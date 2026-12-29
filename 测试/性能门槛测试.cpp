// 测试/性能门槛测试.cpp
// 目的：把核心热路径的性能下限做成 CTest 常规门槛（阈值刻意放宽，只拦 O(N²)/退化级回归，
// 不追基准数字）。三项热路径：
//   1) 通配匹配内核（*.txt 星号后缀 / * 纯星号，UTF-8 直匹配不转码）；
//   2) 同步队列（10 万条 USN 创建 + 2 万条重复路径合并 + 全量弹出，必须线性）；
//   3) 父目录子链大目录（5 万子项头插 + 5000 次随机摘除按值，删除不得退化为 O(N×K)）。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "../匹配/码表.h"
#include "../匹配/匹配掩码.h"
#include "../匹配/通配内核.h"
#include "../索引/父目录子链.h"
#include "../同步/USN记录.h"
#include "../同步/同步队列.h"

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

double 毫秒数(std::chrono::steady_clock::time_point 起, std::chrono::steady_clock::time_point 止) {
    return std::chrono::duration<double, std::milli>(止 - 起).count();
}

void 测试通配匹配吞吐() {
    using namespace 迅捷搜::匹配;
#ifdef XJS_DATA_DIR
    const char* 码表目录 = XJS_DATA_DIR;
#else
    const char* 码表目录 = "../../../../匹配/数据";
#endif
    断言(加载码表(码表目录), "性能门槛：码表加载成功（XJS_DATA_DIR 指到 匹配/数据）");
    if (!加载码表(码表目录)) {
        return;
    }
    std::vector<std::string> 样本;
    样本.reserve(15000);
    for (int 序 = 0; 序 < 5000; ++序) {
        样本.push_back("文档" + std::to_string(序) + ".txt");
        样本.push_back("report" + std::to_string(序) + ".docx");
        样本.push_back("项目" + std::to_string(序) + "报告.pdf");
    }
    struct 用例 {
        const char* 模式;
        const char* 说明;
        std::size_t 最少命中;  // 每轮样本的命中下限（只校验确定能命中的模式）
    };
    const 用例 用例表[] = {
        {"*.txt", "星号后缀 *.txt", 5000},
        {"*", "纯星号 *", 15000},
        {"wd.txt", "拼音首拼 wd.txt", 0},
    };
    const int 轮数 = 10;
    const double 总次数 = static_cast<double>(轮数) * static_cast<double>(样本.size());
    for (const 用例& 项 : 用例表) {
        std::size_t 命中 = 0;
        const auto 起 = std::chrono::steady_clock::now();
        for (int 轮 = 0; 轮 < 轮数; ++轮) {
            for (const std::string& 名 : 样本) {
                if (通配是否匹配(名, 项.模式, 搜索端默认掩码)) {
                    ++命中;
                }
            }
        }
        const auto 止 = std::chrono::steady_clock::now();
        const double 毫秒 = 毫秒数(起, 止);
        const double 每次纳秒 = 毫秒 * 1e6 / 总次数;
        std::printf("  [性能] 通配 %-16s %.0f 次 %.2f ms（%.1f ns/次，命中 %zu）\n", 项.说明,
                    总次数, 毫秒, 每次纳秒, 命中);
        断言(命中 >= 项.最少命中 * static_cast<std::size_t>(轮数), "通配匹配命中数不低于预期");
        // 基线约 10~100ns/次；门槛 1500ms（约 50000ns/次）只拦退化到逐条正则/全量转码级别的回归。
        断言(毫秒 < 1500.0, "通配匹配 15 万次 < 1.5 秒（不退化）");
    }
}

void 测试星号跳跃不退化() {
    using namespace 迅捷搜::匹配;
    // 星号回溯首字符 memchr 跳跃 + 双候选位置缓存（对照 pcre2_match.c:7695-7735）：
    // 若缺失的一方候选每轮回溯都重扫到文末，长文本 + 只存在一种大小写就会退化成 O(n²)。
    const std::string 长串(4096, 'x');
    const std::string 命中串 = 长串 + "Xab";
    const std::uint32_t 掩码 = 掩码_星号 | 掩码_问号;  // 不分大小写、无容错 → 走跳跃
    bool 全部一致 = true;
    for (int i = 0; i < 20; ++i) {
        全部一致 = 全部一致 && !通配是否匹配(长串, "*Xab", 掩码);
        全部一致 = 全部一致 && 通配是否匹配(命中串, "*Xab", 掩码);
    }
    断言(全部一致, "星号跳跃：无命中的长串为假、尾部命中的长串为真");
    constexpr int 次数 = 2000;
    const auto 起 = std::chrono::steady_clock::now();
    std::size_t 命中 = 0;
    for (int i = 0; i < 次数; ++i) {
        if (通配是否匹配(长串, "*Xab", 掩码)) {
            ++命中;
        }
    }
    const auto 止 = std::chrono::steady_clock::now();
    const double 毫秒 = 毫秒数(起, 止);
    std::printf("  [性能] 星号跳跃 4096 字节 × %d 次 = %.2f ms（命中 %zu）\n", 次数, 毫秒, 命中);
    断言(命中 == 0, "星号跳跃：4096 字节无命中串不误命中");
    // 线性实现约几毫秒；无位置缓存的 O(n²) 双 memchr 是 16GB 级扫描（秒级）。
    断言(毫秒 < 500.0, "星号跳跃 4096 字节 × 2000 次 < 500 ms（无 O(n²) 退化）");
}

void 测试同步队列吞吐() {
    using namespace 迅捷搜::同步;
    constexpr int 总数 = 100000;
    constexpr int 重复数 = 20000;
    同步队列 压力队;
    USN记录 记录;
    记录.原因 = USN原因::文件创建;
    记录.时间戳 = 0;  // 1601 年：必然可弹出
    const auto 起 = std::chrono::steady_clock::now();
    for (int i = 0; i < 总数; ++i) {
        记录.文件编号 = static_cast<std::int64_t>(i) + 1;
        记录.父目录编号 = 10;
        记录.文件名 = "f" + std::to_string(i) + ".dat";
        (void)压力队.压入USN创建("C:", 记录, false);
    }
    for (int i = 0; i < 重复数; ++i) {
        记录.文件编号 = static_cast<std::int64_t>(i) + 1;
        记录.父目录编号 = 10;
        记录.文件名 = "f" + std::to_string(i) + ".dat";
        (void)压力队.压入USN删除("C:", 记录, false);
    }
    std::size_t 弹出数 = 0;
    while (压力队.弹出(0).has_value()) {
        ++弹出数;
    }
    const auto 止 = std::chrono::steady_clock::now();
    const double 毫秒 = 毫秒数(起, 止);
    std::printf("  [性能] 同步队列 %d 条压入 + %d 条重复合并 + %zu 条弹出 = %.2f ms\n", 总数,
                重复数, 弹出数, 毫秒);
    断言(弹出数 == static_cast<std::size_t>(总数), "同步队列弹出数 == 压入的不重复条数");
    断言(压力队.数量() == 0, "同步队列弹空");
    // 修复前 13 万积压为分钟级；门槛 3 秒只拦 O(N²) 退化。
    断言(毫秒 < 3000.0, "同步队列 10 万规模压入+弹出 < 3 秒（线性）");
}

void 测试子链大目录删除() {
    using 迅捷搜::索引::父目录子链索引;
    constexpr int 子项数 = 50000;
    constexpr int 删除数 = 5000;
    父目录子链索引 链;
    链.确保_容量(子项数 + 1);

    const auto 建起 = std::chrono::steady_clock::now();
    for (int id = 1; id <= 子项数; ++id) {
        链.添加子ID(0, id);
    }
    const auto 建止 = std::chrono::steady_clock::now();
    const double 建毫秒 = 毫秒数(建起, 建止);

    auto 走链统计 = [&](std::vector<char>& 在链) {
        std::size_t 数 = 0;
        const std::size_t 上限 = 链.走链上限();
        for (std::int32_t 当前 = 链.取首子ID(0); 当前 != -1 && 数 < 上限; 当前 = 链.取下一兄弟(当前)) {
            if (当前 >= 1 && 当前 <= 子项数) {
                在链[static_cast<std::size_t>(当前)] = 1;
            }
            ++数;
        }
        return 数;
    };
    std::vector<char> 初始在链(子项数 + 1, 0);
    const std::size_t 初始数 = 走链统计(初始在链);
    断言(初始数 == 子项数, "子链大目录：头插 5 万子项后走链数 == 50000");

    std::vector<int> 顺序(子项数);
    for (int i = 0; i < 子项数; ++i) {
        顺序[static_cast<std::size_t>(i)] = i + 1;
    }
    std::mt19937 随机(20261221);
    std::shuffle(顺序.begin(), 顺序.end(), 随机);
    std::vector<char> 已删(子项数 + 1, 0);
    const auto 删起 = std::chrono::steady_clock::now();
    for (int i = 0; i < 删除数; ++i) {
        const int id = 顺序[static_cast<std::size_t>(i)];
        链.摘除按值(0, id);
        已删[static_cast<std::size_t>(id)] = 1;
    }
    const auto 删止 = std::chrono::steady_clock::now();
    const double 删毫秒 = 毫秒数(删起, 删止);

    std::vector<char> 剩余在链(子项数 + 1, 0);
    const std::size_t 剩余数 = 走链统计(剩余在链);
    bool 一致 = 剩余数 == 子项数 - 删除数;
    for (int id = 1; id <= 子项数 && 一致; ++id) {
        const bool 应在 = 已删[static_cast<std::size_t>(id)] == 0;
        if ((剩余在链[static_cast<std::size_t>(id)] != 0) != 应在) {
            一致 = false;
        }
    }
    std::printf("  [性能] 子链大目录：建链 5 万 %.2f ms，随机摘除 %d 次 %.2f ms（剩 %zu）\n", 建毫秒,
                删除数, 删毫秒, 剩余数);
    断言(一致, "子链大目录：摘除后链上剩余集合与预期完全一致（无漏摘/误摘）");
    断言(链.前驱表内存占用() > 0, "子链大目录：摘除触发了前驱表建立");
    // 基线：建链约几毫秒~几十毫秒；建表后删除 O(1)。门槛 2 秒只拦退化回 O(N×K)（约秒级~十秒级）。
    断言(建毫秒 < 2000.0, "子链建链 5 万 < 2 秒");
    断言(删毫秒 < 2000.0, "子链大目录摘除 5000 次 < 2 秒（前驱表 O(1)，不退化）");
}

}  // namespace

int main() {
    std::printf("=== 性能门槛测试（宽松阈值防回归，只拦退化级）===\n");
    测试通配匹配吞吐();
    测试星号跳跃不退化();
    测试同步队列吞吐();
    测试子链大目录删除();
    std::printf("=== 性能门槛测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}