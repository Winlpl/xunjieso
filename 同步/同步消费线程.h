// 同步/同步消费线程.h
// 旧源：src/文件同步更新 同步线程主体（循环 弹出队列 → 改库；空闲让出 CPU）
//
// 跨平台（std::thread），便于单测；USN 读数线程因依赖 Windows 卷句柄，放 平台/Windows/。
// 空闲检查回调（原版 队列空分支 每 3 秒 检查分区移除/数据清理，引擎注入；可空）。
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include "同步消费者.h"

namespace 迅捷搜::同步 {

class 同步消费线程 {
public:
    同步消费线程(同步队列& 队列, 同步消费者& 消费者,
                 std::size_t 每批上限 = 4096, std::int64_t 窗口毫秒 = 100,
                 std::function<void()> 空闲检查回调 = {},
                 const std::atomic<std::size_t>* 每批上限源 = nullptr,
                 const std::atomic<std::int64_t>* 窗口毫秒源 = nullptr);
    ~同步消费线程();

    同步消费线程(const 同步消费线程&) = delete;
    同步消费线程& operator=(const 同步消费线程&) = delete;

    void 启动();
    void 停止();  // 置停止位并 join（析构也会调用）
    bool 运行中() const noexcept { return m_运行.load(); }

    // 空闲分支分段计时（性能统计 由消费者持有；这里只拿索引和一个不透明指针）。
    // 必须在 启动() 之前调用；缺省不统计（单测/无统计表）。
    void 置空闲统计(const 同步消费者::空闲计时配置& 配置) noexcept {
        m_空闲计时 = 配置;
    }

    同步消费者::统计 取统计() const;
    // 累计已处理的队列事件条数（诊断用：配合 GetPendingCount 可算实际消费速率）。
    std::uint64_t 已处理条数() const;

private:
    void 循环();

    同步队列& m_队列;
    同步消费者& m_消费者;
    std::size_t m_每批上限;
    std::int64_t m_窗口毫秒;
    // 运行期参数源（引擎注入，可空）：非空时循环每拍现读，宿主改值立即生效。
    // 指针指向引擎成员；引擎析构先停同步线程（join）再销毁成员，生命周期安全。
    const std::atomic<std::size_t>* m_每批上限源 = nullptr;
    const std::atomic<std::int64_t>* m_窗口毫秒源 = nullptr;
    std::function<void()> m_空闲检查回调;
    同步消费者::空闲计时配置 m_空闲计时{};
    std::thread m_线程;
    std::atomic<bool> m_运行{false};
    std::atomic<bool> m_停止{true};
    mutable std::mutex m_统计锁;
    同步消费者::统计 m_统计{};
};

}  // namespace 迅捷搜::同步
