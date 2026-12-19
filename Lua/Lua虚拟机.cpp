#include "Lua虚拟机.h"

#include <chrono>
#include <cstring>

#include "../平台/内存.h"

// Lua 以 C++ 编译（见 CMakeLists.txt 的 xjs_lua 段与 D-095），故这里的头文件
// 不能套 extern "C"，否则声明是 C 链接、定义是 C++ 链接，链接期 LNK2019。
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

namespace 迅捷搜::Lua脚本 {

namespace {
    // 看门狗步进：每 100 万条虚拟机指令进一次 C（旧源 Lua搜索 看门狗钩子周期）
    constexpr int 钩子步进 = 1000000;

    // 分配器状态与钩子状态都挂在 Lua虚拟机 实例上（见头文件），此处的辅助只做文本拼装
    int 压入错误提示(lua_State *L, const char *格式, long long 数值) {
        return luaL_error(L, 格式, static_cast<lua_Integer>(数值));
    }
}  // namespace

std::uint64_t Lua虚拟机::当前单调毫秒() noexcept {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// ---------------------------------------------------------------------------
// 生命周期
// ---------------------------------------------------------------------------
Lua虚拟机::~Lua虚拟机() { 销毁(); }

bool Lua虚拟机::新建() {
    销毁();
    m_内存已用 = 0;
    m_已走指令 = 0;
    m_起始毫秒 = 0;
    m_状态 = lua_newstate(&Lua虚拟机::分配回调, this);
    if (m_状态 == nullptr) {
        return false;
    }
    // extraspace 只留给看门狗（宿主上下文指针走 LUA_REGISTRYINDEX，见 Lua宿主.cpp）
    *static_cast<Lua虚拟机 **>(lua_getextraspace(m_状态)) = this;
    return true;
}

void Lua虚拟机::销毁() {
    if (m_状态 != nullptr) {
        lua_close(m_状态);  // 关闭期会回调分配器释放全部内存，m_内存已用 随之归零
        m_状态 = nullptr;
    }
    m_内存已用 = 0;
    m_取消检查 = nullptr;
}

// ---------------------------------------------------------------------------
// 分配器：拦截超过上限的增长（Lua 收到 nullptr 会抛 LUA_ERRMEM，调用方映射为固定错误串）
// ---------------------------------------------------------------------------
void *Lua虚拟机::分配回调(void *用户数据, void *指针, std::size_t 原大小, std::size_t 新大小) {
    Lua虚拟机 *虚拟机 = static_cast<Lua虚拟机 *>(用户数据);
    if (虚拟机 == nullptr) {
        return nullptr;
    }
    if (新大小 == 0) {
        平台::内存::释放(指针);
        虚拟机->m_内存已用 -= (原大小 <= 虚拟机->m_内存已用 ? 原大小 : 虚拟机->m_内存已用);
        return nullptr;
    }
    if (虚拟机->m_内存上限 != 0 && 新大小 > 原大小) {
        const std::size_t 增量 = 新大小 - 原大小;
        if (增量 > 虚拟机->m_内存上限 - (虚拟机->m_内存已用 < 虚拟机->m_内存上限 ? 虚拟机->m_内存已用 : 虚拟机->m_内存上限)) {
            return nullptr;  // 超限：不增长，Lua 抛 not enough memory
        }
    }
    void *新指针 = 平台::内存::重分配(指针, 新大小);
    if (新指针 != nullptr) {
        虚拟机->m_内存已用 = 虚拟机->m_内存已用 - (原大小 <= 虚拟机->m_内存已用 ? 原大小 : 虚拟机->m_内存已用) + 新大小;
    }
    return 新指针;
}

// ---------------------------------------------------------------------------
// 沙箱
// ---------------------------------------------------------------------------
bool Lua虚拟机::打开标准库() {
    if (m_状态 == nullptr) {
        return false;
    }
    static const luaL_Reg 白名单库[] = {
        {LUA_GNAME, luaopen_base},      {LUA_TABLIBNAME, luaopen_table},
        {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math},
        {LUA_UTF8LIBNAME, luaopen_utf8}, {nullptr, nullptr},
    };
    for (int i = 0; 白名单库[i].name != nullptr; ++i) {
        luaL_requiref(m_状态, 白名单库[i].name, 白名单库[i].func, 1);
        lua_pop(m_状态, 1);  // 弹掉 requiref 压入的模块表
    }
    摘除逃逸入口();
    return true;
}

void Lua虚拟机::摘除逃逸入口() {
    if (m_状态 == nullptr) {
        return;
    }
    // 手册 §2：删除 io/os/package/debug/coroutine/load/loadfile/dofile/require/string.dump。
    // io/os/package/debug/coroutine 本就没打开（不在白名单里），这里补摘 base/string 上的逃逸口。
    static const char *逃逸入口[] = {"load", "loadfile", "dofile", "require", nullptr};
    for (int i = 0; 逃逸入口[i] != nullptr; ++i) {
        lua_pushnil(m_状态);
        lua_setglobal(m_状态, 逃逸入口[i]);
    }
    lua_getglobal(m_状态, LUA_STRLIBNAME);  // string 表
    if (lua_istable(m_状态, -1)) {
        lua_pushnil(m_状态);
        lua_setfield(m_状态, -2, "dump");
    }
    lua_pop(m_状态, 1);
}

// ---------------------------------------------------------------------------
// 看门狗：取消检查 → 时间预算 → 指令/内存闸（顺序与旧源 看门狗钩子 一致）
// ---------------------------------------------------------------------------
void Lua虚拟机::看门狗(lua_State *L, lua_Debug *调试信息) {
    (void)调试信息;
    Lua虚拟机 *虚拟机 = *static_cast<Lua虚拟机 **>(lua_getextraspace(L));
    if (虚拟机 == nullptr) {
        return;
    }
    虚拟机->m_已走指令 += 钩子步进;
    // 旧源口径：先看“是否需要停止搜索(指纹)”，再判超时，最后才是内存/指令上限。
    if (虚拟机->m_取消检查 && 虚拟机->m_取消检查()) {
        luaL_error(L, "Lua脚本已取消");  // 文案与旧源 7 处逐字一致（Lua搜索:2909 等）
        return;
    }
    if (虚拟机->m_时间预算毫秒 > 0) {
        const std::uint64_t 已用 = 当前单调毫秒() - 虚拟机->m_起始毫秒;
        if (已用 > static_cast<std::uint64_t>(虚拟机->m_时间预算毫秒)) {  // 严格大于
            luaL_error(L, "Lua脚本执行超时");
            return;
        }
    }
    if (虚拟机->m_指令上限 != 0 && 虚拟机->m_已走指令 >= 虚拟机->m_指令上限) {
        压入错误提示(L, "脚本执行超出指令上限（%I 条）", static_cast<long long>(虚拟机->m_指令上限));
        return;
    }
}

// ---------------------------------------------------------------------------
// 载入 / 调用
// ---------------------------------------------------------------------------
bool Lua虚拟机::载入文本(std::string_view 脚本, std::string_view 脚本名, 执行结果 &结果) {
    结果.成功 = false;
    结果.错误.clear();
    if (m_状态 == nullptr) {
        结果.错误 = "Lua虚拟机未创建";
        return false;
    }
    const std::string 名称 = 脚本名.empty() ? std::string("?") : std::string(脚本名);
    const int 返回值 = luaL_loadbufferx(m_状态, 脚本.data(), 脚本.size(), 名称.c_str(), nullptr);
    if (返回值 == LUA_OK) {
        结果.成功 = true;
        return true;
    }
    const char *信息 = lua_tostring(m_状态, -1);
    结果.错误 = 信息 != nullptr ? 信息 : "Lua脚本编译失败";
    lua_pop(m_状态, 1);
    return false;
}

bool Lua虚拟机::保护调用(int 参数量, int 结果数量, 执行结果 &结果, bool 重置时钟) {
    结果.成功 = false;
    结果.错误.clear();
    if (m_状态 == nullptr) {
        结果.错误 = "Lua虚拟机未创建";
        return false;
    }
    m_已走指令 = 0;
    if (重置时钟) {
        m_起始毫秒 = 当前单调毫秒();
    }
    lua_sethook(m_状态, &Lua虚拟机::看门狗, LUA_MASKCOUNT, 钩子步进);
    const int 返回值 = lua_pcall(m_状态, 参数量, 结果数量, 0);
    lua_sethook(m_状态, nullptr, 0, 0);
    if (返回值 == LUA_OK) {
        结果.成功 = true;
        return true;
    }
    // 错误对象位于栈顶（字符串或任意值）；ERRMEM 统一成旧源固定错误串
    const char *信息 = lua_tostring(m_状态, -1);
    if (返回值 == LUA_ERRMEM) {
        结果.错误 = "Lua脚本内存超限(脚本自我膨胀)";
    } else if (信息 != nullptr) {
        结果.错误 = 信息;
    } else {
        结果.错误 = "Lua 执行失败（错误对象不是字符串）";
    }
    lua_pop(m_状态, 1);
    return false;
}

bool Lua虚拟机::执行(std::string_view 脚本, std::string_view 脚本名, 执行结果 &结果) {
    if (!载入文本(脚本, 脚本名, 结果)) {
        return false;
    }
    return 保护调用(0, 0, 结果);
}

}  // namespace 迅捷搜::Lua脚本
