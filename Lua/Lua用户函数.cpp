// Lua/Lua用户函数.cpp
// 注册表实现 + VM 装配挂载。旧源 Lua搜索:122-147（注销保序）、:2849-2866（先进程级后对象级）、
// :2889-2950（注册用户函数：类名空=全局变量；否则 全局.类名.方法名，类表不存在或非表时新建，rawset 不触发元方法）。
#include "Lua用户函数.h"

#include <utility>

// Lua 以 C++ 编译（D-095），头文件不套 extern "C"
#include "lua.h"
#include "lauxlib.h"

namespace 迅捷搜::Lua脚本 {
namespace {

bool 合法名(std::string_view 名) {
    return 名.find('.') == std::string_view::npos;
}

}  // namespace

bool 用户函数注册表::注册(const char *类名, const char *方法名, 用户函数地址 函数) {
    if (类名 == nullptr || 方法名 == nullptr || 函数 == nullptr) {
        return false;
    }
    const std::string_view 类(类名);
    const std::string_view 方法(方法名);
    if (方法.empty() || !合法名(类) || !合法名(方法)) {
        return false;
    }
    用户函数项 项;
    项.类名.assign(类);
    项.方法名.assign(方法);
    项.函数 = 函数;
    std::lock_guard<std::mutex> 锁(m_锁);
    m_项.push_back(std::move(项));  // 旧源：重复注册追加，挂载时后者覆盖前者
    return true;
}

bool 用户函数注册表::注销(const char *类名, const char *方法名) {
    if (类名 == nullptr) {
        return false;
    }
    const std::string_view 类(类名);
    const std::string_view 方法 = 方法名 != nullptr ? std::string_view(方法名) : std::string_view();
    bool 已注销 = false;
    std::lock_guard<std::mutex> 锁(m_锁);
    std::size_t i = 0;
    while (i < m_项.size()) {
        if (m_项[i].类名 == 类 && (方法.empty() || m_项[i].方法名 == 方法)) {
            m_项.erase(m_项.begin() + static_cast<std::ptrdiff_t>(i));  // 原地删除保序，本轮不前进
            已注销 = true;
        } else {
            ++i;
        }
    }
    return 已注销;
}

std::size_t 用户函数注册表::取数量() const {
    std::lock_guard<std::mutex> 锁(m_锁);
    return m_项.size();
}

用户函数注册表 &取进程用户函数注册表() {
    static 用户函数注册表 表;
    return 表;
}

// 挂载单项：正常路径进出栈严格平衡；返回假=方法名为空（注册时已挡住，防御）
bool 挂载用户函数(::lua_State *L, const 用户函数项 &项) {
    if (L == nullptr || 项.方法名.empty() || 项.函数 == nullptr) {
        return false;
    }
    lua_pushglobaltable(L);  // [全局表]
    if (项.类名.empty()) {
        lua_pushlstring(L, 项.方法名.data(), 项.方法名.size());  // [全局表, 方法名键]
        lua_pushcfunction(L, reinterpret_cast<lua_CFunction>(项.函数));
        lua_rawset(L, -3);  // 全局表[方法名]=函数（弹2）
        lua_pop(L, 1);
        return true;
    }
    lua_pushlstring(L, 项.类名.data(), 项.类名.size());  // [全局表, 类名键]
    lua_rawget(L, -2);                                  // [全局表, 类表?]
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);  // [全局表]
        lua_pushlstring(L, 项.类名.data(), 项.类名.size());
        lua_newtable(L);
        lua_rawset(L, -3);  // 全局表[类名]=新表
        lua_pushlstring(L, 项.类名.data(), 项.类名.size());
        lua_rawget(L, -2);  // [全局表, 类表]
    }
    lua_pushlstring(L, 项.方法名.data(), 项.方法名.size());  // [全局表, 类表, 键]
    lua_pushcfunction(L, reinterpret_cast<lua_CFunction>(项.函数));
    lua_rawset(L, -3);  // 类表[方法名]=函数
    lua_pop(L, 2);      // 弹 全局表+类表
    return true;
}

// 先进程级后对象级：同名时对象级后挂、覆盖进程级（更具体的注册生效）
void 挂载全部用户函数(::lua_State *L, const 用户函数注册表 *对象级) {
    if (L == nullptr) {
        return;
    }
    取进程用户函数注册表().遍历([L](const 用户函数项 &项) { 挂载用户函数(L, 项); });
    if (对象级 != nullptr) {
        对象级->遍历([L](const 用户函数项 &项) { 挂载用户函数(L, 项); });
    }
}

}  // namespace 迅捷搜::Lua脚本
