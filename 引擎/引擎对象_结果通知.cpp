// 引擎/引擎对象_结果通知.cpp
// 结果登记表与变化通知：登记/注销、批量删除、单文件前后通知、锁外回调、候选序作废。
#include "引擎对象.h"

#include "../结果/结果对象.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace 迅捷搜::引擎 {

void 登记结果(xjs_engine* 引擎, xjs_result* 结果) {
    if (引擎 == nullptr || 结果 == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    引擎->结果登记.insert(结果);
}

bool 注销结果(xjs_engine* 引擎, xjs_result* 结果) {
    if (引擎 == nullptr || 结果 == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    if (引擎->正在搜索结果对象.load(std::memory_order_acquire) == 结果) {
        引擎->正在搜索结果对象.store(nullptr, std::memory_order_release);
    }
    return 引擎->结果登记.erase(结果) != 0;
}

bool 结果已登记(xjs_engine* 引擎, xjs_result* 结果) {
    if (引擎 == nullptr || 结果 == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    return 引擎->结果登记.find(结果) != 引擎->结果登记.end();
}

void 通知结果批量删除(xjs_engine* 引擎, const std::vector<std::int32_t>& 文件ID数组,
                      const std::uint64_t* ID位图, std::size_t 位图字节数) {
    // 旧源 文件同步更新:1577-1596 两段口径的写锁内段：只做结果行移除（批量、无宿主回调）。
    // 宿主变化回调由 通知结果变化回调 在锁释放后统一触发。
    if (引擎 == nullptr || 文件ID数组.empty()) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    for (xjs_result* 结果 : 引擎->结果登记) {
        if (结果 != nullptr && 结果->对象.是否有效.load(std::memory_order_acquire)) {
            结果->对象.批量移除文件ID(文件ID数组, ID位图, 位图字节数);
        }
    }
}

bool 通知结果单文件变化前(xjs_engine* 引擎, std::int32_t ID, int 变化类型) {
    // Q-022：写锁内、改库前。每个结果对象自己保存改前状态；有任一结果需要改后评估/刷新
    // 才让生产者调用 通知结果单文件变化后。锁外不碰宿主回调。
    if (引擎 == nullptr || ID < 0) {
        return false;
    }
    bool 需要后置 = false;
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    for (xjs_result* 结果 : 引擎->结果登记) {
        if (结果 == nullptr || !结果->对象.是否有效.load(std::memory_order_acquire)) {
            continue;
        }
        const auto 状态 = 结果->对象.准备文件变化(ID, 变化类型);
        需要后置 = 需要后置 || 状态.需要后置;
        // 普通修改未移除但仍在结果中：改后要发“变化(假)”刷新显示值。
        if (变化类型 == 3) {
            需要后置 = 需要后置 || 状态.改前在结果;
        }
    }
    return 需要后置;
}

void 通知结果单文件变化后(xjs_engine* 引擎, std::int32_t ID, int 变化类型) {
    // Q-022：写锁内、改库后。只改数组/挂待定事件，不触发宿主回调；
    // 批末 通知结果变化回调 统一把各结果的 待变化通知 抛到锁外。
    if (引擎 == nullptr || ID < 0) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    for (xjs_result* 结果 : 引擎->结果登记) {
        if (结果 == nullptr || !结果->对象.是否有效.load(std::memory_order_acquire)) {
            continue;
        }
        (void)结果->对象.完成文件变化(ID, 变化类型);
    }
}

void 通知结果变化回调(xjs_engine* 引擎) {
    // 旧源 :1577-1596 的锁外段（原版持读锁调用）：有待定移除的结果对象触发宿主变化回调。
    // 两段式（D-223 锁序铁律同族）：宿主变化回调完全可能在回调里 Create/Destroy 结果，
    // 持 结果登记锁 触发即同线程对非递归锁二次加锁自死锁，回调耗时也放大登记锁段。
    // 锁内只收集指针；锁外逐个触发，失效对象由 是否有效 原子位兜底。
    if (引擎 == nullptr) {
        return;
    }
    std::vector<xjs_result*> 待触发;
    {
        std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
        for (xjs_result* 结果 : 引擎->结果登记) {
            if (结果 != nullptr && 结果->对象.是否有效.load(std::memory_order_acquire)) {
                待触发.push_back(结果);
            }
        }
        // F-17：在飞计数的递增必须落在 登记锁 临界区内——收集快照与 fetch_add 之间，
        // 删除线程可先查 在飞==0 通过并 delete 快照对象 → 随后遍历触发段 UAF 读。
        // 锁内递增后，删除线程在计数回落前不可能通过 让路检查，窗口闭合。
        引擎->结果通知进行中.fetch_add(1, std::memory_order_acq_rel);
    }
    // 并发 Destroy（别的线程）摘登记入队后，删除线程可能在本次遍历中途 delete 快照里的
    // 对象——在飞计数让删除线程让路，保证 是否有效 的读取与触发都落在存活对象上；
    // 回调内 Destroy 自身/他人只入队不释放，无死锁路径。
    for (xjs_result* 结果 : 待触发) {
        if (!结果->对象.是否有效.load(std::memory_order_acquire)) {
            continue;
        }
        (void)结果->对象.触发待定变化事件();
    }
    引擎->结果通知进行中.fetch_sub(1, std::memory_order_acq_rel);
}

void 作废结果候选查询序(xjs_engine* 引擎) {
    // 默认序被重置/整库重建后，各结果手里的 m_等待查询ID 仍是旧库快照：
    // 非默认排序的窗口下次 Query 会拿它当扫描源 → 重建后新增/改名的行永远不出现。
    // 调用方已持引擎写锁（与 SetFilterJSON refresh_results 同一口径）。
    if (引擎 == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    for (xjs_result* 结果 : 引擎->结果登记) {
        if (结果 != nullptr) {
            结果->对象.刷新查询顺序();
        }
    }
}

bool 确保默认查询序已构建(xjs_engine* 引擎, int 超时毫秒) {
    if (引擎 == nullptr) {
        return true;
    }
    // 重建搜索资源 / 清库 / 同步恢复失败处置 会在写锁内整体替换 默认查询序 指针：
    // 凡读该指针或判 已构建 都必须在锁内（本线程已持读/写锁时 加读锁 重入直接放行）。
    const bool 原先持锁 = 引擎->锁.当前线程持读锁() || 引擎->锁.当前线程持写锁();
    if (!引擎->锁.加读锁(0)) {
        return false;
    }
    const bool 已好 = 引擎->默认查询序 == nullptr || 引擎->默认查询序->已构建();
    引擎->锁.解读锁();
    if (已好) {
        return true;
    }
    // 本线程已持读锁（搜索函数/完成回调里重入 Query 或 SetSortField）：升级为写锁会在
    // 解写锁时把调用方那层读锁一并收掉，只能跳过，交给之后正常查询构建。
    if (原先持锁) {
        return false;
    }
    const auto 超时 = static_cast<std::uint32_t>(超时毫秒 > 0 ? 超时毫秒 : 0);
    if (!引擎->锁.加写锁(超时)) {
        return false;
    }
    bool 成功 = true;
    if (引擎->默认查询序 != nullptr) {
        if (!引擎->默认查询序->已构建()) {
            引擎->默认查询序->刷新();
        }
        成功 = 引擎->默认查询序->已构建();
    }
    引擎->锁.解写锁();
    return 成功;
}

bool 确保索引已重建(xjs_engine* 引擎, int 超时毫秒) {
    if (引擎 == nullptr) {
        return true;
    }
    // 原子标志快路径：不碰 索引 指针（重建搜索资源在写锁内替换它）。
    if (引擎->索引已重建.load(std::memory_order_acquire)) {
        return true;
    }
    // 本线程只持读锁（只读回调里重入 Query / 搜索线程本体）：加写锁要等读者表清空（自己就在
    // 表里），会自等。与 确保默认查询序已构建 同口径直接跳过，交给之后正常查询；
    // 持写锁时 加写锁 是重入，照常放行。
    if (!引擎->锁.当前线程持写锁() && 引擎->锁.当前线程持读锁()) {
        return false;
    }
    const auto 超时 = static_cast<std::uint32_t>(超时毫秒 > 0 ? 超时毫秒 : 0);
    if (!引擎->锁.加写锁(超时)) {
        return false;
    }
    // 双检：等锁期间 保存 / 自动恢复同步 可能已建好，或 Load 已把 索引 换新。
    bool 成功 = true;
    if (引擎->索引 != nullptr && !引擎->索引已重建.load(std::memory_order_acquire)) {
        成功 = 引擎->索引->重建();
        if (成功) {
            引擎->索引已重建.store(true, std::memory_order_release);
        }
    }
    引擎->锁.解写锁();
    return 成功;
}

xjs_result* 取正在搜索结果(xjs_engine* 引擎) {
    return 引擎 == nullptr ? nullptr : 引擎->正在搜索结果对象.load(std::memory_order_acquire);
}

void 置正在搜索结果(xjs_engine* 引擎, xjs_result* 结果) {
    if (引擎 != nullptr) {
        引擎->正在搜索结果对象.store(结果, std::memory_order_release);
    }
}

}  // namespace 迅捷搜::引擎
