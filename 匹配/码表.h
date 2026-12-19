// 匹配/码表.h
// 旧源：蜗牛模块 文本操作
//   :2140-2157  w_字符_取拼音指针 —— 拼音索引表.txt，每汉字 42 字节（6 个拼音槽 × 7 字节）
//               索引 = (汉字码点 - '一'(0x4E00)) * 42；槽首字节 0 = 无更多发音
//   :3028-3051  w_字符_简繁匹配 —— OpenCC.txt 每行一组可互通字形（行内两两互认），
//               收录范围 0x3437..0x9FD4（旧实现 13367..40916），超出 BMP 不收
//   :2927-2957  w_字符_是否匹配首拼；:2960-3026 w_字符_是否匹配拼音A
//
// 码表原样取自 蜗牛模块\依赖数据\{拼音索引表.txt, OpenCC.txt}，已拷入 匹配/数据/，未改一字。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace 迅捷搜::匹配 {

// 加载码表目录（目录下需有 拼音索引表.txt 与 OpenCC.txt）；重复调用只认第一次
bool 加载码表(std::string_view 数据目录);
bool 码表已加载() noexcept;

// 拼音槽（42 字节）；未加载或非汉字返回 nullptr
const std::uint8_t* 取拼音槽(std::uint32_t 汉字码点) noexcept;

// 首字母：表达式字母（a-z/A-Z）是否等于该汉字任一读音的首字母
bool 匹配首拼(std::uint32_t 汉字码点, char 表达式字母) noexcept;

// 全拼：从 表达式[0..] 起，看该汉字的某个读音能否被吃掉；返回吃掉的表达式字节数（0=不匹配）
//   是否完全匹配 = 真：表达式必须正好吃完整条读音（"算" 认 "suan"，不认 "sua"）
//   是否完全匹配 = 假：允许前缀（"算" 认 "sua"）
// u/v 互通：两侧都是 u 或 v 时视为相等（旧源 :3001）
std::size_t 匹配拼音(std::uint32_t 汉字码点, std::string_view 表达式, bool 是否完全匹配) noexcept;

// 简繁：两字相同或属同一 OpenCC 互通组
bool 是否简繁相等(std::uint32_t 甲, std::uint32_t 乙) noexcept;

// P1-29：该码点是否收录在简繁互通表（文本特征 bit58 的置位依据）
bool 是否简繁表成员(std::uint32_t 码点) noexcept;

// 同音：任一读音全等（多音字任一相同即同音，旧源 :3216）
bool 是否同音(std::uint32_t 甲, std::uint32_t 乙) noexcept;

}  // namespace 迅捷搜::匹配
