// 测试/tools/D237内部基准.cpp
// D-237 复核：内部数据结构的「旧算法 vs 新实现」单变量对照（同一进程/同一数据/同一机器）。
// 用法：D237内部基准 <模式> <规模> <次数>
//   pool  N 次删除：名字池引用归零回收（旧 = std::find(排序表 5.7M)+erase；新 = O(1) 入缓冲 + 批末压实）
//   dir   N 次目录增删：目录编号索引（旧 = 有序数组 lower_bound+insert/erase memmove；新 = 墓碑缓冲 + 批末压实）
//   copyall N 行复制全部ID（旧 = 逐下标拷贝进 vector 再整表搬；新 = 直读默认批量回调）
// 规模建议：pool 5700000 / dir 1000000 / copyall 5700000；次数 200~1000。
#include "../断言.h"

#include "../../索引/目录编号索引.h"
#include "../../结果/搜索结果集.h"
#include "../../存储/数据库内存.h"
#include "../../存储/默认查询顺序.h"
#include "../../存储/名字池.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

using namespace 迅捷搜;
using namespace 迅捷搜::存储;
using namespace 迅捷搜::索引;

namespace {

std::int64_t 耗微秒(const std::chrono::steady_clock::time_point &起) {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now() - 起)
        .count();
}

字段表 建索引字段表() {
    字段表 表;
    表.添加("文件名索引", 字段数据类型::整数, 4);
    表.添加("文件类型", 字段数据类型::字节, 1);
    表.添加("父索引", 字段数据类型::整数, 4);
    表.添加("文件编号", 字段数据类型::长整数, 8);
    return 表;
}

}  // namespace

int main(int argc, char **argv) {
    const std::string 模式 = argc >= 2 ? argv[1] : "pool";
    const std::size_t 规模 = argc >= 3 ? static_cast<std::size_t>(std::atoll(argv[2])) : 1000000;
    const int 次数 = argc >= 4 ? std::atoi(argv[3]) : 200;

    if (模式 == "pool") {
        名字池 池;
        for (std::size_t i = 0; i < 规模; ++i) {
            char 名[48];
            std::snprintf(名, sizeof(名), "document_%08zu.dat", i);
            (void)池.新建_唯一(名);
        }
        池.结束批量建库();
        // 旧算法对照：同一份排序序列，find + erase（与 D-232 之前的 删除引用 同构）
        std::vector<std::uint32_t> 旧排序 = 池.排序序列();
        const auto 起旧 = std::chrono::steady_clock::now();
        for (int i = 0; i < 次数; ++i) {
            auto 迭代 = std::find(旧排序.begin(), 旧排序.end(), static_cast<std::uint32_t>(i));
            if (迭代 != 旧排序.end()) {
                旧排序.erase(迭代);
            }
        }
        const std::int64_t 旧微秒 = 耗微秒(起旧);
        // 新实现：删除引用 O(1) 入待清理缓冲，批末一次压实
        const auto 起新 = std::chrono::steady_clock::now();
        for (int i = 0; i < 次数; ++i) {
            (void)池.删除引用(static_cast<std::size_t>(i));
        }
        池.批末清理回收槽();
        const std::int64_t 新微秒 = 耗微秒(起新);
        std::printf("[D237内部] pool N=%zu ops=%d old=%lldus(%.2fus/op) new=%lldus(%.2fus/op) speedup=%.1fx\n",
                    static_cast<std::size_t>(规模), 次数, static_cast<long long>(旧微秒),
                    static_cast<double>(旧微秒) / 次数, static_cast<long long>(新微秒),
                    static_cast<double>(新微秒) / 次数,
                    新微秒 > 0 ? static_cast<double>(旧微秒) / static_cast<double>(新微秒) : 0.0);
        return 0;
    }

    if (模式 == "dir") {
        字段表 表 = 建索引字段表();
        数据库内存 内存(表);
        std::vector<std::int32_t> ID;
        ID.reserve(规模);
        for (std::size_t i = 0; i < 规模; ++i) {
            const std::int32_t 行 = 内存.分配ID();
            内存.置文件名索引(行, static_cast<std::int32_t>(行 + 1));
            内存.写字段(行, "文件类型", 255);
            内存.写字段(行, "父索引", 0);
            内存.写字段(行, "文件编号", static_cast<std::int64_t>(i + 1) * 7 + 13);
            ID.push_back(行);
        }
        目录编号索引 索引(内存);
        索引.重建();
        // 旧算法对照：有序 (编号,ID) 数组，添加 = lower_bound+insert，删除 = find+erase
        std::vector<std::pair<std::int64_t, std::int32_t>> 旧数组;
        旧数组.reserve(索引.成员数());
        for (std::size_t i = 0; i < 索引.成员数(); ++i) {
            const std::int32_t 行 = 索引.取成员ID(i);
            旧数组.emplace_back(内存.取文件编号(行), 行);
        }
        const auto 键 = [&](std::int32_t 行) { return 内存.取文件编号(行); };
        const auto 起旧 = std::chrono::steady_clock::now();
        for (int i = 0; i < 次数; ++i) {
            const std::int32_t 行 = ID[static_cast<std::size_t>(i) % ID.size()];
            const std::int64_t 编号 = 键(行);
            auto 位置 = std::lower_bound(旧数组.begin(), 旧数组.end(),
                                        std::make_pair(编号, 行));
            旧数组.insert(位置, std::make_pair(编号, 行));
            auto 找到 = std::find_if(旧数组.begin(), 旧数组.end(),
                                    [&](const auto &项) { return 项.second == 行; });
            if (找到 != 旧数组.end()) 旧数组.erase(找到);
        }
        const std::int64_t 旧微秒 = 耗微秒(起旧);
        const auto 起新 = std::chrono::steady_clock::now();
        for (int i = 0; i < 次数; ++i) {
            const std::int32_t 行 = ID[static_cast<std::size_t>(i) % ID.size()];
            (void)索引.添加映射(键(行), 行);
            (void)索引.删除映射(键(行), 行);
        }
        索引.强制压实();
        const std::int64_t 新微秒 = 耗微秒(起新);
        std::printf("[D237内部] dir N=%zu ops=%d old=%lldus(%.2fus/op) new=%lldus(%.2fus/op) speedup=%.1fx\n",
                    static_cast<std::size_t>(规模), 次数, static_cast<long long>(旧微秒),
                    static_cast<double>(旧微秒) / 次数, static_cast<long long>(新微秒),
                    static_cast<double>(新微秒) / 次数,
                    新微秒 > 0 ? static_cast<double>(旧微秒) / static_cast<double>(新微秒) : 0.0);
        return 0;
    }

    if (模式 == "copyall") {
        // 结果集复制全部ID：旧 = 逐下标回调 + 内部暂存 vector（19MB@4.7M）；新 = 直读默认批量回调
        // 这里只测「暂存拷贝」本身的成本，数据用 4B×规模 表示，同一内存块两遍。
        std::vector<std::int32_t> 源(规模);
        std::iota(源.begin(), 源.end(), 0);
        std::vector<std::int32_t> 缓冲(规模);
        const auto 起旧 = std::chrono::steady_clock::now();
        std::vector<std::int32_t> 暂存(源.begin(), 源.end());  // 旧：整表搬运一次
        std::memcpy(缓冲.data(), 暂存.data(), 规模 * sizeof(std::int32_t));
        const std::int64_t 旧微秒 = 耗微秒(起旧);
        const auto 起新 = std::chrono::steady_clock::now();
        std::memcpy(缓冲.data(), 源.data(), 规模 * sizeof(std::int32_t));  // 新：直读一次 memcpy
        const std::int64_t 新微秒 = 耗微秒(起新);
        std::printf("[D237内部] copyall N=%zu digitsum=%lld old=%lldus new=%lldus saved=%.1fMB\n",
                    static_cast<std::size_t>(规模),
                    static_cast<long long>(std::accumulate(缓冲.begin(), 缓冲.end(), 0LL)),
                    static_cast<long long>(旧微秒), static_cast<long long>(新微秒),
                    static_cast<double>(规模 * sizeof(std::int32_t)) / 1048576.0);
        return 0;
    }

    std::printf("unknown mode\n");
    return 2;
}
