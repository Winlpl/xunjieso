// 存储/文档抽取/字节读取.h
// 显式小端读取与带边界检查的字节视图：不依赖任何平台头，不按结构体布局强转。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace 迅捷搜::存储::文档抽取 {

inline std::uint16_t 读小端16(const unsigned char* 数据) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(数据[0]) |
                                      (static_cast<std::uint16_t>(数据[1]) << 8));
}

inline std::uint32_t 读小端32(const unsigned char* 数据) noexcept {
    return static_cast<std::uint32_t>(数据[0]) | (static_cast<std::uint32_t>(数据[1]) << 8) |
           (static_cast<std::uint32_t>(数据[2]) << 16) | (static_cast<std::uint32_t>(数据[3]) << 24);
}

inline std::uint64_t 读小端64(const unsigned char* 数据) noexcept {
    return static_cast<std::uint64_t>(读小端32(数据)) | (static_cast<std::uint64_t>(读小端32(数据 + 4)) << 32);
}

// 只读视图：所有访问都带边界判断，越界返回 false 而不是崩溃。
class 字节视图 {
public:
    字节视图() noexcept = default;
    字节视图(const unsigned char* 数据, std::size_t 长度) noexcept : m_数据(数据), m_长度(长度) {}
    字节视图(const char* 数据, std::size_t 长度) noexcept
        : m_数据(reinterpret_cast<const unsigned char*>(数据)), m_长度(长度) {}
    explicit 字节视图(std::string_view 文本) noexcept : 字节视图(文本.data(), 文本.size()) {}

    const unsigned char* 数据() const noexcept { return m_数据; }
    std::size_t 大小() const noexcept { return m_长度; }
    bool 空() const noexcept { return m_长度 == 0; }

    bool 取子视图(std::size_t 偏移, std::size_t 长度, 字节视图* 子) const noexcept {
        if (子 == nullptr || 偏移 > m_长度 || 长度 > m_长度 - 偏移) {
            return false;
        }
        *子 = 字节视图(m_数据 + 偏移, 长度);
        return true;
    }

    bool 读8(std::size_t 偏移, std::uint8_t* 值) const noexcept {
        if (值 == nullptr || 偏移 >= m_长度) {
            return false;
        }
        *值 = m_数据[偏移];
        return true;
    }

    bool 读16(std::size_t 偏移, std::uint16_t* 值) const noexcept {
        if (值 == nullptr || 偏移 > m_长度 || m_长度 - 偏移 < 2) {
            return false;
        }
        *值 = 读小端16(m_数据 + 偏移);
        return true;
    }

    bool 读32(std::size_t 偏移, std::uint32_t* 值) const noexcept {
        if (值 == nullptr || 偏移 > m_长度 || m_长度 - 偏移 < 4) {
            return false;
        }
        *值 = 读小端32(m_数据 + 偏移);
        return true;
    }

    bool 读64(std::size_t 偏移, std::uint64_t* 值) const noexcept {
        if (值 == nullptr || 偏移 > m_长度 || m_长度 - 偏移 < 8) {
            return false;
        }
        *值 = 读小端64(m_数据 + 偏移);
        return true;
    }

    std::string_view 字节串(std::size_t 偏移, std::size_t 长度) const noexcept {
        if (偏移 > m_长度 || 长度 > m_长度 - 偏移) {
            return {};
        }
        return std::string_view(reinterpret_cast<const char*>(m_数据 + 偏移), 长度);
    }

private:
    const unsigned char* m_数据 = nullptr;
    std::size_t m_长度 = 0;
};

}  // namespace 迅捷搜::存储::文档抽取