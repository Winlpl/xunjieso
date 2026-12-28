// 存储/文档抽取/OOXML文本.h
// OOXML（.docx/.xlsx/.pptx 及其宏/模板变体）文本抽取：读取 ZIP 包内 XML 文字层。
#pragma once

#include <string_view>

#include "UTF转换.h"

namespace 迅捷搜::存储::文档抽取 {

bool 抽取WordXML文本(std::string_view 包字节, 文本输出& 输出, const 取消函数& 取消);
bool 抽取ExcelXML文本(std::string_view 包字节, 文本输出& 输出, const 取消函数& 取消);
bool 抽取PowerPointXML文本(std::string_view 包字节, 文本输出& 输出, const 取消函数& 取消);

}  // namespace 迅捷搜::存储::文档抽取