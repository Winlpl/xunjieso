// 查询/文本高亮.h
// 搜索词 → 文本高亮区间（旧源 搜索查询:1958-2613 的高亮族）。
//
// 为什么单独成模块：这段此前是 接口/实现_结果.cpp 里约 370 行匿名 helper，
// 只吃「文本 + 搜索词」，不碰 xjs_result / ABI，却和导出函数挤在同一个 TU；
// 抽出来后「高亮规则」只有一处，接口只负责取词、分发与 JSON 拼装。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../匹配/通配内核.h"
#include "多重搜索解析.h"

namespace 迅捷搜::查询 {

// 单个正则表达式在文本中的命中区间；主文件名/扩展名目标先切片再匹配，
// 区间已回填切片起点。忽略大小写跟随搜索设置（正则阶段按阶段自己的口径）。
std::vector<迅捷搜::匹配::匹配区间> 正则高亮片段(
    std::string_view 文本, std::string_view 表达式, bool 忽略大小写 = false,
    匹配目标类型 目标 = 匹配目标类型::自动);

// SQL 搜索词的高亮：只认单引号字面量，按紧邻关键字决定 LIKE / 正则 / 普通口径；
// 词里没有字面量就返回空（旧实现兜底整串高亮是 GetMatchKeywords 误报的根因）。
std::vector<迅捷搜::匹配::匹配区间> 提取SQL高亮(std::string_view 文本, std::string_view SQL);

// 通配搜索词的高亮：按 或 拆组、组内按 且 逐词命中；先 /→\\ 归一，
// 含未引号反斜杠时拆目录/文件名两段各自提取，取第一个命中的或组。
std::vector<迅捷搜::匹配::匹配区间> 通配高亮片段(
    std::string_view 文本, std::string_view 表达式, char 或符号, char 且符号,
    bool 删首尾空, std::uint32_t 掩码, 匹配目标类型 目标 = 匹配目标类型::自动);

}  // namespace 迅捷搜::查询
