// 测试/tools/PG语法排查.cpp
// 用法：xjs_pg_dump "SELECT ..."
// 打印 libpg_query 产出的 JSON AST，用于核对字段名与节点形状（不参与 ctest）。
#include <cstdio>
#include <string>

#include "../../SQL/PG解析.h"

int main(int argc, char **argv) {
    if (argc < 2) {
        std::printf("用法: xjs_pg_dump \"SELECT ...\"\n");
        return 1;
    }
    std::string sql;
    for (int i = 1; i < argc; ++i) {
        if (i > 1) {
            sql += ' ';
        }
        sql += argv[i];
    }
    const 迅捷搜::SQL::PG解析结果 结果 = 迅捷搜::SQL::解析SQL(sql);
    std::printf("SQL: %s\n", sql.c_str());
    if (!结果.成功) {
        std::printf("解析失败: %s\n", 结果.错误.消息.c_str());
        std::printf("  位置=%d 行=%d 函数=%s 文件=%s\n", 结果.错误.光标位置, 结果.错误.行号,
                    结果.错误.函数名.c_str(), 结果.错误.文件名.c_str());
        return 1;
    }
    std::printf("AST(%zu 字节):\n%s\n", 结果.解析树JSON.size(), 结果.解析树JSON.c_str());
    return 0;
}
