// 平台/Windows/盘变化_Windows.cpp
// Windows 盘变化信号源：CM_Register_Notification（Config Manager，系统线程回调）。
// 不建窗口、不挂消息泵、不依赖宿主线程模型；只报“卷接口有到达/移除”，
// 盘符是否真的挂上由 平台/盘变化.cpp 的位图对账决定。
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602  // CM_Register_Notification 需要 Windows 8+
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <cfgmgr32.h>

#pragma comment(lib, "Cfgmgr32.lib")

#include "../盘变化内部.h"
#include "../../工具/线程类型.h"

#include <mutex>
#include <string>
#include <utility>

namespace 迅捷搜::平台 {
namespace {

// GUID_DEVINTERFACE_VOLUME {53F5630D-B6BF-11D0-94F2-00A0C91EFB8B}
const GUID k卷设备接口 = {0x53f5630d,
                          0xb6bf,
                          0x11d0,
                          {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};

class Windows盘变化信号源 final : public 盘变化信号源 {
public:
    ~Windows盘变化信号源() override { 停止(); }

    bool 启动(std::function<void()> 唤醒, std::string* 错误) override {
        std::lock_guard<std::mutex> 锁(m_锁);
        if (m_通知 != nullptr) {
            m_唤醒 = std::move(唤醒);
            return true;
        }
        m_唤醒 = std::move(唤醒);
        CM_NOTIFY_FILTER 过滤{};
        过滤.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
        过滤.u.DeviceInterface.ClassGuid = k卷设备接口;
        const CONFIGRET 结果 = ::CM_Register_Notification(
            &过滤, this, reinterpret_cast<PCM_NOTIFY_CALLBACK>(&Windows盘变化信号源::通知回调),
            &m_通知);
        if (结果 != CR_SUCCESS) {
            m_通知 = nullptr;
            m_唤醒 = {};
            if (错误 != nullptr) {
                *错误 = "CM_Register_Notification 失败，CONFIGRET=" + std::to_string(结果);
            }
            return false;
        }
        return true;
    }

    void 停止() override {
        HCMNOTIFICATION 通知 = nullptr;
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            通知 = m_通知;
            m_通知 = nullptr;
        }
        if (通知 != nullptr) {
            // 文档保证返回时所有在途回调都已结束，因此随后清回调是安全的。
            ::CM_Unregister_Notification(通知);
        }
        std::lock_guard<std::mutex> 锁(m_锁);
        m_唤醒 = {};
    }

private:
    static DWORD __stdcall 通知回调(PCM_NOTIFY_EVENT_DATA 数据, PVOID 上下文) {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DRIVE_WATCH);
        if (数据 == nullptr || 上下文 == nullptr) {
            return ERROR_SUCCESS;
        }
        // 到达和移除都只当“可能有变化”：接口到达不等于盘符已挂载，移除也可能只是
        // 卷离线而盘符仍在，具体差异交给位图对账，避免在系统回调线程里做重活。
        static_cast<Windows盘变化信号源*>(上下文)->唤醒();
        return ERROR_SUCCESS;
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
    HCMNOTIFICATION m_通知 = nullptr;
    std::function<void()> m_唤醒;
};

}  // namespace

std::unique_ptr<盘变化信号源> 创建盘变化信号源() {
    return std::make_unique<Windows盘变化信号源>();
}

}  // namespace 迅捷搜::平台
