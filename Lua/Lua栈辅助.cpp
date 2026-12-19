// Lua/Lua栈辅助.cpp
// 旧源 Lua搜索:150-597。JSON 双向：读取复用 公共/JSON读取（严格解析、深度 64），
// 序列化按旧源逐字规则（rawlen>0=数组，否则对象；非文本键跳过；函数/用户数据失败；深度 64）。
#include "Lua栈辅助.h"

#include "../公共/JSON读取.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

// Lua 以 C++ 编译（D-095），头文件不套 extern "C"
#include "lua.h"
#include "lauxlib.h"

namespace 迅捷搜::Lua脚本 {
namespace {

lua_State *转状态(void *L) { return static_cast<lua_State *>(L); }

bool 规范索引(lua_State *L, int &索引) {
    if (L == nullptr) {
        return false;
    }
    const int 栈顶 = lua_gettop(L);
    if (索引 < 0) {
        索引 = 栈顶 + 索引 + 1;  // 负索引转绝对：脚本实参不足/宿主乱传时防越界
    }
    return 索引 >= 1 && 索引 <= 栈顶;
}

void 压JSON值(lua_State *L, const 公共::JSON值 &值, int 深度) {
    if (深度 > 64) {
        lua_pushnil(L);
        return;
    }
    switch (值.类型) {
        case 公共::JSON类型::空: lua_pushnil(L); break;
        case 公共::JSON类型::布尔: lua_pushboolean(L, 值.布尔 ? 1 : 0); break;
        case 公共::JSON类型::数字:
            if (值.是整数) {
                lua_pushinteger(L, static_cast<lua_Integer>(值.整数值));
            } else {
                lua_pushnumber(L, static_cast<lua_Number>(值.数字));
            }
            break;
        case 公共::JSON类型::字符串:
            lua_pushlstring(L, 值.字符串.data(), 值.字符串.size());
            break;
        case 公共::JSON类型::数组: {
            lua_createtable(L, static_cast<int>(值.数组.size()), 0);
            for (std::size_t i = 0; i < 值.数组.size(); ++i) {
                压JSON值(L, 值.数组[i], 深度 + 1);
                lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
            }
            break;
        }
        case 公共::JSON类型::对象: {
            lua_createtable(L, 0, static_cast<int>(值.对象键.size()));
            for (std::size_t i = 0; i < 值.对象键.size(); ++i) {
                lua_pushlstring(L, 值.对象键[i].data(), 值.对象键[i].size());
                压JSON值(L, 值.对象值[i], 深度 + 1);
                lua_rawset(L, -3);
            }
            break;
        }
    }
}

void 转义(std::string &输出, const char *文本, std::size_t 长度) {
    输出 += '"';
    for (std::size_t i = 0; i < 长度; ++i) {
        const unsigned char 字符 = static_cast<unsigned char>(文本[i]);
        switch (字符) {
            case '"': 输出 += "\\\""; break;
            case '\\': 输出 += "\\\\"; break;
            case '\b': 输出 += "\\b"; break;
            case '\f': 输出 += "\\f"; break;
            case '\n': 输出 += "\\n"; break;
            case '\r': 输出 += "\\r"; break;
            case '\t': 输出 += "\\t"; break;
            default:
                if (字符 < 0x20) {
                    char 缓冲[8];
                    std::snprintf(缓冲, sizeof(缓冲), "\\u%04x", 字符);
                    输出 += 缓冲;
                } else {
                    输出 += static_cast<char>(字符);
                }
                break;
        }
    }
    输出 += '"';
}

bool 序列化值(lua_State *L, int 索引, int 深度, std::string &输出) {
    if (深度 > 64 || L == nullptr) {
        return false;
    }
    if (索引 < 0) {
        索引 += lua_gettop(L) + 1;  // 相对索引统一转绝对：递归压栈后相对索引会错位
    }
    switch (lua_type(L, 索引)) {
        case LUA_TNIL: 输出 += "null"; return true;
        case LUA_TBOOLEAN: 输出 += lua_toboolean(L, 索引) ? "true" : "false"; return true;
        case LUA_TNUMBER: {
            const double 数 = lua_tonumber(L, 索引);
            if (std::isnan(数) || std::isinf(数)) {  // JSON 无 NaN/inf：惯例置 null
                输出 += "null";
                return true;
            }
            if (lua_isinteger(L, 索引)) {
                输出 += std::to_string(static_cast<long long>(lua_tointeger(L, 索引)));
                return true;
            }
            char 缓冲[40];
            std::snprintf(缓冲, sizeof(缓冲), "%.14g", 数);
            输出 += 缓冲;
            return true;
        }
        case LUA_TSTRING: {
            std::size_t 长度 = 0;
            const char *文本 = lua_tolstring(L, 索引, &长度);
            if (文本 == nullptr) {
                return false;
            }
            转义(输出, 文本, 长度);
            return true;
        }
        case LUA_TTABLE: {
            const lua_Integer 数组长 = lua_rawlen(L, 索引);
            if (数组长 > 0) {  // 有数组段：按 1..n 输出（与旧源一致，忽略散列段）
                输出 += '[';
                for (lua_Integer i = 1; i <= 数组长; ++i) {
                    if (i > 1) {
                        输出 += ',';
                    }
                    lua_rawgeti(L, 索引, static_cast<lua_Integer>(i));
                    if (!序列化值(L, -1, 深度 + 1, 输出)) {
                        lua_pop(L, 1);
                        return false;
                    }
                    lua_pop(L, 1);
                }
                输出 += ']';
                return true;
            }
            输出 += '{';
            bool 首项 = true;
            lua_pushnil(L);
            while (lua_next(L, 索引) != 0) {  // [.., 键, 值]
                if (lua_type(L, -2) != LUA_TSTRING) {
                    lua_pop(L, 1);  // 非文本键跳过
                    continue;
                }
                std::size_t 键长 = 0;
                const char *键 = lua_tolstring(L, -2, &键长);
                if (键 == nullptr) {
                    lua_pop(L, 2);
                    return false;
                }
                if (!首项) {
                    输出 += ',';
                }
                首项 = false;
                转义(输出, 键, 键长);
                输出 += ':';
                if (!序列化值(L, -1, 深度 + 1, 输出)) {
                    lua_pop(L, 2);
                    return false;
                }
                lua_pop(L, 1);  // 弹值，留键给 lua_next
            }
            输出 += '}';
            return true;
        }
        default:
            return false;  // 函数/线程/用户数据不可序列化
    }
}

int 写入缓冲(const std::string &输出, char *缓冲, int 缓冲字节数) {
    const std::size_t 需要 = 输出.size() + 1;
    if (缓冲 == nullptr || 缓冲字节数 < static_cast<int>(需要)) {
        return static_cast<int>(需要);  // 只量尺寸
    }
    std::memcpy(缓冲, 输出.c_str(), 需要);
    return static_cast<int>(需要);
}

}  // namespace

int 取栈数量(void *L) {
    lua_State *状态 = 转状态(L);
    return 状态 == nullptr ? 0 : lua_gettop(状态);
}

long long 取整数(void *L, int 索引) {
    lua_State *状态 = 转状态(L);
    if (!规范索引(状态, 索引)) {
        return 0;
    }
    int 可转 = 0;
    const lua_Integer 值 = lua_tointegerx(状态, 索引, &可转);
    return 可转 != 0 ? static_cast<long long>(值) : 0;
}

double 取小数(void *L, int 索引) {
    lua_State *状态 = 转状态(L);
    if (!规范索引(状态, 索引)) {
        return 0.0;
    }
    int 可转 = 0;
    const lua_Number 值 = lua_tonumberx(状态, 索引, &可转);
    return 可转 != 0 ? static_cast<double>(值) : 0.0;
}

const char *取文本指针(void *L, int 索引) {
    lua_State *状态 = 转状态(L);
    if (!规范索引(状态, 索引)) {
        return nullptr;
    }
    return lua_tolstring(状态, 索引, nullptr);  // 数字会临时转文本（旧源同口径）
}

bool 取逻辑(void *L, int 索引) {
    lua_State *状态 = 转状态(L);
    if (!规范索引(状态, 索引)) {
        return false;
    }
    return lua_toboolean(状态, 索引) != 0;  // nil/假=假，其余全真
}

void 压入整数(void *L, long long 值) {
    if (lua_State *状态 = 转状态(L); 状态 != nullptr) {
        lua_pushinteger(状态, static_cast<lua_Integer>(值));
    }
}

void 压入小数(void *L, double 值) {
    if (lua_State *状态 = 转状态(L); 状态 != nullptr) {
        lua_pushnumber(状态, static_cast<lua_Number>(值));
    }
}

void 压入文本(void *L, const char *UTF8) {
    lua_State *状态 = 转状态(L);
    if (状态 == nullptr) {
        return;
    }
    if (UTF8 == nullptr) {
        lua_pushnil(状态);  // 旧源：指针 0 = nil
        return;
    }
    lua_pushstring(状态, UTF8);  // Lua 侧拷贝
}

void 压入逻辑(void *L, bool 值) {
    if (lua_State *状态 = 转状态(L); 状态 != nullptr) {
        lua_pushboolean(状态, 值 ? 1 : 0);
    }
}

void 压入空(void *L) {
    if (lua_State *状态 = 转状态(L); 状态 != nullptr) {
        lua_pushnil(状态);
    }
}

bool 压入JSON(void *L, const char *JSON) {
    lua_State *状态 = 转状态(L);
    if (状态 == nullptr || JSON == nullptr) {
        return false;
    }
    公共::JSON值 根;
    std::string 错误;
    if (!公共::解析JSON(JSON, 根, 错误)) {
        return false;  // 失败不压任何值
    }
    if (根.类型 != 公共::JSON类型::对象 && 根.类型 != 公共::JSON类型::数组) {
        return false;  // 旧源只接受顶层对象/数组
    }
    // 深层对象/数组每层至少占 2 个栈槽（表/键），默认 LUA_MINSTACK 不够；
    // C API 压栈不会自动扩容，必须先确保 64 层深度所需空间。
    if (lua_checkstack(状态, 200) == 0) {
        return false;
    }
    压JSON值(状态, 根, 0);
    return true;
}

int 取JSON(void *L, int 索引, char *缓冲, int 缓冲字节数) {
    lua_State *状态 = 转状态(L);
    if (!规范索引(状态, 索引)) {
        return 0;
    }
    std::string 输出;
    if (!序列化值(状态, 索引, 0, 输出)) {
        return 0;
    }
    return 写入缓冲(输出, 缓冲, 缓冲字节数);
}

int 参数表取JSON(void *L, char *缓冲, int 缓冲字节数) {
    lua_State *状态 = 转状态(L);
    if (状态 == nullptr) {
        return 0;
    }
    std::string 输出 = "[";
    const int 栈顶 = lua_gettop(状态);
    for (int i = 1; i <= 栈顶; ++i) {
        if (i > 1) {
            输出 += ',';
        }
        if (!序列化值(状态, i, 0, 输出)) {
            return 0;
        }
    }
    输出 += ']';
    return 写入缓冲(输出, 缓冲, 缓冲字节数);
}

}  // namespace 迅捷搜::Lua脚本
