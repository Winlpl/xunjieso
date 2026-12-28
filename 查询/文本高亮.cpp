// 查询/文本高亮.cpp
// 旧源：搜索查询:2056-2091（高亮_正则）、:2093-2304（高亮_SQL）、:1958-2613（通配高亮族）。
// 与查询端同口径的三条（改之前先读被搬走函数上的旧源注释）：
//   ① 正则忽略大小写跟随搜索设置，主文件名/扩展名目标先切片再匹配、区间回填起点；
//   ② SQL 只认单引号字面量，紧邻关键字决定 LIKE/正则/普通；无字面量 → 空高亮；
//   ③ 通配先 /→\\ 归一，含未引号反斜杠时拆目录/文件名两段各自提取，取首个命中的或组。
#include "../匹配/条件匹配器.h"
#include "../匹配/正则引擎.h"
#include "../匹配/通配内核.h"
#include "../SQL/高亮.h"
#include "多重搜索解析.h"
#include "文本高亮.h"
#include "../平台/平台.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::查询 {
namespace {

bool SQL标识符字节(char 字符) {
    return (字符 >= 'a' && 字符 <= 'z') || (字符 >= 'A' && 字符 <= 'Z') ||
           (字符 >= '0' && 字符 <= '9') || 字符 == '_';
}

// 旧源 文本比较(..., 假)：只折 ASCII 大小写的等词判定
bool SQL词相等(std::string_view 词, std::string_view 目标) {
    if (词.size() != 目标.size()) return false;
    for (std::size_t i = 0; i < 词.size(); ++i) {
        char 甲 = 词[i];
        char 乙 = 目标[i];
        if (甲 >= 'A' && 甲 <= 'Z') 甲 = static_cast<char>(甲 - 'A' + 'a');
        if (乙 >= 'A' && 乙 <= 'Z') 乙 = static_cast<char>(乙 - 'A' + 'a');
        if (甲 != 乙) return false;
    }
    return true;
}

// 旧源 文本条件匹配器（匹配算法:27-1290）在高亮侧的同一口径：
// 搜索词没有 * ? 时自动前后加星；按设置的「或/且」拆组，双引号内不拆；
// 命中后收集真实文本区间。此前直接拿原始搜索词喂 通配匹配，裸词会被当成整串精确匹配，
// 于是能搜到的文件反而一个高亮片段都拿不到（GetMatchKeywords 的根因）。
std::vector<std::string_view> 拆分高亮段(std::string_view 表达式, char 分隔符) {
    std::vector<std::string_view> 段;
    std::size_t 起 = 0;
    bool 引号中 = false;
    for (std::size_t i = 0; i < 表达式.size(); ++i) {
        const char 字符 = 表达式[i];
        if (字符 == '"') {
            引号中 = !引号中;
            continue;
        }
        if (!引号中 && 字符 == 分隔符) {
            段.push_back(表达式.substr(起, i - 起));
            起 = i + 1;
        }
    }
    段.push_back(表达式.substr(起));
    return 段;
}

std::string 去高亮引号(std::string_view 段) {
    // 与条件匹配器同口径：引号只负责分组，任意位置的引号都不进入搜索词。
    // 只剥首尾会漏掉嵌入引号（如 ab"cd"ef），导致搜索已命中但高亮模式仍带引号而取不到片段。
    std::string 净;
    净.reserve(段.size());
    for (char 字符 : 段) {
        if (字符 != '"') 净.push_back(字符);
    }
    return 净;
}

std::string_view 裁高亮空白(std::string_view 段, bool 删首尾空) {
    if (!删首尾空) return 段;
    static const std::string_view 全角空格 = "\xE3\x80\x80";
    auto 是空白 = [](std::string_view 文本, std::size_t 位, std::size_t& 步) {
        const char 字符 = 文本[位];
        if (字符 == ' ' || 字符 == '\t' || 字符 == '\r' || 字符 == '\n') {
            步 = 1;
            return true;
        }
        if (位 + 3 <= 文本.size() && 文本.substr(位, 3) == 全角空格) {
            步 = 3;
            return true;
        }
        步 = 0;
        return false;
    };
    for (std::size_t 步 = 0; !段.empty() && 是空白(段, 0, 步); 段.remove_prefix(步)) {
    }
    while (!段.empty()) {
        if (段.size() >= 3 && 段.substr(段.size() - 3) == 全角空格) {
            段.remove_suffix(3);
            continue;
        }
        const char 字符 = 段.back();
        if (字符 == ' ' || 字符 == '\t' || 字符 == '\r' || 字符 == '\n') {
            段.remove_suffix(1);
            continue;
        }
        break;
    }
    return 段;
}

// 旧源 通配符_单表达式高亮 把命中表达式按 * 拆成若干字面段，逐段在文本里找命中位置
// （等价于每段都按「包含」口径匹配）。这里无条件前后补 *：已带 * 也只会被内核折叠，
// 之前「无 * 且无 ?」才补星会让 a?c 这类模式退化成整串相等，能搜到却拿不到高亮。
std::string 构造高亮模式(std::string_view 词) {
    std::string 模式;
    模式.reserve(词.size() + 2);
    模式.push_back('*');
    模式.append(词.data(), 词.size());
    模式.push_back('*');
    return 模式;
}

// 旧源 搜索查询:1958-1960：/ 先替换为 \ 再提取，否则带 / 的搜索词能搜到但高亮取不到。
// 跨平台：Windows 形路径统一成 '\'；POSIX 原生路径统一成 '/'，文件名里的 '\' 保持字面量。
std::string 斜杠归一(std::string_view 表达式) {
    std::string 归一(表达式);
    const char 规范分隔符 = 迅捷搜::平台::是Windows形路径(表达式) ? '\\'
                                                                : 迅捷搜::平台::路径分隔符();
    for (auto& 字符 : 归一) {
        if (字符 != 规范分隔符 && 迅捷搜::平台::是路径分隔符(表达式, 字符)) {
            字符 = 规范分隔符;
        }
    }
    return 归一;
}

std::size_t 最后未引号路径分隔符(std::string_view 表达式) {
    std::size_t 位置 = std::string_view::npos;
    bool 引号中 = false;
    for (std::size_t i = 0; i < 表达式.size(); ++i) {
        if (表达式[i] == '"') {
            引号中 = !引号中;
        } else if (!引号中 && 迅捷搜::平台::是路径分隔符(表达式, 表达式[i])) {
            位置 = i;
        }
    }
    return 位置;
}

// 旧源 搜索查询:2569-2613 取比对文本：先取最后一个路径分隔符之后的名称，
// 再按 主文件名=最后一个 . 之前 / 扩展名=. 之后（不含 .）切。
std::string_view 目标切片(std::string_view 文本, std::size_t& 起点,
                         迅捷搜::查询::匹配目标类型 目标) {
    起点 = 0;
    if (文本.empty()) return {};
    std::size_t 名称起 = 0;
    for (std::size_t i = 0; i < 文本.size(); ++i) {
        if (迅捷搜::平台::是路径分隔符(文本, 文本[i])) 名称起 = i + 1;
    }
    std::size_t 点位置 = std::string_view::npos;
    for (std::size_t i = 名称起; i < 文本.size(); ++i) {
        if (文本[i] == '.') 点位置 = i;
    }
    if (目标 == 迅捷搜::查询::匹配目标类型::主文件名) {
        起点 = 名称起;
        if (点位置 == std::string_view::npos) return 文本.substr(名称起);
        return 文本.substr(名称起, 点位置 - 名称起);
    }
    if (点位置 == std::string_view::npos) return {};
    起点 = 点位置 + 1;
    return 文本.substr(点位置 + 1);
}

// 旧源 通配符_单表达式高亮：英文缩写位必须按本行文本收口（搜索端 条件数组_是否匹配
// 只在 .lnk/.exe/.rar/.zip/.7z 上开放缩写），否则非白名单后缀会被高亮点出搜索没吃到的片段。
bool 追加模式命中(std::string_view 文本, std::string_view 词段, std::uint32_t 掩码,
                  std::vector<迅捷搜::匹配::匹配区间>& 输出, std::size_t 偏移) {
    const std::string 净词串 = 去高亮引号(词段);
    if (净词串.empty()) return false;
    const std::string_view 净词 = 净词串;
    std::uint32_t 有效掩码 = 掩码;
    if ((有效掩码 & 迅捷搜::匹配::掩码_英文缩写) != 0 &&
        !迅捷搜::匹配::是否启用英文缩写搜索(文本)) {
        有效掩码 &= ~迅捷搜::匹配::掩码_英文缩写;
    }
    const auto 结果 = 迅捷搜::匹配::通配匹配(文本, 构造高亮模式(净词), 有效掩码);
    if (!结果.命中) return false;
    for (const auto& 项 : 结果.片段) {
        if (项.长度 == 0) continue;
        迅捷搜::匹配::匹配区间 区间 = 项;
        区间.起点 += 偏移;
        输出.push_back(区间);
    }
    return true;
}

// 一个或组内全部 AND 词都命中才算该组命中；与搜索同一口径，取首个命中的或组。
std::vector<迅捷搜::匹配::匹配区间> 通配单表达式高亮(
    std::string_view 文本, std::string_view 表达式, char 或符号, char 且符号,
    bool 删首尾空, std::uint32_t 掩码, std::size_t 偏移 = 0) {
    std::vector<迅捷搜::匹配::匹配区间> 片段;
    if (文本.empty() || 表达式.empty()) return 片段;
    for (const std::string_view 或段 : 拆分高亮段(表达式, 或符号)) {
        std::vector<迅捷搜::匹配::匹配区间> 本组片段;
        bool 本组命中 = true;
        std::size_t 项数 = 0;
        for (const std::string_view 原且段 : 拆分高亮段(或段, 且符号)) {
            const std::string 净化 = 去高亮引号(原且段);
            const std::string_view 且段 = 裁高亮空白(净化, 删首尾空);
            if (且段.empty()) continue;
            ++项数;
            if (!追加模式命中(文本, 且段, 掩码, 本组片段, 偏移)) {
                本组命中 = false;
                break;
            }
        }
        if (本组命中 && 项数 != 0) {
            return 本组片段;
        }
    }
    return 片段;
}

}  // namespace

// 旧源 搜索查询:2056-2091 高亮_正则：
//   ① 区分大小写按搜索端设置（默认不分大小写）+ 多重搜索阶段按 匹配目标 先切片；
//   ② 切片后区间相对切片文本，返回给界面时要回填切片起点；
//   ③ 循环匹配取组 0，空匹配不入高亮。
std::vector<迅捷搜::匹配::匹配区间> 正则高亮片段(
    std::string_view 文本, std::string_view 表达式, bool 忽略大小写,
    迅捷搜::查询::匹配目标类型 目标) {
    std::vector<迅捷搜::匹配::匹配区间> 片段;
    if (表达式.empty()) return 片段;
    std::string_view 比对 = 文本;
    std::size_t 文本起点 = 0;
    if (目标 == 迅捷搜::查询::匹配目标类型::主文件名 ||
        目标 == 迅捷搜::查询::匹配目标类型::扩展名) {
        比对 = 目标切片(文本, 文本起点, 目标);
    }
    if (比对.empty()) return 片段;
    迅捷搜::匹配::正则引擎 引擎;
    std::uint32_t 选项 = 迅捷搜::匹配::正则选项_启用UTF模式;
    if (忽略大小写) 选项 |= 迅捷搜::匹配::正则选项_忽略大小写;
    if (!引擎.创建(表达式, 选项)) return 片段;
    迅捷搜::匹配::正则搜索结果 结果;
    结果.创建(引擎.原生());
    std::size_t 扫描 = 0;
    while (扫描 <= 比对.size()) {
        const int 匹配组 = 引擎.匹配(比对, 扫描, 迅捷搜::匹配::正则匹配选项_禁用UTF检查, &结果);
        if (匹配组 < 0) break;
        const std::size_t 起点 = 结果.取开始位置(0);
        const std::size_t 终点 = 结果.取结束位置(0);
        if (终点 > 起点 && 起点 < 比对.size() && 终点 <= 比对.size()) {
            片段.push_back({文本起点 + 起点, 终点 - 起点});
        }
        扫描 = 终点 > 扫描 ? 终点 : 扫描 + 1;
    }
    return 片段;
}

int 十六进制数字值(char 字符) {
    if (字符 >= '0' && 字符 <= '9') return 字符 - '0';
    if (字符 >= 'a' && 字符 <= 'f') return 字符 - 'a' + 10;
    if (字符 >= 'A' && 字符 <= 'F') return 字符 - 'A' + 10;
    return -1;
}

void 追加UTF8码点(std::string& 出, std::uint32_t 码点) {
    if (码点 <= 0x7Fu) {
        出.push_back(static_cast<char>(码点));
    } else if (码点 <= 0x7FFu) {
        出.push_back(static_cast<char>(0xC0u | (码点 >> 6)));
        出.push_back(static_cast<char>(0x80u | (码点 & 0x3Fu)));
    } else if (码点 <= 0xFFFFu) {
        出.push_back(static_cast<char>(0xE0u | (码点 >> 12)));
        出.push_back(static_cast<char>(0x80u | ((码点 >> 6) & 0x3Fu)));
        出.push_back(static_cast<char>(0x80u | (码点 & 0x3Fu)));
    } else {
        出.push_back(static_cast<char>(0xF0u | (码点 >> 18)));
        出.push_back(static_cast<char>(0x80u | ((码点 >> 12) & 0x3Fu)));
        出.push_back(static_cast<char>(0x80u | ((码点 >> 6) & 0x3Fu)));
        出.push_back(static_cast<char>(0x80u | (码点 & 0x3Fu)));
    }
}

// PostgreSQL E'...' 转义字符串：按 PG 口径解码， 位指向反斜杠，解码后推进到转义序列之后。
void 处理E串转义(std::string_view SQL, std::size_t& 位, std::string& 出) {
    if (位 + 1 >= SQL.size()) {
        出.push_back('\\');
        ++位;
        return;
    }
    const char 类型 = SQL[位 + 1];
    switch (类型) {
        case 'b': 出.push_back('\b'); 位 += 2; return;
        case 'f': 出.push_back('\f'); 位 += 2; return;
        case 'n': 出.push_back('\n'); 位 += 2; return;
        case 'r': 出.push_back('\r'); 位 += 2; return;
        case 't': 出.push_back('\t'); 位 += 2; return;
        case '\\': 出.push_back('\\'); 位 += 2; return;
        case '\'': 出.push_back('\''); 位 += 2; return;
        default: break;
    }
    if (类型 == 'x') {
        std::size_t 读 = 位 + 2;
        int 数值 = 0;
        int 位数 = 0;
        while (读 < SQL.size() && 位数 < 2) {
            const int 十六 = 十六进制数字值(SQL[读]);
            if (十六 < 0) break;
            数值 = 数值 * 16 + 十六;
            ++读;
            ++位数;
        }
        if (位数 > 0) {
            出.push_back(static_cast<char>(数值));
            位 = 读;
            return;
        }
        出.push_back('x');
        位 += 2;
        return;
    }
    if (类型 >= '0' && 类型 <= '7') {
        std::size_t 读 = 位 + 1;
        int 数值 = 0;
        int 位数 = 0;
        while (读 < SQL.size() && 位数 < 3 && SQL[读] >= '0' && SQL[读] <= '7') {
            数值 = 数值 * 8 + (SQL[读] - '0');
            ++读;
            ++位数;
        }
        出.push_back(static_cast<char>(数值 & 0xFF));
        位 = 读;
        return;
    }
    if (类型 == 'u' || 类型 == 'U') {
        // 读一个 \uXXXX / \UXXXXXXXX 转义（不含前面的反斜杠）；成功时 尾位 指向转义末尾之后。
        auto 读Unicode转义 = [&](std::size_t 反斜杠位, std::uint32_t& 值, std::size_t& 尾位) -> bool {
            if (反斜杠位 + 1 >= SQL.size() ||
                (SQL[反斜杠位 + 1] != 'u' && SQL[反斜杠位 + 1] != 'U')) {
                return false;
            }
            const int 期望位数 = (SQL[反斜杠位 + 1] == 'u') ? 4 : 8;
            const std::size_t 数字起 = 反斜杠位 + 2;
            if (数字起 + static_cast<std::size_t>(期望位数) > SQL.size()) return false;
            std::uint32_t 码 = 0;
            for (int k = 0; k < 期望位数; ++k) {
                const int 十六 = 十六进制数字值(SQL[数字起 + static_cast<std::size_t>(k)]);
                if (十六 < 0) return false;
                码 = 码 * 16u + static_cast<std::uint32_t>(十六);
            }
            值 = 码;
            尾位 = 数字起 + static_cast<std::size_t>(期望位数);
            return true;
        };
        std::uint32_t 码点 = 0;
        std::size_t 尾位 = 位;
        if (!读Unicode转义(位, 码点, 尾位) || 码点 > 0x10FFFFu) {
            出.push_back(类型);
            位 += 2;
            return;
        }
        if (码点 >= 0xD800u && 码点 <= 0xDBFFu) {  // 高代理必须紧跟低代理，PG 合并成一个 Unicode 码点
            std::uint32_t 低码 = 0;
            std::size_t 低尾 = 尾位;
            if (尾位 < SQL.size() && SQL[尾位] == '\\' &&
                读Unicode转义(尾位, 低码, 低尾) && 低码 >= 0xDC00u && 低码 <= 0xDFFFu) {
                const std::uint32_t 合并 =
                    0x10000u + ((码点 - 0xD800u) << 10) + (低码 - 0xDC00u);
                追加UTF8码点(出, 合并);
                位 = 低尾;
                return;
            }
            出.push_back(类型);
            位 += 2;
            return;
        }
        if (码点 >= 0xDC00u && 码点 <= 0xDFFFu) {  // 孤立低代理：编译端报错，这里保守原样处理
            出.push_back(类型);
            位 += 2;
            return;
        }
        追加UTF8码点(出, 码点);
        位 = 尾位;
        return;
    }
    出.push_back(类型);
    位 += 2;
}

bool 读取固定十六进制数(std::string_view 源, std::size_t 起, std::size_t 位数, std::uint32_t& 值) {
    值 = 0;
    if (起 + 位数 > 源.size()) return false;
    for (std::size_t i = 0; i < 位数; ++i) {
        const int 十六 = 十六进制数字值(源[起 + i]);
        if (十六 < 0) return false;
        值 = 值 * 16u + static_cast<std::uint32_t>(十六);
    }
    return true;
}

// PostgreSQL U&'...' Unicode 转义字符串：\XXXX、\+XXXXXX、双写转义符，4 位代理对合并。
bool 解码U串内容(std::string_view 原始, char 转义符, std::string& 出) {
    出.clear();
    出.reserve(原始.size());
    // 读取一个 Unicode 转义 token：\XXXX（4 位）或 \+XXXXXX（6 位）；成功时 读位 指向 token 之后。
    auto 读转义码点 = [&](std::size_t& 读位, std::uint32_t& 码) -> bool {
        if (读位 >= 原始.size() || 原始[读位] != 转义符) return false;
        if (读位 + 1 >= 原始.size() || 原始[读位 + 1] == 转义符) return false;
        std::size_t 数字起 = 读位 + 1;
        std::size_t 位数 = 4;
        if (原始[读位 + 1] == '+') {
            数字起 = 读位 + 2;
            位数 = 6;
        }
        if (!读取固定十六进制数(原始, 数字起, 位数, 码)) return false;
        读位 = 数字起 + 位数;
        return true;
    };
    std::size_t i = 0;
    while (i < 原始.size()) {
        if (原始[i] != 转义符) {
            出.push_back(原始[i]);
            ++i;
            continue;
        }
        if (i + 1 >= 原始.size()) return false;
        if (原始[i + 1] == 转义符) {
            出.push_back(转义符);
            i += 2;
            continue;
        }
        std::uint32_t 码点 = 0;
        if (!读转义码点(i, 码点)) return false;
        if (码点 >= 0xD800u && 码点 <= 0xDBFFu) {
            // 高代理后面必须紧跟低代理 token（\XXXX 或 \+XXXXXX 均可，且可使用自定义转义符）。
            std::uint32_t 低位 = 0;
            std::size_t 低读 = i;
            if (低读 >= 原始.size() || 原始[低读] != 转义符 || 低读 + 1 >= 原始.size() ||
                原始[低读 + 1] == 转义符 || !读转义码点(低读, 低位) ||
                低位 < 0xDC00u || 低位 > 0xDFFFu) {
                return false;
            }
            码点 = 0x10000u + ((码点 - 0xD800u) << 10) + (低位 - 0xDC00u);
            i = 低读;
        } else if (码点 >= 0xDC00u && 码点 <= 0xDFFFu) {
            return false;
        }
        if (码点 == 0 || 码点 > 0x10FFFFu) return false;
        追加UTF8码点(出, 码点);
    }
    return true;
}


// 跳过 PostgreSQL 块注释（支持嵌套 /* /* ... */ ... */）；位指向起始 '/'，成功后停在最外层闭合之后。
void 跳过SQL块注释(std::string_view SQL, std::size_t& 位) {
    int 深度 = 0;
    while (位 + 1 < SQL.size()) {
        if (SQL[位] == '/' && SQL[位 + 1] == '*') {
            ++深度;
            位 += 2;
            continue;
        }
        if (SQL[位] == '*' && SQL[位 + 1] == '/') {
            --深度;
            位 += 2;
            if (深度 == 0) return;
            continue;
        }
        ++位;
    }
    位 = SQL.size();
}

// 跳过 SQL 空白/注释，返回是否还有可读字符。
bool 跳过SQL空白和注释(std::string_view SQL, std::size_t& 位) {
    while (位 < SQL.size()) {
        const char 字符 = SQL[位];
        if (字符 == ' ' || 字符 == '\t' || 字符 == '\r' || 字符 == '\n' ||
            字符 == '\f' || 字符 == '\v') {
            ++位;
            continue;
        }
        if (字符 == '-' && 位 + 1 < SQL.size() && SQL[位 + 1] == '-') {
            位 += 2;
            while (位 < SQL.size() && SQL[位] != '\n' && SQL[位] != '\r') ++位;
            continue;
        }
        if (字符 == '/' && 位 + 1 < SQL.size() && SQL[位 + 1] == '*') {
            跳过SQL块注释(SQL, 位);
            continue;
        }
        break;
    }
    return 位 < SQL.size();
}

bool SQL美元标签首字节(char 字符) {
    if (字符 >= '0' && 字符 <= '9') return false;
    return SQL标识符字节(字符) || static_cast<unsigned char>(字符) >= 0x80;
}

bool SQL美元标签字节(char 字符) {
    return SQL标识符字节(字符) || static_cast<unsigned char>(字符) >= 0x80;
}

// 读取一个 SQL 字符串常量值：'...'、E'...'、$tag$...$tag$；位指向起始字符，成功后停在字面量之后。
bool 读SQL字符串常量(std::string_view SQL, std::size_t& 位, std::string& 值) {
    值.clear();
    if (位 >= SQL.size()) return false;
    bool 是E串 = false;
    if ((SQL[位] == 'E' || SQL[位] == 'e') && 位 + 1 < SQL.size() && SQL[位 + 1] == '\'') {
        是E串 = true;
        ++位;
    }
    if (SQL[位] == '\'') {
        ++位;
        while (位 < SQL.size()) {
            if (是E串 && SQL[位] == '\\') {
                处理E串转义(SQL, 位, 值);
                continue;
            }
            if (SQL[位] != '\'') {
                值.push_back(SQL[位]);
                ++位;
                continue;
            }
            if (位 + 1 < SQL.size() && SQL[位 + 1] == '\'') {
                值.push_back('\'');
                位 += 2;
                continue;
            }
            ++位;
            return true;
        }
        return false;
    }
    if (SQL[位] == '$') {
        std::size_t 标签尾 = 位 + 1;
        bool 是标签 = false;
        if (标签尾 < SQL.size() && SQL[标签尾] == '$') {
            是标签 = true;
        } else if (标签尾 < SQL.size() && SQL美元标签首字节(SQL[标签尾])) {
            ++标签尾;
            while (标签尾 < SQL.size() && SQL美元标签字节(SQL[标签尾])) ++标签尾;
            if (标签尾 < SQL.size() && SQL[标签尾] == '$') 是标签 = true;
        }
        if (!是标签) return false;
        const std::string_view 定界符 = SQL.substr(位, 标签尾 - 位 + 1);
        const std::size_t 内容起 = 标签尾 + 1;
        const std::size_t 结束 = SQL.find(定界符, 内容起);
        if (结束 == std::string_view::npos) return false;
        值.assign(SQL.substr(内容起, 结束 - 内容起));
        位 = 结束 + 定界符.size();
        return true;
    }
    return false;
}

// PostgreSQL 普通字符串常量续接：相邻 '...' 仅隔空白且空白含换行时，PG 词法合并成一个字符串。
void 追加续接普通字符串(std::string_view SQL, std::size_t& 读位, std::string& 字面量) {
    while (true) {
        std::size_t 看 = 读位;
        bool 有换行 = false;
        while (看 < SQL.size()) {
            const char 续字符 = SQL[看];
            if (续字符 == ' ' || 续字符 == '\t' || 续字符 == '\r' || 续字符 == '\n' ||
                续字符 == '\f' || 续字符 == '\v') {
                if (续字符 == '\r' || 续字符 == '\n') 有换行 = true;
                ++看;
                continue;
            }
            break;
        }
        if (!有换行 || 看 >= SQL.size() || SQL[看] != '\'') return;
        ++看;
        bool 闭合 = false;
        while (看 < SQL.size()) {
            if (SQL[看] != '\'') {
                字面量.push_back(SQL[看]);
                ++看;
                continue;
            }
            if (看 + 1 < SQL.size() && SQL[看 + 1] == '\'') {
                字面量.push_back('\'');
                看 += 2;
                continue;
            }
            ++看;
            闭合 = true;
            break;
        }
        读位 = 看;
        if (!闭合) return;
    }
}

bool UESCAPE字节合法(unsigned char 字符) {
    if (字符 >= 0x80u) return false;
    if (十六进制数字值(static_cast<char>(字符)) >= 0) return false;
    if (字符 == '+' || 字符 == '\'' || 字符 == '"') return false;
    if (字符 == ' ' || 字符 == '\t' || 字符 == '\r' || 字符 == '\n' || 字符 == '\f' || 字符 == '\v') {
        return false;
    }
    return true;
}

// U&'...' 后可选 UESCAPE 'x'：识别并跳过该子句，返回是否采用了合法单字节转义符。
bool 取UESCAPE转义符(std::string_view SQL, std::size_t 起始位, char& 转义符,
                       std::size_t& 子句尾位) {
    std::size_t 位 = 起始位;
    if (!跳过SQL空白和注释(SQL, 位) || !SQL标识符字节(SQL[位])) return false;
    const std::size_t 词起 = 位;
    while (位 < SQL.size() && SQL标识符字节(SQL[位])) ++位;
    if (!SQL词相等(SQL.substr(词起, 位 - 词起), "UESCAPE")) return false;
    if (!跳过SQL空白和注释(SQL, 位)) return false;
    std::string 值;
    if (!读SQL字符串常量(SQL, 位, 值)) return false;
    子句尾位 = 位;
    if (值.size() == 1 && UESCAPE字节合法(static_cast<unsigned char>(值[0]))) {
        转义符 = 值[0];
    }
    return true;
}

// 读取 U&'...'（含可选 UESCAPE 子句）形式的字符串常量并解码；位指向 U/u 字符，成功后停在字面量/UESCAPE 之后。
bool 读U转义常量(std::string_view SQL, std::size_t& 位, std::string& 值) {
    if (位 + 2 >= SQL.size() || (SQL[位] != 'U' && SQL[位] != 'u') ||
        SQL[位 + 1] != '&' || SQL[位 + 2] != '\'') {
        return false;
    }
    位 += 3;  // 越过 U&'
    std::string 原始;
    原始.reserve(64);
    while (位 < SQL.size()) {
        if (SQL[位] != '\'') {
            原始.push_back(SQL[位]);
            ++位;
            continue;
        }
        if (位 + 1 < SQL.size() && SQL[位 + 1] == '\'') {  // '' 转义
            原始.push_back('\'');
            位 += 2;
            continue;
        }
        ++位;  // 越过结束引号
        break;
    }
    // U& 字符串可跨行续接普通字符串：先把各段原始内容合并，再整体按最终 UESCAPE 解码。
    追加续接普通字符串(SQL, 位, 原始);
    char U转义符 = '\\';
    std::size_t 子句尾 = 位;
    if (取UESCAPE转义符(SQL, 位, U转义符, 子句尾)) 位 = 子句尾;
    if (!解码U串内容(原始, U转义符, 值)) 值 = 原始;
    return true;
}

// LIKE 'pat' 后可选 ESCAPE 'x' / E'x' / U&'...' / $tag$x$tag$，常量可被括号包裹：
// 只前瞻识别，子句尾位用于跳过转义符字面量（它本身不是查询值）。
bool 取LIKE显式ESCAPE(std::string_view SQL, std::size_t 起始位, std::string& 转义串,
                       std::size_t& 子句尾位) {
    std::size_t 位 = 起始位;
    // 模式表达式可被括号包裹：LIKE ('%.exe') ESCAPE '!' 的 ESCAPE 位于右括号之后。
    while (true) {
        if (!跳过SQL空白和注释(SQL, 位)) return false;
        if (SQL[位] == ')') {
            ++位;
            continue;
        }
        break;
    }
    if (!SQL标识符字节(SQL[位])) return false;
    const std::size_t 词起 = 位;
    while (位 < SQL.size() && SQL标识符字节(SQL[位])) ++位;
    if (!SQL词相等(SQL.substr(词起, 位 - 词起), "ESCAPE")) return false;
    std::string 值;
    bool 已读 = false;
    // ESCAPE 常量本身也可能被括号包裹：ESCAPE ('!') / ESCAPE (E'!') / ESCAPE ($$!$$)。
    while (!已读) {
        if (!跳过SQL空白和注释(SQL, 位)) return false;
        if (SQL[位] == '(') {
            ++位;
            continue;
        }
        if ((SQL[位] == 'U' || SQL[位] == 'u') && 位 + 2 < SQL.size() &&
            SQL[位 + 1] == '&' && SQL[位 + 2] == '\'') {
            if (!读U转义常量(SQL, 位, 值)) return false;
            已读 = true;
            break;
        }
        if (!读SQL字符串常量(SQL, 位, 值)) return false;
        已读 = true;
    }
    转义串 = std::move(值);
    子句尾位 = 位;
    return true;
}

// 把 LIKE ESCAPE 口径归一成内核统一的反斜杠转义模式（与 SQL 谓词编译 取LIKE转义模式共用同一实现）。
std::string 归一LIKE高亮模式(std::string_view 源, const std::string& 显式转义串, bool 有显式) {
    if (!有显式) return std::string(源);
    std::string 结果;
    if (!迅捷搜::SQL::归一LIKE显式转义(源, 显式转义串, 结果)) {
        return std::string(源);  // 非法 ESCAPE 由 SQL 编译报错；高亮不扩大解释
    }
    return 结果;
}

// 旧源 搜索查询:2093-2304 高亮_SQL 的扩展：
//   支持单引号字面量（'' 转义）、PostgreSQL E'...' 转义串、$tag$...$tag$ 美元引号串；
//   -- 行注释、/* */ 块注释按空白跳过；字面量紧邻的前一个「词」判定模式：
//   LIKE/ILIKE/~~/~~* → 按 % _ 当通配片段，~/~* → 正则，其余（= / IN / 函数参数等）
//   → 字面量按出现即高亮。**SQL 里没有字面量 → 空高亮**；旧实现这里兜底「整串文本一个区间」，
//   导致 ModTime 这类无字面量命中的 SQL 把每一行整列点亮（GetMatchKeywords 误报的根因）。
// 比较操作（= / LIKE / ILIKE / NOT LIKE 等）左操作数是否被 LOWER(...) / UPPER(...)
// 包裹：折叠后比较在原文上等价于忽略 ASCII 大小写，高亮必须同口径。
// 字面量起 = 字面量（含 E / U& / 美元引号前缀）在 SQL 中的起始位置。
bool 左操作数折叠比较(std::string_view SQL, std::size_t 字面量起) {
    auto 退空白 = [&](std::size_t &位) {
        while (位 > 0) {
            const char c = SQL[位 - 1];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
                --位;
                continue;
            }
            break;
        }
    };
    auto 是运算符 = [](char c) {
        return c == '=' || c == '<' || c == '>' || c == '!' || c == '~' || c == '*';
    };
    std::size_t 位 = 字面量起;
    退空白(位);
    // IN ('a', 'b') 的后续项：向前跳过逗号分隔的前项字符串字面量
    while (位 > 0 && SQL[位 - 1] == ',') {
        --位;
        退空白(位);
        if (位 == 0 || SQL[位 - 1] != '\'') break;
        --位;  // 越过前项结束引号
        while (位 > 0) {
            if (SQL[位 - 1] == '\'') {
                if (位 >= 2 && SQL[位 - 2] == '\'') {  // 字面量内的 '' 转义
                    位 -= 2;
                    continue;
                }
                --位;  // 越过前项起始引号
                break;
            }
            --位;
        }
        退空白(位);
    }
    // 包裹字面量的左括号，如 LIKE ('%x%') / = ('x') / IN ('a', 'b')
    while (位 > 0 && SQL[位 - 1] == '(') {
        --位;
        退空白(位);
    }
    bool 有运算符 = false;
    for (int 轮 = 0; 轮 < 6; ++轮) {
        if (位 == 0) break;
        // BETWEEN 'a' AND 'b' 的后界：向前越过前一个字符串字面量，再继续找 BETWEEN / NOT。
        if (SQL[位 - 1] == '\'') {
            --位;
            while (位 > 0) {
                if (SQL[位 - 1] == '\'') {
                    if (位 >= 2 && SQL[位 - 2] == '\'') {  // 字面量内的 '' 转义
                        位 -= 2;
                        continue;
                    }
                    --位;  // 越过前项起始引号
                    break;
                }
                --位;
            }
            退空白(位);
            continue;
        }
        if (SQL标识符字节(SQL[位 - 1])) {
            std::size_t 尾 = 位;
            while (位 > 0 && SQL标识符字节(SQL[位 - 1])) --位;
            const std::string_view 词 = SQL.substr(位, 尾 - 位);
            if (SQL词相等(词, "LIKE") || SQL词相等(词, "ILIKE") || SQL词相等(词, "NOT") ||
                SQL词相等(词, "IN") || SQL词相等(词, "BETWEEN") || SQL词相等(词, "SYMMETRIC") ||
                SQL词相等(词, "AND")) {
                有运算符 = true;
                退空白(位);
                continue;
            }
            return false;  // 先遇到普通标识符/列名：不是折叠函数作左操作数
        }
        if (是运算符(SQL[位 - 1])) {
            while (位 > 0 && 是运算符(SQL[位 - 1])) --位;
            有运算符 = true;
            退空白(位);
            continue;
        }
        break;
    }
    if (!有运算符 || 位 == 0 || SQL[位 - 1] != ')') return false;
    int 深 = 0;
    while (位 > 0) {
        --位;
        const char c = SQL[位];
        if (c == ')') {
            ++深;
        } else if (c == '(') {
            --深;
            if (深 == 0) {
                std::size_t 词止 = 位;
                退空白(词止);
                std::size_t 词起 = 词止;
                while (词起 > 0 && SQL标识符字节(SQL[词起 - 1])) --词起;
                const std::string_view 词 = SQL.substr(词起, 词止 - 词起);
                return SQL词相等(词, "LOWER") || SQL词相等(词, "UPPER");
            }
        }
    }
    return false;
}

std::vector<迅捷搜::匹配::匹配区间> 提取SQL高亮(std::string_view 文本, std::string_view SQL) {
    std::vector<迅捷搜::匹配::匹配区间> 片段;
    if (文本.empty() || SQL.empty()) return 片段;
    std::string 当前词;              // 紧邻字面量之前的关键字/操作符
    bool 正在累积单词 = false;       // 区分 LIKE 与 ABCLIKE 这类连写
    const std::size_t 长度 = SQL.size();
    std::size_t i = 0;

    auto 收集字面量片段 = [&](const std::string& 字面量, const std::string& 前词,
                              std::size_t 字面量起, std::size_t& 阅读位) {
        int 模式类型 = 0;  // 0=普通字面量，1=LIKE/ILIKE，2=正则
        bool 是ILIKE = false;
        if (SQL词相等(前词, "~") || SQL词相等(前词, "~*")) {
            模式类型 = 2;
        } else if (SQL词相等(前词, "~~") || SQL词相等(前词, "~~*") ||
                   SQL词相等(前词, "LIKE") || SQL词相等(前词, "ILIKE")) {
            模式类型 = 1;
            是ILIKE = SQL词相等(前词, "ILIKE") || SQL词相等(前词, "~~*");
        }
        const bool 折叠比较 = 左操作数折叠比较(SQL, 字面量起);
        if (模式类型 == 2 && !字面量.empty()) {
            // 与 SQL 编译端同源：~ 恒区分大小写、~* 恒忽略大小写（不跟随全局设置）；
            // LOWER/UPPER 折叠比较在原文上等价于忽略 ASCII 大小写。
            const bool 忽略大小写 = SQL词相等(前词, "~*") || 折叠比较;
            const auto 命中 = 正则高亮片段(文本, 字面量, 忽略大小写);
            for (const auto& 项 : 命中) 片段.push_back(项);
        } else if (模式类型 == 1) {
            std::string 显式转义串;
            std::size_t 子句尾 = 阅读位;
            const bool 有显式转义 = 取LIKE显式ESCAPE(SQL, 阅读位, 显式转义串, 子句尾);
            if (有显式转义) 阅读位 = 子句尾;  // 无论模式是否为空都要跳过 ESCAPE 的转义符字面量
            if (!字面量.empty()) {
                const std::string 归一模式 =
                    归一LIKE高亮模式(字面量, 显式转义串, 有显式转义);
                const auto 命中 = 迅捷搜::SQL::模式高亮片段(
                    文本, 归一模式,
                    (是ILIKE || 折叠比较) ? 迅捷搜::SQL::ILIKE转义掩码
                                          : 迅捷搜::SQL::LIKE转义掩码);
                for (const auto& 项 : 命中) 片段.push_back(项);
            }
        } else if (模式类型 == 0 && !字面量.empty()) {
            // 普通字面量：旧源 匹配高亮文本 对无通配片段即「出现即高亮」，
            // 与通配高亮的裸词口径一致（前后加星取命中区间）。
            // 字面量里的 * ? \ 不是通配符，先转义再交给带反斜杠转义的匹配内核。
            std::string 模式文本;
            模式文本.reserve(字面量.size() * 2 + 2);
            模式文本.push_back('*');
            for (const char 字面字符 : 字面量) {
                if (字面字符 == '\\' || 字面字符 == '*' || 字面字符 == '?') {
                    模式文本.push_back('\\');
                }
                模式文本.push_back(字面字符);
            }
            模式文本.push_back('*');
            const auto 命中 = 迅捷搜::匹配::通配匹配(
                文本, 模式文本,
                折叠比较 ? 迅捷搜::SQL::ILIKE转义掩码 : 迅捷搜::SQL::LIKE转义掩码);
            for (const auto& 项 : 命中.片段) 片段.push_back(项);
        }
    };

    while (i < 长度) {
        const char 字符 = SQL[i];
        if (字符 == '-' && i + 1 < 长度 && SQL[i + 1] == '-') {  // 行注释：视同空白
            i += 2;
            while (i < 长度 && SQL[i] != '\n' && SQL[i] != '\r') ++i;
            正在累积单词 = false;
            continue;
        }
        if (字符 == '/' && i + 1 < 长度 && SQL[i + 1] == '*') {  // 块注释（支持嵌套）：视同空白
            跳过SQL块注释(SQL, i);
            正在累积单词 = false;
            continue;
        }
        if (字符 == '"') {  // 双引号标识符：整体跳过，内部关键字/引号不参与字面量解析
            const bool 是U标识符 =
                i >= 2 && (SQL[i - 2] == 'U' || SQL[i - 2] == 'u') && SQL[i - 1] == '&' &&
                (i < 3 || !SQL标识符字节(SQL[i - 3]));
            ++i;
            while (i < 长度) {
                if (SQL[i] != '"') {
                    ++i;
                    continue;
                }
                if (i + 1 < 长度 && SQL[i + 1] == '"') {  // "" 表示标识符内的一个双引号
                    i += 2;
                    continue;
                }
                ++i;
                break;
            }
            if (是U标识符) {
                char 忽略转义符 = '\\';
                std::size_t 子句尾 = i;
                if (取UESCAPE转义符(SQL, i, 忽略转义符, 子句尾)) i = 子句尾;
            }
            当前词.clear();
            正在累积单词 = false;
            continue;
        }
        if (字符 == '$') {  // PostgreSQL 美元引号字符串：$tag$...$tag$
            const std::size_t 字面量起 = i;
            std::size_t 标签尾 = i + 1;
            bool 是标签 = false;
            if (标签尾 < 长度 && SQL[标签尾] == '$') {
                是标签 = true;
            } else if (标签尾 < 长度 && SQL美元标签首字节(SQL[标签尾])) {
                ++标签尾;
                while (标签尾 < 长度 && SQL美元标签字节(SQL[标签尾])) ++标签尾;
                if (标签尾 < 长度 && SQL[标签尾] == '$') 是标签 = true;
            }
            if (是标签) {
                const std::string_view 定界符 = SQL.substr(i, 标签尾 - i + 1);
                const std::size_t 内容起 = 标签尾 + 1;
                const std::size_t 结束 = SQL.find(定界符, 内容起);
                if (结束 != std::string_view::npos) {
                    std::string 字面量(SQL.substr(内容起, 结束 - 内容起));
                    i = 结束 + 定界符.size();
                    收集字面量片段(字面量, 当前词, 字面量起, i);
                    当前词.clear();
                    正在累积单词 = false;
                    continue;
                }
            }
            当前词.clear();
            正在累积单词 = false;
            ++i;
            continue;
        }
        if (!正在累积单词 && (字符 == 'U' || 字符 == 'u') && i + 2 < 长度 &&
            SQL[i + 1] == '&' && SQL[i + 2] == '\'') {
            const std::size_t 字面量起 = i;
            i += 3;  // 越过 U&' 前缀，保留其前面的关键字（LIKE/ILIKE 等）
            std::string 原始;
            原始.reserve(64);
            while (i < 长度) {
                if (SQL[i] != '\'') {
                    原始.push_back(SQL[i]);
                    ++i;
                    continue;
                }
                if (i + 1 < 长度 && SQL[i + 1] == '\'') {  // '' 转义
                    原始.push_back('\'');
                    i += 2;
                    continue;
                }
                ++i;  // 越过结束引号
                break;
            }
            // U& 字符串可跨行续接普通字符串：先把各段原始内容合并，再整体按最终 UESCAPE 解码。
            追加续接普通字符串(SQL, i, 原始);
            char U转义符 = '\\';
            std::size_t 子句尾 = i;
            if (取UESCAPE转义符(SQL, i, U转义符, 子句尾)) i = 子句尾;
            std::string 字面量;
            if (!解码U串内容(原始, U转义符, 字面量)) 字面量 = 原始;
            收集字面量片段(字面量, 当前词, 字面量起, i);
            当前词.clear();
            正在累积单词 = false;
            continue;
        }
        const std::size_t 字面量起 = i;
        bool 是E串 = false;
        if (!正在累积单词 && (字符 == 'E' || 字符 == 'e') && i + 1 < 长度 &&
            SQL[i + 1] == '\'') {
            是E串 = true;
            ++i;  // 越过 E/e 前缀，保留其前面的关键字（LIKE/ILIKE 等）
        }
        if (SQL[i] == '\'') {  // 字符串字面量：依据前面的关键字/操作符决定高亮方式
            ++i;
            std::string 字面量;
            字面量.reserve(64);
            while (i < 长度) {
                if (是E串 && SQL[i] == '\\') {
                    处理E串转义(SQL, i, 字面量);
                    continue;
                }
                if (SQL[i] != '\'') {
                    字面量.push_back(SQL[i]);
                    ++i;
                    continue;
                }
                if (i + 1 < 长度 && SQL[i + 1] == '\'') {  // '' 转义
                    字面量.push_back('\'');
                    i += 2;
                    continue;
                }
                ++i;  // 越过结束引号
                break;
            }
            if (!是E串) 追加续接普通字符串(SQL, i, 字面量);
            收集字面量片段(字面量, 当前词, 字面量起, i);
            当前词.clear();
            正在累积单词 = false;
            continue;
        }
        if (字符 == '~') {  // 正则/LIKE 操作符首字符
            if (!正在累积单词 && !当前词.empty() && 当前词.front() == '~') {
                当前词.push_back(字符);  // 连写操作符 ~~ ~~* ~*
            } else {
                当前词 = "~";
            }
            正在累积单词 = false;
            ++i;
            continue;
        }
        if (字符 == '*' && !正在累积单词 && !当前词.empty() && 当前词.front() == '~') {
            当前词.push_back(字符);  // 操作符尾部的 *
            ++i;
            continue;
        }
        if (SQL标识符字节(字符)) {  // 标识符/关键字字符（LIKE/ILIKE 等）
            if (!正在累积单词) 当前词.clear();
            当前词.push_back(字符);
            正在累积单词 = true;
            ++i;
            continue;
        }
        if (字符 == ' ' || 字符 == '\t' || 字符 == '\r' || 字符 == '\n' ||
            字符 == '\f' || 字符 == '\v') {
            正在累积单词 = false;  // 空白保留当前词（关键字与字面量之间可有空白）
            ++i;
            continue;
        }
        if (字符 == '(') {  // 括号包裹模式常量时保留前面的 LIKE/ILIKE/~/~~ 关键字
            正在累积单词 = false;
            ++i;
            continue;
        }
        当前词.clear();  // 其他符号(= < ) , ; 等)：当前词作废
        正在累积单词 = false;
        ++i;
    }
    return 片段;
}

std::vector<迅捷搜::匹配::匹配区间> 通配高亮片段(
    std::string_view 文本, std::string_view 表达式, char 或符号, char 且符号,
    bool 删首尾空, std::uint32_t 掩码,
    迅捷搜::查询::匹配目标类型 目标) {
    if (文本.empty() || 表达式.empty()) return {};
    // 旧源 搜索查询:1964：先 /→\ 归一（与查询参数初始化同口径）。
    const std::string 归一 = 斜杠归一(表达式);
    if (目标 == 迅捷搜::查询::匹配目标类型::主文件名 ||
        目标 == 迅捷搜::查询::匹配目标类型::扩展名) {
        // 该目标下搜索词本就只吃名称：切出那一段后整条表达式只对它提取，不再拆段。
        std::size_t 起点 = 0;
        const std::string_view 比对 = 目标切片(文本, 起点, 目标);
        return 通配单表达式高亮(比对, 归一, 或符号, 且符号, 删首尾空, 掩码, 起点);
    }
    // 旧源 :1972-1998：只要含未引号路径分隔符就无条件按最后一个拆成目录/文件名两段，
    // 两段各自对同一文本提取，谁命中谁贡献高亮（不先试整段）。
    const std::size_t 分段 = 最后未引号路径分隔符(归一);
    if (分段 == std::string_view::npos) {
        return 通配单表达式高亮(文本, 归一, 或符号, 且符号, 删首尾空, 掩码);
    }
    std::vector<迅捷搜::匹配::匹配区间> 片段;
    const std::string_view 目录模式(归一.data(), 分段);
    const std::string_view 文件名模式(归一.data() + 分段 + 1, 归一.size() - 分段 - 1);
    if (!目录模式.empty()) {
        auto 命中 = 通配单表达式高亮(文本, 目录模式, 或符号, 且符号, 删首尾空, 掩码);
        片段.insert(片段.end(), 命中.begin(), 命中.end());
    }
    if (!文件名模式.empty()) {
        auto 命中 = 通配单表达式高亮(文本, 文件名模式, 或符号, 且符号, 删首尾空, 掩码);
        片段.insert(片段.end(), 命中.begin(), 命中.end());
    }
    return 片段;
}

}  // namespace 迅捷搜::查询
