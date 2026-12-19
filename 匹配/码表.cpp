// 匹配/码表.cpp
#include "码表.h"

#include "内嵌码表.h"
#include "../平台/平台.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::匹配 {
namespace {

constexpr std::uint32_t 汉字起点 = 0x4E00u;   // '一'
constexpr std::size_t 单字槽数 = 6;
constexpr std::size_t 单槽字节 = 7;
constexpr std::size_t 单字字节 = 单字槽数 * 单槽字节;  // 42
constexpr std::size_t 简繁下限 = 0x3437u;
constexpr std::size_t 简繁上限 = 0x9FD4u;

struct 码表状态 {
    std::vector<std::uint8_t> 拼音;
    std::unordered_set<std::uint64_t> 简繁对;
    std::unordered_set<std::uint32_t> 简繁成员;
    std::atomic<bool> 已加载{false};
};

码表状态& 状态() {
    static 码表状态 实例;
    return 实例;
}

std::mutex g_加载锁;

std::uint32_t 取码点(const std::uint8_t* 指针, std::size_t 可用, std::size_t& 字节数) {
    const std::uint32_t 首 = 指针[0];
    if (首 < 0x80u) {
        字节数 = 1;
        return 首;
    }
    // 外部表文件可被截断：多字节序列剩余字节不足时按单字节跳过，不得越过缓冲尾读后续字节。
    if ((首 & 0xE0u) == 0xC0u && 可用 >= 2) {
        字节数 = 2;
        return ((首 & 0x1Fu) << 6) | (指针[1] & 0x3Fu);
    }
    if ((首 & 0xF0u) == 0xE0u && 可用 >= 3) {
        字节数 = 3;
        return ((首 & 0x0Fu) << 12) | ((指针[1] & 0x3Fu) << 6) | (指针[2] & 0x3Fu);
    }
    if ((首 & 0xF8u) == 0xF0u && 可用 >= 4) {
        字节数 = 4;
        return ((首 & 0x07u) << 18) | ((指针[1] & 0x3Fu) << 12) | ((指针[2] & 0x3Fu) << 6) |
               (指针[3] & 0x3Fu);
    }
    字节数 = 1;
    return 首;  // 非法/截断首字节按单字节跳过
}

constexpr std::uint64_t 简繁键(std::uint32_t 甲, std::uint32_t 乙) {
    return (static_cast<std::uint64_t>(甲 & 0xFFFFu) << 16) | (乙 & 0xFFFFu);
}

bool 读文件(std::string_view 路径, std::vector<std::uint8_t>& 输出) {
    // 中文路径读取统一走平台层：Windows 内部用宽路径打开，POSIX 直接按 UTF-8 字节打开。
    std::string 内容;
    if (!平台::读取文件内容(std::string(路径), static_cast<std::size_t>(-1), 内容, {})) {
        return false;
    }
    输出.resize(内容.size());
    for (std::size_t i = 0; i < 内容.size(); ++i) {
        输出[i] = static_cast<std::uint8_t>(static_cast<unsigned char>(内容[i]));
    }
    return true;
}

// —— 简繁槽组打包（蜗牛 文本操作:3070-3186 简繁打包加入/取槽/合并 的逐位复刻）——
// 每个字符一个 64 位打包值,4 个 16 位槽登记它最多 4 个可互通字形。
constexpr std::uint32_t 简繁表基 = 0x3437u;  // 13367
constexpr std::uint32_t 简繁表顶 = 0x9FD4u;  // 40916

std::uint32_t 打包取槽(std::uint64_t 打包值, int 槽位) noexcept {
    return static_cast<std::uint32_t>((打包值 >> (槽位 * 16)) & 0xFFFFu);
}

std::uint64_t 打包加入(std::uint64_t 当前打包值, std::uint32_t 要加入字符) noexcept {
    const std::uint32_t 待加入 = 要加入字符 & 0xFFFFu;
    for (int 槽 = 0; 槽 < 4; ++槽) {
        const std::uint32_t 槽内 = static_cast<std::uint32_t>((当前打包值 >> (槽 * 16)) & 0xFFFFu);
        if (槽内 == 待加入) return 当前打包值;  // 已登记
        if (槽内 == 0) return 当前打包值 | (static_cast<std::uint64_t>(待加入) << (槽 * 16));
    }
    return 当前打包值;  // 槽满丢弃（现行 OpenCC.txt 数据不会走到这里）
}

std::uint64_t 打包合并(std::uint64_t 目标打包, std::uint64_t 来源打包,
                      std::uint32_t 排除字符) noexcept {
    const std::uint32_t 不需并入 = 排除字符 & 0xFFFFu;
    for (int 取位 = 0; 取位 < 4; ++取位) {
        const std::uint32_t 待并入 = static_cast<std::uint32_t>((来源打包 >> (取位 * 16)) & 0xFFFFu);
        if (待并入 == 0 || 待并入 == 不需并入) continue;
        for (int 放位 = 0; 放位 < 4; ++放位) {
            const std::uint32_t 现有值 = static_cast<std::uint32_t>((目标打包 >> (放位 * 16)) & 0xFFFFu);
            if (现有值 == 待并入) break;  // 目标里已经有了
            if (现有值 == 0) {
                目标打包 |= static_cast<std::uint64_t>(待并入) << (放位 * 16);
                break;
            }
        }
    }
    return 目标打包;
}

void 解析简繁(const std::uint8_t* 原始, std::size_t 原始大小) {
    auto& 表 = 状态().简繁对;
    auto& 成员 = 状态().简繁成员;
    constexpr std::size_t 表成员数 = 简繁表顶 - 简繁表基 + 1;  // 40916 - 13367 + 1
    std::vector<std::uint64_t> 槽组(表成员数, 0);
    std::vector<std::uint32_t> 行内;
    行内.reserve(8);
    std::size_t 位置 = 0;
    // 第一轮:同一行内的字形两两互认(只与后面的字形配对,双向登记进对方槽组)。
    while (位置 < 原始大小) {
        行内.clear();
        while (位置 < 原始大小 && 原始[位置] != '\n' && 原始[位置] != '\r') {
            std::size_t 字节数 = 0;
            const std::uint32_t 码点 = 取码点(原始 + 位置, 原始大小 - 位置, 字节数);
            位置 += 字节数;
            // 非 BMP 字在原版 文本型 里是代理对,两半都落不进 [13367,40916] 被过滤,口径一致
            if (码点 >= 简繁表基 && 码点 <= 简繁表顶) {
                行内.push_back(码点);
            }
        }
        // 跳过换行
        while (位置 < 原始大小 && (原始[位置] == '\n' || 原始[位置] == '\r')) {
            ++位置;
        }
        for (std::size_t 甲 = 0; 甲 < 行内.size(); ++甲) {
            for (std::size_t 乙 = 甲 + 1; 乙 < 行内.size(); ++乙) {
                const std::size_t 甲索引 = 行内[甲] - 简繁表基;
                const std::size_t 乙索引 = 行内[乙] - 简繁表基;
                槽组[甲索引] = 打包加入(槽组[甲索引], 行内[乙]);
                槽组[乙索引] = 打包加入(槽组[乙索引], 行内[甲]);
            }
        }
    }
    // 第二轮:跨行连锁闭包。一行内的字形已互认,但跨行还差一环(如 线-線 与 缐-線 两行
    // 需要让 线 与 缐 也互认)。每轮把同伴的同伴并进自己的槽组(排除自己),槽满丢弃;
    // 直到某一轮不再变化(最多 6 轮,现行数据 2 轮即稳定)。文本操作:3120-3150
    for (int 轮次 = 0; 轮次 < 6; ++轮次) {
        bool 已改变 = false;
        for (std::size_t i = 0; i < 表成员数; ++i) {
            const std::uint64_t 原打包 = 槽组[i];
            if (原打包 == 0) {
                continue;
            }
            std::uint64_t 新打包 = 原打包;
            for (int 槽 = 0; 槽 < 4; ++槽) {
                const std::uint32_t 同伴字符 = 打包取槽(原打包, 槽);
                if (同伴字符 != 0) {
                    const std::uint64_t 同伴打包 = 槽组[同伴字符 - 简繁表基];
                    新打包 = 打包合并(新打包, 同伴打包, 简繁表基 + static_cast<std::uint32_t>(i));
                }
            }
            if (新打包 != 原打包) {
                槽组[i] = 新打包;
                已改变 = true;
            }
        }
        if (!已改变) {  // 已稳定,不必再扫
            break;
        }
    }
    // 槽组展开为有序对集合 + 成员集合:是否简繁相等 查 字符1 槽组含 字符2(contains_u16
    // 口径),是否简繁表成员 查 槽组非 0,与原版逐位一致。
    for (std::size_t i = 0; i < 表成员数; ++i) {
        const std::uint64_t 打包值 = 槽组[i];
        if (打包值 == 0) {
            continue;
        }
        const std::uint32_t 本字符 = 简繁表基 + static_cast<std::uint32_t>(i);
        成员.insert(本字符);
        for (int 槽 = 0; 槽 < 4; ++槽) {
            const std::uint32_t 同伴 = 打包取槽(打包值, 槽);
            if (同伴 != 0) {
                表.insert(简繁键(本字符, 同伴));
            }
        }
    }
}

bool 装载内置码表() {
    auto& 当前 = 状态();
    try {
        当前.拼音.assign(内嵌拼音索引表, 内嵌拼音索引表 + 内嵌拼音索引表大小);
        解析简繁(内嵌简繁表, 内嵌简繁表大小);
        当前.已加载.store(true, std::memory_order_release);
        return true;
    } catch (...) {
        当前.拼音.clear();
        当前.简繁对.clear();
        当前.已加载.store(false, std::memory_order_release);
        return false;
    }
}

void 确保加载() noexcept {
    if (状态().已加载.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> 锁(g_加载锁);
    if (状态().已加载.load(std::memory_order_acquire)) return;
    (void)装载内置码表();
}

}  // namespace

bool 加载码表(std::string_view 数据目录) {
    std::lock_guard<std::mutex> 锁(g_加载锁);
    auto& 当前 = 状态();
    if (当前.已加载.load(std::memory_order_acquire)) {
        return true;
    }
    const std::string 目录{数据目录};
    std::vector<std::uint8_t> 拼音原始;
    const std::string 拼音文件 = 平台::拼接路径(目录, "拼音索引表.txt");
    if (读文件(拼音文件, 拼音原始)) {
        std::vector<std::uint8_t> 简繁原始;
        const std::string 简繁文件 = 平台::拼接路径(目录, "OpenCC.txt");
        if (读文件(简繁文件, 简繁原始)) {
            try {
                当前.拼音 = std::move(拼音原始);
                解析简繁(简繁原始.data(), 简繁原始.size());
                当前.已加载.store(true, std::memory_order_release);
                return true;
            } catch (...) {
                当前.拼音.clear();
                当前.简繁对.clear();
                当前.已加载.store(false, std::memory_order_release);
            }
        }
    }
    // GUI 只部署 DLL，不带 匹配/数据 目录；原版 DLL 本身尾段内嵌这两张表。
    // 外部目录读不到时直接装内置表，不能让拼音在宿主里静默失效（D-079 的老坑）。
    return 装载内置码表();
}

bool 码表已加载() noexcept {
    确保加载();
    return 状态().已加载.load(std::memory_order_acquire);
}

const std::uint8_t* 取拼音槽(std::uint32_t 汉字码点) noexcept {
    确保加载();
    const auto& 当前 = 状态();
    if (!当前.已加载.load(std::memory_order_acquire) || 汉字码点 < 汉字起点) {
        return nullptr;
    }
    const std::size_t 索引 = static_cast<std::size_t>(汉字码点 - 汉字起点) * 单字字节;
    if (索引 + 单字字节 > 当前.拼音.size()) {
        return nullptr;
    }
    return 当前.拼音.data() + 索引;
}

bool 匹配首拼(std::uint32_t 汉字码点, char 表达式字母) noexcept {
    if (!((表达式字母 >= 'a' && 表达式字母 <= 'z') || (表达式字母 >= 'A' && 表达式字母 <= 'Z'))) {
        return false;
    }
    const std::uint8_t* 槽 = 取拼音槽(汉字码点);
    if (槽 == nullptr) {
        return false;
    }
    const std::uint8_t 小写 =
        (表达式字母 >= 'A' && 表达式字母 <= 'Z')
            ? static_cast<std::uint8_t>(表达式字母 - 'A' + 'a')
            : static_cast<std::uint8_t>(表达式字母);
    for (std::size_t 槽序 = 0; 槽序 < 单字字节; 槽序 += 单槽字节) {
        if (槽[槽序] == 0) {
            return false;
        }
        if (槽[槽序] == 小写) {
            return true;
        }
    }
    return false;
}

std::size_t 匹配拼音(std::uint32_t 汉字码点, std::string_view 表达式, bool 是否完全匹配) noexcept {
    const std::uint8_t* 槽 = 取拼音槽(汉字码点);
    if (槽 == nullptr || 表达式.empty()) {
        return 0;
    }
    auto 小写 = [](char 字符) -> std::uint8_t {
        return (字符 >= 'A' && 字符 <= 'Z') ? static_cast<std::uint8_t>(字符 - 'A' + 'a')
                                            : static_cast<std::uint8_t>(字符);
    };
    auto 是uv = [](std::uint8_t 字节) { return 字节 == 'u' || 字节 == 'v'; };

    std::size_t 末槽长度 = 0;
    for (std::size_t 槽序 = 0; 槽序 < 单字字节; 槽序 += 单槽字节) {
        末槽长度 = 0;
        if (槽[槽序] == 0) {
            return 0;
        }
        std::size_t 长度 = 0;
        bool 成功 = true;
        for (std::size_t 字节序 = 0; 字节序 < 单槽字节; ++字节序) {
            const std::uint8_t 拼音字节 = 槽[槽序 + 字节序];
            const std::uint8_t 表达式字节 =
                (长度 < 表达式.size()) ? 小写(表达式[长度]) : std::uint8_t{0};
            if (拼音字节 == 0) {
                if (字节序 > 0) {
                    return 长度;  // 拼音先耗尽（表达式还有余）→ 旧源(:2992-2995)按命中返回
                }
                成功 = false;
                break;
            }
            if (拼音字节 != 表达式字节 && !(是uv(拼音字节) && 是uv(表达式字节))) {
                成功 = false;
                break;
            }
            if (表达式字节 == 0) {
                成功 = false;
                break;
            }
            ++长度;
        }
        if (成功) {
            return 长度;
        }
        if (!是否完全匹配 && 长度 > 0) {
            return 长度;  // 允许前缀
        }
        末槽长度 = 长度;
    }
    // 旧源 匹配拼音A 收尾 return 末槽长度：6 个读音槽全部非空时，
    // 末槽“完全匹配=真”的部分命中仍按已吃长度返回（不是 0）。
    return 末槽长度;
}

bool 是否简繁相等(std::uint32_t 甲, std::uint32_t 乙) noexcept {
    if (甲 == 乙) {
        return true;
    }
    确保加载();
    const auto& 当前 = 状态();
    if (!当前.已加载.load(std::memory_order_acquire)) {
        return false;
    }
    if (甲 < 简繁下限 || 甲 > 简繁上限 || 乙 < 简繁下限 || 乙 > 简繁上限) {
        return false;
    }
    return 当前.简繁对.find(简繁键(甲, 乙)) != 当前.简繁对.end();
}

bool 是否简繁表成员(std::uint32_t 码点) noexcept {
    确保加载();
    const auto& 当前 = 状态();
    if (!当前.已加载.load(std::memory_order_acquire)) {
        return false;
    }
    return 当前.简繁成员.find(码点) != 当前.简繁成员.end();
}

bool 是否同音(std::uint32_t 甲, std::uint32_t 乙) noexcept {
    const std::uint8_t* 槽甲 = 取拼音槽(甲);
    const std::uint8_t* 槽乙 = 取拼音槽(乙);
    if (槽甲 == nullptr || 槽乙 == nullptr) {
        return false;
    }
    // 蜗牛 文本操作:3261-3290 _是否匹配拼音EX:调用点(是否同音)传 是否完全匹配=真。
    // 字节不等时 u↔v 互通(两侧都必须是 u/v,仅 lv↔lu 类读音对)。
    auto 是uv = [](std::uint8_t 字节) { return 字节 == 'u' || 字节 == 'v'; };
    for (std::size_t 甲槽 = 0; 甲槽 < 单字字节; 甲槽 += 单槽字节) {
        if (槽甲[甲槽] == 0) {
            break;
        }
        for (std::size_t 乙槽 = 0; 乙槽 < 单字字节; 乙槽 += 单槽字节) {
            if (槽乙[乙槽] == 0) {
                break;
            }
            bool 相同 = true;
            for (std::size_t 字节序 = 0; 字节序 < 单槽字节; ++字节序) {
                const std::uint8_t 拼音甲 = 槽甲[甲槽 + 字节序];
                const std::uint8_t 拼音乙 = 槽乙[乙槽 + 字节序];
                if (拼音甲 == 0 || 拼音乙 == 0) {
                    // 任意一方拼音已结束:长度不同则非同音(完全匹配口径),双方同时结束则本组相等
                    if (拼音甲 != 拼音乙) {
                        相同 = false;
                    }
                    break;
                }
                if (拼音甲 != 拼音乙 && !(是uv(拼音甲) && 是uv(拼音乙))) {
                    相同 = false;
                    break;
                }
            }
            if (相同) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace 迅捷搜::匹配
