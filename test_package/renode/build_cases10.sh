#!/usr/bin/env bash
# 构建 cases10 板级镜像：10 算例 × 双引擎，输出 token 流到静态 RAM。
#
# 与 build_bayes_matrix.sh 同一套工具链解析、链接脚本与运行时，区别只有两处：
#   1. 源是 cases10_{arm,riscv}.cpp，共用 xpert_tmp 里的 cases10_run.hpp / cases10_cases.h；
#   2. model.bin 总是内嵌（不再按 domain 分镜像）。
#
# 用法: build_cases10.sh <m7|m33|rv64> <out_dir>
#
# 交叉仓库输入：算例与共享实现放在 /home/leon/Desktop/projects/xpert_tmp/algo-vs-hardware
# （受它自己的 git 管理）。可用 CASES10_ROOT 覆盖。这些文件的 sha256 由该目录的
# manifest.json 钉住，改一个字节就会在 P0 门禁里报漂移。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CPU="${1:?usage: build_cases10.sh <m0|m0p|m3|m23|m4|m4f|m7|m33|m55|m85|rv64|rv64imac> <out_dir> [tag] [extra -D...]}"
OUT="${2:?usage: build_cases10.sh <m7|m33|rv64> <out_dir> [tag] [extra -D...]}"
TAG="${3:-}"
shift $(( $# < 3 ? $# : 3 ))
EXTRA_DEFS=("$@")
SUFFIX="${TAG:+_$TAG}"
CASES10_ROOT="${CASES10_ROOT:-$(cd "$ROOT/.." && pwd)/xpert_tmp/algo-vs-hardware}"

[ -f "$CASES10_ROOT/src/cases10_run.hpp" ] || {
    echo "missing $CASES10_ROOT/src/cases10_run.hpp; set CASES10_ROOT" >&2
    exit 2
}

XPERT_TC_ROOT="${XPERT_TC_ROOT:-$ROOT/workspace/toolchains}"
. "$ROOT/test_package/toolchain.sh"
ETL_INC="${ETL_INCLUDE:-$(find "$HOME/.conan2/p" -type d -name etl -path '*/include/etl' 2>/dev/null | head -1 | sed 's|/etl$||')}"
[ -n "$ETL_INC" ] || { echo "ETL headers missing; set ETL_INCLUDE" >&2; exit 2; }
mkdir -p "$OUT"
IMAGE="$OUT/cases10_${CPU}${SUFFIX}.elf"
rm -f "$IMAGE"

# 与宿主完全相同的浮点语义：关收缩、禁 fast-math。P2 的逐位可比性靠这一行。
COMMON=(-O2 -std=c++17 -ffp-contract=off -fno-fast-math
    -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit
    -ffunction-sections -fdata-sections -nostartfiles --specs=nosys.specs
    -DXPERT_NO_HOSTED_MATH "${EXTRA_DEFS[@]}"
    -I"$ROOT/include" -I"$ETL_INC"
    -I"$CASES10_ROOT/src" -I"$CASES10_ROOT/inputs")
MODEL="$ROOT/test_package/resources/kat/bayes_kat/model.bin"

# 每个 cpu 给一组默认内存预算；具体板型用 CASES10_RAM / CASES10_FLASH 覆盖成它自己的数字。
# 这样做是为了让「这块板跑不跑得下」成为一个被链接器强制的事实，而不是表格里的一句话。
case "$CPU" in
    # 低算力档（M0/M0+/M3/M23）：这些核连「小内存预算」的板都要能构建，
    # 用于验证「传统AI 跑得动、自适应AI 跑不动」的算力门槛。默认给 64 KiB RAM /
    # 256 KiB Flash（低端 MCU 的量级），具体型号用 CASES10_RAM/FLASH 覆盖。
    m0)  CORE=cortex-m0;    RAM=65536;  FLASH=262144 ;;
    m0p) CORE=cortex-m0plus; RAM=65536; FLASH=262144 ;;
    m3)  CORE=cortex-m3;    RAM=65536;  FLASH=262144 ;;
    m23) CORE=cortex-m23;   RAM=65536;  FLASH=262144 ;;
    m4)  CORE=cortex-m4;  RAM=786432;  FLASH=2097152 ;;
    # M4F：GCC 的 -mcpu 只认 cortex-m4，FPU 靠 -mfpu 开。本表全程用软浮点 ABI
    # （与 P2 的 M7/M33 一致，跨组逐位可比），所以这里刻意不加 -mfpu：
    # 芯片有 FPU，但这次的镜像不用它。备注里会写明这一点。
    m4f) CORE=cortex-m4; RAM=786432;  FLASH=2097152 ;;
    m7)  CORE=cortex-m7;  RAM=786432;  FLASH=2097152 ;;
    m33) CORE=cortex-m33; RAM=786432;  FLASH=2097152 ;;
    m55) CORE=cortex-m55; RAM=786432;  FLASH=2097152 ;;
    m85) CORE=cortex-m85; RAM=786432;  FLASH=2097152 ;;
    rv64)     CORE=rv64;     RAM=268435456; FLASH=0 ;;
    rv64imac) CORE=rv64imac; RAM=268435456; FLASH=0 ;;
    *) echo "invalid cpu: $CPU" >&2; exit 2 ;;
esac
RAM="${CASES10_RAM:-$RAM}"
FLASH="${CASES10_FLASH:-$FLASH}"

# 传统AI（固定逻辑专家系统）不需要 model.bin：设置 CASES10_NO_MODEL=1 时
# 既不内嵌模型也不编进 JSON/模型解析，量到的才是这个方法真正的资源占用。
NO_MODEL="${CASES10_NO_MODEL:-0}"
if [ "$NO_MODEL" = 1 ]; then
    COMMON+=(-DCASES10_NO_MODEL)
fi

if [ "$CPU" = rv64 ] || [ "$CPU" = rv64imac ]; then
    GXX=$(xp_toolchain_cc riscv-none-elf riscv-none-elf-g++ "${RISCV_GXX:-}")
    OBJCOPY=$(xp_toolchain_cc riscv-none-elf riscv-none-elf-objcopy "${RISCV_OBJCOPY:-}")
    NM=$(xp_toolchain_cc riscv-none-elf riscv-none-elf-nm "${RISCV_NM:-}")
    # rv64imac = Kendryte K210 这类没有 F/D 扩展的核：软浮点、lp64 ABI。
    # 与 rv64gc/lp64d 相比是另一条数值路径，不能靠「同是 RV64」推定结果相同。
    if [ "$CPU" = rv64imac ]; then
        MARCH=(-march=rv64imac -mabi=lp64)
    else
        MARCH=(-march=rv64gc -mabi=lp64d)
    fi
    EXTRA=("${MARCH[@]}" -mcmodel=medany -fno-builtin
        -Wl,--defsym,dram_length="$RAM" -T "$HERE/link/riscv64.ld" -Wl,--gc-sections)
    SOURCES=("$HERE/driver/cases10_riscv.cpp" "$ROOT/src/engine/bayes/model.cpp"
        "$ROOT/src/engine/bayes/json.cpp" "$HERE/driver/rv64_runtime.cpp" "$HERE/driver/rv64_start.S")
    FORMAT=elf64-littleriscv; ARCH=riscv
else
    GXX=$(xp_toolchain_cc arm-none-eabi arm-none-eabi-g++ "${ARM_EABI_GXX:-}")
    OBJCOPY=$(xp_toolchain_cc arm-none-eabi arm-none-eabi-objcopy "${ARM_EABI_OBJCOPY:-}")
    NM=$(xp_toolchain_cc arm-none-eabi arm-none-eabi-nm "${ARM_EABI_NM:-}")
    EXTRA=(-mcpu="$CORE" -mthumb -Wl,--defsym,ram_length="$RAM",--defsym,flash_length="$FLASH"
        -T "$HERE/link/bayes_cortexm.ld" -Wl,--gc-sections)
    SOURCES=("$HERE/driver/cases10_arm.cpp" "$ROOT/src/engine/bayes/model.cpp"
        "$ROOT/src/engine/bayes/json.cpp" "$HERE/driver/bayes_arm_runtime.cpp"
        "$HERE/driver/bayes_arm_start.S")
    FORMAT=elf32-littlearm; ARCH=arm
fi

# 把「这一版镜像到底由哪套编译器产出」打进日志。P2/P2b 的报告要能回答这个问题，
# 否则「用固定工具链跑的」只是一句话——PATH 上恰好有个同名程序就会静默换掉编译器。
xpert_toolchain_report

if [ "$NO_MODEL" = 1 ]; then
    # 去掉模型解析两件套；bayes 分支在 CASES10_ENGINE=1 下是死代码，--gc-sections 会丢掉。
    KEEP=()
    for f in "${SOURCES[@]}"; do
        case "$f" in
            */engine/bayes/model.cpp|*/engine/bayes/json.cpp) ;;
            *) KEEP+=("$f") ;;
        esac
    done
    SOURCES=("${KEEP[@]}")
else
    MODEL_OBJECT="$OUT/model_${CPU}.o"
    (cd "$(dirname "$MODEL")" && "$OBJCOPY" -I binary -O "$FORMAT" -B "$ARCH" \
        --rename-section .data=.rodata,alloc,load,readonly,data,contents \
        model.bin "$MODEL_OBJECT")
    SOURCES+=("$MODEL_OBJECT")
fi

"$GXX" "${EXTRA[@]}" "${COMMON[@]}" "${SOURCES[@]}" -o "$IMAGE"

# 符号地址交给运行脚本读内存；抓不到就当场失败，避免运行到一半才发现读错地址。
EXTRA_SYMS='$3=="cases10_out"||$3=="cases10_len"'
if [ "$CPU" != rv64 ] && [ "$CPU" != rv64imac ]; then
    # DWT 周期计数只在 Cortex-M 上有意义；RISC-V 没有这个外设。
    EXTRA_SYMS="$EXTRA_SYMS||\$3==\"cases10_cycles\"||\$3==\"cases10_cycles_load\""
fi
SYMFILE="$OUT/cases10_${CPU}${SUFFIX}.sym"
"$NM" "$IMAGE" | awk "$EXTRA_SYMS" > "$SYMFILE"
# 必须查带 tag 的那个 .sym：写成 ${CPU}.sym 时会读到别的构建留下的旧文件，
# 于是「符号齐了」这句话对当前镜像并不成立（带 tag 构建一律 rc=3）。
for sym in cases10_out cases10_len; do
    grep -q " $sym\$" "$SYMFILE" || {
        echo "symbol $sym missing from $IMAGE (looked in $SYMFILE)" >&2; exit 3; }
done

size_out=$("$NM" -S "$IMAGE" | awk '$4=="cases10_out"{print "0x"$2}')
echo "[build_cases10] $CPU${SUFFIX}: $IMAGE (RAM=$RAM FLASH=$FLASH out=$size_out)"
cat "$SYMFILE"
