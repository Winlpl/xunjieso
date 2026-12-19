// 查询/SQL后处理.h
// SQL 结果后处理入口：HAVING/排序/去重/分页/填列；聚合与非聚合共用。
#pragma once

#include "SQL执行公共.h"
#include "../SQL/聚合.h"
#include "../SQL/SQL输出.h"

#include <cstdint>
#include <string>
#include <vector>

namespace 迅捷搜::查询 {

// 聚合路径后处理（实现见 SQL后处理聚合.cpp）：HAVING → 分组排序 → 聚合输出 → 分页。
bool SQL后处理聚合(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                   std::vector<std::int32_t> &返回ID数组,
                   std::vector<std::vector<SQL::聚合累加器>> *组累加器);

bool SQL统一后处理(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                   std::vector<std::int32_t> &返回ID数组,
                   std::vector<std::vector<SQL::聚合累加器>> *组累加器, std::string &后处理错误);

}  // namespace 迅捷搜::查询
