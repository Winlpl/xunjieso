// 平台/盘变化.cpp
// 盘变化监视器的唯一共用实现：平台只报“可能有变化”，盘符差异统一在这里按
// 卷提供器::取卷位图 对账。这样三平台的语义差（Windows 卷接口早于盘符挂载 /
// Linux uevent 只给内核设备名 / macOS DADisk）全部被“信号 + 位图 diff”吸收，
// 去抖、兜底对账、线程生命周期也只有一份。
#include "盘变化内部.h"
#include "平台.h"
#include "../工具/线程类型.h"

#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace 迅捷搜::平台 {
namespace {

constexpr std::chrono::milliseconds 兜底对账间隔{10000};
constexpr std::chrono::milliseconds 同盘去抖窗口{500};

std::size_t 事件槽(卷变化类型 类型) {
    return 类型 == 卷变化类型::到达 ? 0 : 1;
}

class 盘变化监视器实现 final : public 盘变化监视器 {
public:
    盘变化监视器实现(std::unique_ptr<盘变化信号源> 信号源, std::unique_ptr<卷提供器> 卷源)
        : m_信号源(std::move(信号源)), m_卷提供器(std::move(卷源)) {}

    ~盘变化监视器实现() override { 停止(); }

    bool 启动(const std::function<void(const 卷变化事件&)>& 回调, std::string* 错误) override {
        std::lock_guard<std::mutex> 生命周期锁(m_生命周期锁);
        if (m_运行.load(std::memory_order_acquire)) {
            return true;
        }
        if (!m_卷提供器) {
            if (错误 != nullptr) *错误 = "无卷提供器";
            return false;
        }
        m_回调 = 回调;
        m_上次位图 = m_卷提供器->取卷位图();
        m_上次卷表 = m_卷提供器->枚举卷();
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            m_停止 = false;
            m_唤醒 = false;
        }
        // 事件源失败（平台不支持/无权限/容器里 netlink 被挡）不视为致命：继续纯轮询。
        if (m_信号源) {
            std::string 源错误;
            if (!m_信号源->启动([this] { 唤醒(); }, &源错误) && 错误 != nullptr && 错误->empty()) {
                *错误 = 源错误;
            }
        }
        m_运行.store(true, std::memory_order_release);
        m_线程 = std::thread([this] {
            迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DRIVE_WATCH);
            线程循环();
        });
        return true;
    }

    void 停止() override {
        std::lock_guard<std::mutex> 生命周期锁(m_生命周期锁);
        if (m_信号源) {
            m_信号源->停止();
        }
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            m_停止 = true;
        }
        m_条件.notify_all();
        if (m_线程.joinable()) {
            if (m_线程.get_id() == std::this_thread::get_id()) {
                m_线程.detach();
            } else {
                m_线程.join();
            }
        }
        m_运行.store(false, std::memory_order_release);
        m_回调 = {};
    }

    bool 正在运行() const override { return m_运行.load(std::memory_order_acquire); }

private:
    void 唤醒() {
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            m_唤醒 = true;
        }
        m_条件.notify_one();
    }

    void 线程循环() {
        while (true) {
            std::unique_lock<std::mutex> 锁(m_锁);
            m_条件.wait_for(锁, 兜底对账间隔, [this] { return m_停止 || m_唤醒; });
            if (m_停止) {
                break;
            }
            m_唤醒 = false;
            锁.unlock();
            对账();
        }
    }

    void 对账() {
        const std::uint32_t 新位图 = m_卷提供器->取卷位图();
        if (新位图 == m_上次位图) {
            return;
        }
        const std::vector<卷信息> 卷表 = m_卷提供器->枚举卷();
        std::vector<卷变化事件> 事件 = 计算盘变化(m_上次位图, 新位图, 卷表);
        // 移除事件在纯函数里拿不到已消失卷的根路径（当前卷表里已经没有它），
        // 这里用上一拍卷表补齐，POSIX 上宿主才能按挂载点清索引/摘监听。
        for (卷变化事件& 项 : 事件) {
            if (项.类型 != 卷变化类型::移除 || !项.根路径.empty()) {
                continue;
            }
            for (const 卷信息& 旧卷 : m_上次卷表) {
                if (旧卷.盘符 != 项.盘符) {
                    continue;
                }
                项.根路径 = 旧卷.根路径;
                项.类型值 = 旧卷.类型;
                break;
            }
        }
        m_上次位图 = 新位图;
        m_上次卷表 = 卷表;
        const auto 现在 = std::chrono::steady_clock::now();
        for (const 卷变化事件& 项 : 事件) {
            if (项.盘符 < 'A' || 项.盘符 > 'Z') {
                continue;
            }
            const std::size_t 槽 = static_cast<std::size_t>(项.盘符 - 'A');
            const std::size_t 型 = 事件槽(项.类型);
            if (m_有上次事件[槽][型] && 现在 - m_上次事件[槽][型] < 同盘去抖窗口) {
                continue;
            }
            m_有上次事件[槽][型] = true;
            m_上次事件[槽][型] = 现在;
            if (m_回调) {
                m_回调(项);
            }
        }
    }

    std::unique_ptr<盘变化信号源> m_信号源;
    std::unique_ptr<卷提供器> m_卷提供器;
    std::function<void(const 卷变化事件&)> m_回调;
    std::mutex m_生命周期锁;
    std::mutex  m_锁;
    std::condition_variable m_条件;
    std::thread m_线程;
    bool m_停止 = true;
    bool m_唤醒 = false;
    std::atomic<bool> m_运行{false};
    std::uint32_t m_上次位图 = 0;
    std::vector<卷信息> m_上次卷表;
    std::array<std::array<bool, 2>, 26> m_有上次事件{};
    std::array<std::array<std::chrono::steady_clock::time_point, 2>, 26> m_上次事件{};
};

}  // namespace

std::vector<卷变化事件> 计算盘变化(std::uint32_t 旧位图, std::uint32_t 新位图,
                                    const std::vector<卷信息>& 当前卷) {
    const 卷信息* 卷表[26] = {};
    for (const 卷信息& 项 : 当前卷) {
        if (项.盘符 >= 'A' && 项.盘符 <= 'Z') {
            卷表[项.盘符 - 'A'] = &项;
        }
    }
    std::vector<卷变化事件> 结果;
    for (int 序号 = 0; 序号 < 26; ++序号) {
        const std::uint32_t 位 = 1u << 序号;
        const bool 旧有 = (旧位图 & 位) != 0;
        const bool 新有 = (新位图 & 位) != 0;
        if (旧有 == 新有) {
            continue;
        }
        卷变化事件 事件;
        事件.类型 = 新有 ? 卷变化类型::到达 : 卷变化类型::移除;
        事件.盘符 = static_cast<char>('A' + 序号);
        if (新有 && 卷表[序号] != nullptr) {
            事件.类型值 = 卷表[序号]->类型;
            事件.根路径 = 卷表[序号]->根路径;
        }
        结果.push_back(std::move(事件));
    }
    return 结果;
}

std::unique_ptr<盘变化监视器> 创建盘变化监视器_注入(
    std::unique_ptr<盘变化信号源> 信号源, std::unique_ptr<卷提供器> 卷源) {
    if (!卷源) {
        卷源 = 创建卷提供器();
    }
    return std::make_unique<盘变化监视器实现>(std::move(信号源), std::move(卷源));
}

std::unique_ptr<盘变化监视器> 创建盘变化监视器() {
    return 创建盘变化监视器_注入(创建盘变化信号源(), 创建卷提供器());
}

}  // namespace 迅捷搜::平台
