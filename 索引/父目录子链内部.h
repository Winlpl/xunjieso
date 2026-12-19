// 索引/父目录子链内部.h
// 父目录子链各 TU 共用的纯函数与常量：块槽容量档位、位图 popcount、前驱表散列。
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>

namespace 迅捷搜::索引::内部 {

// 前驱表桶位：64 位乘法散列后取模（容量不要求 2 的幂，按 链长×4/3 精确分配，内存≈10.7B/项）。
inline std::size_t 前驱槽位(std::int32_t 子ID, std::size_t 容量) {
    return static_cast<std::size_t>(
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(子ID)) * 2654435761u) % 容量);
}

inline std::size_t 前驱步进(std::size_t 槽, std::size_t 容量) {
    return 槽 + 1 < 容量 ? 槽 + 1 : 0;
}

inline std::uint32_t 字节置位数(std::uint8_t 值) {
    return static_cast<std::uint32_t>(std::popcount(值));
}

// 块槽容量（槽数）按 2 的幂增长：16B..2048B 恰好落在池的 8 个尺寸组内（原版 m_槽内存池 同口径）。
inline constexpr std::size_t 首槽容量 = 4;   // 16B
inline constexpr std::size_t 满槽容量 = 512; // 2048B

inline std::size_t 上取2幂(std::size_t 值) {
    std::size_t 容量 = 首槽容量;
    while (容量 < 值 && 容量 < 满槽容量) {
        容量 <<= 1;
    }
    return 容量;
}

}  // namespace 迅捷搜::索引::内部
