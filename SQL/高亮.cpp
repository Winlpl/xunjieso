// SQL/高亮.cpp
#include "高亮.h"

namespace 迅捷搜::SQL {

namespace {

bool 读UTF8字符长(std::string_view 文本, std::size_t 位, std::size_t &长) noexcept {
    if (位 >= 文本.size()) return false;
    const unsigned char 首 = static_cast<unsigned char>(文本[位]);
    if (首 < 0x80u) {
        长 = 1;
        return true;
    }
    if ((首 & 0xE0u) == 0xC0u) 长 = 2;
    else if ((首 & 0xF0u) == 0xE0u) 长 = 3;
    else if ((首 & 0xF8u) == 0xF0u) 长 = 4;
    else return false;
    if (位 + 长 > 文本.size()) return false;
    for (std::size_t k = 1; k < 长; ++k) {
        if ((static_cast<unsigned char>(文本[位 + k]) & 0xC0u) != 0x80u) return false;
    }
    return true;
}

void 收集片段(const 谓词 &节点, std::string_view 文本, std::vector<匹配::匹配区间> &出) {
    switch (节点.类型) {
        case 谓词类型::与:
        case 谓词类型::或:
            for (const 谓词 &子 : 节点.子) {
                收集片段(子, 文本, 出);
            }
            return;
        case 谓词类型::非:
            if (!节点.子.empty()) {
                收集片段(节点.子[0], 文本, 出);
            }
            return;
        case 谓词类型::比较:
            if (节点.运算 == 比较运算::模糊匹配 ||
                节点.运算 == 比较运算::模糊匹配不区分大小写) {
                std::uint32_t 掩码 =
                    (节点.运算 == 比较运算::模糊匹配) ? LIKE转义掩码 : ILIKE转义掩码;
                // LOWER/UPPER 折叠比较：编译期常量已按同一规则折叠，求值时对原文本
                // 忽略 ASCII 大小写；高亮必须同样忽略大小写，否则原文大写会漏片段。
                if (节点.函数 == 谓词标量函数::小写 || 节点.函数 == 谓词标量函数::大写) {
                    掩码 &= ~匹配::掩码_区分大小写;
                }
                auto 片段 = 模式高亮片段(文本, 节点.常量.文本, 掩码);
                出.insert(出.end(), 片段.begin(), 片段.end());
            }
            return;
        default:
            return;
    }
}

}  // namespace

bool 归一LIKE显式转义(std::string_view 源, std::string_view 转义串, std::string &出) {
    出.clear();
    出.reserve(源.size() * 2);
    if (转义串.empty()) {
        for (const char 字符 : 源) {
            出.push_back(字符);
            if (字符 == '\\') 出.push_back('\\');
        }
        return true;
    }
    std::size_t 转义长 = 0;
    if (!读UTF8字符长(转义串, 0, 转义长) || 转义长 != 转义串.size()) return false;
    for (std::size_t i = 0; i < 源.size();) {
        if (源.size() - i >= 转义长 && 源.substr(i, 转义长) == 转义串) {
            i += 转义长;
            if (i >= 源.size()) return false;
            std::size_t 实际长 = 0;
            if (!读UTF8字符长(源, i, 实际长)) 实际长 = 1;
            const char 实际 = 源[i];
            // 引擎通配层同时把 *、? 当通配符（兼容扩展），显式转义出的字面 *、? 也要补反斜杠。
            if (实际长 == 1 &&
                (实际 == '%' || 实际 == '_' || 实际 == '\\' || 实际 == '*' || 实际 == '?')) {
                出.push_back('\\');
            }
            出.append(源.data() + i, 实际长);
            i += 实际长;
            continue;
        }
        std::size_t 字符长 = 0;
        if (!读UTF8字符长(源, i, 字符长)) 字符长 = 1;
        const char 字符 = 源[i];
        if (字符长 == 1 && 字符 == '\\') {
            出.push_back('\\');
            出.push_back('\\');
        } else {
            出.append(源.data() + i, 字符长);
        }
        i += 字符长;
    }
    return true;
}

std::vector<匹配::匹配区间> 模式高亮片段(std::string_view 文本UTF8, std::string_view 模式UTF8,
                                        std::uint32_t 掩码) {
    if (文本UTF8.empty() || 模式UTF8.empty()) {
        return {};
    }
    // PG 的 % / _ 与通配内核的 * / ? 是同一语义的两种记号，这里统一成后者
    std::string 转换;
    转换.reserve(模式UTF8.size());
    bool 有换 = false;
    const bool 支持转义 = (掩码 & 匹配::掩码_反斜杠转义) != 0;
    for (std::size_t i = 0; i < 模式UTF8.size(); ++i) {
        const char 字符 = 模式UTF8[i];
        if (支持转义 && 字符 == '\\' && i + 1 < 模式UTF8.size()) {
            // 反斜杠转义后一个字符：保留 `\x` 原样（不能把转义后的 % / _ 再变成通配符）。
            转换.push_back('\\');
            转换.push_back(模式UTF8[++i]);
        } else if (字符 == '%') {
            转换.push_back('*');
            有换 = true;
        } else if (字符 == '_') {
            转换.push_back('?');
            有换 = true;
        } else {
            转换.push_back(字符);
        }
    }
    const std::uint32_t 实际掩码 = 支持转义 ? (掩码 | 匹配::掩码_反斜杠转义) : 掩码;
    return 匹配::通配匹配(文本UTF8, 有换 ? std::string_view{转换} : 模式UTF8, 实际掩码).片段;
}

std::vector<匹配::匹配区间> 条件高亮片段(const 谓词 &条件, std::string_view 文本UTF8) {
    std::vector<匹配::匹配区间> 出;
    收集片段(条件, 文本UTF8, 出);
    return 出;
}

}  // namespace 迅捷搜::SQL
