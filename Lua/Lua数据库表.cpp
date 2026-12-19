// Lua/Lua数据库表.cpp
// db 表装配入口：-3 只读访问器与 -4 遍历/重绑分别注册，具体实现见同目录两个分文件。
#include "Lua宿主.h"
#include "Lua数据库表内部.h"

#include "lua.h"
#include "lauxlib.h"

namespace 迅捷搜::Lua脚本 {

void 注册数据库表(lua_State *L, bool 执行模式) {
    lua_newtable(L);
    注册数据库基础函数(L);
    if (执行模式) {
        注册数据库执行函数(L);
    }
    lua_setglobal(L, "db");
}

}  // namespace 迅捷搜::Lua脚本

