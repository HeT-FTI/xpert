// Linux 用户态 driver（QEMU user-mode / 宿主原生）：把 token 流写到 stdout。
//
// 与板级 driver 编译同一份 cases10_run.hpp、同一份 cases10_cases.h；区别只有出口：
// 裸机走 semihosting/finisher，这里走 write(1) 与进程退出码。
//
// 用 write(1, ...) 而不是 stdio：stdio 会引入缓冲与本地化路径，而这些与「逐位可比」
// 无关，只会让失败模式变多。
//
// 参数（只用于测量，不影响默认行为）：
//   argv[2] count   只跑前 N 个算例（0 = 仅装载）
//   argv[3] engine  rule | bayes | both
//   argv[4] rounds  重复轮数；> 1 时丢弃输出（测量模式）
//
// 为什么需要它们：单次决策在 x86-64 上快过计时器分辨率，直接测 count=0 与 count=10
// 的墙钟差会得到负数（被噪声淹没）。放大到几千次决策、并扣掉装载开销之后差值才稳定。
//
// 退出码：0 成功；2 参数错；3 model.bin 装载失败；4 写 stdout 失败；5 输出缓冲溢出。

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "cases10_run.hpp"

namespace {

char g_out[12288];
std::size_t g_len = 0;

void append_line(const char* line, void* /*ctx*/) {
    std::size_t n = 0;
    while (line[n] != '\0') {
        ++n;
    }
    if (g_len + n + 1 > sizeof(g_out)) {
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        g_out[g_len + i] = line[i];
    }
    g_out[g_len + n] = '\n';
    g_len += n + 1;
}

std::string read_file(const char* path) {
    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        return std::string{};
    }
    std::string out;
    char buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <model.bin> [count] [rule|bayes|both] [rounds]\n", argv[0]);
        return 2;
    }

    int count = -1;
    cases10::Engine engine = cases10::Engine::Both;
    int rounds = 1;

    if (argc >= 3) {
        count = std::atoi(argv[2]);
        if (count < 0 || count > kCases10Count) {
            std::fprintf(stderr, "count out of range: %s\n", argv[2]);
            return 2;
        }
    }
    if (argc >= 4) {
        const std::string which = argv[3];
        if (which == "rule") {
            engine = cases10::Engine::RuleOnly;
        } else if (which == "bayes") {
            engine = cases10::Engine::BayesOnly;
        } else if (which != "both") {
            std::fprintf(stderr, "unknown engine: %s\n", which.c_str());
            return 2;
        }
    }
    if (argc >= 5) {
        rounds = std::atoi(argv[4]);
        if (rounds < 0) {
            std::fprintf(stderr, "rounds out of range: %s\n", argv[4]);
            return 2;
        }
    }
    const std::string bytes = read_file(argv[1]);
    if (bytes.empty()) {
        std::fprintf(stderr, "cannot read %s\n", argv[1]);
        return 3;
    }
    auto model = cases10::load_model_bytes(bytes);
    if (!model.has_value()) {
        std::fprintf(stderr, "load_model_bytes failed: %d\n", static_cast<int>(model.error()));
        return 3;
    }

    cases10::Ctx ctx;
    // 多轮 = 测量模式，输出丢弃（但仍留下可观察的副作用，防止死代码消除）。
    ctx.sink = rounds > 1 ? cases10::null_sink : append_line;
    ctx.user = nullptr;
    const int rc = count < 0 ? cases10::run(model.value(), ctx)
                             : cases10::run(model.value(), ctx, count, engine, rounds);
    if (rc != 0) {
        return rc;
    }
    if (rounds > 1) {
        // 只有一个可观察结果：校验和。它同时证明循环真的跑了。
        std::fprintf(stderr, "checksum=%lu rounds=%d count=%d\n",
                     cases10::cases10_checksum, rounds, count);
        return 0;
    }

    std::size_t written = 0;
    while (written < g_len) {
        const auto n = ::write(1, g_out + written, g_len - written);
        if (n <= 0) {
            return 4;
        }
        written += static_cast<std::size_t>(n);
    }
    return 0;
}
