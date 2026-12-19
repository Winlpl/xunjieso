// Lua/Lua宿主.cpp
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

namespace 迅捷搜::Lua脚本 {

bool 已取消(const Lua上下文& 上下文);  // 定义在文件末尾；读取/MD5 的取消回调复用同一口径

namespace {

// db.match 正则缓存上限（旧源口径：128 条，超出整表清空）
// ---------------------------------------------------------------------------
// print → 引擎调试输出（stderr；不参与结果 JSON）
// ---------------------------------------------------------------------------
int lua_print(lua_State *L) {
    std::string 行;
    const int 参数数 = lua_gettop(L);
    for (int i = 1; i <= 参数数; ++i) {
        if (i > 1) {
            行.push_back('\t');
        }
        if (lua_isstring(L, i)) {
            std::size_t 长度 = 0;
            const char *文本 = lua_tolstring(L, i, &长度);
            行.append(文本, 长度);
        } else {
            行.append(luaL_typename(L, i));
        }
    }
    std::fwrite("[Lua] ", 1, 6, stderr);
    std::fwrite(行.data(), 1, 行.size(), stderr);
    std::fputc('\n', stderr);
    return 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// 注册：f 表（两模式）+ db 表（-3 按 ID 只读子集 / -4 全量）+ res 表（仅 -4）
// ---------------------------------------------------------------------------
bool 注册宿主表(lua_State *L, Lua上下文 *上下文) {
    if (L == nullptr || 上下文 == nullptr) {
        return false;
    }
    lua_pushlightuserdata(L, 上下文);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &上下文注册键);

    // P2-38 / Lua搜索：print 在装配开头挂载，且统一走 调试输出("[Lua] "+拼接) 通道。
    lua_pushcfunction(L, lua_print);
    lua_setglobal(L, "print");

    注册文件表(L);
    注册数据库表(L, 上下文->执行模式);
    if (上下文->执行模式) {
        注册结果表(L);
        注册SQL结果表(L);
        注册文件属性表(L);
    }
    注册输出表(L);

    // 用户自定义 C 函数：先进程级（多引擎共享），后结果对象级（同名覆盖进程级）
    // 旧源 Lua搜索:2849-2866；挂载顺序依赖旧源“后注册覆盖先注册”语义。
    取进程用户函数注册表().遍历([L](const 用户函数项 &项) { 挂载用户函数(L, 项); });
    if (上下文->环境 != nullptr && 上下文->环境->结果 != nullptr) {
        上下文->环境->结果->Lua_遍历用户函数([L](const 用户函数项 &项) { 挂载用户函数(L, 项); });
    }
    return true;
}

// ---------------------------------------------------------------------------
// 对外：上下文/绑定/错误
// ---------------------------------------------------------------------------
void 绑定当前文件(Lua上下文 &上下文, std::int32_t ID, std::int32_t 索引) {
    上下文.当前ID = ID;
    上下文.当前索引 = 索引;
}

void 记录错误(Lua上下文 &上下文, std::string_view 信息) {
    if (信息 == "Lua脚本执行超时" || 信息 == "Lua脚本内存超限(脚本自我膨胀)") {
        上下文.错误锁.lock();
        上下文.超时次数 += 1;
        上下文.错误锁.unlock();
    } else {
        上下文.错误锁.lock();
        上下文.错误次数 += 1;
        上下文.错误锁.unlock();
    }
    上下文.错误锁.lock();
    if (上下文.首条错误.empty()) {
        上下文.首条错误.assign(信息);
    }
    上下文.错误锁.unlock();
}

bool 是超时错误文本(std::string_view 信息) {
    return 信息 == "Lua脚本执行超时" || 信息 == "Lua脚本内存超限(脚本自我膨胀)";
}

bool 已取消(const Lua上下文 &上下文) {
    if (上下文.环境 == nullptr) {
        return false;
    }
    if (上下文.环境->任务 != nullptr &&
        上下文.环境->任务->已放弃.load(std::memory_order_relaxed)) {
        return true;
    }
    if (上下文.环境->结果 != nullptr &&
        (!上下文.环境->结果->是否有效.load(std::memory_order_relaxed) ||
         上下文.环境->结果->是否需要停止搜索(上下文.环境->搜索指纹))) {
        return true;
    }
    return false;
}

}  // namespace 迅捷搜::Lua脚本
