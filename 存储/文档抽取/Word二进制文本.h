// 存储/文档抽取/Word二进制文本.h
// Word 97-2003（.doc）正文抽取：读取 FIB / 表流 Clx（piece table），支持 UTF-16LE 与压缩单字节片段。
#pragma once

#include "UTF转换.h"
#include "复合文档.h"

namespace 迅捷搜::存储::文档抽取 {

bool 抽取Word二进制文本(const 复合文档& 文档, 文本输出& 输出, const 取消函数& 取消);

}  // namespace 迅捷搜::存储::文档抽取