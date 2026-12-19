// 匹配/字符匹配.h
// 旧源：蜗牛模块 文本操作:13470-13571  __模糊匹配_比较UTF16字符（逐字符单步比较，权威顺序）
//       1 完全相等 → 2 基本拉丁大小写归一（区分大小写==假）→ 3 同音别字（完全匹配口径）
//       → 4 简繁互搜 → 5 汉字 vs 英文字母的拼音全拼（优先）/首拼 → 6 全角↔半角（含 ．↔。）
//   码表与判定见 匹配/码表.h（文本操作:2140/2927/2960/3028/3216）
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace 迅捷搜::匹配 {

struct 单字符命中 {
    bool 命中 = false;
    std::size_t 表达式字节 = 0;  // 表达式侧被吃掉的 UTF-8 字节数（首拼=1，全拼=拼音长度）
};

// 文本码点 与 表达式[位置..] 的单步比较；掩码位见 匹配/匹配掩码.h
单字符命中 匹配单字符(std::uint32_t 文本码点, std::string_view 表达式, std::size_t 位置,
                      std::uint32_t 掩码) noexcept;

// UTF-8 专用单步比较（旧源 :13126 __模糊匹配_比较UTF8字符），热路径用它：
//   调用方已解出文本码点与字节长度（拆表时算好），长度一致走快路径，长度 3↔1 才试拼音/全角
单字符命中 匹配UTF8字符(std::uint32_t 文本码点, std::size_t 文本字节,
                        std::string_view 表达式, std::size_t 模位, std::size_t 模长,
                        std::uint32_t 掩码) noexcept;

// 旧源 :11115 UTF8长度EX（256 项查表，返回 1~4）
std::uint8_t UTF8长度(std::uint8_t 首字节) noexcept;

// 旧源 :11139 读UTF8字符的解码部分（不拆代理对，直接给码点）
std::uint32_t 解码UTF8(std::string_view 串, std::size_t 位置, std::size_t 长度) noexcept;

// 旧源 :3377 w_字符_是否为汉字（字符为 16 位，仅 BMP 区）
bool 是否汉字(std::uint32_t 码点) noexcept;

// 旧源 :1565 w_字符_到全角（空格→U+3000，0x21..0x7E → +0xFEE0，其余原样）
std::uint32_t 到全角(std::uint32_t 码点) noexcept;

}  // namespace 迅捷搜::匹配
