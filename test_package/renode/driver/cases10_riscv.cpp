// RISC-V 64 板级 driver：与 cases10_arm.cpp 同构，退出改用 virt 机的 finisher 字。
//
// finisher 约定见 rv64_runtime.cpp / bayes_matrix.cpp：向 0x100000 写
// (code << 16) | 0x5555，监控器读回低 16 位校验 magic。

#include <cstddef>
#include <cstdint>
#include <string>

#include "cases10_run.hpp"

#define FINISHER_ADDR 0x100000UL
#define FINISHER_MAGIC 0x5555U

// Finisher 退出：写 (code<<16)|0x5555，run_cases10.py 从 monitor 读回精确判定。
extern "C" void riscv_exit(std::uint32_t code) {
    volatile std::uint32_t* finisher = reinterpret_cast<volatile std::uint32_t*>(FINISHER_ADDR);
    *finisher = (code << 16U) | FINISHER_MAGIC;
    for (;;) {
        __asm__ volatile("wfi");
    }
}

extern char _binary_model_bin_start;
extern char _binary_model_bin_end;

extern "C" {
char cases10_out[12288];
unsigned cases10_len = 0;
}

// 编译期开关：板级没有 argv，所以测量配置走 -D。
//   CASES10_ENGINE  0=both 1=rule only 2=bayes only
//   CASES10_ROUNDS  重复轮数（测量时放大工作量）
//   CASES10_COUNT   仅跑前 N 个算例（0 = 仅装载，用于扣除固定开销）
#ifndef CASES10_ENGINE
#define CASES10_ENGINE 0
#endif
#ifndef CASES10_ROUNDS
#define CASES10_ROUNDS 1
#endif
#ifndef CASES10_COUNT
#define CASES10_COUNT CASES10_NCASES
#endif

static constexpr cases10::Engine kEngine =
    CASES10_ENGINE == 1 ? cases10::Engine::RuleOnly
                        : (CASES10_ENGINE == 2 ? cases10::Engine::BayesOnly : cases10::Engine::Both);

extern "C" int main() {
    cases10::BufferSink sink{cases10_out, sizeof(cases10_out), 0, false};
    cases10::Ctx ctx;
    // rounds > 1 是测量模式：输出会超过 12 KiB 缓冲（10 行/算例 × 18 行 × 轮数），
    // 第一版因此拿到退出码 5 而误判「没跑到退出」。测量不需要文本，只需要「有副作用
    // 让编译器删不掉计算」，所以改走 null_sink —— 与 Linux driver 的 rounds>1 路径一致。
    // 两个测量点（rounds=2/4）都走 null_sink，.bss 与代码布局完全相同，差值才干净。
    ctx.sink = CASES10_ROUNDS > 1 ? cases10::null_sink : cases10::buffer_sink;
    ctx.user = &sink;

    const char* begin = &_binary_model_bin_start;
    const char* end = &_binary_model_bin_end;
    const std::string bytes(begin, static_cast<std::size_t>(end - begin));

    auto model = cases10::load_model_bytes(bytes);
    if (!model.has_value()) {
        riscv_exit(3U);
    }
    cases10::run(model.value(), ctx, CASES10_COUNT, kEngine, CASES10_ROUNDS);
    cases10_len = static_cast<unsigned>(sink.length);
    // rounds>1 走 null_sink 时没人写输出缓冲，--gc-sections 会把这个全局数组整块删掉，
    // 构建脚本的符号检查随即 rc=3。所以必须引用它一次。
    //
    // 只能**读**，不能写。第一版写成无条件的 `cases10_out[0] = ...`，本意只是保活，
    // 实际把每块板输出的第 1 个字节改掉了 —— 两种模式共用这段收尾代码，于是 P2b
    // 31 块全部从第 1 行起逐字节不一致。一次「无害的保活」把整张表的结论全毁了。
    // 现在只在确实需要保活的 rounds>1 分支里读一次。
    if (CASES10_ROUNDS > 1) {
        volatile char keepalive = cases10_out[0];
        (void)keepalive;
    }
    riscv_exit(sink.overflow ? 5U : 0U);
    return 0;
}
