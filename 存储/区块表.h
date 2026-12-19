// 存储/区块表.h
// 旧源：数据库:11906（_预建区块：按总槽数一次性建齐行区块）
//        数据库格式.md 第三节（区块行数 = 2^17；ID >> 17 取块，低 17 位为块内偏移）
//
// 本层只做纯地址算术（不持有内存）：块分配由 PAL 内存分配器负责；
// 旧源 数据库:8700 对行区块明确传“不能升级大页”，故按普通提交/mmap 分配。
#pragma once

#include <cstddef>
#include <cstdint>

namespace 迅捷搜::存储 {

// 每块行数 = 2^17 = 131072。
inline constexpr std::uint32_t 区块行数 = 1u << 17;
inline constexpr std::uint64_t 块内掩码 = 区块行数 - 1;

// 空页归还的页粒度：整块字节 = 131072 × 行宽 = 4096 × (32 × 行宽)，
// 所以任何行宽下块内页数都是整数（无跨块零头），整页边界永远落在块内。
inline constexpr std::size_t 内存页字节 = 4096;
// 单块页数 = 32 × 行宽（行宽 0 时为 0）。
inline constexpr std::size_t 单块页数(std::uint32_t 行宽) noexcept {
    return static_cast<std::size_t>(32) * 行宽;
}

// 块号 = ID >> 17。
inline std::uint64_t 区块号(std::uint64_t ID) noexcept { return ID >> 17; }

// 块内偏移 = ID & (2^17 - 1)。
inline std::uint64_t 块内偏移(std::uint64_t ID) noexcept { return ID & 块内掩码; }

// 覆盖 记录数 行所需的块数（记录数 0 → 0 块）。
inline std::uint64_t 所需块数(std::uint64_t 记录数) noexcept {
    return (记录数 + 区块行数 - 1) / 区块行数;
}

// 行在块内的字节偏移 = 块内偏移 * 行宽。
inline std::size_t 块内字节偏移(std::uint64_t ID, std::uint32_t 行宽) noexcept {
    return static_cast<std::size_t>(块内偏移(ID)) * 行宽;
}

// 行地址 = 块基址 + 块内偏移 * 行宽。
inline std::uint8_t* 行地址(std::uint8_t* 块基址, std::uint64_t ID, std::uint32_t 行宽) noexcept {
    return 块基址 + 块内字节偏移(ID, 行宽);
}

inline const std::uint8_t* 行地址(const std::uint8_t* 块基址, std::uint64_t ID, std::uint32_t 行宽) noexcept {
    return 块基址 + 块内字节偏移(ID, 行宽);
}

// 单块字节数 = 区块行数 * 行宽（分块分配的申请长度）。
inline std::size_t 单块字节数(std::uint32_t 行宽) noexcept {
    return static_cast<std::size_t>(区块行数) * 行宽;
}

}  // namespace 迅捷搜::存储
