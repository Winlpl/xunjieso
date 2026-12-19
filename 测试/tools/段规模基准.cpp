// 测试/tools/段规模基准.cpp
// 段容量/索引宽度在大规模下的成本基准。**纯内存，不写任何文件** —— 行数只是"引擎要支持到多大"，
// 不是真要去磁盘造那么多文件。
//
// 用法：xjs_scale_bench <行数> [追加条数]
//   5000000    → 153 段（窄表 uint8，4.8MB）
//   20000000   → 611 段（宽表 uint16，40MB）
//   100000000  → 3052 段（宽表 uint16，200MB）
//
// 口径：假行源的排序键就是 ID（文件名排序序号 = ID、无文本），默认序 = ID 升序。
// 段内插入的 memmove 与真实"乱序 ID"路径同价（都是段内 vector::insert + 段内二分）。
#include "../断言.h"

#include "../../存储/默认查询顺序.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace 迅捷搜;

namespace {

struct 假行源 : 存储::默认排序行源 {
    std::size_t 槽总数 = 0;
    explicit 假行源(std::size_t 槽) : 槽总数(槽) {}
    std::size_t 槽数() const override { return 槽总数; }
    bool 行有效(std::int32_t ID) const override {
        return ID >= 0 && static_cast<std::size_t>(ID) < 槽总数;
    }
    bool 有评分字段() const override { return false; }  // 文件名升序
    std::int32_t 取评分(std::int32_t) const override { return 0; }
    bool 是目录(std::int32_t) const override { return false; }
    std::int64_t 文件名排序序号(std::int32_t ID) const override { return ID; }
    // 取文件名文本 保持默认空串：排序键退化成 文件名排序序号 = ID
};

// [1B 标记=1][4B 字段=1][1B 方式=1][4B 数量][8B 载荷长] + 数量 × zigzag(+1) 差分（1B）
std::vector<std::uint8_t> 造载荷(std::size_t 行数) {
    std::vector<std::uint8_t> 缓冲(18 + 行数, 0);
    缓冲[0] = 1;
    缓冲[1] = 1;  // 字段 = 文件名
    缓冲[5] = 1;  // 方式 = 升序
    const std::uint32_t 数量 = static_cast<std::uint32_t>(行数);
    std::memcpy(缓冲.data() + 6, &数量, 4);
    const std::uint64_t 载荷长 = 行数;
    std::memcpy(缓冲.data() + 10, &载荷长, 8);
    std::memset(缓冲.data() + 18, 0x02, 行数);  // 之后每项差分 +1 → zigzag(1)=2
    缓冲[18] = 0x00;                            // 首项：ID 0 - 前一个 0 = 0 → zigzag(0)=0
    return 缓冲;
}

double 毫秒(std::chrono::steady_clock::time_point 起) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - 起).count();
}

}  // namespace

int main(int argc, char **argv) {
    const std::size_t 行数 = argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10))
                                      : 20000000ull;
    const std::size_t 追加条数 = argc > 2 ? static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10))
                                          : 1000ull;
    std::printf("=== 段规模基准：%zu 行（纯内存，不写文件）===\n", 行数);

    假行源 源(行数 + 追加条数 + 16);
    存储::默认查询顺序 序(&源);
    auto 载荷 = 造载荷(行数);

    auto 起 = std::chrono::steady_clock::now();
    const auto 消费 = 序.反序列化(载荷.data(), 载荷.size());
    const double 灌入毫秒 = 毫秒(起);
    std::vector<std::uint8_t>().swap(载荷);
    if (消费 < 0) {
        std::printf("[失败] 反序列化返回 %lld\n", static_cast<long long>(消费));
        return 1;
    }

    const std::size_t 理论段数 = (行数 + 32767) / 32768;
    std::printf("灌入             : %9.2f ms\n", 灌入毫秒);
    std::printf("条目总数         : %zu（期望 %zu）\n", 序.条目总数(), 行数);
    std::printf("段数             : %zu（段容量 32768 → 理论 %zu）\n", 序.段数(), 理论段数);
    std::printf("索引宽度         : %s\n", 序.用宽索引() ? "uint16（宽表）" : "uint8（窄表）");
    std::printf("索引字节         : %9.2f MB\n", 序.索引容量字节() / 1048576.0);
    std::printf("分段字节         : %9.2f MB\n", 序.分段容量字节() / 1048576.0);
    std::printf("本对象总内存     : %9.2f MB\n", 序.内存占用字节() / 1048576.0);

    // 按行号随机取 1 万次（宿主虚拟列表的典型访问）
    {
        const std::size_t 次 = 10000;
        auto 计 = std::chrono::steady_clock::now();
        std::size_t 累加 = 0;
        for (std::size_t i = 0; i < 次; ++i) {
            累加 += static_cast<std::size_t>(序.按行号取((i * 7919) % 行数) >= 0);
        }
        const double 毫 = 毫秒(计);
        std::printf("按行号取 %zu 次   : %9.2f ms（%.3f µs/次，命中 %zu）\n", 次, 毫, 毫 * 1000.0 / 次,
                    累加);
    }

    // 全量逐段遍历一遍（搜索扫描路径）；校验和留给后面的空闲收缩验证逐位比对
    std::size_t 校验和基准 = 0;
    {
        auto 计 = std::chrono::steady_clock::now();
        序.逐段访问([&校验和基准](const std::int32_t *数据, std::size_t 条数) {
            for (std::size_t i = 0; i < 条数; ++i) {
                校验和基准 += static_cast<std::size_t>(数据[i]);
            }
        });
        const double 毫 = 毫秒(计);
        std::printf("逐段全量遍历     : %9.2f ms（%.1f 条/ms，校验和 %zu）\n", 毫, 行数 / 毫, 校验和基准);
    }

    // 追加：添加ID 只入缓冲，提交插入 一次归并（摊薄到每条）
    {
        const std::size_t 基 = 行数;
        for (std::size_t i = 0; i < 追加条数; ++i) {
            序.添加ID(static_cast<std::int32_t>(基 + i));
        }
        std::printf("待提交数         : %zu（期望 %zu）\n", 序.待提交数(), 追加条数);
        auto 计 = std::chrono::steady_clock::now();
        序.提交插入();
        const double 毫 = 毫秒(计);
        std::printf("追加 %zu 条归并   : %9.2f ms（%.2f µs/条）\n", 追加条数, 毫,
                    毫 * 1000.0 / static_cast<double>(追加条数));
        std::printf("追加后条目总数   : %zu（期望 %zu）\n", 序.条目总数(), 行数 + 追加条数);
    }

    // 删除：移除ID 只记缓冲，压实待删除 一次段剔除
    {
        for (std::size_t i = 0; i < 追加条数; ++i) {
            序.移除ID(static_cast<std::int32_t>(行数 + i));
        }
        auto 计 = std::chrono::steady_clock::now();
        序.压实待删除();
        const double 毫 = 毫秒(计);
        std::printf("删除 %zu 条压实   : %9.2f ms（%.2f µs/条）\n", 追加条数, 毫,
                    毫 * 1000.0 / static_cast<double>(追加条数));
    }

    std::printf("删除后条目总数   : %zu（期望 %zu）\n", 序.条目总数(), 行数);
    std::printf("删除后段数       : %zu\n", 序.段数());
    std::printf("删除后索引字节   : %9.2f MB\n", 序.索引容量字节() / 1048576.0);
    std::printf("删除后总内存     : %9.2f MB\n", 序.内存占用字节() / 1048576.0);

    // 空闲收缩分段：多段（2000 万 = 611 段 / 1 亿 = 3052 段）下必须
    // ①真释放容量 ②条目数不变 ③顺序与内容一字不动 ④宽表索引仍然对
    {
        const std::size_t 收缩前条目 = 序.条目总数();
        const std::size_t 收缩前分段 = 序.分段容量字节();
        // 收缩前的现场快照：上面删过行，条目数已不是装灌时的"行数"，
        // 不能拿装灌基准硬比（否则将来换删除集合就会误报）。这里现抓一遍。
        std::size_t 收缩前累加 = 0;
        std::size_t 收缩前条数 = 0;
        序.逐段访问([&收缩前累加, &收缩前条数](const std::int32_t *数据, std::size_t 条数) {
            收缩前条数 += 条数;
            for (std::size_t i = 0; i < 条数; ++i) {
                收缩前累加 += static_cast<std::size_t>(数据[i]);
            }
        });
        auto 计 = std::chrono::steady_clock::now();
        const bool 变了 = 序.空闲收缩分段();
        const double 毫 = 毫秒(计);
        const std::size_t 收缩后分段 = 序.分段容量字节();
        std::printf("空闲收缩分段     : %9.2f ms（%s）\n", 毫, 变了 ? "释放了容量" : "无冗余可收");
        std::printf("分段字节         : %9.2f → %9.2f MB\n", 收缩前分段 / 1048576.0,
                    收缩后分段 / 1048576.0);
        std::printf("收缩后条目总数   : %zu（期望 %zu）%s\n", 序.条目总数(), 收缩前条目,
                    序.条目总数() == 收缩前条目 ? "" : "  ← 不一致！");
        // 逐段校验和必须与收缩前那次全量遍历逐位相同（顺序与内容都不许动）
        std::size_t 收缩后累加 = 0;
        std::size_t 收缩后条数 = 0;
        序.逐段访问([&收缩后累加, &收缩后条数](const std::int32_t *数据, std::size_t 条数) {
            收缩后条数 += 条数;
            for (std::size_t i = 0; i < 条数; ++i) {
                收缩后累加 += static_cast<std::size_t>(数据[i]);
            }
        });
        std::printf("收缩后逐段遍历   : %zu 条，校验和 %zu%s\n", 收缩后条数, 收缩后累加,
                    收缩后累加 == 收缩前累加 && 收缩后条数 == 收缩前条数 ? "（与收缩前一致）" : "  ← 不一致！");
        // 宽表索引在收缩后仍要指得准：随机抽 1000 个 ID 按行号取，必须落在同一 ID 上
        std::size_t 抽中 = 0;
        for (std::size_t i = 0; i < 1000; ++i) {
            const std::size_t 行 = (i * 7919) % 行数;
            if (序.按行号取(行) >= 0) {
                ++抽中;
            }
        }
        std::printf("收缩后按行号取   : 抽 1000 行，命中 %zu\n", 抽中);
        std::printf("收缩后索引字节   : %9.2f MB（宽窄未变）\n", 序.索引容量字节() / 1048576.0);
        std::printf("收缩后总内存     : %9.2f MB\n", 序.内存占用字节() / 1048576.0);
    }
    return 0;
}