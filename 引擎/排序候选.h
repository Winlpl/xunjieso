// 引擎/排序候选.h
// SetSortField 的候选序重建（旧源 数据库:5252 / :5429 / :6799-6893）。
//
// 为什么下沉到引擎层：它按 ID 直读数据库列数组、文件名池名次、别名索引与子链，
// 全是引擎内部结构；留在 ABI 层会让「排序键口径」和「数据库布局」焊在导出函数里。
#pragma once

#include <cstdint>
#include <vector>

#include "../结果/排序类型.h"

struct xjs_engine;

namespace 迅捷搜::引擎 {

// 按 26 个字段重建候选序；调用方须已持引擎读锁（本函数只读、可并行排序）。
// 文本字段按 UTF-8 字节序；文件名/别名按名字池名次；平局键 (目录权重, 文件名序号, ID)。
std::vector<std::int32_t> 构建排序候选(xjs_engine* 引擎, 迅捷搜::结果::排序字段 字段,
                                       bool 升序);

}  // namespace 迅捷搜::引擎
