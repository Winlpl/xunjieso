// Lua/Lua结果SQL表.cpp
// sql 表（-4 只读视图）与 output 表（-3/-4 自定义统计列）的 C 回调与装配。
#include "Lua宿主.h"
#include "Lua宿主内部.h"

#include "../SQL/SQL输出.h"
#include "../结果/搜索结果集.h"

#include "lua.h"
#include "lauxlib.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::Lua脚本 {

// ---------------------------------------------------------------------------
// sql 表（仅 -4）：上一次 SQL 搜索输出的只读视图（手册 §7）
// 旧源 Lua搜索 sql 表家族：行/列/组号 1 起（与 res 的 0 起不同）。
// 输出由结果对象在上一轮 [搜索完成] 时整表换入；本表只在 -4 读，不写任何状态。
// ---------------------------------------------------------------------------
// 统计项英文键名：项号 1 起 = C 侧 分组统计项::* + 1（SQL/SQL输出.h，22 项只追加不改号）
constexpr const char *分组统计键名[] = {
    "itemCount",      "fileCount",       "dirCount",          "totalSize",
    "maxSize",        "minSize",         "emptyFileCount",    "maxSizeFileId",
    "minModTime",     "maxModTime",      "maxModTimeFileId",  "minCreateTime",
    "maxCreateTime",  "minAccessTime",   "maxAccessTime",     "maxScore",
    "minScore",       "totalScore",      "ratedCount",        "hiddenOrSystemCount",
    "reparseCount",   "compressedOrEncryptedCount",
};
constexpr std::size_t 分组统计键名数 = sizeof(分组统计键名) / sizeof(分组统计键名[0]);
static_assert(分组统计键名数 == 22, "分组统计键名必须与 SQL 分组统计项 22 项对齐");



char ASCII折叠(char 字符) {
    return (字符 >= 'A' && 字符 <= 'Z') ? static_cast<char>(字符 + 32) : 字符;
}

bool ASCII相等(std::string_view 甲, std::string_view 乙) {
    if (甲.size() != 乙.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 甲.size(); ++i) {
        if (ASCII折叠(甲[i]) != ASCII折叠(乙[i])) {
            return false;
        }
    }
    return true;
}

// 列参数：1 起整数序号 或 列名（ASCII 大小写不敏感）
bool 解析SQL列(lua_State *L, int 位置, const SQL::SQL输出列表 &输出, std::size_t &列号) {
    if (lua_isinteger(L, 位置)) {
        const lua_Integer 序号 = lua_tointeger(L, 位置);
        if (序号 < 1 || static_cast<std::size_t>(序号) > 输出.字段数组.size()) {
            return false;
        }
        列号 = static_cast<std::size_t>(序号 - 1);
        return true;
    }
    if (lua_isstring(L, 位置)) {
        const std::string_view 名(lua_tostring(L, 位置), static_cast<std::size_t>(lua_rawlen(L, 位置)));
        for (std::size_t 列 = 0; 列 < 输出.字段数组.size(); ++列) {
            if (ASCII相等(输出.字段数组[列], 名)) {
                列号 = 列;
                return true;
            }
        }
    }
    return false;
}

void 压SQL值(lua_State *L, const SQL::SQL字段值 &值) {
    if (const auto *文本 = std::get_if<std::string>(&值)) {
        lua_pushlstring(L, 文本->data(), 文本->size());
        return;
    }
    if (const auto *长整 = std::get_if<std::int64_t>(&值)) {
        lua_pushinteger(L, static_cast<lua_Integer>(*长整));
        return;
    }
    if (const auto *整数 = std::get_if<std::int32_t>(&值)) {
        lua_pushinteger(L, static_cast<lua_Integer>(*整数));
        return;
    }
    if (const auto *浮 = std::get_if<double>(&值)) {
        lua_pushnumber(L, static_cast<lua_Number>(*浮));
        return;
    }
    lua_pushnil(L);
}

// 列类型：按列式值实际类型判定（SQL执行.cpp:545-547 文本列推 string、其余推 int64）
// "unknown"=空列；"int"=只有 int32 占位值的列。
std::string_view 推断SQL列类型(const std::vector<SQL::SQL字段值> &列) {
    bool 有长整 = false;
    for (const SQL::SQL字段值 &值 : 列) {
        if (std::holds_alternative<std::string>(值)) {
            return "text";
        }
        if (std::holds_alternative<std::int64_t>(值)) {
            有长整 = true;
        }
        if (std::holds_alternative<double>(值)) {
            return "double";
        }
    }
    if (有长整) {
        return "int64";
    }
    if (!列.empty()) {
        return "int";
    }
    return "unknown";
}

std::size_t 取SQL行数(const SQL::SQL输出列表 &输出, bool 是否聚合) {
    std::size_t 行数 = 输出.字段值数组.empty() ? 0 : 输出.字段值数组[0].size();
    if (是否聚合) {
        行数 = std::max(行数, 输出.分组数组.size());
    }
    return 行数;
}

void 压组统计表(lua_State *L, const SQL::组统计容器 &统计) {
    lua_createtable(L, 0, static_cast<int>(分组统计键名数));
    for (std::size_t 项 = 0; 项 < 分组统计键名数; ++项) {
        const std::int64_t 值 = 项 < 统计.size() ? 统计[项] : 0;
        lua_pushinteger(L, static_cast<lua_Integer>(值));
        lua_setfield(L, -2, 分组统计键名[项]);
    }
}

int sql_fields(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    lua_newtable(L);
    if (!取结果对象(上下文, 对象)) {
        return 1;
    }
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        int 序号 = 0;
        for (const std::string &名 : 输出.字段数组) {
            lua_pushlstring(L, 名.data(), 名.size());
            lua_rawseti(L, -2, ++序号);
        }
    });
    return 1;
}

int sql_count(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    std::size_t 行数 = 0;
    if (取结果对象(上下文, 对象)) {
        const bool 是否聚合 = 对象->SQL_取是否聚合查询();
        对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) { 行数 = 取SQL行数(输出, 是否聚合); });
    }
    lua_pushinteger(L, static_cast<lua_Integer>(行数));
    return 1;
}

int sql_type(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象)) {
        lua_pushnil(L);
        return 1;
    }
    std::string_view 类型;
    bool 命中 = false;
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        std::size_t 列号 = 0;
        if (!解析SQL列(L, 1, 输出, 列号)) {
            return;
        }
        类型 = 推断SQL列类型(输出.字段值数组[列号]);
        命中 = true;
    });
    if (!命中) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, 类型.data(), 类型.size());
    return 1;
}

int sql_get(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象) || !lua_isinteger(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 行号 = lua_tointeger(L, 1);
    if (行号 < 1) {
        lua_pushnil(L);
        return 1;
    }
    bool 命中 = false;
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        std::size_t 列号 = 0;
        if (!解析SQL列(L, 2, 输出, 列号)) {
            return;
        }
        const std::vector<SQL::SQL字段值> &列 = 输出.字段值数组[列号];
        if (static_cast<std::size_t>(行号) > 列.size()) {
            return;
        }
        压SQL值(L, 列[static_cast<std::size_t>(行号 - 1)]);
        命中 = true;
    });
    if (!命中) {
        lua_pushnil(L);
    }
    return 1;
}

int sql_row(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象) || !lua_isinteger(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 行号 = lua_tointeger(L, 1);
    if (行号 < 1) {
        lua_pushnil(L);
        return 1;
    }
    bool 命中 = false;
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        const std::size_t 行 = static_cast<std::size_t>(行号 - 1);
        if (行 >= 取SQL行数(输出, false)) {
            return;
        }
        命中 = true;
        lua_createtable(L, 0, static_cast<int>(输出.字段数组.size()));
        for (std::size_t 列 = 0; 列 < 输出.字段数组.size(); ++列) {
            const std::vector<SQL::SQL字段值> &值列 = 输出.字段值数组[列];
            if (行 >= 值列.size()) {
                continue;
            }
            压SQL值(L, 值列[行]);
            lua_setfield(L, -2, 输出.字段数组[列].c_str());
        }
    });
    if (!命中) {
        lua_pushnil(L);
    }
    return 1;
}

int sql_sort(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    lua_newtable(L);
    if (!取结果对象(上下文, 对象)) {
        return 1;
    }
    std::vector<std::string> 列名;
    std::vector<bool> 倒序;
    对象->SQL排序_取排序信息(列名, 倒序);
    const std::size_t 数量 = std::min(列名.size(), 倒序.size());
    for (std::size_t i = 0; i < 数量; ++i) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, 列名[i].data(), 列名[i].size());
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, 倒序[i] ? 1 : 0);
        lua_setfield(L, -2, "desc");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int sql_error(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象)) {
        lua_pushnil(L);
        return 1;
    }
    const std::string 信息 = 对象->SQL_取错误信息();
    if (信息.empty()) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 3);
    lua_pushlstring(L, 信息.data(), 信息.size());
    lua_setfield(L, -2, "message");
    lua_pushinteger(L, static_cast<lua_Integer>(对象->SQL_取错误位置()));
    lua_setfield(L, -2, "pos");
    lua_pushinteger(L, static_cast<lua_Integer>(对象->SQL_取错误长度()));
    lua_setfield(L, -2, "len");
    return 1;
}

int sql_groupcount(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    std::size_t 数量 = 0;
    if (取结果对象(上下文, 对象)) {
        对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) { 数量 = 输出.分组数组.size(); });
    }
    lua_pushinteger(L, static_cast<lua_Integer>(数量));
    return 1;
}

int sql_group(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象) || !lua_isinteger(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 组号 = lua_tointeger(L, 1);
    if (组号 < 1) {
        lua_pushnil(L);
        return 1;
    }
    bool 命中 = false;
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        const std::size_t 位 = static_cast<std::size_t>(组号 - 1);
        if (位 >= 输出.分组数组.size()) {
            return;
        }
        const SQL::SQL聚合分组项 &组 = 输出.分组数组[位];
        命中 = true;
        lua_createtable(L, 0, 10);
        lua_pushinteger(L, static_cast<lua_Integer>(组.分组键整数));
        lua_setfield(L, -2, "keyint");
        const std::string_view 键文本 = 组.键文本视图();
        if (!键文本.empty()) {
            lua_pushlstring(L, 键文本.data(), 键文本.size());
            lua_setfield(L, -2, "keytext");
        }
        lua_pushinteger(L, static_cast<lua_Integer>(组.计数));
        lua_setfield(L, -2, "count");
        lua_pushinteger(L, static_cast<lua_Integer>(组.求和值));
        lua_setfield(L, -2, "sum");
        lua_pushinteger(L, static_cast<lua_Integer>(组.最小值));
        lua_setfield(L, -2, "min");
        lua_pushinteger(L, static_cast<lua_Integer>(组.最大值));
        lua_setfield(L, -2, "max");
        lua_createtable(L, static_cast<int>(组.聚合值数组.size()), 0);
        int 序 = 0;
        for (const std::int64_t 值 : 组.聚合值数组) {
            lua_pushinteger(L, static_cast<lua_Integer>(值));
            lua_rawseti(L, -2, ++序);
        }
        lua_setfield(L, -2, "agg");
        lua_pushinteger(L, static_cast<lua_Integer>(组.去重文本集合.size()));
        lua_setfield(L, -2, "distincttext");
        lua_pushinteger(L, static_cast<lua_Integer>(组.去重整数集合.size()));
        lua_setfield(L, -2, "distinctint");
        压组统计表(L, 组.组统计);
        lua_setfield(L, -2, "stats");
    });
    if (!命中) {
        lua_pushnil(L);
    }
    return 1;
}

int sql_members(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    // G-19 / 旧源 Lua搜索:6335-6340：组号/上限用 取栈整数EX 宽松转换（数字串/小数
    // 经 lua_tointeger 可转，缺省落 0），不用 lua_isinteger 严格门槛。
    if (!取结果对象(上下文, 对象)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 组号 = lua_tointeger(L, 1);
    if (组号 < 1) {
        lua_pushnil(L);
        return 1;
    }
    std::size_t 上限 = 65536;  // 旧源缺省上限：防巨组一次铺满栈/表
    const lua_Integer 参 = lua_tointeger(L, 2);
    // P2-38 / Lua搜索：0 表示缺省，仍取 65536；仅正数才覆盖上限。
    if (参 > 0) {
        上限 = static_cast<std::size_t>(参);
    }
    bool 命中 = false;
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        const std::size_t 位 = static_cast<std::size_t>(组号 - 1);
        if (位 >= 输出.分组数组.size()) {
            return;
        }
        命中 = true;
        const SQL::SQL聚合分组项 &组 = 输出.分组数组[位];
        const std::size_t 数量 = std::min(组.组成员数(), 上限);
        lua_createtable(L, static_cast<int>(数量), 0);
        int 序号 = 0;
        for (std::size_t i = 0; i < 数量; ++i) {
            const std::int32_t ID = 组.组成员ID(i);
            // 旧源 Lua搜索:6357-6360：组成员 ID<=-1（墓碑/越界）跳过并压缩序号（同 res_getall）
            if (ID <= -1) {
                continue;
            }
            lua_pushinteger(L, static_cast<lua_Integer>(ID));
            lua_rawseti(L, -2, ++序号);
        }
    });
    if (!命中) {
        lua_pushnil(L);
    }
    return 1;
}

int sql_groupstatcount(lua_State *L) {
    lua_pushinteger(L, static_cast<lua_Integer>(分组统计键名数));
    return 1;
}

int sql_groupstatname(lua_State *L) {
    if (!lua_isinteger(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 项号 = lua_tointeger(L, 1);
    if (项号 < 1 || static_cast<std::size_t>(项号) > 分组统计键名数) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, 分组统计键名[static_cast<std::size_t>(项号 - 1)]);
    return 1;
}

int sql_groupstat(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象) || !lua_isinteger(L, 1) || !lua_isinteger(L, 2)) {
        lua_pushnil(L);
        return 1;
    }
    const lua_Integer 组号 = lua_tointeger(L, 1);
    const lua_Integer 项号 = lua_tointeger(L, 2);
    if (组号 < 1 || 项号 < 1 || static_cast<std::size_t>(项号) > 分组统计键名数) {
        lua_pushnil(L);
        return 1;
    }
    bool 命中 = false;
    std::int64_t 值 = 0;
    对象->SQL_只读输出([&](const SQL::SQL输出列表 &输出) {
        const std::size_t 位 = static_cast<std::size_t>(组号 - 1);
        if (位 >= 输出.分组数组.size()) {
            return;
        }
        const SQL::组统计容器 &统计 = 输出.分组数组[位].组统计;
        const std::size_t 项 = static_cast<std::size_t>(项号 - 1);
        if (项 >= 统计.size()) {
            return;
        }
        命中 = true;
        值 = 统计[项];
    });
    if (!命中) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(值));
    return 1;
}

int sql_groupstatenabled(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || !lua_isinteger(L, 1)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const lua_Integer 项号 = lua_tointeger(L, 1);
    if (项号 < 1 || static_cast<std::size_t>(项号) > 分组统计键名数) {
        lua_pushboolean(L, 0);
        return 1;
    }
    // 可选字段只有"文件评分"一类（项号 16..19 = 最高/最低/总和/已评分数）；
    // 大小/时间/属性是内建字段恒开（旧源 groupstatenabled 口径）。
    bool 可用 = true;
    if (项号 >= 16 && 项号 <= 19) {
        可用 = 上下文->环境 != nullptr && 上下文->环境->文件评分字段开启;
    }
    lua_pushboolean(L, 可用 ? 1 : 0);
    return 1;
}

// ---------------------------------------------------------------------------
// output 表（-3/-4 均装配）：按文件 ID 挂自定义统计列（手册附录 :679-722）
// 旧源 Lua搜索:4063-4362 output_* 家族；存储/并发口径见 结果/Lua统计列.*。
// 建列只在 -3 脚本顶层（当前ID=-1）；-4 单线程不限。文本列走结果对象共享字典。
// ---------------------------------------------------------------------------
int output_报错(lua_State *L, const char *信息) {
    return luaL_error(L, "%s", 信息);
}

bool 取输出列(lua_State *L, 结果::搜索结果集 *对象, int &列索引) {
    if (!lua_isinteger(L, 1)) {
        output_报错(L, "output: 第1参要 GetKeyIndex 返回的列索引");
        return false;
    }
    const lua_Integer 索引 = lua_tointeger(L, 1);
    if (对象->Lua_取列类型(static_cast<int>(索引)) < 0) {
        output_报错(L, "output: 列索引无效(这列没建过, 先 GetKeyIndex)");
        return false;
    }
    列索引 = static_cast<int>(索引);
    return true;
}

// 栈位 <= 0 或该位置缺参 = 省略 ID，取本线程当前绑定文件（旧源 output_取ID参数）
bool 取输出ID(lua_State *L, Lua上下文 *上下文, int 栈位, std::int64_t &ID) {
    if (栈位 <= 0 || 栈位 > lua_gettop(L)) {
        if (上下文->当前ID < 0) {
            return false;
        }
        ID = 上下文->当前ID;
        return true;
    }
    if (!lua_isinteger(L, 栈位)) {
        return false;
    }
    ID = static_cast<std::int64_t>(lua_tointeger(L, 栈位));
    return true;
}

int output_建列(lua_State *L, std::int32_t 列类型) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象)) {
        return output_报错(L, "output: 本脚本未绑定搜索上下文/结果对象");
    }
    // -3 建列会让共享列数组扩容搬迁，并行评估期扩容会撞上其它线程正在写的行；
    // 顶层执行时当前ID 还是未绑定的 -1。 -4 不设这道闸（单线程，db.get/f 重绑是正常的）。
    if (!上下文->执行模式 && 上下文->当前ID != -1) {
        return output_报错(L,
                           "output: 建列只能放脚本顶层(local k = output.GetKeyIndex(...))"
                           "——现在是逐文件评估期, 建列扩容会撞上其它线程正在写的行; "
                           "表达式模式没有顶层可写, 请改高级模式");
    }
    if (lua_gettop(L) < 1 || lua_type(L, 1) != LUA_TSTRING) {
        return output_报错(L, "output.GetKeyIndex(名): 名要字符串");
    }
    const std::string_view 主键(lua_tostring(L, 1), static_cast<std::size_t>(lua_rawlen(L, 1)));
    const std::size_t 槽数 = 上下文->环境->库 != nullptr ? 上下文->环境->库->槽数() : 0;
    const int 索引 = 对象->Lua_建输出列(主键, 列类型, 槽数);
    if (索引 < 0) {
        return output_报错(L, "output: 建列失败(名为空, 或列数超上限)");
    }
    lua_pushinteger(L, static_cast<lua_Integer>(索引));
    return 1;
}

int output_GetKeyIndex(lua_State *L) { return output_建列(L, 结果::Lua统计列集合::列_数值); }

int output_GetTextKeyIndex(lua_State *L) { return output_建列(L, 结果::Lua统计列集合::列_文本); }

int output_SetValue(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象)) {
        return output_报错(L, "output: 本脚本未绑定搜索上下文/结果对象");
    }
    const int 参数数 = lua_gettop(L);
    if (参数数 < 2) {
        return output_报错(L, "output.SetValue(列, [ID,] 值): 参数不足");
    }
    int 列索引 = -1;
    if (!取输出列(L, 对象, 列索引)) {
        return 0;  // 报错已抛
    }
    std::int64_t ID = -1;
    if (!取输出ID(L, 上下文, 参数数 >= 3 ? 2 : 0, ID)) {
        return output_报错(L, "output.SetValue: ID 要整数(或不传=当前文件), 且本文件须已绑定");
    }
    const int 值栈位 = 参数数 >= 3 ? 3 : 2;
    std::int64_t 统计值 = 0;
    if (对象->Lua_取列类型(列索引) == 结果::Lua统计列集合::列_文本) {
        if (lua_type(L, 值栈位) != LUA_TSTRING) {
            return output_报错(L, "output.SetValue: 这列是 GetTextKeyIndex 建的文本列, 值要字符串");
        }
        const std::string_view 文本(lua_tostring(L, 值栈位),
                                    static_cast<std::size_t>(lua_rawlen(L, 值栈位)));
        // 逐文件写同一个标签是常态：命中每 VM 缓存就不进共享字典、不拿锁
        if (上下文->输出上次文本号 == -1 || 上下文->输出上次文本 != 文本) {
            上下文->输出上次文本.assign(文本);
            上下文->输出上次文本号 = 对象->Lua_文本入号(文本);
        }
        统计值 = 上下文->输出上次文本号;
    } else {
        if (!lua_isinteger(L, 值栈位)) {
            return output_报错(L,
                               "output.SetValue: 数值列只收整数(小数请自行放大取整; "
                               "要存字符串就用 GetTextKeyIndex 建列)");
        }
        统计值 = static_cast<std::int64_t>(lua_tointeger(L, 值栈位));
    }
    lua_pushboolean(L, 对象->Lua_置统计值(列索引, ID, 统计值) ? 1 : 0);
    return 1;
}

int output_GetValue(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象)) {
        return output_报错(L, "output: 本脚本未绑定搜索上下文/结果对象");
    }
    int 列索引 = -1;
    if (!取输出列(L, 对象, 列索引)) {
        return 0;
    }
    std::int64_t ID = -1;
    if (!取输出ID(L, 上下文, 2, ID)) {
        return output_报错(L, "output.GetValue(列, ID): ID 要整数, 且本文件须已绑定");
    }
    std::int64_t 统计值 = 0;
    if (!对象->Lua_取统计值(列索引, ID, 统计值)) {
        lua_pushnil(L);  // 从没写过才是 nil；写过且值为 0 会走下面压 0
        return 1;
    }
    if (对象->Lua_取列类型(列索引) == 结果::Lua统计列集合::列_文本) {
        std::string 文本;
        if (!对象->Lua_取文本(统计值, 文本)) {
            lua_pushnil(L);
            return 1;
        }
        lua_pushlstring(L, 文本.data(), 文本.size());
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(统计值));
    return 1;
}

int output_AddValue(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    结果::搜索结果集 *对象 = nullptr;
    if (!取结果对象(上下文, 对象)) {
        return output_报错(L, "output: 本脚本未绑定搜索上下文/结果对象");
    }
    const int 参数数 = lua_gettop(L);
    if (参数数 < 2) {
        return output_报错(L, "output.AddValue(列, [ID,] 增量): 参数不足");
    }
    int 列索引 = -1;
    if (!取输出列(L, 对象, 列索引)) {
        return 0;
    }
    if (对象->Lua_取列类型(列索引) == 结果::Lua统计列集合::列_文本) {
        return output_报错(L, "output.AddValue: 文本列不能累加, 请用 GetKeyIndex 建的数值列");
    }
    std::int64_t ID = -1;
    if (!取输出ID(L, 上下文, 参数数 >= 3 ? 2 : 0, ID)) {
        return output_报错(L, "output.AddValue: ID 要整数(或不传=当前文件), 且本文件须已绑定");
    }
    const int 增量栈位 = 参数数 >= 3 ? 3 : 2;
    if (!lua_isinteger(L, 增量栈位)) {
        return output_报错(L, "output.AddValue: 增量要整数");
    }
    std::int64_t 新值 = 0;
    const bool 已加 = 对象->Lua_加统计值(列索引, ID,
                                          static_cast<std::int64_t>(lua_tointeger(L, 增量栈位)),
                                          新值);
    lua_pushinteger(L, static_cast<lua_Integer>(新值));
    lua_pushboolean(L, 已加 ? 1 : 0);  // 成功标记单给一个返回值：累加结果本身可能是任意整数
    return 2;
}

void 注册SQL结果表(lua_State *L) {
    static const luaL_Reg sql函数[] = {
        {"fields", sql_fields},
        {"count", sql_count},
        {"type", sql_type},
        {"get", sql_get},
        {"row", sql_row},
        {"sort", sql_sort},
        {"error", sql_error},
        {"groupcount", sql_groupcount},
        {"group", sql_group},
        {"members", sql_members},
        {"groupstatcount", sql_groupstatcount},
        {"groupstatname", sql_groupstatname},
        {"groupstat", sql_groupstat},
        {"groupstatenabled", sql_groupstatenabled},
        {nullptr, nullptr},
    };
    lua_newtable(L);
    luaL_setfuncs(L, sql函数, 0);
    lua_setglobal(L, "sql");
}

void 注册输出表(lua_State *L) {
    static const luaL_Reg output函数[] = {
        {"GetKeyIndex", output_GetKeyIndex},
        {"GetTextKeyIndex", output_GetTextKeyIndex},
        {"SetValue", output_SetValue},
        {"GetValue", output_GetValue},
        {"AddValue", output_AddValue},
        {nullptr, nullptr},
    };
    lua_newtable(L);
    luaL_setfuncs(L, output函数, 0);
    lua_setglobal(L, "output");
}

}  // namespace 迅捷搜::Lua脚本
