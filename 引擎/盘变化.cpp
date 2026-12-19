// 引擎/盘变化.cpp
// 盘变化监视的引擎装配层：平台监视器只负责发现卷到达/移除，这里把事件转成
// 引擎事件（到达=18，移除复用 17 的单盘收尾），线程/队列生命周期挂在同步域上。
#include "引擎对象.h"
#include "../xunjieso.h"

#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::引擎 {
namespace {

// 宿主长时间不 Start 同步时事件会攒着；只保留最近 64 条，盘符级事件重复丢弃无害。
constexpr std::size_t 待派发上限 = 64;

void 收事件(xjs_engine* 引擎, const 迅捷搜::平台::卷变化事件& 事件) {
    if (引擎 == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->盘变化.锁);
    if (引擎->盘变化.待派发.size() >= 待派发上限) {
        引擎->盘变化.待派发.erase(引擎->盘变化.待派发.begin());
    }
    引擎->盘变化.待派发.push_back(事件);
}

}  // namespace

bool 启动盘变化监视(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> 生命周期锁(引擎->盘变化.生命周期锁);
    if (!引擎->盘变化.已启用.load(std::memory_order_acquire)) {
        return false;
    }
    if (引擎->盘变化.监视 && 引擎->盘变化.监视->正在运行()) {
        return true;
    }
    std::unique_ptr<迅捷搜::平台::盘变化监视器> 监视 = 迅捷搜::平台::创建盘变化监视器();
    if (!监视) {
        return false;
    }
    std::string 错误;
    if (!监视->启动([引擎](const 迅捷搜::平台::卷变化事件& 事件) { 收事件(引擎, 事件); }, &错误)) {
        return false;
    }
    引擎->盘变化.监视 = std::move(监视);
    return true;
}

void 停止盘变化监视(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> 生命周期锁(引擎->盘变化.生命周期锁);
    if (引擎->盘变化.监视) {
        引擎->盘变化.监视->停止();
        引擎->盘变化.监视.reset();
    }
    std::lock_guard<std::mutex> 队列锁(引擎->盘变化.锁);
    引擎->盘变化.待派发.clear();
}

void 派发盘变化(xjs_engine* 引擎) {
    if (引擎 == nullptr || 引擎->数据库状态 != XJS_DB_STATE_IDLE) {
        return;  // 扫描/加载期间盘符表在重建，事件留在队列下一拍再派发
    }
    std::vector<迅捷搜::平台::卷变化事件> 事件;
    {
        std::lock_guard<std::mutex> 锁(引擎->盘变化.锁);
        if (引擎->盘变化.待派发.empty()) {
            return;
        }
        事件.swap(引擎->盘变化.待派发);
    }
    for (const 迅捷搜::平台::卷变化事件& 项 : 事件) {
        if (项.盘符 < 'A' || 项.盘符 > 'Z') {
            continue;
        }
        if (项.类型 == 迅捷搜::平台::卷变化类型::移除) {
            // 事件可能在扫描期间排队，派发时盘又插回来了：位图已恢复，旧移除作废。
            if (迅捷搜::平台::创建卷提供器()->卷存在(项.盘符)) {
                continue;
            }
            处理分区被移除(引擎, 项.盘符, 项.根路径);
            continue;
        }
        if (引擎->回调函数[XJS_EVENT_SYNC_PARTITION_ADDED] == nullptr) {
            continue;
        }
        const auto 回调 = reinterpret_cast<int (*)(void*, xjs_engine*, const char*)>(
            const_cast<void*>(引擎->回调函数[XJS_EVENT_SYNC_PARTITION_ADDED]));
        const std::string 盘符文本 =
            (!迅捷搜::平台::平台有盘符() && !项.根路径.empty())
                ? 项.根路径
                : std::string(1, 项.盘符) + ":";
        (void)回调(引擎->回调用户数据[XJS_EVENT_SYNC_PARTITION_ADDED], 引擎, 盘符文本.c_str());
    }
}

}  // namespace 迅捷搜::引擎
