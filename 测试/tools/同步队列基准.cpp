// 测试/tools/同步队列基准.cpp
// 目的：同步队列热路径的 A/B 事实采集（不依赖数据库，故无需库路径参数）。
//   ① 解析压入：合成 USN 批量缓冲 → USN批处理器 → 同步队列（含键构造/同文件索引登记）；
//   ② 同文件合并：固定 K 个文件反复「修改」压入（命中索引 → 删旧入新）；
//   ③ 弹出：整批弹出（含注销位置）；
//   ④ 常驻：队列 内存占用字节() + sizeof(同步事件) + 平台分配统计增量。
// 输出全部为事实数字，不做取舍；A/B 由同一二进制在两版代码上各跑一次。
//
// 用法：xjs_sync_queue_bench [记录数=30000] [去重风暴推送数=20000]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../平台/内存.h"
#include "../../同步/USN批处理器.h"
#include "../../同步/USN记录.h"
#include "../../同步/同步队列.h"
#include "../../同步/同步类型.h"

namespace {

using 迅捷搜::同步::USN记录;
using 迅捷搜::同步::USN批处理器;
using 迅捷搜::同步::USN分派器;
using 迅捷搜::同步::同步事件;
using 迅捷搜::同步::同步队列;
using 迅捷搜::同步::文件变化类型;
using 迅捷搜::同步::分区监听类型;

constexpr std::int64_t k秒差_1601到1970 = 11644473600LL;

std::int64_t 当前时间戳100ns() {
    const auto 现在 = std::chrono::system_clock::now().time_since_epoch();
    const auto 百纳秒 = std::chrono::duration_cast<std::chrono::nanoseconds>(现在).count() / 100;
    return static_cast<std::int64_t>(百纳秒) + k秒差_1601到1970 * 10000000LL;
}

// 名字分布：多数为英文常见长度，1/7 为中文名（覆盖 UTF-16→UTF-8 多字节路径）。
std::wstring 造名字(int 序号) {
    if (序号 % 7 == 0) {
        return L"文档资料_" + std::to_wstring(序号) + L"_报告.txt";
    }
    const std::string 英文 = "file_" + std::to_string(序号) + "_sample_name.dat";
    return std::wstring(英文.begin(), 英文.end());
}

void 写16(std::uint8_t* 位置, std::uint16_t 值) {
    std::memcpy(位置, &值, 2);
}
void 写32(std::uint8_t* 位置, std::uint32_t 值) {
    std::memcpy(位置, &值, 4);
}
void 写64(std::uint8_t* 位置, std::int64_t 值) {
    std::memcpy(位置, &值, 8);
}

// 合成一段 USN V2 批量缓冲（首 8 字节 = 下一 USN，其后逐条记录，8 字节对齐）。
std::vector<std::uint8_t> 造批量缓冲(int 记录数, std::uint32_t 原因) {
    std::vector<std::uint8_t> 缓冲(8, 0);
    缓冲.reserve(static_cast<std::size_t>(记录数) * 160 + 8);
    const std::int64_t 时间戳 = 当前时间戳100ns() - 10LL * 10000000LL;  // 10 秒前：弹出窗口必过
    for (int i = 0; i < 记录数; ++i) {
        const std::wstring 名字 = 造名字(i);
        const std::size_t 名字字节 = 名字.size() * 2;
        const std::size_t 记录长 = (60 + 名字字节 + 7) & ~static_cast<std::size_t>(7);
        const std::size_t 起点 = 缓冲.size();
        缓冲.resize(起点 + 记录长, 0);
        std::uint8_t* 记录 = 缓冲.data() + 起点;
        写32(记录 + 0, static_cast<std::uint32_t>(记录长));
        写16(记录 + 4, 2);  // V2
        写16(记录 + 6, 0);
        写64(记录 + 8, static_cast<std::int64_t>(i) + 1000);       // 文件编号
        写64(记录 + 16, 500);                                      // 父目录编号
        写64(记录 + 24, static_cast<std::int64_t>(i) + 1);         // USN
        写64(记录 + 32, 时间戳);
        写32(记录 + 40, 原因);
        写32(记录 + 44, 0);
        写32(记录 + 48, 0);
        写32(记录 + 52, 0);
        写16(记录 + 56, static_cast<std::uint16_t>(名字字节));
        写16(记录 + 58, 60);
        std::memcpy(记录 + 60, 名字.data(), 名字字节);
    }
    return 缓冲;
}

std::uint64_t 混合(std::uint64_t 值, std::string_view 文本) {
    std::uint64_t 哈希 = 1469598103934665603ull ^ 值;
    for (char 字符 : 文本) {
        哈希 ^= static_cast<std::uint64_t>(static_cast<unsigned char>(字符));
        哈希 *= 1099511628211ull;
    }
    return 哈希;
}

struct 分配快照 {
    std::uint64_t 申请 = 0;
    std::uint64_t 释放 = 0;
    std::uint64_t 小对象申请 = 0;
    std::uint64_t 活动 = 0;
    std::uint64_t 小对象活动 = 0;
    std::uint64_t 小对象槽字节 = 0;
    std::uint64_t 直块活动字节 = 0;
    std::uint64_t 大块活动字节 = 0;

    static 分配快照 取() {
        const auto 统计 = 迅捷搜::平台::内存::取统计();
        分配快照 结果;
        结果.申请 = 统计.申请次数;
        结果.释放 = 统计.释放次数;
        结果.小对象申请 = 统计.小对象申请次数;
        结果.活动 = 统计.活动申请数;
        结果.小对象活动 = 统计.小对象活动数;
        结果.小对象槽字节 = 统计.小对象槽字节;
        结果.直块活动字节 = 统计.直块活动字节;
        结果.大块活动字节 = 统计.大块活动字节;
        return 结果;
    }
};

void 打印增量(const char* 标签, const 分配快照& 前, const 分配快照& 后) {
    std::printf("  [分配-%s] 申请+%llu 释放+%llu（净+%lld） 小对象申请+%llu 活动=%llu "
                "小对象活动=%llu 小对象槽=%llu 直块=%llu 大块=%llu\n",
                标签,
                static_cast<unsigned long long>(后.申请 - 前.申请),
                static_cast<unsigned long long>(后.释放 - 前.释放),
                static_cast<long long>(后.活动) - static_cast<long long>(前.活动),
                static_cast<unsigned long long>(后.小对象申请 - 前.小对象申请),
                static_cast<unsigned long long>(后.活动),
                static_cast<unsigned long long>(后.小对象活动),
                static_cast<unsigned long long>(后.小对象槽字节),
                static_cast<unsigned long long>(后.直块活动字节),
                static_cast<unsigned long long>(后.大块活动字节));
}

double 毫秒计(std::chrono::steady_clock::time_point 起) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - 起).count();
}

// 清空队列并返回（弹出数, 名字哈希）。
std::pair<std::size_t, std::uint64_t> 弹空(同步队列& 队列, std::uint64_t 初值) {
    std::size_t 数 = 0;
    std::uint64_t 哈希 = 初值;
    while (auto 事件 = 队列.弹出(0)) {
        ++数;
        哈希 = 混合(哈希, 事件->文件名);
    }
    return {数, 哈希};
}

}  // namespace

int main(int 参数数, char** 参数) {
    const int 记录数 = 参数数 > 1 ? std::atoi(参数[1]) : 30000;
    const int 风暴数 = 参数数 > 2 ? std::atoi(参数[2]) : 20000;
    if (记录数 <= 0 || 风暴数 <= 0) {
        std::printf("参数必须为正：记录数=%d 风暴数=%d\n", 记录数, 风暴数);
        return 2;
    }
    std::printf("[参数] 记录数=%d 去重风暴推送数=%d sizeof(同步事件)=%zuB\n", 记录数, 风暴数,
                sizeof(同步事件));

    // 缓冲先造好，避免把缓冲自身的分配算进“解析压入”的增量。
    auto 创建缓冲 = 造批量缓冲(记录数, 迅捷搜::同步::USN原因::文件创建);
    auto 修改缓冲 = 造批量缓冲(1024, 迅捷搜::同步::USN原因::数据覆盖);

    // ---------- ① 解析压入（创建：键构造 + 索引登记 + 入队） ----------
    {
        同步队列 队列;
        USN分派器 分派(队列);
        USN批处理器 批(分派);
        批.设置补录(false, 0);

        const auto 前 = 分配快照::取();
        const auto 起 = std::chrono::steady_clock::now();
        const auto 统计 = 批.处理("C:", 创建缓冲.data(), 创建缓冲.size());
        const double 毫秒 = 毫秒计(起);
        const auto 后 = 分配快照::取();

        std::printf("[解析压入] 记录数=%zu 已压入=%zu 未压入=%zu 解析失败=%zu\n",
                    统计.记录数, 统计.已压入, 统计.未压入, 统计.解析失败);
        std::printf("  [吞吐] %.1f ms（%.1f ns/条，%.0f 条/秒）\n", 毫秒,
                    毫秒 * 1e6 / static_cast<double>(记录数),
                    static_cast<double>(记录数) / (毫秒 / 1000.0));
        打印增量("解析压入", 前, 后);
        std::printf("  [队列内存] 内存占用字节=%zuB（%.1f B/条，%zu 条积压）\n",
                    队列.内存占用字节(),
                    static_cast<double>(队列.内存占用字节()) / static_cast<double>(记录数),
                    队列.数量());

        // ---------- ③ 弹出 ----------
        const auto 弹前 = 分配快照::取();
        const auto 弹起 = std::chrono::steady_clock::now();
        const auto [弹出数, 哈希] = 弹空(队列, 0);
        const double 弹毫秒 = 毫秒计(弹起);
        const auto 弹后 = 分配快照::取();
        std::printf("[弹出] %zu 条：%.1f ms（%.1f ns/条）\n", 弹出数, 弹毫秒,
                    弹毫秒 * 1e6 / static_cast<double>(弹出数 > 0 ? 弹出数 : 1));
        打印增量("弹出", 弹前, 弹后);
        std::printf("  [校验] 弹出数=%zu（应=%d） 名字哈希=0x%016llX 队列残留=%zu\n", 弹出数,
                    记录数, static_cast<unsigned long long>(哈希), 队列.数量());
    }

    // ---------- ② 同文件合并（同一批文件反复修改：索引命中 → 删旧入新） ----------
    {
        同步队列 队列;
        USN分派器 分派(队列);
        USN批处理器 批(分派);
        批.设置补录(false, 0);

        std::vector<USN记录> 记录集(1024);
        for (int i = 0; i < 1024; ++i) {
            记录集[i].文件编号 = i + 1;
            记录集[i].父目录编号 = 500;
            记录集[i].文件名 = std::string("merge_") + std::to_string(i) + ".dat";
            记录集[i].时间戳 = 当前时间戳100ns() - 10LL * 10000000LL;
            记录集[i].原因 = 迅捷搜::同步::USN原因::数据覆盖;
        }

        const auto 前 = 分配快照::取();
        const auto 起 = std::chrono::steady_clock::now();
        for (int 序 = 0; 序 < 风暴数; ++序) {
            USN记录& 记录 = 记录集[序 % 1024];
            记录.时间戳 = 当前时间戳100ns() - 10LL * 10000000LL;
            队列.压入USN修改("C:", 记录);
        }
        const double 毫秒 = 毫秒计(起);
        const auto 后 = 分配快照::取();
        std::printf("[去重风暴] %d 次修改压入（1024 个文件循环）：%.1f ms（%.1f ns/条） 队列=%zu\n",
                    风暴数, 毫秒, 毫秒 * 1e6 / static_cast<double>(风暴数), 队列.数量());
        打印增量("去重风暴", 前, 后);
        std::printf("  [队列内存] 内存占用字节=%zuB\n", 队列.内存占用字节());

        const auto [弹出数, 哈希] = 弹空(队列, 0);
        std::printf("  [校验] 弹出数=%zu（应=1024） 名字哈希=0x%016llX\n", 弹出数,
                    static_cast<unsigned long long>(哈希));
    }

    // ---------- ④ 常驻口径 ----------
    const auto 终 = 分配快照::取();
    std::printf("[进程] 活动申请=%llu 小对象活动=%llu 小对象槽=%llu 直块=%llu 大块=%llu\n",
                static_cast<unsigned long long>(终.活动),
                static_cast<unsigned long long>(终.小对象活动),
                static_cast<unsigned long long>(终.小对象槽字节),
                static_cast<unsigned long long>(终.直块活动字节),
                static_cast<unsigned long long>(终.大块活动字节));
    return 0;
}
