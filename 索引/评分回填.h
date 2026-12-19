// 索引/评分回填.h
// 旧源：遍历完成后处理.刷新评分（枚举文件:1162-1215）
//
// 枚举收尾共用的一步：对 [起始索引, 槽数) 每个有效行取完整路径/文件名/修改时间/是否目录，
// 调 文件评分器.取文件评分 后写回「文件评分」列。盘符枚举（NTFS）与 U 盘枚举都走这里。
#pragma once

#include "../评分/文件评分器.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"

#include <cstddef>
#include <cstdint>

namespace 迅捷搜::索引 {

void 回填文件评分(存储::数据库内存& 内存, const 存储::名字池& 名字,
                 const 评分::文件评分器& 评分器, std::size_t 起始索引, std::int64_t 当前时间,
                 int 线程数 = 0);

}  // namespace 迅捷搜::索引
