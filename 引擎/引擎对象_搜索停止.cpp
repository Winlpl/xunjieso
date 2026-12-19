// 引擎/引擎对象_搜索停止.cpp
// 停止当前搜索与单个结果搜索，以及结果已创建事件触发。
#include "引擎对象.h"

#include "../xunjieso.h"
#include "../结果/结果对象.h"

#include <mutex>
#include <thread>

namespace 迅捷搜::引擎 {

void 停止当前搜索_持锁(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return;
    }
    // 旧源 API:4480-4495 停止搜索：任务组停止执行，搜索线程下一检查点退出。
    // 任务/组是每轮 Query 的独立副本（见 引擎对象.h）：这里只打当前那一份，
    // 被覆盖的旧线程手里那份保持「已放弃/已取消」，不会因新一轮重建而复活。
    if (引擎->当前搜索任务) {
        引擎->当前搜索任务->已放弃.store(true, std::memory_order_relaxed);
    }
    if (引擎->搜索任务组) {
        引擎->搜索任务组->停止执行();
    }
    if (引擎->搜索线程.joinable()) {
        // CancelSearch(waitStop) 可能在搜索线程自己的事件回调里调用；不能 join 自己。
        if (引擎->搜索线程.get_id() != std::this_thread::get_id()) {
            引擎->搜索线程.join();
        } else {
            // B2：搜索线程在回调里重入 Query 时走这里。不能 join 自己，但也不能把
            // joinable 的 std::thread 留在原地 —— 调用方紧接着要给它赋新线程，
            // 对 joinable 对象赋值会 std::terminate（改前实测退出码 127）。
            // 旧线程的 lambda 持有自己那份任务/任务组，已置放弃且任务组已取消，
            // 放行后会在下一检查点退出；detach 后它自行跑完退出。
            引擎->搜索线程.detach();
        }
    }
    引擎->当前搜索对象 = nullptr;
    引擎->搜索线程ID = std::thread::id{};
    引擎->搜索线程停止.store(false, std::memory_order_relaxed);
    引擎->正在搜索.store(false, std::memory_order_relaxed);
    置正在搜索结果(引擎, nullptr);
    // 当前代的任务/组在这里脱钩；旧线程的 lambda 仍持有自己的 shared_ptr（对象不会悬垂）。
    引擎->当前搜索任务.reset();
    引擎->搜索任务组.reset();
}

void 停止当前搜索(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->搜索线程锁);
    停止当前搜索_持锁(引擎);
}

void 等待当前搜索停止(xjs_engine* 引擎) {
    停止当前搜索(引擎);
}

bool 停止结果搜索(xjs_engine* 引擎, xjs_result* 结果) {
    if (引擎 == nullptr || 结果 == nullptr) {
        return true;
    }
    std::lock_guard<std::mutex> 锁(引擎->搜索线程锁);
    if (引擎->当前搜索对象 != 结果) {
        return true;
    }
    if (引擎->搜索线程.joinable() && 引擎->搜索线程.get_id() == std::this_thread::get_id()) {
        return false;  // 搜索线程回调内销毁自身结果：不能 join 自己，拒绝删除
    }
    停止当前搜索_持锁(引擎);
    return true;
}

void 触发结果已创建(xjs_engine* 引擎, xjs_result* 结果) {
    using 创建回调 = void (*)(void*, xjs_engine*, xjs_result*);
    if (引擎 == nullptr || 结果 == nullptr) {
        return;
    }
    // 旧源 API:850-883：登记完成后调用 _事件_搜索结果_已创建，调用线程同步触发。
    const auto 回调 = reinterpret_cast<创建回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_RESULT_CREATE]));
    if (回调 != nullptr) {
        回调(引擎->回调用户数据[XJS_EVENT_RESULT_CREATE], 引擎, 结果);
    }
}

}  // namespace 迅捷搜::引擎
