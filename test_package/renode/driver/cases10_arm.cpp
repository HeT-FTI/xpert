// Cortex-M 板级 driver：跑 10 算例，把 token 流写进静态 RAM，再 semihosting 退出。
//
// 与宿主 cases10_run.hpp 编译的是同一段代码 —— 「板级 == 宿主」由构造保证，
// 不是两套实现比对日志。
//
// 为什么写 RAM 而不是 semihosting 写文件：
//   Renode 的 semihosting 文件 I/O 需要在平台描述里额外注册，失败模式（handler 未注册、
//   路径解析、文件缓冲）比「读一块内存」多得多；而读内存是监控器的一条命令。
//
// 退出码：0 = 写完；5 = 输出缓冲溢出（容量不够，属于配置错误）；3 = model.bin 装载失败。

#include <cstddef>
#include <cstdint>
#include <string>

#include "cases10_run.hpp"

extern "C" void arm_exit(std::uint32_t code);

#ifndef CASES10_NO_MODEL
extern char _binary_model_bin_start;
extern char _binary_model_bin_end;
#endif

extern "C" {
// 由仿真器按符号地址读走；容量 12 KiB 覆盖当前 6.8 KB 的黄金文本并留一倍余量。
char cases10_out[12288];
unsigned cases10_len = 0;

// DWT 周期计数：真板上这是「时间」的唯一可信来源（墙钟靠不住，串口日志会改变停顿）。
// Renode 里 DWT 不一定计数，所以它只是可选的旁证；真板标定时读这两个值即可算出
// 每次决策的周期数与 µs，无需再改固件。
unsigned cases10_cycles = 0;
unsigned cases10_cycles_load = 0;
}

namespace {

// DWT CYCCNT：Cortex-M3/M4/M7/M33 都支持。需要先解锁 DEMCR 的 TRCENA，
// 否则 CYCCNT 恒为 0 —— 这是 Cortex-M 上最容易踩的一个坑。
inline void dwt_start() {
    volatile std::uint32_t& demcr = *reinterpret_cast<volatile std::uint32_t*>(0xE000EDFCUL);
    demcr |= (1UL << 24); // TRCENA
    volatile std::uint32_t& cyccnt = *reinterpret_cast<volatile std::uint32_t*>(0xE0001004UL);
    cyccnt = 0;
    volatile std::uint32_t& ctrl = *reinterpret_cast<volatile std::uint32_t*>(0xE0001000UL);
    ctrl |= 1UL; // CYCCNTENA
}

inline std::uint32_t dwt_cycles() {
    return *reinterpret_cast<volatile std::uint32_t*>(0xE0001004UL);
}

} // namespace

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

#ifdef CASES10_NO_MODEL
// 不装载模型只对「传统AI」这一路有意义：别的组合是配置错误，编译期就该炸掉。
static_assert(CASES10_ENGINE == 1, "CASES10_NO_MODEL requires CASES10_ENGINE=1");
#endif

extern "C" int main() {
    cases10::BufferSink sink{cases10_out, sizeof(cases10_out), 0, false};
    cases10::Ctx ctx;
    // rounds > 1 是测量模式：输出会超过 12 KiB 缓冲（10 行/算例 × 18 行 × 轮数），
    // 第一版因此拿到退出码 5 而误判「没跑到退出」。测量不需要文本，只需要「有副作用
    // 让编译器删不掉计算」，所以改走 null_sink —— 与 Linux driver 的 rounds>1 路径一致。
    // 两个测量点（rounds=2/4）都走 null_sink，.bss 与代码布局完全相同，差值才干净。
    ctx.sink = CASES10_ROUNDS > 1 ? cases10::null_sink : cases10::buffer_sink;
    ctx.user = &sink;

    dwt_start();
#ifdef CASES10_NO_MODEL
    // 传统AI（固定逻辑专家系统）不需要模型：不嵌入 model.bin，也不解析 JSON。
    // 低算力选型比较的是「这个方法真正需要多少资源」，而不是测量框架的开销。
    (void)kEngine;
    cases10::Model no_model;
    cases10_cycles_load = dwt_cycles();
    cases10::run(no_model, ctx, CASES10_COUNT, cases10::Engine::RuleOnly, CASES10_ROUNDS);
#else
    const char* begin = &_binary_model_bin_start;
    const char* end = &_binary_model_bin_end;
    const std::string bytes(begin, static_cast<std::size_t>(end - begin));

    auto model = cases10::load_model_bytes(bytes);
    if (!model.has_value()) {
        arm_exit(3U);
    }
    cases10_cycles_load = dwt_cycles(); // 装载开销，可从决策时间里扣除
    cases10::run(model.value(), ctx, CASES10_COUNT, kEngine, CASES10_ROUNDS);
#endif
    cases10_cycles = dwt_cycles();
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
    arm_exit(sink.overflow ? 5U : 0U);
    return 0;
}
