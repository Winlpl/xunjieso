// Lua/Lua数据库表_遍历.cpp
// db 表 -4 全量遍历、重绑、子树检索与执行模式专用访问器。
#include "Lua宿主.h"
#include "Lua用户函数.h"
#include "Lua宿主内部.h"

#include "../索引/父目录子链.h"
#include "../索引/根ID表.h"
#include "../索引/文件路径索引.h"
#include "../平台/平台.h"
#include "../查询/文件名搜索.h"
#include "../查询/搜索参数.h"
#include "../结果/搜索结果集.h"
#include "../筛选器/文件筛选器.h"
#include "../存储/别名表.h"
#include "../存储/文件内容读取.h"
#include "../存储/文件读取限制.h"
#include "../存储/默认查询顺序.h"
#include "../存储/文件属性压缩.h"
#include "../工具/摘要.h"
#include "../工具/时间戳.h"
#include "../工具/文本编码.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>

#include "lua.h"
#include "lauxlib.h"

namespace 迅捷搜::Lua脚本 {

namespace {
int db_childcountex(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    int 模式 = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID)) {
        lua_pushnil(L);
        return 1;
    }
    // P2-38：缺第二个参数按模式 0 处理。
    // G-20 / 旧源 Lua搜索:5348 用 取栈长整数(L,2)：数字串/小数经 lua_tointeger
    // 宽松转换（缺省/布尔也落 0），不能用 lua_isinteger 严格门槛。
    模式 = static_cast<int>(lua_tointeger(L, 2));
    if (模式 < 0 || 模式 > 4) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    if (!有效行(库, ID) || 上下文->环境->子链 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    if (模式 >= 3) {  // 直接文件/直接目录
        const bool 要目录 = (模式 == 4);
        std::int32_t 计数 = 0;
        std::int32_t 子 = 上下文->环境->子链->取首子ID(ID);
        std::size_t 步 = 0;
        const std::size_t 上限 = 库.槽数() + 1;
        while (子 != -1 && 步 < 上限) {
            ++步;
            if (有效行(库, 子) && 库.取父索引(子) == ID && 库.是否目录(子) == 要目录) {
                ++计数;
            }
            子 = 上下文->环境->子链->取下一兄弟(子);
        }
        return 压ID(L, 计数);
    }
    const bool 计目录 = (模式 == 1);
    const bool 全计 = (模式 == 2);
    std::int32_t 计数 = 0;
    索引::遍历目录下所有ID(库, *上下文->环境->子链, ID, true, [&](std::int32_t 子ID) {
        if (全计 || 库.是否目录(子ID) == 计目录) {
            ++计数;
        }
        return 0;
    });
    return 压ID(L, 计数);
}

// ---------------------------------------------------------------------------
// db 表：遍历/重绑（仅 -4）
// ---------------------------------------------------------------------------
int db_count(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        return 压ID(L, 0);
    }
    if (!上下文->执行模式) {
        return luaL_error(L, "db.count 仅执行模式(-4)可用");
    }
    return 压ID(L, 统计有效行(*上下文));
}

// P2-38：db/res 迭代器每 16384 条触发一次「指纹取消 + 过程事件」（Lua搜索:1451-1468）。
int db_ids_step(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    std::int32_t ID = 0;
    std::int32_t 位 = 0;
    if (!取下一个有效行(*上下文, 上下文->遍历位置, ID, 位)) {
        lua_pushnil(L);
        return 1;
    }
    if (遍历取消检查(*上下文, ID, 位)) {
        return luaL_error(L, "Lua脚本已取消");
    }
    return 压ID(L, ID);
}

int db_files_step(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    std::int32_t ID = 0;
    std::int32_t 位 = 0;
    if (!取下一个有效行(*上下文, 上下文->遍历位置, ID, 位)) {
        lua_pushnil(L);
        return 1;
    }
    if (遍历取消检查(*上下文, ID, 位)) {
        return luaL_error(L, "Lua脚本已取消");
    }
    绑定当前文件(*上下文, ID, 位);
    上下文->当前总数 = 0;  // 旧源：-4 执行模式下 f.total 恒 0（精确数用 db.count）
    lua_getglobal(L, "f");
    return 1;
}

int db_ids(lua_State *L) {
    Lua上下文 *上下文 = nullptr;
    if (!要求执行模式(L, 上下文)) {
        return 1;
    }
    上下文->遍历位置 = 0;
    上下文->遍历计数 = 0;
    lua_pushcfunction(L, db_ids_step);
    return 1;
}

int db_files(lua_State *L) {
    Lua上下文 *上下文 = nullptr;
    if (!要求执行模式(L, 上下文)) {
        return 1;
    }
    上下文->遍历位置 = 0;
    上下文->遍历计数 = 0;
    lua_pushcfunction(L, db_files_step);
    return 1;
}

int db_get(lua_State *L) {
    Lua上下文 *上下文 = nullptr;
    if (!要求执行模式(L, 上下文)) {
        return 1;
    }
    std::int32_t ID = 0;
    if (!取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    // P2-38 / Lua搜索：db.get 重绑后 f.index() = -1（无搜索进度语义）。
    绑定当前文件(*上下文, ID, -1);
    上下文->当前总数 = 0;
    lua_getglobal(L, "f");
    return 1;
}

int db_subtree_step(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    const std::int32_t 位置 = 上下文->遍历位置;
    if (位置 < 0 || static_cast<std::size_t>(位置) >= 上下文->子树缓冲.size()) {
        lua_pushnil(L);
        return 1;
    }
    上下文->遍历位置 = 位置 + 1;
    const std::int32_t ID = 上下文->子树缓冲[static_cast<std::size_t>(位置)];
    if (遍历取消检查(*上下文, ID, 位置)) {
        return luaL_error(L, "Lua脚本已取消");
    }
    绑定当前文件(*上下文, ID, 位置);
    上下文->当前总数 = static_cast<std::int32_t>(上下文->子树缓冲.size());
    lua_getglobal(L, "f");
    return 1;
}

int db_subtree(lua_State *L) {
    Lua上下文 *上下文 = nullptr;
    if (!要求执行模式(L, 上下文)) {
        return 1;
    }
    std::int32_t 目录ID = 0;
    if (!取ID参数(L, 1, 目录ID)) {
        return luaL_error(L, "db.subtree(目录ID): 参数必须是整数ID");
    }
    // G-7 / 旧源 Lua搜索:5227-5231：只查 取行指针==0，不查 是否目录——传文件 ID 时
    // 行有效即进收集，收集循环无子链可下钻 → 空迭代（循环体一次不进），不是错误。
    if (!有效行(*上下文->环境->库, 目录ID)) {
        return luaL_error(L, "db.subtree(目录ID): 无效ID");
    }
    if (上下文->环境->子链 == nullptr) {
        return luaL_error(L, "db.subtree(目录ID): 子链索引不可用");
    }
    上下文->子树缓冲.clear();
    bool 取消 = false;
    std::size_t 计数 = 0;
    // G-17 / 旧源 取消检查（Lua搜索:1465-1480）：C 侧长遍历每 65536 次才真查一次，
    // 不是迭代产出侧的 16384。
    索引::遍历目录下所有ID(*上下文->环境->库, *上下文->环境->子链, 目录ID, true,
                              [&](std::int32_t 子ID) {
                                  if ((++计数 & 65535u) == 0 && 已取消(*上下文)) {
                                      取消 = true;
                                      return 1;
                                  }
                                  上下文->子树缓冲.push_back(子ID);
                                  return 0;
                              });
    if (取消) {
        return luaL_error(L, "Lua脚本已取消");
    }
    上下文->遍历位置 = 0;
    上下文->遍历计数 = 0;
    lua_pushcfunction(L, db_subtree_step);
    return 1;
}

int db_find_step(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    std::int32_t ID = 0;
    std::int32_t 位 = 0;
    while (取下一个有效行(*上下文, 上下文->遍历位置, ID, 位)) {
        if (遍历取消检查(*上下文, ID, 位)) {
            return luaL_error(L, "Lua脚本已取消");
        }
        if (通配匹配(*上下文, ID, 上下文->通配模式)) {
            绑定当前文件(*上下文, ID, 位);
            上下文->当前总数 = 0;
            lua_getglobal(L, "f");
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int db_find(lua_State *L) {
    Lua上下文 *上下文 = nullptr;
    if (!要求执行模式(L, 上下文)) {
        return 1;
    }
    if (!lua_isstring(L, 1)) {
        return luaL_error(L, "db.find: 模式必须是文本");
    }
    std::size_t 长度 = 0;
    const char *模式 = lua_tolstring(L, 1, &长度);
    if (长度 == 0) {
        return luaL_error(L, "db.find: 模式不能为空串");
    }
    确保通配匹配器(*上下文, std::string_view(模式, 长度));
    上下文->遍历位置 = 0;
    上下文->遍历计数 = 0;
    lua_pushcfunction(L, db_find_step);
    return 1;
}
}  // namespace

void 注册数据库执行函数(lua_State *L) {
    static const luaL_Reg 函数表[] = {
        {"count", db_count},
        {"ids", db_ids},
        {"files", db_files},
        {"get", db_get},
        {"subtree", db_subtree},
        {"find", db_find},
        {"childcountex", db_childcountex},
        {nullptr, nullptr},
    };
    luaL_setfuncs(L, 函数表, 0);
}

}  // namespace 迅捷搜::Lua脚本

