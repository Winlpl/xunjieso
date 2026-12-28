// 存储/文档抽取/PowerPoint二进制文本.h
// PowerPoint 97-2003（.ppt）文本抽取：遍历 PowerPoint Document 流中的记录树，读取 TextCharsAtom / TextBytesAtom。
#pragma once

#include "UTF转换.h"
#include "复合文档.h"

namespace 迅捷搜::存储::文档抽取 {

bool 抽取PowerPoint二进制文本(const 复合文档& 文档, 文本输出& 输出, const 取消函数& 取消);

}  // namespace 迅捷搜::存储::文档抽取