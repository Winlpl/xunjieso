// 匹配/匹配掩码.h
// 旧源：xunjieso.h:366-380（xjs_wildcard_flag 十位）、搜索查询 的 匹配掩码 结构
//
// 位值与导出 ABI 严格一致，禁止改值。
#pragma once

#include <cstdint>

namespace 迅捷搜::匹配 {

inline constexpr std::uint32_t 掩码_问号 = 1u;        // ? 匹配单个字符
inline constexpr std::uint32_t 掩码_星号 = 2u;        // * 匹配任意长度（含空）
inline constexpr std::uint32_t 掩码_区分大小写 = 4u;   // 置0时 ASCII 不分大小写
inline constexpr std::uint32_t 掩码_全半角 = 8u;      // 全角/半角互认
inline constexpr std::uint32_t 掩码_简繁 = 16u;       // 简繁互搜（仅 BMP 单字对应）
inline constexpr std::uint32_t 掩码_拼音首字母 = 32u;
inline constexpr std::uint32_t 掩码_拼音全拼 = 64u;
inline constexpr std::uint32_t 掩码_拼音完全匹配 = 128u;
inline constexpr std::uint32_t 掩码_英文缩写 = 256u;
inline constexpr std::uint32_t 掩码_同音别字 = 512u;
inline constexpr std::uint32_t 掩码_形近字保留 = 1024u;
// 内部位（不占导出 ABI 十位）：置位时模式里的 '\' 转义下一字符按字面匹配。
// 仅 LIKE 编译出的通配模式置位；普通搜索词不置位，反斜杠仍按字面字符处理。
inline constexpr std::uint32_t 掩码_反斜杠转义 = 2048u;

// 搜索端默认：问号|星号|全半角|拼音首字母|拼音全拼（不分大小写、不开同音/简繁/缩写）
inline constexpr std::uint32_t 搜索端默认掩码 =
    掩码_问号 | 掩码_星号 | 掩码_全半角 | 掩码_拼音首字母 | 掩码_拼音全拼;

// 匹配内核默认：问号|星号|区分大小写|全半角|拼音完全匹配
inline constexpr std::uint32_t 内核默认掩码 =
    掩码_问号 | 掩码_星号 | 掩码_区分大小写 | 掩码_全半角 | 掩码_拼音完全匹配;

}  // namespace 迅捷搜::匹配
