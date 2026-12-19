// 阶段 7-4 自检：用户自定义 Lua C 函数注册/挂载 + xjs_lua_* 栈辅助语义。
// 覆盖：进程级/结果对象级注册表、类名/全局挂载、同名覆盖、注销、VM 即用即毁；
//       取参/压值、JSON 双向（数组/对象/整数精度/深度/非法输入）、参数表 JSON。
#include "../Lua/Lua宿主.h"
#include "../Lua/Lua栈辅助.h"
#include "../Lua/Lua用户函数.h"
#include "../Lua/Lua虚拟机.h"
#include "../结果/搜索结果集.h"
#include "../xunjieso.h"

#include "lua.h"
#include "lauxlib.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace 迅捷搜;

static int g_断言 = 0;
static int g_失败 = 0;

static void 断言(bool 条件, const char *说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

static void 标记(const char *段) {
    std::printf("  %s\n", 段);
    std::fflush(stdout);
}

namespace {

int 回调_加法(void *L) {
    const long long 左 = Lua脚本::取整数(L, 1);
    const long long 右 = Lua脚本::取整数(L, 2);
    Lua脚本::压入整数(L, 左 + 右);
    return 1;
}

int 回调_双倍(void *L) {
    Lua脚本::压入整数(L, Lua脚本::取整数(L, 1) * 2);
    return 1;
}

int 回调_三倍(void *L) {
    Lua脚本::压入整数(L, Lua脚本::取整数(L, 1) * 3);
    return 1;
}

bool 执行(lua_State *L, const char *脚本, const char *名称) {
    if (luaL_loadbuffer(L, 脚本, std::strlen(脚本), 名称) != LUA_OK) {
        std::printf("  [失败] %s 载入: %s\n", 名称, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        std::printf("  [失败] %s 执行: %s\n", 名称, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    const bool 真 = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return 真;
}

}  // namespace

int main() {
    // ---- 注册表校验与注销保序 ----
    标记("注册表校验");
    {
        Lua脚本::用户函数注册表 表;
        断言(!表.注册(nullptr, "方法", 回调_双倍), "类名 NULL 拒绝");
        断言(!表.注册("", nullptr, 回调_双倍), "方法名 NULL 拒绝");
        断言(!表.注册("", "", 回调_双倍), "空方法名拒绝");
        断言(!表.注册("类.名", "方法", 回调_双倍), "类名含点拒绝");
        断言(!表.注册("类", "方.法", 回调_双倍), "方法名含点拒绝");
        断言(!表.注册("类", "方法", nullptr), "空函数拒绝");
        断言(表.注册("", "全局", 回调_双倍), "全局函数登记");
        断言(表.注册("工具", "双倍", 回调_双倍), "类方法登记");
        断言(表.注册("工具", "双倍", 回调_三倍), "重复登记追加");
        断言(表.取数量() == 3, "登记数量 3");
        断言(表.注销("工具", "双倍"), "按名注销两项");
        断言(表.取数量() == 1, "注销后剩全局 1");
        断言(!表.注销("工具", "双倍"), "再注销返回假");
    }

    // 进程级注册表（挂载用）
    Lua脚本::用户函数注册表 &进程表 = Lua脚本::取进程用户函数注册表();
    进程表.注销("", nullptr);
    进程表.注销("工具", nullptr);
    断言(进程表.注册("", "全局加", 回调_加法), "进程级全局加");
    断言(进程表.注册("工具", "双倍", 回调_双倍), "进程级工具.双倍");

    // ---- 进程级挂载 ----
    标记("进程级挂载");
    {
        Lua脚本::宿主环境 宿主;
        Lua脚本::Lua上下文 上下文;
        上下文.环境 = &宿主;
        上下文.执行模式 = false;
        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "VM 就绪");
        断言(Lua脚本::注册宿主表(虚拟机.状态(), &上下文), "装配含用户函数");
        const bool 通过 = 执行(虚拟机.状态(),
                              "assert(全局加(2, 3) == 5)\n"
                              "assert(工具.双倍(7) == 14)\n"
                              "return true",
                              "=用户函数挂载");
        断言(通过, "全局/类方法可调用");
    }

    // ---- 结果对象级覆盖 + VM 即用即毁 ----
    标记("结果对象级覆盖");
    {
        结果::搜索结果集 结果对象;
        断言(结果对象.Lua_注册用户函数("工具", "双倍", 回调_三倍), "对象级登记");
        Lua脚本::宿主环境 宿主;
        宿主.结果 = &结果对象;
        Lua脚本::Lua上下文 上下文;
        上下文.环境 = &宿主;
        上下文.执行模式 = false;
        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "对象级 VM 就绪");
        断言(Lua脚本::注册宿主表(虚拟机.状态(), &上下文), "对象级装配");
        断言(执行(虚拟机.状态(), "assert(工具.双倍(7) == 21)\nreturn true", "=对象级覆盖"),
             "对象级同名覆盖进程级");
        断言(结果对象.Lua_注销用户函数("工具", "双倍"), "对象级注销");
        断言(结果对象.Lua_取用户函数数量() == 0, "对象级计数归零");

        Lua脚本::Lua虚拟机 新虚拟机;
        断言(新虚拟机.新建() && 新虚拟机.打开标准库(), "新 VM 就绪");
        断言(Lua脚本::注册宿主表(新虚拟机.状态(), &上下文), "新 VM 装配");
        断言(执行(新虚拟机.状态(), "assert(工具.双倍(7) == 14)\nreturn true", "=注销后新VM"),
             "注销对之后创建的 VM 生效");
    }

    // ---- 栈辅助取参/压值 ----
    标记("栈辅助");
    {
        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "栈辅助 VM 就绪");
        lua_State *L = 虚拟机.状态();
        lua_pushinteger(L, 10);
        lua_pushinteger(L, 20);
        断言(Lua脚本::取栈数量(L) == 2, "取栈数量");
        断言(Lua脚本::取整数(L, 1) == 10 && Lua脚本::取整数(L, -1) == 20, "正整数/负索引");
        断言(Lua脚本::取整数(L, 3) == 0 && Lua脚本::取整数(L, -3) == 0, "越界返回 0");

        lua_pushnumber(L, 1.5);
        断言(Lua脚本::取小数(L, 3) == 1.5, "取小数");
        断言(Lua脚本::取整数(L, 3) == 0, "非整数值的取整数返回 0");

        lua_pushlstring(L, "abc", 3);
        断言(std::string(Lua脚本::取文本指针(L, 4)) == "abc", "取文本");
        断言(Lua脚本::取文本指针(L, 9) == nullptr, "越界文本 NULL");

        lua_pushboolean(L, 1);
        lua_pushboolean(L, 0);
        断言(Lua脚本::取逻辑(L, 5) && !Lua脚本::取逻辑(L, 6), "取逻辑 true/false");

        Lua脚本::压入整数(L, 42);
        Lua脚本::压入小数(L, 2.5);
        断言(Lua脚本::取整数(L, -2) == 42 && Lua脚本::取小数(L, -1) == 2.5, "压整数/小数");

        Lua脚本::压入文本(L, "文本值");
        断言(std::string(Lua脚本::取文本指针(L, -1)) == "文本值", "压文本");
        Lua脚本::压入文本(L, nullptr);
        断言(lua_isnil(L, -1), "压文本 NULL = nil");

        Lua脚本::压入逻辑(L, true);
        Lua脚本::压入空(L);
        断言(Lua脚本::取逻辑(L, -2) && lua_isnil(L, -1), "压逻辑/压空");

        lua_settop(L, 0);
        Lua脚本::压入空(nullptr);  // L=NULL 不崩
        Lua脚本::压入整数(nullptr, 1);
        断言(true, "空 L 防御");
    }

    // ---- JSON 双向 ----
    标记("JSON 双向");
    {
        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "JSON VM 就绪");
        lua_State *L = 虚拟机.状态();
        lua_settop(L, 0);
        标记("  JSON VM 与栈清零");

        lua_pushinteger(L, 7);
        lua_pushnumber(L, 1.5);
        lua_pushlstring(L, "abc", 3);
        lua_pushboolean(L, 1);
        lua_pushnil(L);
        char 缓冲[256];
        int 长度 = Lua脚本::参数表取JSON(L, 缓冲, static_cast<int>(sizeof(缓冲)));
        断言(长度 > 0 && std::string(缓冲) == "[7,1.5,\"abc\",true,null]", "参数表 JSON");
        断言(Lua脚本::参数表取JSON(L, nullptr, 0) == 长度, "只量尺寸");
        断言(Lua脚本::参数表取JSON(L, 缓冲, 长度 - 1) == 长度, "缓冲不足返回所需");
        lua_settop(L, 0);
        标记("  参数表");

        lua_newtable(L);
        lua_pushinteger(L, 1);
        lua_rawseti(L, -2, 1);
        lua_pushinteger(L, 2);
        lua_rawseti(L, -2, 2);
        长度 = Lua脚本::取JSON(L, -1, 缓冲, static_cast<int>(sizeof(缓冲)));
        断言(长度 > 0 && std::string(缓冲) == "[1,2]", "数组 JSON");
        lua_pop(L, 1);

        lua_newtable(L);
        lua_pushlstring(L, "a", 1);
        lua_pushinteger(L, 1);
        lua_rawset(L, -3);
        长度 = Lua脚本::取JSON(L, -1, 缓冲, static_cast<int>(sizeof(缓冲)));
        断言(长度 > 0 && std::string(缓冲) == "{\"a\":1}", "对象 JSON");
        lua_pop(L, 1);

        // PushJson：数组/对象/整数精度/顶层标量拒绝/非法拒绝
        lua_settop(L, 0);
        断言(Lua脚本::压入JSON(L, "[1,\"x\",true]"), "PushJson 数组");
        长度 = Lua脚本::取JSON(L, -1, 缓冲, static_cast<int>(sizeof(缓冲)));
        断言(长度 > 0 && std::string(缓冲) == "[1,\"x\",true]", "数组往返一致");
        lua_pop(L, 1);
        标记("  PushJson 数组");

        断言(Lua脚本::压入JSON(L, "{\"n\":9223372036854775807}"), "PushJson 对象");
        长度 = Lua脚本::取JSON(L, -1, 缓冲, static_cast<int>(sizeof(缓冲)));
        断言(长度 > 0 && std::string(缓冲) == "{\"n\":9223372036854775807}", "int64 精度保留");
        lua_pop(L, 1);
        标记("  int64");

        const int 原栈 = lua_gettop(L);
        断言(!Lua脚本::压入JSON(L, "123") && lua_gettop(L) == 原栈, "顶层标量拒绝且不压值");
        断言(!Lua脚本::压入JSON(L, "{bad}") && lua_gettop(L) == 原栈, "非法 JSON 拒绝");
        断言(!Lua脚本::压入JSON(L, nullptr), "空 JSON 拒绝");
        标记("  标量/非法");

        // 深度 65：ToJson 失败返回 0
        luaL_checkstack(L, 100, "深度构造");
        lua_newtable(L);
        for (int i = 0; i < 65; ++i) {
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_rawseti(L, -3, 1);
        }
        标记("  深度构造完成");
        断言(Lua脚本::取JSON(L, 1, 缓冲, static_cast<int>(sizeof(缓冲))) == 0, "深度超 64 失败");
        lua_settop(L, 0);
        标记("  深度");
    }

    // ---- 导出层转发（接口/实现_Lua.cpp）----
    标记("导出层转发");
    {
        xjs_engine *假引擎 = reinterpret_cast<xjs_engine *>(1);
        断言(xjs_lua_RegisterFunction(nullptr, "全局A", "接口加",
                                       reinterpret_cast<xjs_lua_CFunction>(回调_加法)) == FALSE,
             "空引擎拒绝");
        断言(xjs_lua_RegisterFunction(假引擎, "", "接口加",
                                       reinterpret_cast<xjs_lua_CFunction>(回调_加法)) == TRUE,
             "导出层登记");
        断言(xjs_lua_UnregisterFunction(假引擎, "", "接口加") == TRUE, "导出层注销");
        断言(xjs_lua_UnregisterFunction(nullptr, "", "接口加") == FALSE, "空引擎注销拒绝");

        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "导出层 VM 就绪");
        void *L = 虚拟机.状态();
        lua_pushinteger(虚拟机.状态(), 9);
        断言(xjs_lua_GetTop(L) == 1 && xjs_lua_ToInteger(L, -1) == 9, "导出层取栈/取整数");
        xjs_lua_PushInteger(L, 4);
        断言(xjs_lua_GetTop(L) == 2 && xjs_lua_ToInteger(L, -1) == 4, "导出层压整数");
        char 缓冲[64];
        const int 长度 = xjs_lua_ArgsToJson(L, 缓冲, static_cast<int>(sizeof(缓冲)));
        断言(长度 > 0 && std::string(缓冲) == "[9,4]", "导出层参数表 JSON");
        lua_settop(虚拟机.状态(), 0);
    }

    std::printf("=== Lua 用户函数测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}
