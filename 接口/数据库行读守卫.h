// 接口/数据库行读守卫.h
// 数据库只读导出面的统一门禁：引擎非空 → 非遍历中 → 加读锁(0)，析构释放。
// 由 实现_数据库.cpp 及按域拆出的实现文件共用，避免每个导出各写一套门禁。
#pragma once

#include "../xunjieso.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "../引擎/引擎对象.h"
#include "实现_数据库_内部.h"

namespace 迅捷搜::接口::数据库内部 {

// 只读导出面的统一门禁 + 引擎读锁 RAII。
// 原本约 30 个只读导出逐字重复同一段四重门禁（引擎非空 → 拦截遍历中 → 加读锁(0) →
// 手写 解读锁 配对），约 1700 行样板；口径一改就要改 30 处，必然漏（GetFileCount/
// GetFileCountEX 就已经漏成另一套口径）。收口成这一个守卫：
//   构造 = 走完前三步；operator bool = 三步全过；析构 = 释放读锁。
// 用 RAII 而不是手写配对：读锁内会回调宿主（TraverseChildrenIds 的 callback）与做
// 字符串/JSON 构造，抛异常时手写的 解读锁() 会在栈展开中漏掉 → 引擎读锁永久泄漏，
// 此后所有写者永久阻塞。
// 线程类型快速路径：搜索线程（搜索线程本体 / 搜索并行工作线程 / xjs_result_ParallelForEach
// 的工作线程，统一 TLS=XJS_THREAD_SEARCH）运行时，其控制线程已全程持引擎读锁，只读访问
// 不会与写者冲突；若仍每次 getter 都 加读锁/解读锁，多线程并行取列会全挤在读写锁的
// 单互斥上（每行 1~5 次锁操作），并行反而比串行慢。故该线程类型下直接放行、不加锁。
class 行读守卫 {
public:
    explicit 行读守卫(xjs_engine* 引擎) : m_引擎(引擎) {
        if (m_引擎 == nullptr || 拦截遍历中(m_引擎)) {
            return;
        }
        if (迅捷搜::工具::线程类型::取当前线程类型() == XJS_THREAD_SEARCH) {
            m_外层已持读锁 = true;
            return;
        }
        m_已加锁 = m_引擎->锁.加读锁(0);  // 0 = 拿不到就返回，不等待
        if (!m_已加锁) {
            迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        }
    }
    ~行读守卫() {
        if (m_已加锁) {
            m_引擎->锁.解读锁();
        }
    }
    行读守卫(const 行读守卫&) = delete;
    行读守卫& operator=(const 行读守卫&) = delete;

    // 门禁全过：引擎非空 + 不在遍历中 + 已持读锁（或外层搜索/并行回调已持读锁）
    [[nodiscard]] explicit operator bool() const noexcept { return m_已加锁 || m_外层已持读锁; }

private:
    xjs_engine* m_引擎 = nullptr;
    bool m_已加锁 = false;
    bool m_外层已持读锁 = false;
};

}  // namespace 迅捷搜::接口::数据库内部
