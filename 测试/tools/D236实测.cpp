// 测试/tools/D236实测.cpp
// D-236 各项优化的**实测价值核查**（用户要求：每项必须实测，有价值才采纳；方案必须通用，
// 不得只对某台机器的文件名分布成立）。本工具只产出事实，不做取舍：
//
//   [1] 特征互异值分布——字典编码(①)的价值完全取决于"全库互异特征值数量"这一数据分布：
//       a) 真实库（命令行传入 xjs_db.dat）：4.7M 真实文件名；
//       b) 合成英文语料：4.7M 个英文风格文件名（单词+数字+扩展名组合）；
//       c) 病态语料：随机十六进制名（理论上每名互异）。
//       互异值 > 65535 时字典溢出 → 取特征 走现算兜底，附带 [4] 的兜底开销实测。
//   [2] 是卸载程序 新旧实现吞吐对比（⑥）+ 结果一致性交叉校验。
//   [3] API 队列背压判定开销（③）：压入普通监听事件（含数量检查）vs 裸 压入。
//   [4] 取特征 现算兜底的单次开销（字典命中 vs 重算）——溢出场景的回归风险量化。
//   [5] 默认查询序 暂存空闲归还（②）：风暴后容量驻留，空闲 6 秒后收缩到保留水位。
#include "../断言.h"

#include "../../算法/文本特征.h"
#include "../../存储/数据库镜像.h"
#include "../../存储/数据库内存.h"
#include "../../存储/默认查询顺序.h"
#include "../../存储/名字池.h"
#include "../../同步/同步队列.h"
#include "../../评分/文件评分器.h"
#include "../../平台/平台.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace 迅捷搜;

namespace {

std::int64_t 耗毫秒(const std::chrono::steady_clock::time_point &起) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - 起)
        .count();
}

// 特征互异值计数：给一段"名字产生器"，产 N 个名字，报互异特征数与耗时
template <typename 产生函数>
void 特征分布报告(const char *标签, std::size_t N, 产生函数 &&产生) {
    std::unordered_set<std::uint64_t> 互异;
    互异.reserve(N / 2 + 1);
    const auto 起 = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < N; ++i) {
        互异.insert(算法::从文本创建(产生(i)));
    }
    std::printf("  [%s] N=%zu 互异特征=%zu (占比 %.2f%%) 耗时 %lldms\n", 标签, N,
                互异.size(), 100.0 * static_cast<double>(互异.size()) / static_cast<double>(N),
                static_cast<long long>(耗毫秒(起)));
    if (互异.size() > 65534) {
        std::printf("    → 超过字典容量 65534：该分布下字典编码会溢出，取特征 走现算兜底\n");
    }
}

// 是卸载程序 的旧实现（D-236 前：整名小写拷贝），仅用于吞吐对照
bool 旧是卸载程序(std::string_view 文件名) {
    if (文件名.size() < 10) {
        return false;
    }
    std::string 小写(文件名);
    for (char &字符 : 小写) {
        if (字符 >= 'A' && 字符 <= 'Z') {
            字符 = static_cast<char>(字符 + 32);
        }
    }
    if (小写.compare(0, 5, "unins") != 0) {
        return false;
    }
    if (!(小写.ends_with(".exe") || 小写.ends_with(".lnk"))) {
        return false;
    }
    for (std::size_t i = 5; i < 小写.size() - 4; ++i) {
        const char 字符 = 小写[i];
        const bool 字母数字 = (字符 >= '0' && 字符 <= '9') || (字符 >= 'a' && 字符 <= 'z');
        if (!字母数字) {
            return false;
        }
    }
    return true;
}

std::string 读文件字节(const char *路径, std::vector<std::uint8_t> &输出) {
    std::ifstream 文件(路径, std::ios::binary);
    if (!文件) {
        return "打不开";
    }
    文件.seekg(0, std::ios::end);
    const std::size_t 大小 = static_cast<std::size_t>(文件.tellg());
    文件.seekg(0);
    输出.resize(大小);
    文件.read(reinterpret_cast<char *>(输出.data()), static_cast<std::streamsize>(大小));
    return {};
}

// 默认查询序的假行源（最小实现，仅够 刷新/提交插入 走通）
class 假行源 : public 存储::默认排序行源 {
public:
    explicit 假行源(std::int32_t 槽数量) : m_槽数量(槽数量), m_有效上限(槽数量) {}
    std::size_t 槽数() const override { return static_cast<std::size_t>(m_槽数量); }
    bool 行有效(std::int32_t ID) const override { return ID >= 0 && ID < m_有效上限; }
    bool 有评分字段() const override { return true; }
    std::int32_t 取评分(std::int32_t ID) const override {
        return ID >= 0 && ID < m_有效上限 ? static_cast<std::int32_t>(ID % 32000) : 0;
    }
    bool 是目录(std::int32_t) const override { return false; }
    std::int64_t 文件名排序序号(std::int32_t ID) const override {
        return ID >= 0 ? ID : 0;
    }
    // 模拟"新增行已落库"：扩大有效区（刷新时只含初值范围，随后扩容再添加新 ID）
    void 扩有效区(std::int32_t 新上限) { m_有效上限 = 新上限; }

private:
    std::int32_t m_槽数量;
    std::int32_t m_有效上限;
};

}  // namespace

int main(int argc, char **argv) {
    std::printf("=== D-236 实测价值核查 ===\n");

    // ---- [1a] 真实库特征分布 ----
    if (argc >= 2) {
        std::vector<std::uint8_t> 字节;
        const std::string 读错误 = 读文件字节(argv[1], 字节);
        if (!读错误.empty()) {
            std::printf("  [真实库] 读不到 %s: %s\n", argv[1], 读错误.c_str());
        } else {
            存储::数据库镜像 镜像;
            std::unique_ptr<存储::数据库内存> 库;
            std::string 原因;
            const auto 起载 = std::chrono::steady_clock::now();
            const auto 状态 = 存储::加载镜像到数据库(
                std::span<const std::uint8_t>(字节), 迅捷搜::平台::取机器标识(), 镜像, 库, &原因);
            std::printf("  [真实库] 加载=%d 行=%zu 名字=%zu 耗时 %lldms\n",
                        static_cast<int>(状态), 库 != nullptr ? 库->槽数() : 0,
                        镜像.名字.有效数(), static_cast<long long>(耗毫秒(起载)));
            if (状态 == 存储::加载状态::成功) {
                const std::size_t 槽数 = 镜像.名字.成员数();
                std::unordered_set<std::uint64_t> 互异;
                互异.reserve(镜像.名字.有效数() / 2 + 1);
                const auto 起 = std::chrono::steady_clock::now();
                for (std::size_t 槽 = 0; 槽 < 槽数; ++槽) {
                    if (镜像.名字.是否有效(槽)) {
                        互异.insert(算法::从文本创建(镜像.名字.取文本(槽)));
                    }
                }
                std::printf("  [真实库] 互异特征=%zu (占有效名 %.2f%%) 计算耗时 %lldms\n",
                            互异.size(),
                            100.0 * static_cast<double>(互异.size()) /
                                static_cast<double>(镜像.名字.有效数() + 1),
                            static_cast<long long>(耗毫秒(起)));
                if (互异.size() > 65534) {
                    std::printf("    → 真实分布即溢出：字典编码(①)在本类数据上不成立，需回退或改设计\n");
                }
            }
        }
    } else {
        std::printf("  [真实库] 未传库路径，跳过（用法：D236实测 <xjs_db.dat>）\n");
    }

    // ---- [1b] 合成英文语料（通用性：英文机器的文件名分布）----
    {
        std::mt19937 随机(2026);
        static const char *词表[] = {
            "report", "budget", "photo", "invoice", "resume", "presentation", "contract",
            "notes", "backup", "setup", "installer", "readme", "manual", "schedule",
            "meeting", "project", "design", "draft", "final", "copy", "template",
            "archive", "export", "summary", "letter", "form", "scan", "spec"};
        static const char *后缀[] = {".doc", ".xlsx", ".pdf", ".jpg", ".txt", ".exe", ".dll"};
        特征分布报告("合成英文", 4700000, [&](std::size_t) {
            char 名[96];
            const int 词数 = 1 + static_cast<int>(随机() % 3);
            int 写 = 0;
            for (int w = 0; w < 词数; ++w) {
                const char *词 = 词表[随机() % (sizeof(词表) / sizeof(词表[0]))];
                写 += std::snprintf(名 + 写, sizeof(名) - static_cast<std::size_t>(写),
                                    "%s%s%04u", w == 0 ? "" : "_", 词,
                                    static_cast<unsigned>(随机() % 10000u));
            }
            std::snprintf(名 + 写, sizeof(名) - static_cast<std::size_t>(写), "%s",
                          后缀[随机() % (sizeof(后缀) / sizeof(后缀[0]))]);
            return std::string_view(名);
        });
    }

    // ---- [1c] 病态语料（随机十六进制，理论上每名互异）----
    {
        std::mt19937_64 随机(777);
        特征分布报告("病态十六进制", 1000000, [&](std::size_t) {
            char 名[40];
            std::snprintf(名, sizeof(名), "%016llx%016llx.dat",
                          static_cast<unsigned long long>(随机()),
                          static_cast<unsigned long long>(随机()));
            return std::string_view(名);
        });
    }

    // ---- [2] 是卸载程序 新旧吞吐 + 一致性 ----
    {
        std::mt19937 随机(42);
        std::vector<std::string> 名单;
        名单.reserve(1000000);
        for (int i = 0; i < 1000000; ++i) {
            const unsigned 值 = 随机();
            char 名[64];
            if (值 % 5 == 0) {
                std::snprintf(名, sizeof(名), "unins%06u.exe", 值 % 1000000u);
            } else if (值 % 5 == 1) {
                std::snprintf(名, sizeof(名), "un%06d_helper.lnk", i % 1000000);
            } else {
                std::snprintf(名, sizeof(名), "doc%06u.pdf", 值 % 1000000u);
            }
            名单.emplace_back(名);
        }
        // 一致性交叉校验
        std::size_t 不一致 = 0;
        for (const std::string &名 : 名单) {
            if (旧是卸载程序(名) != 评分::判卸载程序(名)) {
                ++不一致;
            }
        }
        std::printf("  [卸载判定] 1e6 名一致性：不一致=%zu\n", 不一致);
        volatile long long 哨兵 = 0;
        const auto 起旧 = std::chrono::steady_clock::now();
        for (const std::string &名 : 名单) {
            哨兵 = 哨兵 + (旧是卸载程序(名) ? 1 : 0);
        }
        const auto 旧毫秒 = 耗毫秒(起旧);
        const auto 起新 = std::chrono::steady_clock::now();
        for (const std::string &名 : 名单) {
            哨兵 = 哨兵 + (评分::判卸载程序(名) ? 1 : 0);
        }
        std::printf("  [卸载判定] 旧(整名拷贝)=%lldms 新(就地折叠)=%lldms\n", static_cast<long long>(旧毫秒),
                    static_cast<long long>(耗毫秒(起新)));
        (void)哨兵;
    }

    // ---- [3] API 队列背压判定开销 ----
    // 注意：API 判重走队列线性扫描（O(N²)），基准规模压到 2000 条；背压判定
    // 与 裸压入 同口径对照，差值即 数量() 检查的单次开销。
    {
        同步::同步队列 队;
        const int 轮次 = 2000;
        const auto 起背压 = std::chrono::steady_clock::now();
        for (int i = 0; i < 轮次; ++i) {
            char 路径[64];
            std::snprintf(路径, sizeof(路径), "D:\\bench\\f%06d.txt", i);
            (void)队.压入普通监听事件(同步::文件变化类型::新建, false, 路径, "");
        }
        const auto 背压毫秒 = 耗毫秒(起背压);
        const std::size_t 经背压数 = 队.数量();
        队.清空();
        const auto 起裸压 = std::chrono::steady_clock::now();
        for (int i = 0; i < 轮次; ++i) {
            同步::同步事件 事件;
            事件.监听类型 = 同步::分区监听类型::API;
            事件.变化类型 = 同步::文件变化类型::新建;
            char 路径[64];
            std::snprintf(路径, sizeof(路径), "D:\\bench\\f%06d.txt", i);
            事件.新文件路径.assign(路径);
            队.压入(std::move(事件));
        }
        const auto 裸毫秒 = 耗毫秒(起裸压);
        std::printf("  [背压开销] %d 次压入：经背压判定 %lldms vs 裸压入 %lldms（差 %lldns/条）\n",
                    轮次, static_cast<long long>(背压毫秒), static_cast<long long>(裸毫秒),
                    裸毫秒 > 0 && 背压毫秒 > 裸毫秒
                        ? static_cast<long long>((背压毫秒 - 裸毫秒) * 1000000LL / 轮次)
                        : 0LL);
        std::printf("             （合并规则两条路径同样执行，差值=数量()检查）入队=%zu\n",
                    经背压数);
    }

    // ---- [4] 取特征 命中 vs 现算兜底 单次开销 ----
    {
        存储::名字池 池;
        for (int i = 0; i < 200000; ++i) {
            char 名[40];
            std::snprintf(名, sizeof(名), "file_%06d.dat", i);
            (void)池.新建(名);
        }
        volatile std::uint64_t 哨兵 = 0;
        const auto 起命中 = std::chrono::steady_clock::now();
        for (std::size_t 槽 = 0; 槽 < 200000; ++槽) {
            哨兵 = 哨兵 + 池.取特征(槽);
        }
        const auto 命中毫秒 = 耗毫秒(起命中);
        const auto 起现算 = std::chrono::steady_clock::now();
        for (std::size_t 槽 = 0; 槽 < 200000; ++槽) {
            哨兵 = 哨兵 + 算法::从文本创建(池.取文本(槽));
        }
        const auto 现算毫秒 = 耗毫秒(起现算);
        std::printf("  [取特征] 20万次：数组直读 %lldms vs 现算兜底 %lldms（比值 %.1f×）\n",
                    static_cast<long long>(命中毫秒), static_cast<long long>(现算毫秒),
                    命中毫秒 > 0 ? static_cast<double>(现算毫秒) / static_cast<double>(命中毫秒)
                                 : 0.0);
        (void)哨兵;
    }

    // ---- [5] 默认查询序 暂存空闲归还（②）----
    {
        假行源 源(102000);
        存储::默认查询顺序 序(&源);
        序.刷新();  // 行有效=ID<100000 → 数组 10 万行
        std::printf("  [暂存归还] 刷新后: 已构建=%d 数组=%zu\n", 序.已构建() ? 1 : 0,
                    序.取数组().size());
        源.扩有效区(102000);  // 模拟 2000 行新落库
        for (int i = 0; i < 2000; ++i) {
            序.添加ID(100000 + i);
        }
        序.提交插入();
        std::printf("  [暂存归还] 提交后: 数组=%zu\n", 序.取数组().size());
        const std::size_t 归还前 = 序.暂存容量();
        const bool 风暴期 = 序.空闲归还暂存();  // 刚提交 5 秒内：必须不归还
        std::printf("  [暂存归还] 提交后暂存容量=%zu 风暴期归还=%s\n", 归还前,
                    风暴期 ? "是(错误!)" : "否(正确)");
        std::this_thread::sleep_for(std::chrono::seconds(6));
        const bool 空闲归还 = 序.空闲归还暂存();
        std::printf("  [暂存归还] 空闲 6 秒后归还=%s 归还后容量=%zu（预期保留 %zu 条，≈%zuKB 释放）\n",
                    空闲归还 ? "是" : "否", 序.暂存容量(),
                    存储::k默认序暂存保留条数,
                    归还前 * 4 / 1024 - 存储::k默认序暂存保留条数 * 4 / 1024);
    }

    std::printf("=== D-236 实测核查结束 ===\n");
    return 0;
}
