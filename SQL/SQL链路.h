// SQL/SQL链路.h
// 旧源：搜索查询:578-675（强制 SQL 分支）+ :183-345（光标换算 / 嵌套粗检）
// 一次调用走完全链路：嵌套拦截 → PG 解析 → 谓词编译 → 回报错误信息与字节位置。
#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "谓词.h"

namespace 迅捷搜::SQL {

struct SQL编译结果 {
    bool 成功 = false;
    // 成功时的 WHERE 谓词（无 WHERE 时为「恒真」节点，绝不会是 nullptr）
    std::unique_ptr<谓词> 条件;
    std::string 错误信息;
    // 原始 SQL 文本里的 UTF-8 字节偏移；-1 = 无位置信息（旧源 编译错误位置 同义）
    int 错误字节位置 = -1;
    // 错误跨度（字节）：本结构保留字段但不填；对外 API 的错误跨度由
    // 搜索参数.cpp 的 计算SQL错误跨度 在编译失败时算好（旧源 搜索查询:211/641 口径）。
    int 错误字节长度 = 0;
};

// 旧源语义：即使 SQL 不以 SELECT/WITH 开头也按 SQL 执行；解析/编译失败按 SQL 错误上报，
// 不进入搜索（避免「猜成通配符」把非法 SQL 当成文件名去搜）。
SQL编译结果 编译SQL查询(std::string_view SQL文本U8);

}  // namespace 迅捷搜::SQL
