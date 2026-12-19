// Lua/Lua用户函数.h
// 用户自定义 Lua C 函数注册表（旧源 Lua搜索:107-147 注册项/进程级表、:2849-2866 装配挂载；
// 结果对象级：src/搜索结果:1041-1042 / :5625-5660）。
// 进程级表进程内共享；结果对象级表随结果对象生命周期；同名后者覆盖前者（挂载顺序决定）。
#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;  // Lua 全局类型（本命名空间内不重复声明）

namespace 迅捷搜::Lua脚本 {

// 与 xjs_lua_CFunction(int (*)(void*)) 二进制兼容；此处不引公共头，避免业务层依赖 ABI 头。
using 用户函数地址 = int (*)(void*);

struct 用户函数项 {
    std::string 类名;    // UTF-8；空 = 方法名直接注册为全局变量
    std::string 方法名;  // UTF-8；不允许为空或含 '.'
    用户函数地址 函数 = nullptr;
};

// 线程安全：注册/注销/VM 挂载共用同一把锁，临界区全为内存操作。
class 用户函数注册表 {
public:
    // 校验：类名非空指针、方法名非空且非空串、类名/方法名不含 '.'、函数非空。
    // 通过则追加（不查重；后注册在挂载时覆盖先注册）。
    bool 注册(const char *类名, const char *方法名, 用户函数地址 函数);
    // 方法名 = nullptr = 注销该类名下全部；返回是否至少注销一项；从未注册返回 false。
    bool 注销(const char *类名, const char *方法名);
    std::size_t 取数量() const;

    template <typename 访问器>
    void 遍历(访问器 &&访问) const {
        std::lock_guard<std::mutex> 锁(m_锁);
        for (const 用户函数项 &项 : m_项) {
            访问(项);
        }
    }

private:
    mutable std::mutex m_锁;
    std::vector<用户函数项> m_项;
};

// 进程级注册表（多引擎共享；函数指针本就是宿主进程静态地址）
用户函数注册表 &取进程用户函数注册表();

// VM 装配时调用：先进程级、后对象级（对象级覆盖同名）。
void 挂载全部用户函数(::lua_State *L, const 用户函数注册表 *对象级 = nullptr);

// 单项挂载（测试/诊断用；正常装配走 挂载全部用户函数）
bool 挂载用户函数(::lua_State *L, const 用户函数项 &项);

}  // namespace 迅捷搜::Lua脚本
