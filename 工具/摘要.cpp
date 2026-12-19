// 工具/摘要.cpp
// 旧源：校验/MD5/md5.cpp（RFC 1321）；输出大写见 SQL函数:15
#include "摘要.h"

#include <cstring>

namespace 迅捷搜::工具 {
namespace {

constexpr std::uint32_t 常量表[64] = {
    0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
    0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
    0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
    0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
    0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
    0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
    0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
    0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
    0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
    0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
    0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
    0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
    0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
    0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
    0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
    0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U,
};

constexpr int 移位表[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

constexpr std::uint32_t 左旋(std::uint32_t 值, int 位数) noexcept {
    return (值 << 位数) | (值 >> (32 - 位数));
}

}  // namespace

void 摘要MD5::重置() noexcept {
    m_状态[0] = 0x67452301U;
    m_状态[1] = 0xefcdab89U;
    m_状态[2] = 0x98badcfeU;
    m_状态[3] = 0x10325476U;
    m_已处理字节 = 0;
    m_缓冲已用 = 0;
    std::memset(m_缓冲, 0, sizeof(m_缓冲));
}

void 摘要MD5::处理块(const std::uint8_t* 块) noexcept {
    std::uint32_t 小端[16]{};
    for (int 序号 = 0; 序号 < 16; ++序号) {
        小端[序号] = static_cast<std::uint32_t>(块[序号 * 4 + 0]) |
                     (static_cast<std::uint32_t>(块[序号 * 4 + 1]) << 8) |
                     (static_cast<std::uint32_t>(块[序号 * 4 + 2]) << 16) |
                     (static_cast<std::uint32_t>(块[序号 * 4 + 3]) << 24);
    }
    std::uint32_t a = m_状态[0];
    std::uint32_t b = m_状态[1];
    std::uint32_t c = m_状态[2];
    std::uint32_t d = m_状态[3];
    for (int 序号 = 0; 序号 < 64; ++序号) {
        std::uint32_t 函数值 = 0;
        int 下标 = 0;
        if (序号 < 16) {
            函数值 = (b & c) | (~b & d);
            下标 = 序号;
        } else if (序号 < 32) {
            函数值 = (d & b) | (~d & c);
            下标 = (5 * 序号 + 1) % 16;
        } else if (序号 < 48) {
            函数值 = b ^ c ^ d;
            下标 = (3 * 序号 + 5) % 16;
        } else {
            函数值 = c ^ (b | ~d);
            下标 = (7 * 序号) % 16;
        }
        const std::uint32_t 中间 = d;
        d = c;
        c = b;
        b = b + 左旋(a + 函数值 + 常量表[序号] + 小端[下标], 移位表[序号]);
        a = 中间;
    }
    m_状态[0] += a;
    m_状态[1] += b;
    m_状态[2] += c;
    m_状态[3] += d;
}

void 摘要MD5::更新(const void* 数据, std::size_t 长度) noexcept {
    if (数据 == nullptr || 长度 == 0) {
        return;
    }
    const std::uint8_t* 字节 = static_cast<const std::uint8_t*>(数据);
    m_已处理字节 += 长度;
    while (长度 > 0) {
        const std::size_t 可填 = 64 - m_缓冲已用;
        const std::size_t 本次 = 长度 < 可填 ? 长度 : 可填;
        std::memcpy(m_缓冲 + m_缓冲已用, 字节, 本次);
        m_缓冲已用 += 本次;
        字节 += 本次;
        长度 -= 本次;
        if (m_缓冲已用 == 64) {
            处理块(m_缓冲);
            m_缓冲已用 = 0;
        }
    }
}

std::array<std::uint8_t, 16> 摘要MD5::完成() noexcept {
    const std::uint64_t 总位数 = m_已处理字节 * 8ULL;
    std::uint8_t 补位[64 + 64]{};
    std::size_t 补位长度 = 0;
    补位[补位长度++] = 0x80U;
    // 补零到 (总长 ≡ 56 mod 64)
    while ((m_缓冲已用 + 补位长度) % 64 != 56) {
        补位[补位长度++] = 0x00U;
    }
    // 追加 64 位长度（小端）
    std::uint64_t 位长度 = 总位数;
    for (int 序号 = 0; 序号 < 8; ++序号) {
        补位[补位长度++] = static_cast<std::uint8_t>(位长度 & 0xFFULL);
        位长度 >>= 8;
    }
    // 直接分块处理补位（不走 更新，避免污染 m_已处理字节）
    const std::uint8_t* 游标 = 补位;
    std::size_t 剩余 = 补位长度;
    while (剩余 > 0) {
        const std::size_t 可填 = 64 - m_缓冲已用;
        const std::size_t 本次 = 剩余 < 可填 ? 剩余 : 可填;
        std::memcpy(m_缓冲 + m_缓冲已用, 游标, 本次);
        m_缓冲已用 += 本次;
        游标 += 本次;
        剩余 -= 本次;
        if (m_缓冲已用 == 64) {
            处理块(m_缓冲);
            m_缓冲已用 = 0;
        }
    }

    std::array<std::uint8_t, 16> 摘要{};
    for (int 序号 = 0; 序号 < 4; ++序号) {
        摘要[序号 * 4 + 0] = static_cast<std::uint8_t>(m_状态[序号] & 0xFFU);
        摘要[序号 * 4 + 1] = static_cast<std::uint8_t>((m_状态[序号] >> 8) & 0xFFU);
        摘要[序号 * 4 + 2] = static_cast<std::uint8_t>((m_状态[序号] >> 16) & 0xFFU);
        摘要[序号 * 4 + 3] = static_cast<std::uint8_t>((m_状态[序号] >> 24) & 0xFFU);
    }
    return 摘要;
}

std::array<std::uint8_t, 16> 计算MD5(const void* 数据, std::size_t 长度) noexcept {
    摘要MD5 计算器;
    计算器.重置();
    计算器.更新(数据, 长度);
    return 计算器.完成();
}

std::string 摘要转大写(const std::array<std::uint8_t, 16>& 摘要) {
    static constexpr char 十六进制[] = "0123456789ABCDEF";
    std::string 结果;
    结果.resize(32);
    for (std::size_t 序号 = 0; 序号 < 16; ++序号) {
        结果[序号 * 2 + 0] = 十六进制[(摘要[序号] >> 4) & 0x0FU];
        结果[序号 * 2 + 1] = 十六进制[摘要[序号] & 0x0FU];
    }
    return 结果;
}

std::string 计算MD5大写(const void* 数据, std::size_t 长度) {
    const auto 摘要 = 计算MD5(数据, 长度);
    return 摘要转大写(摘要);
}

std::string 计算MD5大写(std::string_view 文本) { return 计算MD5大写(文本.data(), 文本.size()); }

}  // namespace 迅捷搜::工具
