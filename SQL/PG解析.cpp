// SQL/PG解析.cpp
#include "PG解析.h"

#include <cctype>
#include <cstddef>
#include <string>

#include "SQL词法工具.h"
#include "pg_query.h"

namespace 迅捷搜::SQL {

namespace {

std::string 复制或空(const char *指针) {
    return 指针 != nullptr ? std::string(指针) : std::string();
}

}  // namespace

PG解析结果 解析SQL(std::string_view 文本) {
    PG解析结果 结果;
    // pg_query_parse 需要 NUL 结尾且按 C 串读取：若原文夹带 '\0'，其后的 SQL 会被
    // 静默丢弃（甚至可能把截断后的前缀当成合法查询执行）。必须在入口明确拒绝。
    if (const std::size_t 空字节 = 文本.find('\0'); 空字节 != std::string_view::npos) {
        int 字符位置 = 1;
        for (std::size_t i = 0; i < 空字节; ++i) {
            if ((static_cast<unsigned char>(文本[i]) & 0xC0u) != 0x80u) ++字符位置;
        }
        结果.成功 = false;
        结果.错误.存在 = true;
        结果.错误.消息 = "SQL 文本包含非法空字符 (NUL)";
        结果.错误.光标位置 = 字符位置;
        return 结果;
    }
    std::string 缓冲{文本};
    PgQueryParseResult 原始 = pg_query_parse(缓冲.c_str());
    if (原始.error != nullptr) {
        结果.成功 = false;
        结果.错误.存在 = true;
        结果.错误.消息 = 复制或空(原始.error->message);
        结果.错误.函数名 = 复制或空(原始.error->funcname);
        结果.错误.文件名 = 复制或空(原始.error->filename);
        结果.错误.行号 = 原始.error->lineno;
        结果.错误.光标位置 = 原始.error->cursorpos;
        结果.错误.上下文 = 复制或空(原始.error->context);
    } else {
        结果.成功 = true;
        结果.解析树JSON = 复制或空(原始.parse_tree);
    }
    pg_query_free_parse_result(原始);
    return 结果;
}

std::size_t 光标位置转字节偏移(std::string_view 文本, int 光标位置) {
    if (光标位置 <= 0) {
        return 0;  // 非法位置（旧源语义：返回 0）
    }
    // cursorpos 是 1 基「字符」位置；UTF-8 文本按字符计数折算成字节偏移
    const std::size_t 目标字符 = static_cast<std::size_t>(光标位置 - 1);
    std::size_t 字符序 = 0;
    for (std::size_t 字节 = 0; 字节 < 文本.size(); ++字节) {
        const unsigned char 首 = static_cast<unsigned char>(文本[字节]);
        // 只在 UTF-8 首字节上计一个字符（0x80..0xBF 是续字节）
        if ((首 & 0xC0u) == 0x80u) {
            continue;
        }
        if (字符序 == 目标字符) {
            return 字节;
        }
        ++字符序;
    }
    return 文本.size();  // 超出文本长度：夹到末尾（旧源按字符逐折算，末端等价）
}

bool 嵌套是否超限(std::string_view 文本, int 最大括号深度, int 最大NOT数) {
    using namespace 词法;
    int 深度 = 0;
    int NOT数 = 0;
    int CASE数 = 0;
    for (std::size_t i = 0; i < 文本.size();) {
        const char 当前 = 文本[i];
        // 跳过注释与各类字面量/标识符：里面的括号、CASE、NOT 不是 SQL 结构。
        if (当前 == '/' && i + 1 < 文本.size() && 文本[i + 1] == '*') {
            i = 跳块注释(文本, i);
            continue;
        }
        if (当前 == '-' && i + 1 < 文本.size() && 文本[i + 1] == '-') {
            i = 跳行注释(文本, i);
            continue;
        }
        if (当前 == '\'') {
            i = 跳单引号串(文本, i);
            continue;
        }
        if (当前 == '"') {
            i = 跳双引号(文本, i);
            continue;
        }
        if (当前 == '$') {
            const std::size_t 之后 = 跳美元引号(文本, i);
            if (之后 != i) {
                i = 之后;
                continue;
            }
        }
        if (当前 == '(') {
            ++深度;
            if (深度 > 最大括号深度) {
                return true;
            }
            ++i;
        } else if (当前 == ')') {
            if (深度 > 0) {
                --深度;
            }
            ++i;
        } else if (当前 == 'C' || 当前 == 'c') {
            // P2-36：CASE 数量 > 128 直接短路；词边界把 '_' 也当标识符字符。
            if (i + 3 < 文本.size() &&
                (文本[i + 1] == 'A' || 文本[i + 1] == 'a') &&
                (文本[i + 2] == 'S' || 文本[i + 2] == 's') &&
                (文本[i + 3] == 'E' || 文本[i + 3] == 'e') &&
                (i == 0 || !是标识符字符(文本[i - 1])) &&
                (i + 4 >= 文本.size() || !是标识符字符(文本[i + 4]))) {
                ++CASE数;
                if (CASE数 > 128) {
                    return true;
                }
                i += 4;
            } else {
                ++i;
            }
        } else if (当前 == 'N' || 当前 == 'n') {
            if (i + 2 < 文本.size() && (文本[i + 1] == 'O' || 文本[i + 1] == 'o') &&
                (文本[i + 2] == 'T' || 文本[i + 2] == 't') &&
                (i == 0 || !是标识符字符(文本[i - 1])) &&
                (i + 3 >= 文本.size() || !是标识符字符(文本[i + 3]))) {
                ++NOT数;
                if (NOT数 > 最大NOT数) {
                    return true;
                }
                i += 3;
            } else {
                ++i;
            }
        } else {
            ++i;
        }
    }
    return false;
}

}  // namespace 迅捷搜::SQL
