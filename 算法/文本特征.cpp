// 算法/文本特征.cpp
#include "文本特征.h"

#include "../匹配/码表.h"

namespace 迅捷搜::算法 {

namespace {

// 26 字母位：0~25（大小写同一位，旧源「0~25 = 26字母表」）
inline std::uint64_t 字母位(unsigned char 小写) noexcept {
    return 1ull << static_cast<std::uint64_t>(小写 - 'a');
}

// 其它字符位：26 + (字符 % 32)，落在 26~57（旧源「按 %32 折叠」）
inline std::uint64_t 其它字符位(unsigned char 字符) noexcept {
    return 1ull << static_cast<std::uint64_t>(26u + (static_cast<unsigned>(字符) & 31u));
}

// UTF-8 解码（非法/截断按单字节吞掉，绝不越界读）
std::uint32_t 取码点(const unsigned char* 指针, std::size_t 剩余, std::size_t& 字节数) noexcept {
    const unsigned char 首 = 指针[0];
    if (首 < 0x80u) {
        字节数 = 1;
        return 首;
    }
    if ((首 & 0xE0u) == 0xC0u && 剩余 >= 2) {
        字节数 = 2;
        return ((首 & 0x1Fu) << 6) | (指针[1] & 0x3Fu);
    }
    if ((首 & 0xF0u) == 0xE0u && 剩余 >= 3) {
        字节数 = 3;
        return ((首 & 0x0Fu) << 12) | ((指针[1] & 0x3Fu) << 6) | (指针[2] & 0x3Fu);
    }
    if ((首 & 0xF8u) == 0xF0u && 剩余 >= 4) {
        字节数 = 4;
        return ((首 & 0x07u) << 18) | ((指针[1] & 0x3Fu) << 12) |
               ((指针[2] & 0x3Fu) << 6) | (指针[3] & 0x3Fu);
    }
    字节数 = 1;
    return 首;
}

// 原版 rg_TianJiaZiFuTeZheng（文本操作:4266-4288）：先归一半角（变了就置 [全角]），
// 再按字母/其它桶落位。[英文]/[大写字母] 不在这里置——由调用方按【原始字符】判定
// （:4274 注释：全角字母不置[英文]，不会被误当拼音查询）。
void 添加字符特征(文本特征64& 特征, std::uint32_t 码点) noexcept {
    std::uint32_t 归一 = 码点;
    if (码点 == 0x3002u) {
        // `。`(U+3002) 与 `.`/`．`(U+FF0E) 在匹配端按全半角句点互认：
        // 归到 `.` 的其它字符桶（不置 [全角] 标记），保证特征预筛与 匹配UTF8字符 同口径。
        // 注意 `.` 与 `。` 互认、`.` 与 `．` 互认，而 `。` 与 `．` 同长不互认（内核原语义）。
        归一 = 0x2Eu;
    } else if (码点 == 0x3000u || 码点 == 0xFFE5u) {
        // 全角空格→' '（:1582）、￥→'$'（:1590-1593 到半角特例，G-4）；
        // ￥ 折到 '$' 才落 bit30，否则原样折叠会掉进 bit31 错桶。
        归一 = (码点 == 0x3000u) ? 0x20u : 0x24u;
        特征 |= 特征位_全角;
    } else if (码点 >= 0xFF01u && 码点 <= 0xFF5Eu) {
        归一 = 码点 - 0xFEE0u;
        特征 |= 特征位_全角;
    }
    if (归一 < 0x80u) {
        const unsigned char 字节 = static_cast<unsigned char>(归一);
        if ((字节 >= 'a' && 字节 <= 'z') || (字节 >= 'A' && 字节 <= 'Z')) {
            特征 |= 字母位(static_cast<unsigned char>(字节 | 0x20u));
            return;
        }
        if (字节 == '*' || 字节 == '?') {
            特征 |= 特征位_通配;
            return;
        }
        // 数字/空白/标点统一进桶位（原版 else：非字母且非视同中文 → %32 折叠 26~57）。
        特征 |= 其它字符位(字节);
        return;
    }
    // 非 ASCII 的非中文：按码点 %32 折叠（原版 TCHAR % (64-6-26)），空白同样进桶。
    特征 |= 1ull << (26u + (归一 & 31u));
}

}  // namespace

文本特征64 从文本创建(std::string_view 文本) noexcept {
    文本特征64 特征 = 0;
    std::size_t 位 = 0;
    while (位 < 文本.size()) {
        const unsigned char* 指针 =
            reinterpret_cast<const unsigned char*>(文本.data() + 位);
        std::size_t 字节数 = 1;
        const std::uint32_t 码点 = 取码点(指针, 文本.size() - 位, 字节数);
        位 += 字节数;

        // P1-28/P1-29 原版 rg__ShiFouShiTongZhongWen：
        //   汉字 = U+4E00..U+9FA5；或 0x3437..0x9FD4 且在 OpenCC 简繁表内。
        //   命中 → [中文]；在简繁表内 → 同时 [简繁]。全角字母走半角字母桶，不再一律当中文。
        if (码点 >= 0x4E00u && 码点 <= 0x9FA5u) {
            特征 |= 特征位_中文;
            if (匹配::是否简繁表成员(码点)) {
                特征 |= 特征位_简繁;
            }
            continue;
        }
        if (码点 >= 0x3437u && 码点 <= 0x9FD4u && 匹配::是否简繁表成员(码点)) {
            特征 |= 特征位_中文 | 特征位_简繁;
            continue;
        }
        // G-5 / 文本操作:4231-4242：[英文]/[大写字母] 由调用方按【原始字符】判定。
        // w_字符_是否为英文字母 = (字符|32)-'a' < 26，全角字母（Ａ-Ｚａ-ｚ）不算，
        // 所以全角字母不置 [英文]/[大写]；字母位（0~25）仍由 添加字符特征 按归一后字符置。
        if ((码点 >= 'a' && 码点 <= 'z') || (码点 >= 'A' && 码点 <= 'Z')) {
            特征 |= 特征位_英文;
            if (码点 >= 'A' && 码点 <= 'Z') {
                特征 |= 特征位_大写;
            }
        }
        添加字符特征(特征, 码点);
    }
    return 特征;
}

bool 是否需要匹配(文本特征64 表达式特征, 文本特征64 文本特征, bool 允许拼音逃生) noexcept {
    // 旧源 :4310-4313 原样：
    //   if (允许拼音逃生 && (表达式 >> 61 & 1) && (文本 >> 60 & 1)) 表达式 &= ~0x03FFFFFF
    //   return ((表达式 & 0x13FFFFFFFFFFFFFF) & ~文本) == 0
    if (允许拼音逃生 && (表达式特征 & 特征位_英文) != 0 && (文本特征 & 特征位_中文) != 0) {
        表达式特征 &= ~特征掩码_字母区;
    }
    return ((表达式特征 & 特征掩码_参与判定) & ~文本特征) == 0;
}

}  // namespace 迅捷搜::算法
