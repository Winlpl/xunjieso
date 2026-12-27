// 结果对象并行回调：对已有搜索结果逐行并行触发宿主回调（通用并行遍历/聚合原语）。
// 说明：公开 C ABI 导出，见 xunjieso.h 的 xjs_result_ParallelForEach / xjs_result_ParallelRowCallback。
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"
#include "../结果/结果对象.h"
#include "../平台/线程池.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "结果_内部.h"
#include "线程门禁.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::接口::结果可用;
using 迅捷搜::接口::结果拦截遍历中;

constexpr int k每块行数 = 2048;
constexpr int k最大线程数 = 64;

// 整个并行回调期间持引擎读锁：与搜索线程同口径，保证数据库/默认查询序不被写者替换；
// 并行工作线程（TLS=XJS_THREAD_SEARCH）内的只读导出（行读守卫）据此免逐行加解锁。
struct 引擎读锁守卫 {
    xjs_engine* 引擎 = nullptr;
    bool 已加锁 = false;

    explicit 引擎读锁守卫(xjs_engine* 引擎句柄) : 引擎(引擎句柄) {
        if (引擎 != nullptr) {
            已加锁 = 引擎->锁.加读锁(0);
        }
    }
    ~引擎读锁守卫() {
        if (引擎 != nullptr && 已加锁) {
            引擎->锁.解读锁();
        }
    }
    引擎读锁守卫(const 引擎读锁守卫&) = delete;
    引擎读锁守卫& operator=(const 引擎读锁守卫&) = delete;
};

}  // namespace

XJS_API int XJS_CALL xjs_result_ParallelForEach(
    xjs_engine* engine,
    xjs_result* result,
    int threadCount,
    xjs_result_ParallelRowCallback callback,
    void* userData,
    int startIndex,
    int rowCount) {
    if (!结果可用(result)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    if (engine == nullptr || result->引擎 != engine || callback == nullptr ||
        startIndex < 0 || rowCount < 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    // 引擎内部线程/持锁上下文内调用会与并行工作线程的只读锁/结果锁形成嵌套或死锁，显式拒绝。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return 0;
    }
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return 0;
    }
    if (结果拦截遍历中(engine)) {
        return 0;
    }
    if (result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return 0;
    }

    // 全程持引擎读锁（门禁已保证调用线程此前未持锁）：写者（同步/重建）不会在回调期间改库。
    引擎读锁守卫 读锁(engine);
    if (!读锁.已加锁) {
        置错误码(XJS_ERROR_DB_BUSY);
        return 0;
    }

    const std::size_t 原始数量 = result->对象.取结果数量();
    if (原始数量 == 0) {
        return 0;
    }
    const int 总数量 = 原始数量 > static_cast<std::size_t>(INT_MAX)
                           ? INT_MAX
                           : static_cast<int>(原始数量);
    if (startIndex >= 总数量) {
        return 0;
    }
    // 范围 [处理起, 处理止)：rowCount=0 表示到末尾；加法用 64 位防溢出。
    const long long 止长 = rowCount == 0
                               ? static_cast<long long>(总数量)
                               : static_cast<long long>(startIndex) + rowCount;
    const int 处理起 = startIndex;
    const int 处理止 = 止长 > 总数量 ? 总数量 : static_cast<int>(止长);
    if (处理起 >= 处理止) {
        return 0;
    }

    int 线程数 = threadCount;
    if (线程数 <= 0) {
        const unsigned 硬件 = std::thread::hardware_concurrency();
        线程数 = 硬件 > 0 ? static_cast<int>(硬件) : 1;
    }
    线程数 = std::max(1, std::min(线程数, k最大线程数));

    std::atomic<bool> 停止{false};
    std::atomic<long long> 已调用{0};

    // 每块先一次性复制块内文件 ID（单次结果锁），再逐行触发回调，避免每行取 ID 的锁开销。
    auto 处理区间 = [&](int 起, int 止) {
        迅捷搜::工具::线程类型::作用域 类型守卫(XJS_THREAD_SEARCH);
        if (停止.load(std::memory_order_relaxed) || 起 >= 止) {
            return;
        }
        const int 长度 = 止 - 起;
        std::vector<int> 块ID(static_cast<std::size_t>(长度));
        const int 实际 = result->对象.复制范围ID(起, 块ID.data(), 长度);
        for (int j = 0; j < 实际; ++j) {
            if (停止.load(std::memory_order_relaxed)) {
                break;
            }
            const int 行号 = 起 + j;
            const int 文件ID = 块ID[static_cast<std::size_t>(j)];
            已调用.fetch_add(1, std::memory_order_relaxed);
            if (callback(engine, result, 行号, 文件ID, userData) != 0) {
                停止.store(true, std::memory_order_relaxed);
                break;
            }
        }
    };

    const int 范围行数 = 处理止 - 处理起;
    if (线程数 <= 1 || 范围行数 <= k每块行数) {
        处理区间(处理起, 处理止);
        return static_cast<int>(std::min<long long>(已调用.load(std::memory_order_relaxed), INT_MAX));
    }

    /* 复用引擎常驻搜索线程池（不再每次新建/销毁一批 OS 线程）。
       只切 线程数 个连续大块（索引 0..线程数-1 各执行一次），无论 TBB 如何调度，
       同时执行的回调数严格不超过 threadCount（满足 C API 并发上限契约）。
       搜索线程（TLS=XJS_THREAD_SEARCH）内不能向同一搜索池派任务嵌套等待，回退分块串行。 */
    if (engine->搜索线程池.已启动() && !迅捷搜::接口::线程门禁::是搜索线程()) {
        const int 块数 = std::min(线程数, 范围行数);
        const long long 块长 = (static_cast<long long>(范围行数) + 块数 - 1) / 块数;
        迅捷搜::平台::任务组 组;
        迅捷搜::平台::并行循环(engine->搜索线程池, 组, 0, static_cast<std::size_t>(块数),
                               [&](std::size_t 块号) {
                                   const long long 起 = static_cast<long long>(处理起) + 块号 * 块长;
                                   const long long 止 = std::min<long long>(处理止, 起 + 块长);
                                   if (起 < 止) 处理区间(static_cast<int>(起), static_cast<int>(止));
                               });
    } else {
        for (int 起 = 处理起; 起 < 处理止; 起 += k每块行数)
            处理区间(起, std::min(处理止, 起 + k每块行数));
    }
    return static_cast<int>(std::min<long long>(已调用.load(std::memory_order_relaxed), INT_MAX));
}
