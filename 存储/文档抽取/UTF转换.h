// 存储/文档抽取/UTF转换.h
// 文本输出缓冲（带字节上限）与 UTF-16LE / Latin-1 / CP1252 到 UTF-8 的跨平台转换。
// 全部结果统一 UTF-8 无 BOM、换行统一 '\n'，不依赖 wchar_t / locale / codecvt。
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace 迅捷搜::存储::文档抽取 {

using 取消函数 = std::function<bool()>;

inline bool 已请求取消(const 取消函数& 取消) {
    return 取消 && 取消();
}

class 文本输出 {
public:
    explicit 文本输出(std::size_t 上限字节);

    // 追加一个 Unicode 码点；空间不足时按字符边界截断并标记已满，返回 false。
    bool 追加码点(std::uint32_t 码点);
    // 追加 UTF-8 文本；无效字节原样保留，空间不足按 UTF-8 字符边界截断。
    bool 追加UTF8(std::string_view 文本);
    // 追加 单字节内码（0x00-0xFF 按原码点，即 Latin-1）。
    bool 追加Latin1(const unsigned char* 数据, std::size_t 长度);
    // 追加 Windows-1252 单字节文本（0x80-0x9F 按 CP1252 映射）。
    bool 追加CP1252(const unsigned char* 数据, std::size_t 长度);
    // 追加 UTF-16LE 字节串，支持代理对；孤立代理按 U+FFFD 输出。
    bool 追加UTF16LE(const unsigned char* 数据, std::size_t 字节数);
    // 追加 UTF-16BE 字节串（OOXML 少数属性可能出现）。
    bool 追加UTF16BE(const unsigned char* 数据, std::size_t 字节数);
    // 追加十进制/科学计数法的不含 locale 的数字文本（供 BIFF 数值单元格使用）。
    bool 追加数值(double 数值);

    bool 已满() const noexcept { return m_已满; }
    std::size_t 大小() const noexcept { return m_文本.size(); }
    const std::string& 文本() const noexcept { return m_文本; }
    std::string& 可变文本() noexcept { return m_文本; }
    std::string 取走文本() noexcept { return std::move(m_文本); }

private:
    bool 追加码点内部(std::uint32_t 码点, bool 允许截断);
    bool 检查还能追加(std::size_t 字节数);

    std::string m_文本;
    std::size_t m_上限 = 0;
    bool m_已满 = false;
};

std::string ASCII小写(std::string_view 文本);

// 把 UTF-16LE 字节串转成 UTF-8（遇到 U+0000 停止）；主要用于 CFB 目录项名。
std::string UTF16LE转UTF8(const unsigned char* 数据, std::size_t 字节数);

}  // namespace 迅捷搜::存储::文档抽取