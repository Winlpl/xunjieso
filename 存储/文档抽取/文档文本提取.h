// 存储/文档抽取/文档文本提取.h
// 文档扩展名白名单判定与统一抽取入口：按扩展名类别 + 容器魔数分发 OOXML / OLE2 抽取器。
// 纯内存字节输入输出，跨平台零平台 API 依赖；线程安全（无可变全局状态）。
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace 迅捷搜::存储 {

// 抽取后的正文文本上限（UTF-8 字节）；容器文件本身的读取大小仍受文件读取限制约束。
inline constexpr std::size_t 文档正文上限 = 4u * 1024u * 1024u;

// 文件名（只取文件名部分也可以）是否属于支持的 Office 文档类别。
bool 是文档文件名(std::string_view 文件名);

// 从原始文件字节抽取可检索的 UTF-8 纯文本；识别失败/加密/损坏返回 false，输出清空。
// 成功时输出 UTF-8 无 BOM、换行统一 '\n'，超过 输出上限 时按 UTF-8 字符边界截断并仍返回 true。
bool 抽取文档文本(std::string_view 文件名, std::string_view 原始字节, std::string& 输出,
                  std::size_t 输出上限 = 文档正文上限,
                  const std::function<bool()>& 取消 = {});

}  // namespace 迅捷搜::存储