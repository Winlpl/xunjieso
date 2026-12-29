// SQL/SQL词法工具.h
// SQL 文本的轻量词法扫描辅助：供嵌套深度门禁与错误跨度计算共用，规则与 PostgreSQL 词法一致
// （单引号串含 '' 与 E'' 反斜杠转义、双引号标识符含 ""、美元引号串、-- 与可嵌套 /* */ 注释）。
#pragma once

#include <cstddef>
#include <string_view>

namespace 迅捷搜::SQL::词法 {

inline bool 是标识符字符(char c) noexcept {
    const unsigned char 字节 = static_cast<unsigned char>(c);
    if ((字节 >= '0' && 字节 <= '9') || (字节 >= 'A' && 字节 <= 'Z') ||
        (字节 >= 'a' && 字节 <= 'z')) {
        return true;
    }
    return c == '_' || 字节 >= 0x80;
}

inline bool 是空白(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

// 位于 位置 的 `$tag$` 是否为美元引号开头；是则返回分隔符之后（串内容起点），否则返回 0。
inline std::size_t 美元引号内容起点(std::string_view 文本, std::size_t 位置) noexcept {
    if (位置 >= 文本.size() || 文本[位置] != '$') return 0;
    std::size_t i = 位置 + 1;
    if (i < 文本.size() && 文本[i] == '$') return i + 1;  // $$
    if (i >= 文本.size()) return 0;
    const unsigned char 首 = static_cast<unsigned char>(文本[i]);
    const bool 可作首字符 = (首 >= 'A' && 首 <= 'Z') || (首 >= 'a' && 首 <= 'z') ||
                        首 == '_' || 首 >= 0x80;
    if (!可作首字符) return 0;  // 例如 $1 位置参数
    ++i;
    while (i < 文本.size()) {
        const char c = 文本[i];
        if (c == '$') return i + 1;
        const unsigned char 字节 = static_cast<unsigned char>(c);
        const bool 可作后续字符 = (字节 >= 'A' && 字节 <= 'Z') ||
                              (字节 >= 'a' && 字节 <= 'z') ||
                              (字节 >= '0' && 字节 <= '9') || c == '_' || 字节 >= 0x80;
        if (!可作后续字符) return 0;
        ++i;
    }
    return 0;
}

// 跳过 `--` 行注释：返回换行符之后的位置（无换行则到文本末尾）。位置指向第一个 `-`。
inline std::size_t 跳行注释(std::string_view 文本, std::size_t 位置) noexcept {
    std::size_t i = 位置 + 2;
    while (i < 文本.size() && 文本[i] != '\n') ++i;
    return i < 文本.size() ? i + 1 : i;
}

// 跳过 `/* */` 块注释（支持 PostgreSQL 的嵌套块注释）：返回注释之后的位置。
inline std::size_t 跳块注释(std::string_view 文本, std::size_t 位置) noexcept {
    std::size_t i = 位置 + 2;
    int 层 = 1;
    while (i < 文本.size()) {
        if (文本[i] == '/' && i + 1 < 文本.size() && 文本[i + 1] == '*') {
            ++层;
            i += 2;
            continue;
        }
        if (文本[i] == '*' && i + 1 < 文本.size() && 文本[i + 1] == '/') {
            --层;
            i += 2;
            if (层 == 0) return i;
            continue;
        }
        ++i;
    }
    return 文本.size();
}

// 位于 引号位置 的单引号串是否带 E''/U&'' 前缀（允许反斜杠转义）。
inline bool 串有反斜杠转义前缀(std::string_view 文本, std::size_t 引号位置) noexcept {
    if (引号位置 > 0 && (文本[引号位置 - 1] == 'E' || 文本[引号位置 - 1] == 'e')) {
        if (引号位置 == 1 || !是标识符字符(文本[引号位置 - 2])) return true;
    }
    if (引号位置 > 1 && 文本[引号位置 - 1] == '&' &&
        (文本[引号位置 - 2] == 'U' || 文本[引号位置 - 2] == 'u')) {
        if (引号位置 == 2 || !是标识符字符(文本[引号位置 - 3])) return true;
    }
    return false;
}

// 跳过单引号字符串（位置指向开头 `'`）：处理 '' 与 E''/U&'' 的 \x 转义，返回串之后的位置。
inline std::size_t 跳单引号串(std::string_view 文本, std::size_t 位置) noexcept {
    const bool 反斜杠转义 = 串有反斜杠转义前缀(文本, 位置);
    std::size_t i = 位置 + 1;
    while (i < 文本.size()) {
        const char c = 文本[i];
        if (反斜杠转义 && c == '\\' && i + 1 < 文本.size()) {
            i += 2;
            continue;
        }
        if (c == '\'') {
            if (i + 1 < 文本.size() && 文本[i + 1] == '\'') {
                i += 2;
                continue;
            }
            return i + 1;
        }
        ++i;
    }
    return 文本.size();
}

// 跳过双引号标识符（位置指向开头 `"`）：处理 "" 转义，返回之后的位置。
inline std::size_t 跳双引号(std::string_view 文本, std::size_t 位置) noexcept {
    std::size_t i = 位置 + 1;
    while (i < 文本.size()) {
        if (文本[i] == '"') {
            if (i + 1 < 文本.size() && 文本[i + 1] == '"') {
                i += 2;
                continue;
            }
            return i + 1;
        }
        ++i;
    }
    return 文本.size();
}

// 跳过美元引号字符串（位置指向开头 `$`）；不是美元引号时返回 位置 不变。
inline std::size_t 跳美元引号(std::string_view 文本, std::size_t 位置) noexcept {
    const std::size_t 内容起点 = 美元引号内容起点(文本, 位置);
    if (内容起点 == 0) return 位置;
    const std::size_t 分隔符长度 = 内容起点 - 位置;
    const std::string_view 分隔符 = 文本.substr(位置, 分隔符长度);
    const std::size_t 闭合 = 文本.find(分隔符, 内容起点);
    if (闭合 == std::string_view::npos) return 文本.size();
    return 闭合 + 分隔符长度;
}

}  // namespace 迅捷搜::SQL::词法