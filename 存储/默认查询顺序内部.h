// 存储/默认查询顺序内部.h
// 默认序平局键的跨 TU 内联口径（刷新、排序子集与 排在前 共用同一组合键）。
#pragma once

#include "默认查询顺序.h"

#include <cstdint>

namespace 迅捷搜::存储 {

inline constexpr std::uint64_t 平局键上限 = (1ULL << 33) - 1;

// 平局决胜组合键（旧源 搜索结果:5532 同款：(目录权重 << 32) | 文件名排序序号）
inline std::uint64_t 平局键(bool 是目录, std::int64_t 原始序号) {
    const std::uint64_t 目录权重 = 是目录 ? 1u : 0u;
    // 原版组合键低 32 位是名字排序序号；名字池实际成员数远小于 2^32，
    // 这里仍做一次上限防御，避免异常数据把高位溢出到目录权重位。
    const std::uint64_t 序号 = (原始序号 >= 0 &&
                                static_cast<std::uint64_t>(原始序号) <= 0xFFFFFFFFull)
                                   ? static_cast<std::uint64_t>(原始序号)
                                   : 0xFFFFFFFFull;
    return (目录权重 << 32) | 序号;
}

inline std::uint64_t 平局键(const 默认排序行源& 源, std::int32_t ID) {
    return 平局键(源.是目录(ID), 源.文件名排序序号(ID));
}

}  // namespace 迅捷搜::存储
