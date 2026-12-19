// Lua/Lua文件属性.cpp
// meta 表（-4）：Shell 属性系统的文件元信息读取（真实开硬盘，慢）。
#include "Lua宿主.h"
#include "Lua宿主内部.h"

#include "../平台/平台.h"
#include "../索引/文件路径索引.h"

#include "lua.h"
#include "lauxlib.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::Lua脚本 {

// ---------------------------------------------------------------------------
// meta 表（仅 -4）：Shell 属性系统文件元信息（手册 §8 :445-475；旧源 :6483-6733）
// 目标三态：省略=当前绑定文件 / 整数=文件ID / 文本=完整路径。
// 真实打开硬盘且加载属性处理器，极慢：只给筛剩的少量候选/最终结果用。
// ---------------------------------------------------------------------------
bool 元信息目标路径(lua_State *L, Lua上下文 *上下文, int 目标栈位, std::string &路径) {
    路径.clear();
    if (目标栈位 <= 0 || 目标栈位 > lua_gettop(L)) {
        if (上下文->当前ID < 0 || 上下文->环境->库 == nullptr || 上下文->环境->名字池 == nullptr) {
            return false;
        }
        return 索引::取文件完整路径(*上下文->环境->库, *上下文->环境->名字池, 上下文->当前ID, 路径) &&
               !路径.empty();
    }
    if (lua_isinteger(L, 目标栈位)) {  // ID 必须是整数（小数文件ID不算，同 db 公共行门槛）
        const std::int64_t ID = static_cast<std::int64_t>(lua_tointeger(L, 目标栈位));
        if (上下文->环境->库 == nullptr || 上下文->环境->名字池 == nullptr) {
            return false;
        }
        return 索引::取文件完整路径(*上下文->环境->库, *上下文->环境->名字池, static_cast<std::int32_t>(ID), 路径) &&
               !路径.empty();
    }
    if (lua_type(L, 目标栈位) != LUA_TSTRING) {
        return false;
    }
    const std::string_view 文本(lua_tostring(L, 目标栈位), static_cast<std::size_t>(lua_rawlen(L, 目标栈位)));
    路径.assign(文本);
    return !路径.empty();
}

void 压属性值(lua_State *L, const 平台::属性值 &值) {
    if (值.是多值) {
        const std::size_t 个数 = 值.多值.size();
        lua_createtable(L, static_cast<int>(std::min<std::size_t>(个数, 4096)), 0);
        for (std::size_t i = 0; i < 个数; ++i) {
            压属性值(L, 值.多值[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return;
    }
    switch (值.类型) {
        case 平台::属性值类型::布尔: lua_pushboolean(L, 值.布尔值 ? 1 : 0); break;
        case 平台::属性值类型::整数: lua_pushinteger(L, static_cast<lua_Integer>(值.整数值)); break;
        case 平台::属性值类型::小数: lua_pushnumber(L, static_cast<lua_Number>(值.小数值)); break;
        case 平台::属性值类型::文本: lua_pushlstring(L, 值.文本值.data(), 值.文本值.size()); break;
        case 平台::属性值类型::无: default: lua_pushnil(L); break;
    }
}

int meta_get(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    const int 参数数 = lua_gettop(L);
    if (上下文 == nullptr || 参数数 < 1) {
        lua_pushnil(L);
        return 1;
    }
    const int 目标栈位 = 参数数 >= 2 ? 1 : 0;   // meta.get(目标, 键名) / meta.get(键名)
    const int 键栈位 = 参数数 >= 2 ? 2 : 1;
    if (lua_type(L, 键栈位) != LUA_TSTRING && lua_type(L, 键栈位) != LUA_TNUMBER) {
        lua_pushnil(L);
        return 1;
    }
    std::string 路径;
    if (!元信息目标路径(L, 上下文, 目标栈位, 路径)) {
        lua_pushnil(L);
        return 1;
    }
    const char *键 = lua_tostring(L, 键栈位);
    if (键 == nullptr || 键[0] == '\0') {
        lua_pushnil(L);
        return 1;
    }
    平台::属性值 值;
    if (!平台::读取文件属性(路径, 键, 值)) {
        lua_pushnil(L);
        return 1;
    }
    压属性值(L, 值);
    return 1;
}

int meta_names(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    const int 参数数 = lua_gettop(L);  // 先取，压表后 gettop 就不是调用方参数数了
    lua_newtable(L);
    const int 表栈位 = lua_gettop(L);
    if (上下文 == nullptr) {
        return 1;  // 失败路径一律返回已压入的空表
    }
    std::string 路径;
    if (!元信息目标路径(L, 上下文, 参数数 >= 1 ? 1 : 0, 路径)) {
        return 1;
    }
    std::vector<std::string> 键名;
    if (!平台::枚举文件属性名(路径, 键名)) {
        return 1;
    }
    for (std::size_t i = 0; i < 键名.size(); ++i) {
        lua_pushlstring(L, 键名[i].data(), 键名[i].size());
        lua_rawseti(L, 表栈位, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

void 注册文件属性表(lua_State *L) {
    static const luaL_Reg meta函数[] = {
        {"get", meta_get},
        {"names", meta_names},
        {nullptr, nullptr},
    };
    lua_newtable(L);
    luaL_setfuncs(L, meta函数, 0);
    lua_setglobal(L, "meta");
}

}  // namespace 迅捷搜::Lua脚本
