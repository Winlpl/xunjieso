// 接口/扫描根平台.h
// 接口层扫描根枚举的平台分派接缝：Windows 走 MFT/U 盘枚举，POSIX 走目录枚举。
// 实现按平台放 接口/Windows、接口/Unix（CMake 只收其一），调用方不含任何平台宏/平台头。
#pragma once

#include <filesystem>

struct xjs_engine;

namespace 迅捷搜::接口::数据库内部 {

// 返回 true = 已由本平台卷根枚举处理（成功或用户停止）；false = 交给 std::filesystem 递归回退。
bool 尝试平台扫描根(xjs_engine* 引擎, const std::filesystem::path& 根);

}  // namespace 迅捷搜::接口::数据库内部