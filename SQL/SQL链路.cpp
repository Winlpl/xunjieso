// SQL/SQL链路.cpp
#include "SQL链路.h"

#include "PG解析.h"

namespace 迅捷搜::SQL {

SQL编译结果 编译SQL查询(std::string_view SQL文本U8) {
    SQL编译结果 结果;

    // 旧源 :584-589：深嵌套先在入口拦掉（下游 C 递归/AST 序列化/求值都没有深度防护）
    if (嵌套是否超限(SQL文本U8)) {
        结果.错误信息 = "SQL嵌套过深, 已拒绝解析";
        结果.错误字节位置 = -1;
        return 结果;
    }

    const PG解析结果 解析 = 解析SQL(SQL文本U8);
    if (!解析.成功) {
        结果.错误信息 = 解析.错误.消息.empty() ? "PG SQL解析失败" : 解析.错误.消息;
        // 旧源 :618：cursorpos 是 1 基字符序，统一换算成 UTF-8 字节偏移；
        // cursorpos<=0 表示 PG 没给出位置，按契约写 -1（无位置信息），不能假装 0 号字节。
        结果.错误字节位置 = 解析.错误.光标位置 > 0
                               ? static_cast<int>(光标位置转字节偏移(SQL文本U8, 解析.错误.光标位置))
                               : -1;
        return 结果;
    }

    std::string 编译错误;
    int 编译位置 = -1;
    auto 条件 = 编译WHERE(解析.解析树JSON, 编译错误, 编译位置);
    if (!条件) {
        结果.错误信息 = 编译错误.empty() ? "PG SQL 编译失败" : 编译错误;
        // 旧源 :601：PG AST 节点的 location 本身就是原始 SQL 的字节偏移，直接透传
        结果.错误字节位置 = 编译位置;
        return 结果;
    }

    结果.成功 = true;
    结果.条件 = std::move(条件);
    return 结果;
}

}  // namespace 迅捷搜::SQL
