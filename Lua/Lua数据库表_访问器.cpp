// Lua/Lua数据库表_访问器.cpp
// db 表 -3 只读访问器；-4 遍历/重绑/子树检索见 Lua数据库表_遍历.cpp。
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
// ---------------------------------------------------------------------------
// db 表：按 ID 只读访问器（-3/-4 共用）
// ---------------------------------------------------------------------------
int db_文本访问器(lua_State *L, int 字段) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        上下文->环境->名字池 == nullptr || !取ID参数(L, 1, ID)) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    const 存储::名字池 &名字 = *上下文->环境->名字池;
    const int 模式 = 取模式参数(L, 2);
    if (!有效行(库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    std::string_view 文本;
    switch (字段) {
        case 0:
            if (!取名(库, 名字, ID, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 文本, 模式);
        case 1: {  // path
            if (上下文->环境->根表 == nullptr) {
                lua_pushnil(L);
                return 1;
            }
            std::string 路径;
            if (!索引::取文件完整路径(库, 名字, ID, 路径)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 路径, 模式);
        }
        case 2: {  // alias
            if (上下文->环境->别名表 == nullptr) {
                lua_pushnil(L);
                return 1;
            }
            std::int32_t 槽 = -1;
            if (!上下文->环境->别名表->取(ID, 槽) || 槽 < 0 ||
                !名字.是否有效(static_cast<std::size_t>(槽))) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 名字.取文本(static_cast<std::size_t>(槽)), 模式);
        }
        case 3: {  // ext：无后缀为空串
            if (!取名(库, 名字, ID, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 取后缀(文本), 模式);
        }
        case 4: {  // parentname
            const std::int32_t 父 = 库.取父索引(ID);
            if (父 < 0 || !有效行(库, 父) || !取名(库, 名字, 父, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 文本, 模式);
        }
        case 5: {  // rootname
            const std::int32_t 根 = 取根ID(库, ID);
            if (根 < 0 || !取名(库, 名字, 根, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 文本, 模式);
        }
        case 6: {  // driveletter
            const char 盘符 = 取盘符字母(*上下文, ID);
            if (盘符 == '\0') {
                lua_pushnil(L);
                return 1;
            }
            char 缓冲[2] = {盘符, '\0'};
            return 压文本(L, std::string_view(缓冲, 1), 模式);
        }
        case 7: {  // filetype
            if (上下文->环境->筛选器 == nullptr) {
                lua_pushnil(L);
                return 1;
            }
            const std::uint8_t 类型 =
                static_cast<std::uint8_t>(库.取文件类型(ID));
            const std::string 类型名 = 上下文->环境->筛选器->取类型名称(类型);
            if (类型名.empty()) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 类型名, 模式);
        }
        default:
            lua_pushnil(L);
            return 1;
    }
}

#define XJS_DB文本(名称, 字段号)                          \
    static int 名称(lua_State *L) { return db_文本访问器(L, 字段号); }

XJS_DB文本(db_name, 0)
XJS_DB文本(db_path, 1)
XJS_DB文本(db_alias, 2)
XJS_DB文本(db_ext, 3)
XJS_DB文本(db_parentname, 4)
XJS_DB文本(db_rootname, 5)
XJS_DB文本(db_driveletter, 6)
XJS_DB文本(db_filetype, 7)
#undef XJS_DB文本

int db_数字访问器(lua_State *L, int 字段) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID)) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    if (!有效行(库, ID)) {
        // P2-38：db.depth(无效ID) 压 0；其它数字访问器维持 nil。
        if (字段 == 8) {
            lua_pushinteger(L, 0);
        } else {
            lua_pushnil(L);
        }
        return 1;
    }
    std::int64_t 值 = 0;
    switch (字段) {
        case 0:
            值 = 库.取文件大小(ID);  // 缓存偏移直读，免每行字符串哈希查表
            break;
        case 1:
            值 = 工具::数据库时间戳到毫秒(库.取修改时间(ID));
            break;
        case 2:
            值 = 工具::数据库时间戳到毫秒(库.取创建时间(ID));
            break;
        case 3:
            值 = 工具::数据库时间戳到毫秒(库.取访问时间(ID));
            break;
        case 4:
            值 = static_cast<std::int64_t>(存储::还原文件属性(static_cast<std::uint16_t>(库.取文件属性(ID))));
            break;
        case 5:
            if (!上下文->环境->文件评分字段开启) {
                lua_pushnil(L);
                return 1;
            }
            值 = 库.取文件评分(ID);
            break;
        case 6:
            值 = 库.取文件编号(ID);
            break;
        case 7: {  // parentid
            const std::int32_t 父 = 库.取父索引(ID);
            if (父 < 0) {
                lua_pushnil(L);
                return 1;
            }
            return 压ID(L, 父);
        }
        case 8:  // depth（无效 ID 已在上方返回 nil，这里恒有效）
            return 压ID(L, 取深度(库, ID));
        case 9:  // childcount
            return 压ID(L, 子项计数(*上下文, ID));
        default:
            lua_pushnil(L);
            return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(值));
    return 1;
}

#define XJS_DB数字(名称, 字段号)                          \
    static int 名称(lua_State *L) { return db_数字访问器(L, 字段号); }

XJS_DB数字(db_size, 0)
XJS_DB数字(db_mtime, 1)
XJS_DB数字(db_ctime, 2)
XJS_DB数字(db_atime, 3)
XJS_DB数字(db_attr, 4)
XJS_DB数字(db_rating, 5)
XJS_DB数字(db_frn, 6)
XJS_DB数字(db_parentid, 7)
XJS_DB数字(db_depth, 8)
XJS_DB数字(db_childcount, 9)
#undef XJS_DB数字

int db_isdir(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushboolean(L, 上下文->环境->库->是否目录(ID) ? 1 : 0);
    return 1;
}

int db_children(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    推子项表(L, *上下文, ID);
    return 1;
}

int db_match(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (!lua_isstring(L, 2)) {
        // 旧源 Lua搜索:4593（数字会被 lua_tolstring 转文本，只有布尔/表/nil 才触发）
        return luaL_error(L, "db.match(id, 模式[, 目标]): 模式必须是文本");
    }
    std::size_t 模式长度 = 0;
    const char *模式指针 = lua_tolstring(L, 2, &模式长度);
    if (模式长度 == 0) {
        return luaL_error(L, "db.match(id, 模式[, 目标]): 模式不能为空");  // 旧源 :4598
    }
    const std::string 模式(模式指针, 模式长度);
    std::string 目标("fullname");
    if (!lua_isnoneornil(L, 3)) {
        if (!lua_isstring(L, 3)) {
            return luaL_error(L, "db.match: 目标名必须是文本");
        }
        std::size_t 目标长 = 0;
        const char *目标指针 = lua_tolstring(L, 3, &目标长);
        std::string 原名(目标指针, 目标长);
        // P1-27 旧源 Lua搜索:1198-1219：目标名 ASCII 大小写不敏感 + 别名。
        std::string 小写;
        小写.reserve(原名.size());
        for (char 字符 : 原名) {
            小写.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(字符))));
        }
        // P1-27/G-10 旧源 Lua搜索:1203-1216 匹配目标解析：fname 别名 fullname(1)、
        // fullpath 别名 path(3)，不能错位到 name/fullname。
        if (小写 == "name") {
            目标 = "name";
        } else if (小写 == "fullname" || 小写 == "fname") {
            目标 = "fullname";
        } else if (小写 == "ext" || 小写 == "extension") {
            目标 = "ext";
        } else if (小写 == "path" || 小写 == "fullpath") {
            目标 = "path";
        } else {
            return luaL_error(L,
                             "db.match(id, 模式[, 目标]): 未知目标 \"%s\" (支持 name/fullname/ext/path)",
                             原名.c_str());
        }
    }
    // P1-27 旧源 :4618-4643：先编译/查缓存（坏模式每次都暴露），再校验 ID。
    int 错误码 = 0;
    std::size_t 出错位置 = 0;
    匹配::正则搜索结果 *结果槽 = nullptr;
    const 匹配::正则引擎 *引擎 =
        取正则引擎(*上下文, 模式, 错误码, &出错位置, &结果槽);
    if (引擎 == nullptr) {
        // 旧源 Lua搜索:4643 文案逐字：原因 + 出错位置 + 模式
        return luaL_error(L, "db.match: 正则表达式无效 (%s), 位置 %llu: %s",
                          匹配::取匹配失败原因(错误码),
                          static_cast<unsigned long long>(出错位置), 模式.c_str());
    }
    // ID 整数门槛：小数/文本/越界整数不得经取整落到合法 ID（0 是 C 盘根）。
    // 取ID参数 含 int32 范围检查；旧实现仅 lua_isinteger，2^32 截断成 0 → 有效行恒真。
    std::int32_t ID = 0;
    if (!取ID参数(L, 1, ID)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    const 存储::名字池 *名字池 = 上下文->环境->名字池;
    if (!有效行(库, ID) || 名字池 == nullptr) {
        lua_pushboolean(L, 0);
        return 1;
    }
    std::string 路径;
    std::string_view 文本;
    if (目标 == "path") {
        if (上下文->环境->根表 == nullptr ||
            !索引::取文件完整路径(库, *名字池, ID, 路径)) {
            lua_pushboolean(L, 0);
            return 1;
        }
        文本 = 路径;
    } else {
        if (!取名(库, *名字池, ID, 文本)) {
            lua_pushboolean(L, 0);
            return 1;
        }
        std::string_view 切片 = 文本;
        if (目标 == "name") {
            切片 = 取主名(文本);
        } else if (目标 == "ext") {
            切片 = 取后缀(文本);
        }
        lua_pushboolean(L, 引擎->匹配(切片, 0, 匹配::正则匹配选项_禁用UTF检查, 结果槽) >= 0 ? 1 : 0);
        return 1;
    }
    lua_pushboolean(L, 引擎->匹配(文本, 0, 匹配::正则匹配选项_禁用UTF检查, 结果槽) >= 0 ? 1 : 0);
    return 1;
}

int db_idbypath(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        上下文->环境->名字池 == nullptr || 上下文->环境->根表 == nullptr ||
        上下文->环境->子链 == nullptr || !lua_isstring(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    std::size_t 长度 = 0;
    const char *路径 = lua_tolstring(L, 1, &长度);
    const std::int32_t ID = 索引::取文件路径ID(*上下文->环境->库, *上下文->环境->名字池,
                                              *上下文->环境->根表, *上下文->环境->子链,
                                              std::string_view(路径, 长度));
    if (ID < 0) {
        lua_pushnil(L);
        return 1;
    }
    return 压ID(L, ID);
}

int db_roots(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    lua_newtable(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->根表 == nullptr) {
        return 1;
    }
    const auto &数组 = 上下文->环境->根表->数组();
    int 序号 = 0;
    for (const std::int32_t ID : 数组) {
        lua_pushinteger(L, static_cast<lua_Integer>(ID));
        lua_rawseti(L, -2, ++序号);
    }
    return 1;
}

int db_pathids(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    std::vector<std::int32_t> 链;
    链.push_back(ID);
    std::int32_t 当前 = ID;
    for (int 层 = 0; 层 < 256; ++层) {
        const std::int32_t 父 = 库.取父索引(当前);
        if (父 < 0 || !有效行(库, 父)) {
            break;  // 断链：返回已收集部分
        }
        链.push_back(父);
        当前 = 父;
    }
    lua_newtable(L);
    int 序号 = 0;
    for (auto 迭代 = 链.rbegin(); 迭代 != 链.rend(); ++迭代) {  // [1]=盘符根 … [#n]=自身
        lua_pushinteger(L, static_cast<lua_Integer>(*迭代));
        lua_rawseti(L, -2, ++序号);
    }
    return 1;
}

int db_isbroken(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    std::int32_t 当前 = ID;
    for (int 层 = 0; 层 < 256; ++层) {
        const std::int32_t 父 = 库.取父索引(当前);
        if (父 == -1) {
            lua_pushboolean(L, 0);
            return 1;
        }
        if (父 < 0 || !有效行(库, 父)) {
            lua_pushboolean(L, 1);
            return 1;
        }
        当前 = 父;
    }
    lua_pushboolean(L, 1);
    return 1;
}

int db_pathdepth(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t 目录ID = 0;
    std::int32_t 文件ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, 目录ID) || !取ID参数(L, 2, 文件ID)) {
        lua_pushinteger(L, -1);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(相对层数(*上下文->环境->库, 目录ID, 文件ID)));
    return 1;
}

int db_under(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    std::int32_t 目录ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !取ID参数(L, 2, 目录ID)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, 是否在子树下(*上下文->环境->库, ID, 目录ID) ? 1 : 0);
    return 1;
}

int db_driveid(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    const std::int32_t 根 = 取根ID(*上下文->环境->库, ID);
    if (根 < 0) {
        lua_pushnil(L);
        return 1;
    }
    return 压ID(L, 根);
}

int db_drivetype(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, ID) || !有效行(*上下文->环境->库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    const char 盘符 = 取盘符字母(*上下文, ID);
    const int 类型 = 盘符 != '\0' ? 取盘类型(*上下文, 盘符) : 0;
    if (类型 == 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(类型));
    return 1;
}

int db_drives(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    lua_newtable(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->根表 == nullptr ||
        上下文->环境->名字池 == nullptr) {
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    int 序号 = 0;
    for (const std::int32_t 根 : 上下文->环境->根表->数组()) {
        std::string_view 名;
        const int 类型 = 取名(库, *上下文->环境->名字池, 根, 名) && !名.empty()
                             ? 取盘类型(*上下文, 名.front())
                             : 0;
        lua_newtable(L);
        lua_pushinteger(L, static_cast<lua_Integer>(根));
        lua_setfield(L, -2, "id");
        if (!名.empty()) {
            char 盘符[2] = {名.front(), '\0'};
            lua_pushstring(L, 盘符);
            lua_setfield(L, -2, "letter");
        }
        // P2-38：type=0 也压数字 0，不压 nil。
        lua_pushinteger(L, static_cast<lua_Integer>(类型));
        lua_setfield(L, -2, "type");
        lua_rawseti(L, -2, ++序号);
    }
    return 1;
}


int db_md5(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || !取ID参数(L, 1, ID)) {
        lua_pushnil(L);
        return 1;
    }
    return 推文件MD5(L, *上下文, ID);
}
}  // namespace

void 注册数据库基础函数(lua_State *L) {
    static const luaL_Reg 函数表[] = {
        {"name", db_name},
        {"path", db_path},
        {"isdir", db_isdir},
        {"size", db_size},
        {"mtime", db_mtime},
        {"ctime", db_ctime},
        {"atime", db_atime},
        {"parentid", db_parentid},
        {"alias", db_alias},
        {"filetype", db_filetype},
        {"rating", db_rating},
        {"attr", db_attr},
        {"frn", db_frn},
        {"childcount", db_childcount},
        {"match", db_match},
        {"children", db_children},
        {"idbypath", db_idbypath},
        {"roots", db_roots},
        {"pathids", db_pathids},
        {"driveid", db_driveid},
        {"driveletter", db_driveletter},
        {"isbroken", db_isbroken},
        {"pathdepth", db_pathdepth},
        {"ext", db_ext},
        {"parentname", db_parentname},
        {"depth", db_depth},
        {"rootname", db_rootname},
        {"under", db_under},
        {"drivetype", db_drivetype},
        {"drives", db_drives},
        {"md5", db_md5},
        {nullptr, nullptr},
    };
    luaL_setfuncs(L, 函数表, 0);
}

}  // namespace 迅捷搜::Lua脚本

