// SQL/PG解析.h
// 旧源：搜索查询:578-675（强制 SQL 分支）+ :183-345（光标位置换算 / 嵌套深度粗检）
// 底层：libpg_query 18.4（依赖/libpg_query，原样复用，未改其源码）
//
// 旧源 解析结果.解析 (U8A, m_PG解析树) → 这里对应 解析SQL()，产出 JSON AST 文本；
// 旧源 m_PG解析树 是「哈希表」，由 蜗牛JSON 载入；本工程的 JSON 读取器见 公共/JSON读取.h。
#pragma once

#include <string>
#include <string_view>

namespace 迅捷搜::SQL {

struct PG错误 {
    bool 存在 = false;
    std::string 消息;      // PgQueryError::message
    std::string 函数名;    // funcname
    std::string 文件名;    // filename
    int 行号 = 0;          // lineno
    int 光标位置 = 0;      // cursorpos：**1 基字符序**（旧源 :183 注释）
    std::string 上下文;    // context
};

struct PG解析结果 {
    bool 成功 = false;
    std::string 解析树JSON;  // PG AST JSON（UTF-8）
    PG错误 错误;
};

// 旧源 搜索查询:593：解析入口。失败时 错误 必填。
PG解析结果 解析SQL(std::string_view 文本);

// 旧源 :183-238：PGError.cursorpos（1 基字符序）→ UTF-8 文本的 0 基字节偏移。
// 纯 ASCII 时两者只差 1；含多字节字符（如中文列名）时按字符逐个折算。
// 位置非法返回 0。旧源 :618 分派器依赖此换算做高亮跨度。
std::size_t 光标位置转字节偏移(std::string_view 文本, int 光标位置);

// 旧源 :325-345：SQL 文本嵌套深度粗检（不可信输入防线）。
// 括号深度 > 128 或 NOT 重复数 > 512 → 真（拒绝解析，避免下游递归爆栈）。
// 阈值远超正常 SQL，不会误杀。
bool 嵌套是否超限(std::string_view 文本, int 最大括号深度 = 128, int 最大NOT数 = 512);

}  // namespace 迅捷搜::SQL
