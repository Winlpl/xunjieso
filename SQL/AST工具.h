// SQL/AST工具.h
// PostgreSQL AST（libpg_query 的 protobuf JSON）导航唯一入口。
//
// 背景：查询计划、谓词编译、聚合三份编译器各自复制过 取对象/取位置/取函数名/
// 取函数参数/比不区分 等节点访问函数，已经出现行为漂移（函数名取首段 vs 取末段，
// 见本地缺陷记录）。这里收成一份：节点形态只在本文件解释，编译器只表达业务。
//
// 约定：所有函数对空指针/类型不符都返回空值，不抛异常、不分配内存。
// 性能：全部是只读指针运算，和原来的文件内静态函数同一条路径，无额外开销。
#pragma once

#include "../公共/JSON读取.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace 迅捷搜::SQL::AST {

using 公共::JSON值;
using 公共::JSON类型;

// 对象节点的成员；节点不是对象或键不存在时返回 nullptr。
const JSON值 *取对象(const JSON值 *值, std::string_view 键);

// 数组节点的第 `位` 个元素；越界/类型不符返回 nullptr。
const JSON值 *取数组元素(const JSON值 *数组, std::size_t 位);

// 错误位置：location；缺失时按旧源回退链 lexpr → arg → testexpr → args[0]。
int 取位置(const JSON值 *节点);

// 在节点子树内按广度优先找第一个带数字 location 的节点（不递归、带深度与节点数上限）。
// 用于语句级错误（如“只支持 SELECT”）定位：PG 的非 SELECT 语句节点自身通常没有
// location，但 relation/selectStmt 等子节点带有具体标识符位置；找不到返回 -1。
int 找首个位置(const JSON值 *节点);

// funcname 数组的末段（PostgreSQL 会给标准函数加 pg_catalog 前缀）。
std::string_view 取函数名末段(const JSON值 *funcCall);

// A_Const 的整数常量：`{"ival":{"ival":5}}`、裸数字、`{"fval":{"fval":"1.5"}}`。
// `{"ival":{}}` 是 protobuf JSON 省略零值字段后的 0；无法折成 int64 时返回 false。
// 查询计划与聚合表达式共用这一份口径，禁止再写本地副本。
bool 取常量整数(const JSON值 *常量节点, std::int64_t &值);

// 函数节点 args[序号]；不是函数/越界返回 nullptr。
const JSON值 *取函数参数(const JSON值 *函数节点, std::size_t 序号);

// 函数调用参数数量上限检查：返回第一个超出 最大参数数 的参数节点；
// 未超限或没有 args 返回 nullptr。供各编译入口拒绝被静默忽略的多余实参。
const JSON值 *取函数多余参数(const JSON值 *函数节点, std::size_t 最大参数数);

// `{"String":{"sval":"x"}}` 里的 sval。
std::string_view 取sval(const JSON值 &值);

// ASCII 大小写不敏感比较（返回 -1/0/1；非 ASCII 字节按原值比较）。
int 比不区分(std::string_view 甲, std::string_view 乙);

}  // namespace 迅捷搜::SQL::AST
