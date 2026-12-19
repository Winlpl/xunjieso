// Lua/Lua结果表.cpp
// res 表（-4）：当前结果集的只读视图（行号 0 起）。
// 阶段 7-3：f 表 / db 表 / res 表的 C 回调实现。
// 旧源对照：Lua搜索 装配环境 :2704-2900（表清单）、:4177 起（f_* 家族）、:4910 起（类型名/属性）、
//           db_* 按 ID 访问器与遍历器、res_* 结果只读视图。
//
// 口径（不要自造）：
//   - 文本访问器的末位 模式：0/缺省/非整数 = 原样；1 小写 2 大写 3 半角 4 全角（平台::转换文本）。
//   - 时间字段一律 13 位 Unix 毫秒（工具::数据库时间戳到毫秒，0 保持 0）。
//   - ID 无效（负数/墓碑/空槽）→ nil；0 是合法 ID（盘符根）。
//   - db.match 模式非法抛错；ID 失效返回 false。
//   - 每 VM 一份上下文：-3 多线程各自一份（正则缓存与通配缓存无锁）。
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
#include "Lua宿主内部.h"

namespace 迅捷搜::Lua脚本 {

namespace {

// ---------------------------------------------------------------------------
// res 表（仅 -4）：结果对象只读视图
// ---------------------------------------------------------------------------
// 按批读取结果 ID（每批 1024 条），遍历类访问器不必先把整张结果数组复制出来。
// 回调返回 false 表示提前停止。
template <class 访问>
void 分批遍历结果ID(const 结果::搜索结果集 &结果对象, 访问 &&回调) {
    constexpr int 批量 = 1024;
    const std::size_t 总数 = 结果对象.取结果数量();
    std::int32_t 缓冲[批量];
    std::size_t 起点 = 0;
    while (起点 < 总数) {
        const int 取到 = 结果对象.复制范围ID(static_cast<int>(起点), 缓冲, 批量);
        if (取到 <= 0) {
            break;
        }
        for (int i = 0; i < 取到; ++i) {
            if (!回调(缓冲[i], 起点 + static_cast<std::size_t>(i))) {
                return;
            }
        }
        起点 += static_cast<std::size_t>(取到);
    }
}
int res_count(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (!要求结果(上下文) || 结果为聚合(上下文)) {
        return 压ID(L, 0);
    }
    lua_pushinteger(L, static_cast<lua_Integer>(上下文->环境->结果->取结果数量()));
    return 1;
}

int res_get(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (!要求结果(上下文) || 结果为聚合(上下文) || !lua_isinteger(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 下标 = lua_tointeger(L, 1);
    if (下标 < 0) {
        lua_pushnil(L);
        return 1;
    }
    const auto *结果对象 = 上下文->环境->结果;
    if (static_cast<std::uint64_t>(下标) >= 结果对象->取结果数量()) {
        lua_pushnil(L);
        return 1;
    }
    const std::int32_t ID = 结果对象->取文件ID(static_cast<int>(下标));
    // G-8 / 旧源 Lua搜索:1585-1588 结果取:ID==-1(墓碑)→ 空值(nil),不原样外泄
    if (ID == -1) {
        lua_pushnil(L);
        return 1;
    }
    return 压ID(L, ID);
}

int res_ids_step(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    while (true) {
        const std::int32_t 位置 = 上下文->遍历位置;
        if (位置 < 0 || static_cast<std::size_t>(位置) >= 上下文->结果快照.size()) {
            lua_pushnil(L);
            return 1;
        }
        上下文->遍历位置 = 位置 + 1;
        const std::int32_t ID = 上下文->结果快照[static_cast<std::size_t>(位置)];
        // 旧源 结果下一个：跳过 -1 墓碑与空槽（防御性过滤，结果数组可能带墓碑）。
        if (ID <= -1 || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
            !有效行(*上下文->环境->库, ID)) {
            continue;
        }
        if (遍历取消检查(*上下文, ID, 位置)) {
            return luaL_error(L, "Lua脚本已取消");
        }
        绑定当前文件(*上下文, ID, 位置);
        return 压ID(L, ID);
    }
}

int res_ids(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (!要求结果(上下文) || 结果为聚合(上下文)) {
        lua_pushnil(L);
        return 1;
    }
    上下文->结果快照 = 上下文->环境->结果->取ID数组();  // 旧源：每次取当下值
    上下文->遍历位置 = 0;
    上下文->遍历计数 = 0;
    lua_pushcfunction(L, res_ids_step);
    return 1;
}

int res_getall(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    lua_newtable(L);
    if (!要求结果(上下文) || 结果为聚合(上下文)) {
        return 1;
    }
    int 序号 = 0;
    分批遍历结果ID(*上下文->环境->结果, [L, &序号](std::int32_t ID, std::size_t) {
        // G-8 / 旧源 Lua搜索:5907-5910:id<=-1(墓碑/瞬时越界)跳过并压缩序号
        if (ID <= -1) {
            return true;
        }
        lua_pushinteger(L, static_cast<lua_Integer>(ID));
        lua_rawseti(L, -2, ++序号);
        return true;
    });
    return 1;
}

int res_idindex(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (!要求结果(上下文) || 结果为聚合(上下文) || !取ID参数(L, 1, ID)) {
        lua_pushnil(L);
        return 1;
    }
    bool 命中 = false;
    std::size_t 命中位 = 0;
    分批遍历结果ID(*上下文->环境->结果, [ID, &命中, &命中位](std::int32_t 当前ID,
                                                             std::size_t 位) {
        if (当前ID == ID) {
            命中 = true;
            命中位 = 位;
            return false;
        }
        return true;
    });
    if (命中) {
        lua_pushinteger(L, static_cast<lua_Integer>(命中位));
        return 1;
    }
    lua_pushnil(L);
    return 1;
}
}  // namespace

void 注册结果表(lua_State *L) {
    static const luaL_Reg res函数[] = {
        {"count", res_count},
        {"get", res_get},
        {"ids", res_ids},
        {"getall", res_getall},
        {"idindex", res_idindex},
        {nullptr, nullptr},
    };
    lua_newtable(L);
    luaL_setfuncs(L, res函数, 0);
    lua_setglobal(L, "res");
}

}  // namespace 迅捷搜::Lua脚本
