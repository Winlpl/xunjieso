// 工具/摘要.h
// 旧源：校验/MD5/md5.cpp（标准 RFC 1321 实现）、SQL函数:7（SQL函数_MD5 调用是否小写=假）
// 口径：**输出 32 位大写十六进制**（旧实现 SQL MD5() 传"假"=非小写）。
// 跨平台注意：旧头 typedef UINT4 = unsigned long，Linux 上是 64 位；本实现统一 uint32_t，
//            这是"算法级一致、禁平台相关宽度"的要求。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace 迅捷搜::工具 {

class 摘要MD5 {
public:
    void 重置() noexcept;
    void 更新(const void* 数据, std::size_t 长度) noexcept;
    std::array<std::uint8_t, 16> 完成() noexcept;

private:
    void 处理块(const std::uint8_t* 块) noexcept;
    std::uint32_t m_状态[4]{};
    std::uint64_t m_已处理字节 = 0;
    std::uint8_t m_缓冲[64]{};
    std::size_t m_缓冲已用 = 0;
};

std::array<std::uint8_t, 16> 计算MD5(const void* 数据, std::size_t 长度) noexcept;

// 16 字节摘要转 32 位大写十六进制；流式调用方用它收口，避免重复拼 hex。
std::string 摘要转大写(const std::array<std::uint8_t, 16>& 摘要);

// 32 位大写十六进制（与旧 SQL MD5() 输出一致）
std::string 计算MD5大写(const void* 数据, std::size_t 长度);
std::string 计算MD5大写(std::string_view 文本);

}  // namespace 迅捷搜::工具
