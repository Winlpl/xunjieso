// Lua/Lua数据库表内部.h
// db 表分文件注册：访问器与遍历各自维护函数表，主文件只负责建表。
#pragma once

struct lua_State;

namespace 迅捷搜::Lua脚本 {

void 注册数据库基础函数(lua_State *L);
void 注册数据库执行函数(lua_State *L);

}  // namespace 迅捷搜::Lua脚本

