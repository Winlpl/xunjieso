// 平台/Windows/平台_Windows_文本.h
// Windows 平台层内部共用的 UTF-8 / UTF-16 转换。只给 平台/Windows/*.cpp 使用。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <string_view>

namespace 迅捷搜::平台::Windows内部 {

inline std::string 宽文本转UTF8(const wchar_t* 源, int 源长度 = -1) {
    if (源 == nullptr) {
        return {};
    }
    int 字节数 = ::WideCharToMultiByte(CP_UTF8, 0, 源, 源长度, nullptr, 0, nullptr, nullptr);
    if (字节数 <= 0) {
        return {};
    }
    std::string 结果(static_cast<std::size_t>(字节数), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 源, 源长度, 结果.data(), 字节数, nullptr, nullptr);
    // 源长度为 -1（按 NUL 结尾整串转换）时，WideCharToMultiByte 返回的字节数包含
    // 结尾终止符——不摘的话返回串带内嵌 NUL 尾（"foo\0"）：U 盘入库名后缀快路径
    // 全败、CRC64 编号错位、Recent 主名截取错位。按显式长度调用时不带终止符，不摘。
    if (源长度 == -1) {
        结果.resize(static_cast<std::size_t>(字节数 - 1));
    }
    return 结果;
}

inline std::wstring UTF8转宽文本(std::string_view 源) {
    if (源.empty()) {
        return {};
    }
    int 字符数 = ::MultiByteToWideChar(CP_UTF8, 0, 源.data(), static_cast<int>(源.size()), nullptr, 0);
    if (字符数 <= 0) {
        return {};
    }
    std::wstring 结果(static_cast<std::size_t>(字符数), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, 源.data(), static_cast<int>(源.size()), 结果.data(), 字符数);
    return 结果;
}

}  // namespace 迅捷搜::平台::Windows内部
