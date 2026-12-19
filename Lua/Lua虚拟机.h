// Lua/Lua虚拟机.h
// 阶段 7-1：VM 生命周期 + 沙箱 + 资源限额（口径以 Lua脚本示例/Lua_API手册.md §2 为准）
// 旧源对应：Lua搜索 的 LUA虚拟机 使用点（Lua搜索参数.初始化 :2273-2371、执行驱动 :2456-2529、
//           看门狗钩子：时间预算/内存上限/取消检查）。沙箱与限额口径见 文档/决策日志.md D-094/D-096。
//
// 设计要点（按用户要求"尽可能降低分配/拷贝、跨平台、单类封装"）：
//  - 每个实例独占一个 lua_State，模块内不持全局状态，可多实例并行（每线程一个）。
//  - 载入/执行只接受 string_view，不构造 std::string 中间串（Lua 侧 luaL_loadbuffer 直接读原内存）。
//  - 限额三闸：指令数（可选）、墙钟预算（可选，0/负=不限，见手册 §2）、内存上限（分配器拦截）。
//    另加取消检查（每次钩子回调自查，长脚本可按用户停止立刻收敛）。
//  - 不开放 io/os/package/debug/coroutine，并摘除 load/loadfile/dofile/require/string.dump。
//  - Lua 以 C++ 编译（见 CMakeLists.txt 的 xjs_lua 段与 D-095），因此头文件不套 extern "C"。
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct lua_State;
struct lua_Debug;

namespace 迅捷搜::Lua脚本 {

// 执行结果：成功与否 + 错误文本（失败时带 "文件名:行号: 消息"，与 Lua 解释器一致）
struct 执行结果 {
    bool 成功 = false;
    std::string 错误;

    explicit operator bool() const { return 成功; }
};

class Lua虚拟机 {
public:
    Lua虚拟机() = default;
    ~Lua虚拟机();
    Lua虚拟机(const Lua虚拟机 &) = delete;
    Lua虚拟机 &operator=(const Lua虚拟机 &) = delete;

    // 新建/销毁：三件套与旧源 LUA虚拟机 一致；重复新建先销毁旧状态
    bool 新建();
    void 销毁();
    bool 是否已创建() const { return m_状态 != nullptr; }

    // 限额：0 / 负数 = 不限（手册 §2：预算由搜索过滤配置按趟给出，未写即不限）
    void 置指令上限(std::uint64_t 条) noexcept { m_指令上限 = 条; }
    void 置时间预算毫秒(std::int64_t 毫秒) noexcept { m_时间预算毫秒 = 毫秒; }
    void 置内存上限字节(std::size_t 字节) noexcept { m_内存上限 = 字节; }
    void 置取消检查(std::function<bool()> 检查) { m_取消检查 = std::move(检查); }

    std::uint64_t 取指令上限() const noexcept { return m_指令上限; }
    std::int64_t 取时间预算毫秒() const noexcept { return m_时间预算毫秒; }
    std::size_t 取内存已用() const noexcept { return m_内存已用; }
    std::size_t 取内存上限() const noexcept { return m_内存上限; }

    // 打开沙箱白名单库（base/table/string/math/utf8），并摘除逃逸入口
    bool 打开标准库();
    // 摘除 load/loadfile/dofile/require 与 string.dump（手册 §2 删除清单里与 base/string 相关的部分）
    void 摘除逃逸入口();

    // 一次性执行：载入 + 保护调用（0 参 0 结果）
    bool 执行(std::string_view 脚本, std::string_view 脚本名, 执行结果 &结果);

    // 分步接口（-3 过滤函数/ -4 顶层 chunk 需要把编译产物留在栈上）：
    //   载入文本：成功后 chunk 位于栈顶；失败时已弹栈并填 结果
    bool 载入文本(std::string_view 脚本, std::string_view 脚本名, 执行结果 &结果);
    //   保护调用：挂看门狗钩子后 lua_pcall；重置时钟 = 真 时以本次调用为预算起点
    bool 保护调用(int 参数量, int 结果数量, 执行结果 &结果, bool 重置时钟 = true);

    // 供宿主注册与取栈
    lua_State *状态() const noexcept { return m_状态; }

    // 单调时钟（毫秒）；钩子/看门狗与 f.now() 的引擎侧基准同源
    static std::uint64_t 当前单调毫秒() noexcept;

private:
    // 看门狗钩子（每 1 万条指令进一次 C）：指令闸 → 时间预算 → 取消检查
    static void 看门狗(lua_State *L, lua_Debug *调试信息);
    // 内存分配器：拦截超过上限的增长（返回 nullptr 由 Lua 抛 LUA_ERRMEM）
    static void *分配回调(void *用户数据, void *指针, std::size_t 原大小, std::size_t 新大小);
    void 安装分配器();

    lua_State *m_状态 = nullptr;
    std::uint64_t m_指令上限 = 0;        // 0 = 不限（手册未给指令上限，只有时间预算）
    std::int64_t m_时间预算毫秒 = 0;     // 0/负 = 不限
    std::size_t m_内存上限 = 0;          // 0 = 不限（调用方按手册 §2 给 5GB）
    std::function<bool()> m_取消检查;    // 可空

    // 分配器与钩子共享的计数（单 VM 单线程使用，无需原子）
    std::size_t m_内存已用 = 0;
    std::uint64_t m_已走指令 = 0;
    std::uint64_t m_起始毫秒 = 0;
};

}  // namespace 迅捷搜::Lua脚本
