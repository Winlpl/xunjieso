// 存储/文档抽取/Excel二进制文本.h
// Excel 97-2003（.xls / BIFF8）文本抽取：解析 Workbook 流中的 SST、LABELSST、LABEL、NUMBER、RK、MULRK 等记录。
#pragma once

#include "UTF转换.h"
#include "复合文档.h"

namespace 迅捷搜::存储::文档抽取 {

bool 抽取Excel二进制文本(const 复合文档& 文档, 文本输出& 输出, const 取消函数& 取消);

}  // namespace 迅捷搜::存储::文档抽取