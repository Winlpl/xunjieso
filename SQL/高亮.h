// SQL/高亮.h
// 旧源：搜索查询:1949（高亮_通配符）+ :2001（通配符_单表达式高亮）
// 旧源口径：命中行上调「表达式按 * 拆开的各段常量在文本中的命中部分」加入高亮数组。
// 本层把 SQL 谓词里的 LIKE/ILIKE 模式接到同一套通配内核（匹配/通配内核.h 的 通配匹配），
// 复用的是同一份片段语义，不另造一套定位算法。
#pragma once

#include "谓词.h"

#include "../匹配/匹配掩码.h"
#include "../匹配/通配内核.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::SQL {

// LIKE 与 ILIKE 的基础掩码（与 谓词.cpp 编译时口径：LIKE = 区分大小写|问号|星号 = 7，ILIKE = 1|2 = 3）
constexpr std::uint32_t LIKE掩码 = 7u;
constexpr std::uint32_t ILIKE掩码 = 3u;
// SQL LIKE/ILIKE 默认反斜杠转义：编译后的模式文本保留 `\%`/`\*` 等转义，匹配时需同类掩码。
constexpr std::uint32_t LIKE转义掩码 = LIKE掩码 | 匹配::掩码_反斜杠转义;
constexpr std::uint32_t ILIKE转义掩码 = ILIKE掩码 | 匹配::掩码_反斜杠转义;

// 单条模式：文本中命中片段（PG 的 % / _ 会换成 * / ?，两种写法都接受）
std::vector<匹配::匹配区间> 模式高亮片段(std::string_view 文本UTF8, std::string_view 模式UTF8,
                                        std::uint32_t 掩码);

// 递归收集谓词树里所有 LIKE/ILIKE 的命中片段（与 / 或 / 非 都下钻）
std::vector<匹配::匹配区间> 条件高亮片段(const 谓词 &条件, std::string_view 文本UTF8);

}  // namespace 迅捷搜::SQL
