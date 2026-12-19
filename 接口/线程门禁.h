// 接口/线程门禁.h
// 公开 C API 的线程类型门禁（D-474，2026-12-19）。
//
// 背景：引擎内部线程（搜索线程本体 / 搜索并行工作线程 / 加载 / 扫描 / 同步 / 图标 ...）
// 在回调里调用宿主代码时，物理线程仍是引擎内部线程。宿主若在这些回调里调公开写库 /
// 改引擎状态 / 操作引擎读写锁 / 销毁引擎等导出，轻则重入把引擎状态改坏，重则在
// "0 超时=无限等待" 的读写锁上自锁死。统一在这里显式拒绝并置
// XJS_ERROR_THREAD_FORBIDDEN（73），不再静默失败 / 阻塞 / 死锁。
//
// 口径：
//   - 只拦"写 / 改状态 / 加解锁 / 销毁"类导出；只读导出与结果对象本地修改不拦。
//   - 任何内部线程都拦：拒内部线程（加载 / 扫描 / 同步 / 图标 / 搜索 ...）。
//   - 只拦搜索线程：拒搜索线程（搜索本体 + 并行工作线程）。
//   - 只拦搜索并行工作线程：拒搜索工作线程（TBB 工作线程不持有引擎读锁记录，
//     旧实现会让它进 加写锁(0) 永久死锁；搜索线程本体保留原有拒绝语义）。
//   - 锁上下文（D-475）：宿主回调触发时引擎可能已持读/写锁（TraverseChildrenIds
//     回调持读锁；宿主线程上的结果变化回调由删除路径持写锁等）。此时再调写库 /
//     改状态 / 加解锁 / 销毁引擎 / 等待 join 类导出会自锁死或与外层锁互等；统一用
//     拒持读锁 / 拒持引擎锁 显式拒绝并置 73。已持写锁的同线程内部重入仍流经内部
//     开关可写，不在这里一刀切。
#pragma once

#include <thread>

#include "../xunjieso.h"
#include "../引擎/引擎对象.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"

namespace 迅捷搜::接口::线程门禁 {

// 引擎内部线程：非外部线程且非主线程（TLS 类型见 xjs_GetCurrentThreadType）。
inline bool 是引擎内部线程() noexcept {
    const int 类型 = 迅捷搜::工具::线程类型::取当前线程类型();
    return 类型 != XJS_THREAD_EXTERNAL && 类型 != XJS_THREAD_MAIN;
}

// 搜索线程类型：搜索线程本体与搜索并行工作线程统一标 XJS_THREAD_SEARCH。
inline bool 是搜索线程() noexcept {
    return 迅捷搜::工具::线程类型::取当前线程类型() == XJS_THREAD_SEARCH;
}

// 搜索线程本体（搜索线程字段记录的物理线程；并行工作线程不算）。
inline bool 是搜索线程本体(const xjs_engine* 引擎) noexcept {
    return 引擎 != nullptr && 引擎->搜索线程.joinable() &&
           引擎->搜索线程.get_id() == std::this_thread::get_id();
}

// 命中返回 true 并置错误码；调用方直接按失败返回。
inline bool 拒内部线程() noexcept {
    if (!是引擎内部线程()) {
        return false;
    }
    迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
    return true;
}

inline bool 拒搜索线程() noexcept {
    if (!是搜索线程()) {
        return false;
    }
    迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
    return true;
}

inline bool 拒搜索工作线程(const xjs_engine* 引擎) noexcept {
    if (!是搜索线程() || 是搜索线程本体(引擎)) {
        return false;
    }
    迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
    return true;
}

// 当前线程是否持有该引擎读锁或写锁（写锁内含升级读层；两者任一为真）。
inline bool 持引擎锁(const xjs_engine* 引擎) noexcept {
    if (引擎 == nullptr) {
        return false;
    }
    if (引擎->锁.当前线程持写锁()) {
        return true;
    }
    return 引擎->锁.当前线程持读锁();
}

// 宿主回调持引擎锁期间禁止再做写/改状态/加解锁/销毁/等待 join 类操作。
// 命中置 XJS_ERROR_THREAD_FORBIDDEN(73) 并返回 true。
inline bool 拒持引擎锁(const xjs_engine* 引擎) noexcept {
    if (!持引擎锁(引擎)) {
        return false;
    }
    迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
    return true;
}

// 只拦"纯读锁持有者"（持写锁时同线程重入写锁安全，不算死锁；写层由调用方自己决定）。
// 典型：读锁回调内直接调 加写锁(0) 会无限自等。
inline bool 拒持读锁(const xjs_engine* 引擎) noexcept {
    if (引擎 == nullptr) {
        return false;
    }
    if (!引擎->锁.当前线程持读锁() || 引擎->锁.当前线程持写锁()) {
        return false;
    }
    迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
    return true;
}

}  // namespace 迅捷搜::接口::线程门禁