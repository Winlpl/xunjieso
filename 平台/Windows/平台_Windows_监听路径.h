// 平台/Windows/平台_Windows_监听路径.h
// D-413：Windows 监听键的规范化/分类唯一口径。
// 2026-12-17 自 引擎/引擎对象.h 下沉平台层：只做 Windows 路径字符串语义，不认识引擎对象。
// 卷根 "C:"（含 "C:\\"）走 USN；"C:\\目录" 走目录级 API 监听。路径统一 / → \\、
// 盘符大写、去尾部多余分隔符；只接受本机盘符绝对路径（UNC 留给目录扫描但不自动监听）。
#pragma once

#include <string>
#include <string_view>

namespace 迅捷搜::平台::Windows {

std::string 规范监听路径(std::string_view 路径);
bool 监听路径是卷根(const std::string& 键);
bool 监听路径是目录(const std::string& 键);
// UTF-8 路径转 UTF-16（供目录级 API 监听打开目录）；空串/非法序列返回空 wstring。
std::wstring UTF8转宽路径(std::string_view 源);

}  // namespace 迅捷搜::平台::Windows