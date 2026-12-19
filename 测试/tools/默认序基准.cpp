// 测试/tools/默认序基准.cpp
// 量 默认查询顺序 在 470 万行规模下的批末归并成本（同步风暴期写锁内唯一的 O(N) 步骤）。
// 用法：xjs_default_order_bench [行数] [每次插入数] [轮数]
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../../存储/默认查询顺序.h"

namespace {

struct 假源 : 迅捷搜::存储::默认排序行源 {
    std::size_t 总槽 = 0;
    std::size_t 有效槽 = 0;

    std::size_t 槽数() const override { return 总槽; }
    bool 行有效(std::int32_t ID) const override {
        return ID >= 0 && static_cast<std::size_t>(ID) < 有效槽;
    }
    std::int32_t 取评分(std::int32_t) const override { return 0; }
    std::int64_t 文件名排序序号(std::int32_t ID) const override {
        // 伪随机名字序号：逼近真实库的键分布（避免顺序键让归并走最便宜路径）
        const std::uint64_t x = static_cast<std::uint64_t>(ID) * 2654435761ull;
        return static_cast<std::int64_t>((x >> 7) % 4000000ull);
    }
    bool 是目录(std::int32_t) const override { return false; }
    bool 有评分字段() const override { return true; }
};

}  // namespace

int main(int argc, char **argv) {
    std::size_t 行数 = (argc > 1) ? static_cast<std::size_t>(std::atoll(argv[1])) : 4700000;
    const std::size_t 每次插入 = (argc > 2) ? static_cast<std::size_t>(std::atoll(argv[2])) : 1024;
    const std::size_t 轮数 = (argc > 3) ? static_cast<std::size_t>(std::atoll(argv[3])) : 50;

    假源 源;
    源.总槽 = 行数 + 每次插入 * 轮数 + 16;
    源.有效槽 = 行数;

    迅捷搜::存储::默认查询顺序 序(&源);
    auto t0 = std::chrono::steady_clock::now();
    序.刷新();
    auto t1 = std::chrono::steady_clock::now();
    std::printf("刷新 %zu 行：%.1f ms\n", 行数,
                std::chrono::duration<double, std::milli>(t1 - t0).count());

    double 合计 = 0;
    double 最长 = 0;
    double 确认合计 = 0;
    double 确认最长 = 0;
    std::int32_t 下一个 = static_cast<std::int32_t>(源.有效槽);
    const std::size_t 总插入 = 每次插入 * 轮数;
    for (std::size_t 轮 = 0; 轮 < 轮数; ++轮) {
        for (std::size_t i = 0; i < 每次插入; ++i) {
            序.添加ID(下一个++);
        }
        源.有效槽 = static_cast<std::size_t>(下一个);  // 新行在库侧已有效
        auto a = std::chrono::steady_clock::now();
        序.准备归并();
        auto b = std::chrono::steady_clock::now();
        序.确认归并();
        auto c = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(b - a).count();
        const double 确认ms = std::chrono::duration<double, std::milli>(c - b).count();
        合计 += ms;
        确认合计 += 确认ms;
        if (ms > 最长) 最长 = ms;
        if (确认ms > 确认最长) 确认最长 = 确认ms;
    }
    const std::size_t 已插入 = 总插入;
    std::printf("准备归并 %zu 次（每次 %zu 条，总 %zu 条）：平均 %.2f ms，最长 %.2f ms\n",
                轮数, 每次插入, 已插入, 合计 / static_cast<double>(轮数), 最长);
    std::printf("确认归并（写锁内 O(1) 换入）：平均 %.3f ms，最长 %.3f ms\n",
                确认合计 / static_cast<double>(轮数), 确认最长);
    std::printf("折合 10 万条新增：读锁内 %.1f ms（不挡 GUI 读者），写锁内 %.1f ms\n",
                合计 / static_cast<double>(轮数) * (100000.0 / static_cast<double>(每次插入)),
                确认合计 / static_cast<double>(轮数) * (100000.0 / static_cast<double>(每次插入)));

    // 删除阶段：模拟同步删除风暴里逐条 移除ID（旧实现每条 vector::erase 要 memmove 整数组）。
    // 批量压实版本会把 K 条删除压成批末一次 O(N) 单遍压实，这里量 逐条成本 + 一次压实成本。
    const std::size_t 每次删除 = 每次插入;  // 与插入同量级，便于对照
    const std::size_t 删除轮数 = 轮数;
    double 逐条合计 = 0;
    double 逐条最长 = 0;
    double 压实合计 = 0;
    for (std::size_t 轮 = 0; 轮 < 删除轮数; ++轮) {
        const std::int32_t 起点 = static_cast<std::int32_t>(轮 * 每次删除);
        auto d0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < 每次删除; ++i) {
            auto 单条0 = std::chrono::steady_clock::now();
            序.移除ID(起点 + static_cast<std::int32_t>(i));
            const double 单条ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - 单条0)
                                      .count();
            if (单条ms > 逐条最长) 逐条最长 = 单条ms;
        }
        auto d1 = std::chrono::steady_clock::now();
        auto d2 = std::chrono::steady_clock::now();
        序.压实待删除();  // D-225：批末一次 O(N) 单遍压实（K 条删除只付一次）
        auto d3 = std::chrono::steady_clock::now();
        压实合计 += std::chrono::duration<double, std::milli>(d3 - d2).count();
        逐条合计 += std::chrono::duration<double, std::milli>(d1 - d0).count();
    }
    std::printf("逐条 移除ID %zu 次（每次 %zu 条）：平均 %.2f ms/轮（%.1f µs/条），单条最长 %.2f ms\n",
                删除轮数, 每次删除, 逐条合计 / static_cast<double>(删除轮数),
                逐条合计 / static_cast<double>(删除轮数 * 每次删除) * 1000.0, 逐条最长);
    std::printf("批末压实：平均 %.2f ms/轮（Z 条删除合并一次 O(N)）\n",
                压实合计 / static_cast<double>(删除轮数));
    return 0;
}
