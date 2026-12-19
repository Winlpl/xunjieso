// 评分/评分规则构建.h
// Windows / Linux / macOS 三份评分规则表的公共构造动作。
//
// 背景：三个平台的 加前缀 / 加路径规则 各自复制过一份（分隔符、需为exe 两处差异），
// 规则项字段一改就要改三处。这里收成 inline 实现；是否要求 .exe 由调用方传入，
// 路径分隔符取 评分规则.h 的平台常量。只构造一次规则表，无热路径开销。
#pragma once

#include "评分规则.h"

#include <cstdint>
#include <string>
#include <utility>

namespace 迅捷搜::评分 {

// 给 `目录`（可再拼一层 `子目录`）登记前缀规则；空目录 = 规则整条失效。
inline void 加前缀(评分规则表& 表, const std::string& 目录, const char* 子目录,
                   std::int32_t 内部, std::int32_t 本身, bool 需为exe = false) {
    if (目录.empty()) {
        return;
    }
    std::string 前缀 = 目录;
    if (子目录 != nullptr) {
        前缀 += 路径分隔;
        前缀 += 子目录;
    }
    前缀规则项 规则;
    规则.前缀 = 前缀 + 路径分隔;
    规则.内部分数 = 内部;
    规则.本身分数 = 本身;
    规则.需为exe = 需为exe;
    表.前缀规则.push_back(std::move(规则));
}

// 登记一条路径加分/扣分模式；本身 < 0 进扣分表，否则进加分表。
inline void 加路径规则(评分规则表& 表, std::string 模式, std::int32_t 本身,
                       std::int32_t 子目录) {
    if (模式.empty()) {
        return;
    }
    路径加分规则项 规则;
    拆模式(模式, 规则.前缀, 规则.必含);
    规则.模式 = std::move(模式);
    规则.路径加分 = 本身;
    规则.子目录分数 = 子目录;
    if (本身 < 0) {
        表.路径扣分表.push_back(std::move(规则));
    } else {
        表.路径加分表.push_back(std::move(规则));
    }
}

}  // namespace 迅捷搜::评分
