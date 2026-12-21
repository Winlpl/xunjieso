// 平台/Unix/POSIX内部.h
// 平台/Unix 下多个实现文件共用的小工具；只在本目录的实现文件里 include。
#pragma once

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>

namespace 迅捷搜::平台 {

// "." / ".." 之外的目录项才参与遍历。
inline bool 是目录项(const char* 名) {
    return !(名[0] == '.' && (名[1] == '\0' || (名[1] == '.' && 名[2] == '\0')));
}

inline std::string 家目录() {
    const char* 家 = std::getenv("HOME");
    return 家 == nullptr ? std::string() : std::string(家);
}

// 路径最后一段的扩展名（小写，不含点）；无扩展名返回空。
inline std::string 小写后缀(std::string_view 路径) {
    const std::size_t 点 = 路径.find_last_of('.');
    const std::size_t 斜杠 = 路径.find_last_of('/');
    if (点 == std::string_view::npos || (斜杠 != std::string_view::npos && 点 < 斜杠) ||
        点 + 1 >= 路径.size()) {
        return {};
    }
    std::string 后缀(路径.substr(点 + 1));
    for (char& 字符 : 后缀) {
        字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
    }
    return 后缀;
}

// 以下三个显示名解析由 平台_POSIX_图标.cpp 实现，用户活动与别名来源共用。
std::string 读桌面入口显示名(const std::string& 文件, std::string* 图标 = nullptr);

// 原子落盘的目录 fsync 失败时，哪些错误码可以当成功：仅「文件系统本身不支持
// 对目录 fsync」这一类（EINVAL/ENOTSUP/EOPNOTSUPP/ENOSYS）。其余（EIO/ENOSPC/
// EDQUOT 等）说明重命名可能没落盘，必须让调用方知道。由 平台_POSIX.cpp 实现。
bool 目录落盘错误可忽略(int 错误码);

#if defined(__APPLE__)
std::string 读Finder显示名(const std::string& 路径);
std::string 读应用包显示名(const std::string& 包路径, bool* 显示名命中);
std::string 读本地化目录名(const std::string& 目录);
#endif

}  // namespace 迅捷搜::平台
