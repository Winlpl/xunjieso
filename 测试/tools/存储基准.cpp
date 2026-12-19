// 测试/tools/存储基准.cpp
// 目的：量化 数据库内存 的区块访问热路径，确认对齐旧源“区块数组直寻、无逐行指针/内存池”
//       后没有退化成按字段名查表；同时报告 4 必建 vs 加 6 可选字段的常驻区块字节。
// 用法：从 xunjieso/build/windows-x64/测试/Release 运行；不写盘、不依赖测试框架。
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../存储/数据库内存.h"
#include "../../存储/字段表.h"
#include "../../存储/名字池.h"
#include "../../索引/盘符入库器.h"
#include "../../索引/索引集合.h"

using namespace 迅捷搜::存储;
using namespace 迅捷搜::索引;

namespace {

字段表 建四字段表() {
    字段表 表;
    表.添加("文件名索引", 字段数据类型::整数, 4);
    表.添加("文件类型", 字段数据类型::字节, 1);
    表.添加("父索引", 字段数据类型::整数, 4);
    表.添加("文件编号", 字段数据类型::长整数, 8);
    return 表;
}

[[maybe_unused]] 字段表 建全字段表() {
    字段表 表 = 建四字段表();
    表.添加("文件评分", 字段数据类型::短整数, 2);
    表.添加("文件大小", 字段数据类型::长整数, 6);
    表.添加("修改时间", 字段数据类型::时间, 5);
    表.添加("文件属性", 字段数据类型::短整数, 2);
    表.添加("创建时间", 字段数据类型::时间, 5);
    表.添加("访问时间", 字段数据类型::时间, 5);
    return 表;
}

}  // namespace

int main() {
    constexpr std::int32_t 行数 = 4'000'000;
    constexpr int 轮数 = 5;

    字段表 表 = 建四字段表();
    数据库内存 库(表);
    const auto 建起 = std::chrono::steady_clock::now();
    if (!库.预建区块(行数)) {
        std::printf("预建区块失败\n");
        return 2;
    }
    for (std::int32_t ID = 0; ID < 行数; ++ID) {
        库.置文件名索引(ID, ID);
        库.写字段(ID, "父索引", ID * 3 + 1);
        库.写字段(ID, "文件编号", static_cast<std::int64_t>(ID) * 7 + 3);
    }
    const auto 建止 = std::chrono::steady_clock::now();

    const std::size_t 理论块字节 = static_cast<std::size_t>(行数) * 17;
    const std::size_t 实际 = 库.内存占用字节();
    std::printf("4 必建字段：%d 行，行宽 %u，理论块字节 %zu，实际区块容量 %zu，固定头/尾块差额 %zu\n",
                static_cast<int>(行数), 库.行宽(), 理论块字节, 实际, 实际 - 理论块字节);
    std::printf("旧源数据表占用口径（槽数×行宽 + 空ID×4）%zu 字节\n", 库.行数据占用字节());
    std::printf("全字段（4+6）理论块字节 %zu（每行 42B，仅作对比，不实际分配）\n",
                static_cast<std::size_t>(行数) * 42);

    // 旧源直寻基线：连续行区 + 父索引 offset=5 直接取 4 字节。
    std::vector<std::uint8_t> 原始(理论块字节, 0);
    for (std::int32_t ID = 0; ID < 行数; ++ID) {
        const std::int32_t 值 = ID * 3 + 1;
        std::memcpy(原始.data() + static_cast<std::size_t>(ID) * 17 + 5, &值, 4);
    }

    // 旧源同口径模拟：块号查表 + 越界检查 + 行首 -2 哨兵检查 + 父偏移直读。
    // 关键：旧源行区也是 31 个独立区块（不是一整段连续 68MB），这里同样分块分配，
    // 避免用“连续大数组”把旧算法测得比真实实现更快。只用于量化结构开销，不是旧 DLL 实测。
    const std::size_t 运行行宽 = 库.行宽();
    const std::size_t 运行槽数 = 库.槽数();
    const std::uint32_t 运行父偏移 = 表.取偏移("父索引");
    const std::size_t 模拟块数 = (行数 + 131071) / 131072;
    std::vector<std::vector<std::uint8_t>> 旧块(
        模拟块数, std::vector<std::uint8_t>(static_cast<std::size_t>(131072) * 运行行宽, 0));
    std::vector<std::uint8_t*> 块指针(模拟块数, nullptr);
    for (std::size_t 块 = 0; 块 < 模拟块数; ++块) {
        块指针[块] = 旧块[块].data();
    }
    for (std::int32_t ID = 0; ID < 行数; ++ID) {
        std::uint8_t* 行 = 块指针[static_cast<std::size_t>(ID) >> 17] +
                           (static_cast<std::size_t>(ID) & 131071) * 运行行宽;
        const std::int32_t 值 = ID * 3 + 1;
        std::memcpy(行 + 运行父偏移, &值, 4);
    }
    const auto 旧源取父索引 = [&](std::int32_t ID) -> std::int32_t {
        if (static_cast<std::size_t>(ID) >= 运行槽数 || 运行行宽 == 0) return 0;
        const std::uint8_t* 块 = 块指针[static_cast<std::size_t>(ID) >> 17];
        if (块 == nullptr) return 0;
        const std::uint8_t* 行 = 块 + (static_cast<std::size_t>(ID) & 131071) * 运行行宽;
        std::int32_t 文件名 = 0;
        std::memcpy(&文件名, 行, 4);
        if (文件名 == -2) return 0;
        std::int32_t 值 = 0;
        std::memcpy(&值, 行 + 运行父偏移, 4);
        return 值;
    };

    std::int64_t 校验和 = 0;
    std::int64_t 原始校验和 = 0;
    std::int64_t 旧源校验和 = 0;
    double 库毫秒 = 0.0;
    double 原毫秒 = 0.0;
    double 旧毫秒 = 0.0;
    for (int 轮 = 0; 轮 < 轮数; ++轮) {
        auto 起 = std::chrono::steady_clock::now();
        for (std::int32_t ID = 0; ID < 行数; ++ID) {
            校验和 += 库.取父索引(ID);
        }
        auto 止 = std::chrono::steady_clock::now();
        库毫秒 += std::chrono::duration<double, std::milli>(止 - 起).count();

        起 = std::chrono::steady_clock::now();
        for (std::int32_t ID = 0; ID < 行数; ++ID) {
            std::int32_t 值 = 0;
            std::memcpy(&值, 原始.data() + static_cast<std::size_t>(ID) * 17 + 5, 4);
            原始校验和 += 值;
        }
        止 = std::chrono::steady_clock::now();
        原毫秒 += std::chrono::duration<double, std::milli>(止 - 起).count();

        起 = std::chrono::steady_clock::now();
        for (std::int32_t ID = 0; ID < 行数; ++ID) {
            旧源校验和 += 旧源取父索引(ID);
        }
        止 = std::chrono::steady_clock::now();
        旧毫秒 += std::chrono::duration<double, std::milli>(止 - 起).count();
    }

    const double 总次数 = static_cast<double>(行数) * 轮数;
    std::printf("取父索引：库 %.2f ms (%.2f ns/次)，原始直寻 %.2f ms (%.2f ns/次)，旧源同口径模拟 %.2f ms (%.2f ns/次)，倍率 库/原始 %.2fx 库/旧源 %.2fx，校验和 %lld/%lld/%lld\n",
                库毫秒, 库毫秒 * 1e6 / 总次数, 原毫秒, 原毫秒 * 1e6 / 总次数,
                旧毫秒, 旧毫秒 * 1e6 / 总次数, 库毫秒 / 原毫秒, 库毫秒 / 旧毫秒,
                static_cast<long long>(校验和), static_cast<long long>(原始校验和),
                static_cast<long long>(旧源校验和));

    const double 建毫秒 = std::chrono::duration<double, std::milli>(建止 - 建起).count();
    std::printf("建库并填 4M 行：%.2f ms（一次性）\n", 建毫秒);

    // D-162：名字池批量建库（1M 唯一名）。旧实现每个新名都 vector.insert 到有序表中间，
    // 搬移量随名字数平方增长；改哈希查重 + 末尾追加 + 首次取排序序列时整体排序后应为线性级。
    {
        constexpr std::int32_t 名字数 = 1'000'000;
        名字池 名字;
        const auto 名字起 = std::chrono::steady_clock::now();
        char 缓冲[64] = {};
        for (std::int32_t i = 0; i < 名字数; ++i) {
            std::snprintf(缓冲, sizeof(缓冲), "file_%08d.txt", static_cast<int>(i));
            名字.新建(缓冲);
        }
        const auto 名字止 = std::chrono::steady_clock::now();
        const std::size_t 收缩前内存 = 名字.内存占用字节();
        名字.结束批量建库();
        const auto &序列 = 名字.排序序列();
        const auto 排序止 = std::chrono::steady_clock::now();
        const double 插入毫秒 = std::chrono::duration<double, std::milli>(名字止 - 名字起).count();
        const double 排序毫秒 = std::chrono::duration<double, std::milli>(排序止 - 名字止).count();
        std::printf("名字池 1M 唯一名：新建 %.2f ms（%.1f ns/名），收尾排序+收缩 %.2f ms，"
                    "收缩前 %zu 字节，收缩后 %zu 字节，槽位 %zu\n",
                    插入毫秒, 插入毫秒 * 1e6 / 名字数, 排序毫秒, 收缩前内存,
                    名字.内存占用字节(), 名字.有效数());
        if (序列.size() != static_cast<std::size_t>(名字数)) {
            std::printf("名字池序列长度异常\n");
            return 3;
        }
    }

    // D-164：整条盘符入库管道（根行 + 名字池 + 行分配 + 父链/合集表/编号表），
    // 用 50 万条同父文件模拟 MFT 回调批量，确认除名字池外没有第二处 O(n²)。
    {
        constexpr std::int32_t 项数 = 500'000;
        constexpr std::int64_t 根编号 = (std::int64_t{5} << 48) | 5;  // 盘符根文件编号类.合并(5,5)
        字段表 全表 = 建全字段表();
        数据库内存 库(全表);
        名字池 名字;
        索引集合 索引(库);
        盘符入库器 入库(库, 名字, 索引);
        const auto 管道起 = std::chrono::steady_clock::now();
        if (入库.开始盘符("C", false) < 0) {
            std::printf("盘符入库器开始失败\n");
            return 4;
        }
        char 缓冲[64] = {};
        for (std::int32_t i = 0; i < 项数; ++i) {
            枚举项 项;
            项.文件编号 = static_cast<std::int64_t>(i) + 6;
            项.父目录编号 = 根编号;
            std::snprintf(缓冲, sizeof(缓冲), "file_%08d.txt", static_cast<int>(i));
            项.文件名.assign(缓冲);
            项.文件大小 = 1024;
            项.目录 = false;
            项.文件属性 = 0x20;
            if (入库.添加项(项) < 0) {
                std::printf("盘符入库器添加失败：%d\n", static_cast<int>(i));
                return 5;
            }
        }
        const auto 添加止 = std::chrono::steady_clock::now();
        if (!入库.完成盘符(false)) {
            std::printf("盘符入库器完成失败\n");
            return 6;
        }
        const auto 管道止 = std::chrono::steady_clock::now();
        const double 添加毫秒 = std::chrono::duration<double, std::milli>(添加止 - 管道起).count();
        const double 收尾毫秒 = std::chrono::duration<double, std::milli>(管道止 - 添加止).count();
        const double 管道毫秒 = 添加毫秒 + 收尾毫秒;
        std::printf("盘符入库 50 万条同父文件：%d 行，%.2f ms（%.1f ns/条），"
                    "其中添加 %.2f ms、完成 %.2f ms；库 %zu 字节，名字池 %zu 字节，断层 %zu\n",
                    项数, 管道毫秒, 管道毫秒 * 1e6 / 项数, 添加毫秒, 收尾毫秒, 库.内存占用字节(),
                    名字.内存占用字节(), 入库.断层数());
    }
    return 0;
}
