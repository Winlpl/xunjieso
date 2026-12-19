// 平台/Unix/POSIX编号.h
// POSIX 整卷枚举的合成文件编号（设备号 + inode 混洗）；纯算术、跨平台可单测。
// D-462：高位 16 位强制落在 1..0x7FFF（正数且非 0），确保合成编号不落路径托管号空间
// （托管号高 16 位恒 0）；低 32 位保留非 0/非 5 的盐，避免被归一化按根记录号跳过。
#pragma once

#include <cstdint>

namespace 迅捷搜::平台::Unix {

inline constexpr std::uint64_t POSIX合成盐 = 0x10000000ULL;

inline std::int64_t POSIX合成编号(std::uint64_t 设备, std::uint64_t inode) noexcept {
    std::uint64_t 混 = inode ^ (设备 * 0x9E3779B97F4A7C15ULL);
    混 ^= 混 >> 33;
    混 *= 0xFF51AFD7ED558CCDULL;
    混 ^= 混 >> 33;
    const std::uint64_t 低位 = (混 & 0xFFFFFFFFULL) | POSIX合成盐;
    const std::uint64_t 高16 = (混 >> 48) & 0x7FFFULL;
    const std::uint64_t 高位 = ((高16 == 0 ? 1ULL : 高16) << 48) |
                              (混 & 0x0000FFFF00000000ULL);
    return static_cast<std::int64_t>(高位 | 低位);
}

}  // namespace 迅捷搜::平台::Unix