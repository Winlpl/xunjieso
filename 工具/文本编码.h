// 工具/文本编码.h
// 旧源：API:23-62（返回UTF8文本 / 拷贝STL文本视图A 依赖的宽窄转换）
// 口径：
//   - 宽窄转换一律走 PAL `编码转换`（Windows MultiByteToWideChar / POSIX 手写 UCS-4），
//     本层只负责"裁掉目标尾部 '\0'"，不改变旧转换行为（旧实现不校验非法 UTF-8）；
//   - 是合法UTF8 是独立加固工具（导入路径/宿主入参校验用），不参与旧转换路径。
#pragma once

#include "../平台/平台.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace 迅捷搜::工具 {

// 严格 UTF-8 合法性（RFC 3629）：拒绝 overlong、UTF-16 代理区、> U+10FFFF。
bool 是合法UTF8(std::string_view 文本) noexcept;

// UTF-8 的码点个数（按首字节计数；非法输入返回的只是"看起来的字符数"，仅供诊断）。
std::size_t UTF8字符数(std::string_view 文本) noexcept;

// UTF-16 → UTF-8。输出不含结尾 0；源为空返回 true 且输出清空。
// 返回 false = 转换器报告 0 字节（非法输入或编码器失败）。
bool UTF16转UTF8(std::wstring_view 源, std::string& 目标, 平台::编码转换& 转换器);

// UTF-8 → UTF-16。输出不含结尾 L'\0'；语义同上。
bool UTF8转UTF16(std::string_view 源, std::wstring& 目标, 平台::编码转换& 转换器);

}  // namespace 迅捷搜::工具
