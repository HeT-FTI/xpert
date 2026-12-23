#!/usr/bin/env python3
"""在 Renode 上跑 cases10 镜像，把静态 RAM 里的 token 流读出来并存盘。

只负责「取数」，不负责判定——判定在 xpert_tmp/algo-vs-hardware/tools/compare_cases10.py，
与宿主黄金输出用同一套比较规则。这样「谁判定」与「谁取数」分开，换判定规则不用改板级。

为什么读内存而不是 semihosting 写文件：见 driver/cases10_arm.cpp 的注释。

用法:
    python3 test_package/renode/run_cases10.py m7  /tmp/c10build/cases10_m7.elf  --out DIR
    python3 test_package/renode/run_cases10.py rv64 /tmp/c10build/cases10_rv64.elf --out DIR
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run_renode as rr  # noqa: E402

BOARDS = {
    "m7": {"platform": "nucleo_f767zi", "exit": "semihost", "virtual_seconds": 4,
           "vendor_board": "ST NUCLEO-F767ZI (Cortex-M7, 软浮点)"},
    "m33": {"platform": "stm32u575", "exit": "semihost", "virtual_seconds": 4,
            "vendor_board": "STM32U575ZI (Cortex-M33, 软浮点)"},
    "rv64": {"platform": "riscv_virt64", "exit": "finisher", "finisher": "0x100000",
             "virtual_seconds": 30,
             "vendor_board": "RISC-V 64 virt (rv64gc, 软浮点)"},
}

# 读内存单次上限：Renode 的 ReadBytes 一次几十 KB 没问题，但仍分块，便于定位截断。
CHUNK = 4096


def read_symbols(sym_path: pathlib.Path) -> dict[str, int]:
    out = {}
    for line in sym_path.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) >= 3:
            out[parts[2]] = int(parts[0], 16)
    return out


def read_bytes(monitor, address: int, count: int) -> bytes:
    """优先用 ReadBytes；失败则退回按字读（慢但兼容）。"""
    buf = bytearray()
    remaining = count
    addr = address
    while remaining > 0:
        n = min(CHUNK, remaining)
        out = monitor.cmd(f"sysbus ReadBytes {addr:#x} {n}")
        # Renode 返回 `0x57, 0x30, ...` 形式；不接受裸两位十六进制，避免与地址混淆。
        hexes = re.findall(r"0x([0-9a-fA-F]{2})\b", out)
        if len(hexes) < n:
            raise RuntimeError(f"ReadBytes 只取到 {len(hexes)}/{n} 字节：{out.strip()[:200]}")
        buf.extend(int(h, 16) for h in hexes[:n])
        remaining -= n
        addr += n
    return bytes(buf)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("target", nargs="?", choices=sorted(BOARDS),
                    help="内置目标；要跑别的板型改用 --platform-file")
    ap.add_argument("elf")
    ap.add_argument("--out", required=True)
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--platform-file", help="任意 .repl 路径，覆盖内置平台")
    ap.add_argument("--name", help="输出文件后缀（默认用 target）")
    ap.add_argument("--exit", choices=("semihost", "finisher"), help="退出通道")
    ap.add_argument("--finisher", help="finisher 地址，默认 0x100000")
    ap.add_argument("--virtual-seconds", type=int, help="仿真时间预算（秒）")
    args = ap.parse_args()

    if args.target:
        board = dict(BOARDS[args.target])
    elif args.platform_file:
        # 任意板型：默认 semihosting 退出；RISC-V 由调用方显式给 --exit finisher。
        board = {"platform": None, "exit": "semihost", "virtual_seconds": 10}
    else:
        ap.error("要么给 target，要么给 --platform-file")
    for key, value in (("exit", args.exit), ("finisher", args.finisher),
                       ("virtual_seconds", args.virtual_seconds)):
        if value is not None:
            board[key] = value
    name = args.name or args.target
    elf = pathlib.Path(args.elf).resolve()
    out_dir = pathlib.Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    sym_path = elf.with_suffix(".sym")
    if not sym_path.exists():
        print(f"FAIL 缺少符号表 {sym_path}（build_cases10.sh 会生成）", file=sys.stderr)
        return 2
    syms = read_symbols(sym_path)
    for need in ("cases10_out", "cases10_len"):
        if need not in syms:
            print(f"FAIL 符号 {need} 不在 {sym_path}", file=sys.stderr)
            return 2

    if args.platform_file:
        platform = pathlib.Path(args.platform_file).resolve()
    else:
        platform = HERE / "platforms" / f"{board['platform']}.repl"
    if not platform.exists():
        print(f"FAIL 平台描述缺失 {platform}", file=sys.stderr)
        return 2

    launcher = rr.find_renode()
    log = tempfile.NamedTemporaryFile("w+", suffix=".log", delete=False)
    port = rr.free_port()
    argv = [launcher, "--disable-xwt", "--plain", "-P", str(port)]
    process = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT, text=True)

    try:
        monitor = rr.Monitor(port, "c10")
        monitor.cmd('mach create "c10"')
        out = monitor.cmd(f"machine LoadPlatformDescription @{platform}")
        if "There was an error" in out:
            raise RuntimeError(f"平台描述被拒：{out.strip()}")
        out = monitor.cmd(f"sysbus LoadELF @{elf}")
        if "There was an error" in out:
            raise RuntimeError(f"镜像被拒：{out.strip()}")

        seconds = int(board["virtual_seconds"])
        out = monitor.cmd('emulation RunFor "00:00:%02d"' % seconds, timeout=600,
                          watch=lambda: rr.abort_note(rr.read_log(log.name)))
        if "There was an error" in out:
            raise RuntimeError(f"仿真失败：{out.strip()}")

        if board["exit"] == "finisher":
            out = monitor.cmd(f"sysbus ReadDoubleWord {board['finisher']}")
            words = re.findall(r"0x([0-9a-fA-F]{8})", out)
            if not words:
                raise RuntimeError(f"finisher 读不回来：{out.strip()}")
            value = int(words[-1], 16)
            if (value & 0xFFFF) != rr.FINISHER_MAGIC:
                raise RuntimeError(f"finisher 0x{value:08x} 缺少 magic，程序没跑到退出")
            code = value >> 16
        else:
            deadline = time.time() + 30
            code = None
            while time.time() < deadline:
                code = rr.semihost_exit(rr.read_log(log.name))
                if code is not None:
                    break
                time.sleep(0.2)
            if code is None:
                raise RuntimeError("日志里没有 semihosting 退出")

        if code != 0:
            raise RuntimeError(f"镜像退出码 {code}（5=输出缓冲溢出，3=model.bin 装载失败）")

        out = monitor.cmd(f"sysbus ReadDoubleWord {syms['cases10_len']:#x}")
        words = re.findall(r"0x([0-9a-fA-F]{8})", out)
        if not words:
            raise RuntimeError(f"cases10_len 读不回来：{out.strip()}")
        length = int(words[-1], 16)
        if not (0 < length <= 12288):
            raise RuntimeError(f"cases10_len={length} 越界（缓冲 12288）")

        payload = read_bytes(monitor, syms["cases10_out"], length)

        # DWT 周期计数（Cortex-M 才有）：真板标定时用它换算时间，
        # Renode 里 DWT 可能不计数，读到 0 就如实记 0，不假装有值。
        cycles = {}
        # 循环变量名不能叫 name：上面刚用 name 定过输出文件名，复用会把每块板的
        # 产物都写成最后一个符号的名字，而且看起来完全正常。
        for sym_name in ("cases10_cycles", "cases10_cycles_load"):
            if sym_name not in syms:
                continue
            out = monitor.cmd(f"sysbus ReadDoubleWord {syms[sym_name]:#x}")
            words = re.findall(r"0x([0-9a-fA-F]{8})", out)
            if words:
                cycles[sym_name] = int(words[-1], 16)
        monitor.close()
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
        log.close()

    text = payload.decode("utf-8", errors="strict")
    target_file = out_dir / f"cases10.{name}.txt"
    target_file.write_text(text, encoding="utf-8")
    rn_log = out_dir / f"cases10.{name}.renode.log"
    rn_log.write_text(pathlib.Path(log.name).read_text(encoding="utf-8", errors="replace"),
                      encoding="utf-8")
    # DWT 周期计数（Cortex-M 才有）：真板标定时用它换算时间。Renode 里 DWT 可能不计数，
    # 读到 0 就如实记 0 —— 不假装有值，也不因此判定失败。
    (out_dir / f"cases10.{name}.cycles.json").write_text(
        json.dumps(
            {"target": name,
             "note": "Cortex-M DWT CYCCNT；真板标定用，Renode 下可能为 0",
             **cycles},
            ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8")
    cyc_txt = f"  cycles={cycles.get('cases10_cycles', '?')}" if cycles else ""
    lines = text.count("\n")
    print(f"[run_cases10] {name}: {length} B, {lines} lines{cyc_txt} -> {target_file}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
