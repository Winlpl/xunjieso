// 匹配/字符匹配.cpp
// 旧源：蜗牛模块 文本操作
//   :13126-13290  __模糊匹配_比较UTF8字符 —— UTF-8 专用比较（数据库字段按 UTF-8 存，热路径不转 UTF-16）
//   :13470-13571  __模糊匹配_比较UTF16字符 —— UTF-16 版（界面表达式/短文本用，语义对齐但单位不同）
//   :11115-11137  UTF8长度EX / UTF8长度 —— 256 项查表，长度 1..4
//   :11139-11196  w_文本指针_读UTF8字符 —— 4 字节拆代理对，返回 1~2 个 UTF-16 码元
//   :3377 是否为汉字；:1565 到全角；:2140 拼音指针；:2927 首拼；:2960 拼音A；:3028 简繁；:3216 同音
#include "字符匹配.h"

#include "匹配掩码.h"
#include "码表.h"

namespace 迅捷搜::匹配 {
namespace {

constexpr std::uint32_t 码点_全角空格 = 0x3000u;
constexpr std::uint32_t 码点_全角句点 = 0xFF0Eu;
constexpr std::uint32_t 码点_句号 = 0x3002u;

bool 取码点(std::string_view 串, std::size_t 位置, std::uint32_t& 码点, std::size_t& 字节数) noexcept {
    if (位置 >= 串.size()) {
        return false;
    }
    const std::uint8_t 首 = static_cast<std::uint8_t>(串[位置]);
    if (首 < 0x80u) {
        码点 = 首;
        字节数 = 1;
        return true;
    }
    if ((首 & 0xE0u) == 0xC0u && 位置 + 1 < 串.size()) {
        码点 = ((首 & 0x1Fu) << 6) | (static_cast<std::uint8_t>(串[位置 + 1]) & 0x3Fu);
        字节数 = 2;
        return true;
    }
    if ((首 & 0xF0u) == 0xE0u && 位置 + 2 < 串.size()) {
        码点 = ((首 & 0x0Fu) << 12) | ((static_cast<std::uint8_t>(串[位置 + 1]) & 0x3Fu) << 6) |
               (static_cast<std::uint8_t>(串[位置 + 2]) & 0x3Fu);
        字节数 = 3;
        return true;
    }
    if ((首 & 0xF8u) == 0xF0u && 位置 + 3 < 串.size()) {
        码点 = ((首 & 0x07u) << 18) | ((static_cast<std::uint8_t>(串[位置 + 1]) & 0x3Fu) << 12) |
               ((static_cast<std::uint8_t>(串[位置 + 2]) & 0x3Fu) << 6) |
               (static_cast<std::uint8_t>(串[位置 + 3]) & 0x3Fu);
        字节数 = 4;
        return true;
    }
    码点 = 首;
    字节数 = 1;
    return true;
}

bool 是ASCII字母(std::uint32_t 码点) noexcept {
    return (码点 >= 'a' && 码点 <= 'z') || (码点 >= 'A' && 码点 <= 'Z');
}

std::uint32_t 折叠全角大写(std::uint32_t 码点) noexcept {
    return (码点 >= 0xFF21u && 码点 <= 0xFF3Au) ? (码点 + 0x20u) : 码点;
}

}  // namespace

bool 是否汉字(std::uint32_t 码点) noexcept {
    return (码点 >= 0x4E00u && 码点 <= 0x9FFFu) ||   // CJK 统一表意文字
           (码点 >= 0x3400u && 码点 <= 0x4DBFu) ||   // 扩展 A
           (码点 >= 0xF900u && 码点 <= 0xFAFFu);     // 兼容表意文字
}

std::uint32_t 到全角(std::uint32_t 码点) noexcept {
    if (码点 == ' ') {
        return 码点_全角空格;  // 旧源 :1568
    }
    if (码点 == '$') {
        return 0xFFE5u;  // 旧源 :1572-1575 '$'→'￥' 特例（不是 ＄ U+FF04）
    }
    if (码点 >= 0x21u && 码点 <= 0x7Eu) {
        return 码点 + 0xFEE0u;
    }
    return 码点;
}

// 旧源 :11115 UTF8长度EX（256 项查表）。本表与旧源逐项一致：0x00-0xBF → 1，0xC0-0xDF → 2，
// 0xE0-0xEF → 3，0xF0-0xF7 → 4，0xF8-0xFF → 1。
std::uint8_t UTF8长度(std::uint8_t 首字节) noexcept {
    static constexpr std::uint8_t 表[256] = {
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
        3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3, 4,4,4,4,4,1,1,1,1,1,1,1,1,1,1,1,
    };
    return 表[首字节];
}

std::uint32_t 解码UTF8(std::string_view 串, std::size_t 位置, std::size_t 长度) noexcept {
    const std::uint8_t 甲 = static_cast<std::uint8_t>(串[位置]);
    if (长度 == 1) {
        return 甲;
    }
    const std::uint8_t 乙 = (位置 + 1 < 串.size()) ? static_cast<std::uint8_t>(串[位置 + 1]) : 0;
    if (长度 == 2) {
        return ((甲 & 0x1Fu) << 6) | (乙 & 0x3Fu);
    }
    const std::uint8_t 丙 = (位置 + 2 < 串.size()) ? static_cast<std::uint8_t>(串[位置 + 2]) : 0;
    if (长度 == 3) {
        return ((甲 & 0x0Fu) << 12) | ((乙 & 0x3Fu) << 6) | (丙 & 0x3Fu);
    }
    const std::uint8_t 丁 = (位置 + 3 < 串.size()) ? static_cast<std::uint8_t>(串[位置 + 3]) : 0;
    return ((甲 & 0x07u) << 18) | ((乙 & 0x3Fu) << 12) | ((丙 & 0x3Fu) << 6) | (丁 & 0x3Fu);
}

单字符命中 匹配UTF8字符(std::uint32_t 文本码点, std::size_t 文本字节,
                         std::string_view 表达式, std::size_t 模位, std::size_t 模长,
                         std::uint32_t 掩码) noexcept {
    if (模位 >= 表达式.size()) {
        return {};
    }
    const std::uint8_t 模首 = static_cast<std::uint8_t>(表达式[模位]);
    // 文本首字节由码点反推（调用方只给码点+长度，省掉重复取内存）
    std::uint8_t 文首 = 0;
    if (文本字节 == 1) {
        文首 = static_cast<std::uint8_t>(文本码点);
    } else if (文本字节 == 2) {
        文首 = static_cast<std::uint8_t>(0xC0u | (文本码点 >> 6));
    } else if (文本字节 == 3) {
        文首 = static_cast<std::uint8_t>(0xE0u | (文本码点 >> 12));
    } else {
        文首 = static_cast<std::uint8_t>(0xF0u | (文本码点 >> 18));
    }
    auto 命中 = [](std::size_t 消耗) { return 单字符命中{true, 消耗}; };

    // ===== 情况一：长度一致（旧源 :13145）=====
    if (文本字节 == 模长) {
        if (文本字节 == 1) {  // ASCII 快路径：直接比字节
            if (文首 == 模首) {
                return 命中(1);
            }
            // ASCII 不区分大小写只折叠 A-Z，和通配内核主循环的 ASCII 快路径保持同口径；
            // 不能按 (a|0x20) 折叠，否则 '@'/`、'['/'{' 这类非字母标点会被误判为相等。
            if ((掩码 & 掩码_区分大小写) == 0) {
                const auto 折小写 = [](std::uint8_t 字节) noexcept {
                    return static_cast<std::uint8_t>((字节 >= 'A' && 字节 <= 'Z') ? 字节 + 32u : 字节);
                };
                if (折小写(文首) == 折小写(模首)) {
                    return 命中(1);
                }
            }
            return {};
        }
        // 多字节：首字节相同且解码值相等才算完全一致（旧源逐字节比；数据库写入时已校验 UTF-8）
        if (文首 == 模首 && 解码UTF8(表达式, 模位, 模长) == 文本码点) {
            return 命中(文本字节);
        }
        // 汉字 vs 汉字 → 同音别字 / 简繁互搜（仅 3 字节，旧源 :13190）
        if ((掩码 & (掩码_同音别字 | 掩码_简繁)) != 0 && 文本字节 == 3) {
            const std::uint32_t 表达式汉字 = 解码UTF8(表达式, 模位, 3);
            if ((掩码 & 掩码_同音别字) != 0 && 是否同音(文本码点, 表达式汉字)) {
                return 命中(3);
            }
            // 旧源 :13199 要求两侧解码值不同：读UTF8字符不校验后续字节，畸形序列可能同值
            if ((掩码 & 掩码_简繁) != 0 && 文本码点 != 表达式汉字 &&
                是否简繁相等(文本码点, 表达式汉字)) {
                return 命中(3);
            }
        }
        return {};
    }

    // ===== 情况二：长度不一致 =====
    // 1. 汉字(3字节) vs 英文字母(1字节) → 拼音/首拼（旧源 :13214）
    if (文本字节 == 3 && 模长 == 1 && 是ASCII字母(模首) &&
        (掩码 & (掩码_拼音全拼 | 掩码_拼音首字母)) != 0) {
        if (是否汉字(文本码点)) {
            const char 字母 = static_cast<char>((模首 >= 'A' && 模首 <= 'Z') ? 模首 + 32u : 模首);
            const bool 首拼命中 = 匹配首拼(文本码点, 字母);
            if (首拼命中 && (掩码 & 掩码_拼音全拼) != 0) {
                const std::size_t 长度 =
                    匹配拼音(文本码点, 表达式.substr(模位), (掩码 & 掩码_拼音完全匹配) != 0);
                if (长度 != 0) {
                    return 命中(长度);
                }
            }
            if (首拼命中 && (掩码 & 掩码_拼音首字母) != 0) {
                return 命中(1);
            }
        }
        if ((掩码 & 掩码_全半角) == 0) {
            return {};
        }
    }

    // 2. 全角/半角兼容（仅 3对1 / 1对3，旧源 :13250）
    if ((掩码 & 掩码_全半角) == 0) {
        return {};
    }
    if (!((文本字节 == 3 && 模长 == 1) || (文本字节 == 1 && 模长 == 3))) {
        return {};
    }
    const std::uint32_t 表达式宽 = (模长 == 3) ? 解码UTF8(表达式, 模位, 3) : 模首;
    std::uint32_t 全角文本 = 到全角(文本码点);
    std::uint32_t 全角表达式 = 到全角(表达式宽);
    if ((掩码 & 掩码_区分大小写) == 0) {
        全角文本 = 折叠全角大写(全角文本);
        全角表达式 = 折叠全角大写(全角表达式);
    }
    if (全角文本 == 全角表达式 || (全角文本 == 码点_全角句点 && 全角表达式 == 码点_句号) ||
        (全角文本 == 码点_句号 && 全角表达式 == 码点_全角句点)) {
        return 命中(模长);
    }
    return {};
}

// ---- 便利封装：从字符串解码后转发到 UTF-8 精确实现（UTF-16 轨等价语义）----
单字符命中 匹配单字符(std::uint32_t 文本码点, std::string_view 表达式, std::size_t 位置,
                      std::uint32_t 掩码) noexcept {
    std::uint32_t 表达式码点 = 0;
    std::size_t 表达式字节 = 0;
    if (!取码点(表达式, 位置, 表达式码点, 表达式字节)) {
        return {};
    }
    std::size_t 文本字节 = 1;
    if (文本码点 >= 0x10000u) {
        文本字节 = 4;
    } else if (文本码点 >= 0x800u) {
        文本字节 = 3;
    } else if (文本码点 >= 0x80u) {
        文本字节 = 2;
    }
    return 匹配UTF8字符(文本码点, 文本字节, 表达式, 位置, 表达式字节, 掩码);
}

}  // namespace 迅捷搜::匹配
