// Lua/Lua文件表.cpp
// f 表（-3/-4 同名同义）：绑定文件的只读视图与派生快捷方法。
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
// f 表
// ---------------------------------------------------------------------------
int f_文本访问器(lua_State *L, int 字段) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        上下文->环境->名字池 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    const 存储::名字池 &名字 = *上下文->环境->名字池;
    const std::int32_t ID = 上下文->当前ID;
    const int 模式 = 取模式参数(L, 1);
    if (!有效行(库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    std::string_view 文本;
    switch (字段) {
        case 0:  // fname
            if (!取名(库, 名字, ID, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 文本, 模式);
        case 1: {  // ext
            if (!取名(库, 名字, ID, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 取后缀(文本), 模式);
        }
        case 2: {  // fpath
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
        case 3: {  // parentname
            const std::int32_t 父 = 库.取父索引(ID);
            if (父 < 0 || !有效行(库, 父) || !取名(库, 名字, 父, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 文本, 模式);
        }
        case 4: {  // rootname
            const std::int32_t 根 = 取根ID(库, ID);
            if (根 < 0 || !取名(库, 名字, 根, 文本)) {
                lua_pushnil(L);
                return 1;
            }
            return 压文本(L, 文本, 模式);
        }
        case 5: {  // alias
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
        case 6: {  // filetype：类型名表由结果对象绑定的用户可自定义 文件筛选器 提供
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
        case 7: {  // driveletter
            const char 盘符 = 取盘符字母(*上下文, ID);
            if (盘符 == '\0') {
                lua_pushnil(L);
                return 1;
            }
            char 文本缓冲[2] = {盘符, '\0'};
            return 压文本(L, std::string_view(文本缓冲, 1), 模式);
        }
        default:
            lua_pushnil(L);
            return 1;
    }
}

#define XJS_F文本(名称, 字段号)                          \
    static int 名称(lua_State *L) { return f_文本访问器(L, 字段号); }

XJS_F文本(f_fname, 0)
XJS_F文本(f_ext, 1)
XJS_F文本(f_fpath, 2)
XJS_F文本(f_parentname, 3)
XJS_F文本(f_rootname, 4)
XJS_F文本(f_alias, 5)
XJS_F文本(f_filetype, 6)
XJS_F文本(f_driveletter, 7)
#undef XJS_F文本

int f_数字访问器(lua_State *L, int 字段) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    const std::int32_t ID = 上下文->当前ID;
    if (!有效行(库, ID)) {
        lua_pushnil(L);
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
        default:
            lua_pushnil(L);
            return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(值));
    return 1;
}

#define XJS_F数字(名称, 字段号)                          \
    static int 名称(lua_State *L) { return f_数字访问器(L, 字段号); }

XJS_F数字(f_size, 0)
XJS_F数字(f_mtime, 1)
XJS_F数字(f_ctime, 2)
XJS_F数字(f_atime, 3)
XJS_F数字(f_attr, 4)
XJS_F数字(f_rating, 5)
XJS_F数字(f_frn, 6)
#undef XJS_F数字

int f_isdir(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !有效行(*上下文->环境->库, 上下文->当前ID)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, 上下文->环境->库->是否目录(上下文->当前ID) ? 1 : 0);
    return 1;
}

int f_attr派生(lua_State *L, std::uint32_t 掩码) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !有效行(*上下文->环境->库, 上下文->当前ID)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const std::uint32_t 属性 =
        存储::还原文件属性(static_cast<std::uint16_t>(上下文->环境->库->取文件属性(上下文->当前ID)));
    lua_pushboolean(L, (属性 & 掩码) != 0 ? 1 : 0);
    return 1;
}

int f_ishidden(lua_State *L) { return f_attr派生(L, 0x00000002u); }   // FILE_ATTRIBUTE_HIDDEN
int f_isreadonly(lua_State *L) { return f_attr派生(L, 0x00000001u); }  // FILE_ATTRIBUTE_READONLY
int f_issystem(lua_State *L) { return f_attr派生(L, 0x00000004u); }    // FILE_ATTRIBUTE_SYSTEM

int f_id(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    lua_pushinteger(L, 上下文 != nullptr ? static_cast<lua_Integer>(上下文->当前ID) : 0);
    return 1;
}

int f_parentid(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !有效行(*上下文->环境->库, 上下文->当前ID)) {
        lua_pushnil(L);
        return 1;
    }
    const std::int32_t 父 = 上下文->环境->库->取父索引(上下文->当前ID);
    if (父 < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, static_cast<lua_Integer>(父));
    }
    return 1;
}

int f_depth(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        lua_pushinteger(L, 0);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(取深度(*上下文->环境->库, 上下文->当前ID)));
    return 1;
}

int f_childcount(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !有效行(*上下文->环境->库, 上下文->当前ID)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(子项计数(*上下文, 上下文->当前ID)));
    return 1;
}

int f_children(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !有效行(*上下文->环境->库, 上下文->当前ID)) {
        lua_pushnil(L);
        return 1;
    }
    推子项表(L, *上下文, 上下文->当前ID);
    return 1;
}

int f_index(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    lua_pushinteger(L, 上下文 != nullptr ? static_cast<lua_Integer>(上下文->当前索引) : 0);
    return 1;
}

int f_total(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    lua_pushinteger(L, 上下文 != nullptr ? static_cast<lua_Integer>(上下文->当前总数) : 0);
    return 1;
}

int f_anyparentname(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        上下文->环境->名字池 == nullptr || !lua_isstring(L, 1)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const 存储::数据库内存 &库 = *上下文->环境->库;
    const 存储::名字池 &名字 = *上下文->环境->名字池;
    std::size_t 长度 = 0;
    const char *目标 = lua_tolstring(L, 1, &长度);
    const std::string_view 关键词(目标, 长度);
    if (关键词.empty()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    std::int32_t 当前 = 上下文->当前ID;
    for (int 层 = 0; 层 < 256; ++层) {
        if (!有效行(库, 当前)) {
            break;
        }
        const std::int32_t 父 = 库.取父索引(当前);
        if (父 < 0 || !有效行(库, 父)) {
            break;
        }
        std::string_view 名;
        if (取名(库, 名字, 父, 名) && ASCII包含(名, 关键词)) {
            lua_pushboolean(L, 1);
            return 1;
        }
        当前 = 父;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int f_time(lua_State *L) {
    if (!lua_isstring(L, 1)) {
        return luaL_error(L, "f.time: 需要时间文本");
    }
    std::size_t 长度 = 0;
    const char *文本 = lua_tolstring(L, 1, &长度);
    std::int64_t 毫秒 = 0;
    if (!解析时间文本(std::string_view(文本, 长度), 毫秒)) {
        return luaL_error(L, "f.time: 时间格式错误（应为 \"yyyy-MM-dd hh:mm:ss\"）");
    }
    lua_pushinteger(L, static_cast<lua_Integer>(毫秒));
    return 1;
}

// P2-38：旧源 取栈整数EX —— 数字/数字字符串/布尔都宽松接受，非数字返回假。
bool 取栈整数EX(lua_State *L, int 索引, lua_Integer &出) {
    if (lua_isinteger(L, 索引)) {
        出 = lua_tointeger(L, 索引);
        return true;
    }
    if (lua_isnumber(L, 索引)) {
        出 = static_cast<lua_Integer>(lua_tonumber(L, 索引));
        return true;
    }
    if (lua_isboolean(L, 索引)) {
        出 = lua_toboolean(L, 索引) != 0 ? 1 : 0;
        return true;
    }
    if (lua_isstring(L, 索引)) {
        std::size_t 长度 = 0;
        const char *文本 = lua_tolstring(L, 索引, &长度);
        if (文本 == nullptr || 长度 == 0) return false;
        std::string 缓冲(文本, 长度);
        char *尾 = nullptr;
        const long long 值 = std::strtoll(缓冲.c_str(), &尾, 10);
        if (尾 == 缓冲.c_str()) return false;
        while (尾 != nullptr && *尾 != '\0' && std::isspace(static_cast<unsigned char>(*尾)) != 0) ++尾;
        if (尾 != nullptr && *尾 != '\0') return false;
        出 = static_cast<lua_Integer>(值);
        return true;
    }
    return false;
}

int f_fmttime(lua_State *L) {
    lua_Integer 毫秒 = 0;
    if (!取栈整数EX(L, 1, 毫秒)) {
        return luaL_error(L, "f.fmttime: 需要 13 位毫秒整数");
    }
    lua_pushstring(L, 格式化时间(static_cast<std::int64_t>(毫秒)).c_str());
    return 1;
}

int f_now(lua_State *L) {
    const auto 毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    lua_pushinteger(L, static_cast<lua_Integer>(毫秒));
    return 1;
}

int f_icontains(lua_State *L) {
    // 旧源 Lua搜索:3470-3484：少于两参报错；非串(NULL)按空串处理（空关键词=真）。
    if (lua_gettop(L) < 2) {
        return luaL_error(L, "icontains(文本, 关键词): 缺少参数");
    }
    std::size_t 文本长 = 0;
    std::size_t 关键词长 = 0;
    const char *文本 = lua_tolstring(L, 1, &文本长);
    const char *关键词 = lua_tolstring(L, 2, &关键词长);
    if (文本 == nullptr) 文本长 = 0;
    if (关键词 == nullptr) 关键词长 = 0;
    lua_pushboolean(L, ASCII包含(std::string_view(文本 != nullptr ? 文本 : "", 文本长),
                                 std::string_view(关键词 != nullptr ? 关键词 : "", 关键词长))
                              ? 1
                              : 0);
    return 1;
}

int f_wildcard(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || !lua_isstring(L, 1)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    std::size_t 长度 = 0;
    const char *模式 = lua_tolstring(L, 1, &长度);
    lua_pushboolean(L, 通配匹配(*上下文, 上下文->当前ID, std::string_view(模式, 长度)) ? 1 : 0);
    return 1;
}

int f_driveid(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    const std::int32_t 根 = 取根ID(*上下文->环境->库, 上下文->当前ID);
    if (根 < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, static_cast<lua_Integer>(根));
    }
    return 1;
}

int f_drivetype(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    const char 盘符 = 取盘符字母(*上下文, 上下文->当前ID);
    const int 类型 = 盘符 != '\0' ? 取盘类型(*上下文, 盘符) : 0;
    if (类型 == 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, static_cast<lua_Integer>(类型));
    }
    return 1;
}


int f_under(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    std::int32_t 目录ID = 0;
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr ||
        !取ID参数(L, 1, 目录ID)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, 是否在子树下(*上下文->环境->库, 上下文->当前ID, 目录ID) ? 1 : 0);
    return 1;
}

int f_pathid(lua_State *L) {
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
    } else {
        lua_pushinteger(L, static_cast<lua_Integer>(ID));
    }
    return 1;
}

int f_fmtsize(lua_State *L) {
    lua_Integer 字节 = 0;
    if (!取栈整数EX(L, 1, 字节)) {
        return luaL_error(L, "f.fmtsize: 需要字节整数");
    }
    lua_pushstring(L, 格式化大小(static_cast<std::int64_t>(字节)).c_str());
    return 1;
}

// 文件内容算 MD5（f.md5 / db.md5 共用）；返回压栈值个数

int f_md5(lua_State *L) {
    Lua上下文 *上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    return 推文件MD5(L, *上下文, 上下文->当前ID);
}
}  // namespace

void 注册文件表(lua_State *L) {
    static const luaL_Reg f函数[] = {
        {"fname", f_fname},
        {"ext", f_ext},
        {"fpath", f_fpath},
        {"parentname", f_parentname},
        {"rootname", f_rootname},
        {"anyparentname", f_anyparentname},
        {"isdir", f_isdir},
        {"size", f_size},
        {"mtime", f_mtime},
        {"ctime", f_ctime},
        {"atime", f_atime},
        {"attr", f_attr},
        {"ishidden", f_ishidden},
        {"isreadonly", f_isreadonly},
        {"issystem", f_issystem},
        {"filetype", f_filetype},
        {"rating", f_rating},
        {"frn", f_frn},
        {"alias", f_alias},
        {"id", f_id},
        {"parentid", f_parentid},
        {"depth", f_depth},
        {"childcount", f_childcount},
        {"children", f_children},
        {"index", f_index},
        {"total", f_total},
        {"time", f_time},
        {"fmttime", f_fmttime},
        {"now", f_now},
        {"icontains", f_icontains},
        {"wildcard", f_wildcard},
        {"driveid", f_driveid},
        {"driveletter", f_driveletter},
        {"drivetype", f_drivetype},
        {"under", f_under},
        {"pathid", f_pathid},
        {"fmtsize", f_fmtsize},
        {"md5", f_md5},
        {nullptr, nullptr},
    };
    lua_newtable(L);
    luaL_setfuncs(L, f函数, 0);
    lua_setglobal(L, "f");
}

}  // namespace 迅捷搜::Lua脚本
