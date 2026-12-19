// 工具/线程类型.h
// 当前物理线程的引擎线程类型（TLS）。
// 只在引擎内部线程入口 / 搜索并行任务体里用 RAII 守卫标记；其余线程保持 XJS_THREAD_EXTERNAL。
#pragma once

#include "../xunjieso.h"

namespace 迅捷搜::工具::线程类型 {

inline thread_local int g_当前线程类型 = XJS_THREAD_EXTERNAL;

inline int 取当前线程类型() noexcept { return g_当前线程类型; }
inline void 置当前线程类型(int 类型) noexcept { g_当前线程类型 = 类型; }

// 进入物理线程入口 / 并行任务体时标记，离开时恢复进入前的类型。
// 搜索线程本体与 TBB 工作线程都标 XJS_THREAD_SEARCH（不区分 TBB 工作线程）。
class 作用域 {
public:
    explicit 作用域(int 类型) noexcept : m_旧类型(g_当前线程类型) { g_当前线程类型 = 类型; }
    ~作用域() { g_当前线程类型 = m_旧类型; }
    作用域(const 作用域&) = delete;
    作用域& operator=(const 作用域&) = delete;

private:
    int m_旧类型;
};

}  // namespace 迅捷搜::工具::线程类型