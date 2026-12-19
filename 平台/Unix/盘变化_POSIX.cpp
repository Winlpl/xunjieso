// 平台/Unix/盘变化_POSIX.cpp
// Linux: netlink uevent（NETLINK_KOBJECT_UEVENT，只订阅 block 子系统）。
// macOS: DiskArbitration 的 appeared/disappeared 回调（FSEvents 之外唯一不建窗口的卷级通知）。
// 两者都只是“信号源”：只唤醒对账线程，不解析盘符、不读卷属性。
#include "../盘变化内部.h"
#include "../../工具/线程类型.h"

#if defined(__linux__)
#include <linux/netlink.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <string_view>
#include <thread>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <dispatch/dispatch.h>
#endif

#include <mutex>
#include <string>
#include <utility>

namespace 迅捷搜::平台 {
namespace {

#if defined(__linux__)

class Linux盘变化信号源 final : public 盘变化信号源 {
public:
    ~Linux盘变化信号源() override { 停止(); }

    bool 启动(std::function<void()> 唤醒, std::string* 错误) override {
        std::lock_guard<std::mutex> 锁(m_锁);
        if (m_套接字 >= 0) {
            m_唤醒 = std::move(唤醒);
            return true;
        }
        m_唤醒 = std::move(唤醒);
        m_套接字 = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
        if (m_套接字 < 0) {
            m_唤醒 = {};
            if (错误 != nullptr) {
                *错误 = std::string("netlink socket 失败: ") + std::strerror(errno);
            }
            return false;
        }
        sockaddr_nl 地址{};
        地址.nl_family = AF_NETLINK;
        地址.nl_groups = 1;  // kernel uevent 组
        if (::bind(m_套接字, reinterpret_cast<const sockaddr*>(&地址), sizeof(地址)) < 0) {
            const std::string 原因 = std::string("netlink bind 失败: ") + std::strerror(errno);
            ::close(m_套接字);
            m_套接字 = -1;
            m_唤醒 = {};
            if (错误 != nullptr) {
                *错误 = 原因;
            }
            return false;
        }
        m_运行.store(true, std::memory_order_release);
        m_线程 = std::thread([this] {
            迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DRIVE_WATCH);
            循环();
        });
        return true;
    }

    void 停止() override {
        m_运行.store(false, std::memory_order_release);
        if (m_线程.joinable()) {
            m_线程.join();
        }
        if (m_套接字 >= 0) {
            ::close(m_套接字);
            m_套接字 = -1;
        }
        std::lock_guard<std::mutex> 锁(m_锁);
        m_唤醒 = {};
    }

private:
    void 循环() {
        char 缓冲[4096];
        while (m_运行.load(std::memory_order_acquire)) {
            pollfd 描述符{};
            描述符.fd = m_套接字;
            描述符.events = POLLIN;
            const int 就绪 = ::poll(&描述符, 1, 100);
            if (就绪 <= 0) {
                continue;
            }
            const ssize_t 字节 = ::recv(m_套接字, 缓冲, sizeof(缓冲), 0);
            if (字节 <= 0) {
                continue;
            }
            // uevent 以 '\0' 分隔 KEY=VALUE；只看 block 子系统，add/remove/change 一律唤醒，
            // 反正盘符差异由共享位图对账决定。
            const std::string_view 文本(缓冲, static_cast<std::size_t>(字节));
            if (文本.find("SUBSYSTEM=block") == std::string_view::npos) {
                continue;
            }
            唤醒();
        }
    }

    void 唤醒() {
        std::function<void()> 回调;
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            回调 = m_唤醒;
        }
        if (回调) {
            回调();
        }
    }

    std::mutex m_锁;
    std::function<void()> m_唤醒;
    std::thread m_线程;
    std::atomic<bool> m_运行{false};
    int m_套接字 = -1;
};

#elif defined(__APPLE__)

class Mac盘变化信号源 final : public 盘变化信号源 {
public:
    ~Mac盘变化信号源() override { 停止(); }

    bool 启动(std::function<void()> 唤醒, std::string* 错误) override {
        std::lock_guard<std::mutex> 锁(m_锁);
        if (m_会话 != nullptr) {
            m_唤醒 = std::move(唤醒);
            return true;
        }
        m_唤醒 = std::move(唤醒);
        m_队列 = dispatch_queue_create("com.xunjieso.diskchange", nullptr);
        m_会话 = ::DASessionCreate(kCFAllocatorDefault);
        if (m_会话 == nullptr) {
            m_唤醒 = {};
            if (错误 != nullptr) {
                *错误 = "DASessionCreate 失败";
            }
            return false;
        }
        ::DASessionSetDispatchQueue(m_会话, m_队列);
        ::DARegisterDiskAppearedCallback(m_会话, nullptr, &Mac盘变化信号源::磁盘回调, this);
        ::DARegisterDiskDisappearedCallback(m_会话, nullptr, &Mac盘变化信号源::磁盘回调, this);
        return true;
    }

    void 停止() override {
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            if (m_会话 != nullptr) {
                ::DAUnregisterCallback(m_会话,
                                       reinterpret_cast<void*>(&Mac盘变化信号源::磁盘回调), this);
                ::DASessionSetDispatchQueue(m_会话, nullptr);
                CFRelease(m_会话);
                m_会话 = nullptr;
            }
            if (m_队列 != nullptr) {
#if !defined(OS_OBJECT_USE_OBJC) || !OS_OBJECT_USE_OBJC
                dispatch_release(m_队列);
#endif
                m_队列 = nullptr;
            }
            m_唤醒 = {};
        }
    }

private:
    static void 磁盘回调(DADiskRef 磁盘, void* 上下文) {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DRIVE_WATCH);
        if (磁盘 == nullptr || 上下文 == nullptr) {
            return;
        }
        static_cast<Mac盘变化信号源*>(上下文)->唤醒();
    }

    void 唤醒() {
        std::function<void()> 回调;
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            回调 = m_唤醒;
        }
        if (回调) {
            回调();
        }
    }

    std::mutex m_锁;
    std::function<void()> m_唤醒;
    DASessionRef m_会话 = nullptr;
    dispatch_queue_t m_队列 = nullptr;
};

#endif

}  // namespace

std::unique_ptr<盘变化信号源> 创建盘变化信号源() {
#if defined(__linux__)
    return std::make_unique<Linux盘变化信号源>();
#elif defined(__APPLE__)
    return std::make_unique<Mac盘变化信号源>();
#else
    return nullptr;  // 未覆盖平台：上层退回纯轮询
#endif
}

}  // namespace 迅捷搜::平台
