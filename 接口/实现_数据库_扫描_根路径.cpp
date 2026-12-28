// 接口/实现_数据库_扫描_根路径.cpp
// 枚举事件回调、进度线程，以及一条扫描根的入口（平台卷根枚举分派到 扫描根平台.h）。
#include "../xunjieso.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_map>

#include "../工具/线程类型.h"
#include "../引擎/引擎对象.h"
#include "扫描根平台.h"
#include "实现_数据库_内部.h"

namespace 迅捷搜::接口::数据库内部 {
namespace {

// 旧源 xunjieso.h:158-172 的枚举事件签名；回调由宿主在 ScanPath 前注册。
using 枚举进度回调 = int(XJS_CALL*)(void*, xjs_engine*, const char*, int, int);
using 枚举完成回调 = void(XJS_CALL*)(void*, xjs_engine*, int);
using 枚举终止回调 = void(XJS_CALL*)(void*, xjs_engine*, int);
using 枚举失败回调 = void(XJS_CALL*)(void*, xjs_engine*);

constexpr int 枚举终止_用户 = XJS_ENUM_TERMINATE_USER;  // 0
constexpr int 枚举终止_退出 = XJS_ENUM_TERMINATE_EXIT;  // 1

}  // namespace


void 触发枚举完成(xjs_engine* 引擎, int 毫秒) {
    const auto 回调 = reinterpret_cast<枚举完成回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_ENUM_COMPLETE]));
    if (回调 != nullptr) 回调(引擎->回调用户数据[XJS_EVENT_ENUM_COMPLETE], 引擎, 毫秒);
}

void 触发枚举终止(xjs_engine* 引擎, int 原因) {
    const auto 回调 = reinterpret_cast<枚举终止回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_ENUM_TERMINATED]));
    if (回调 != nullptr) 回调(引擎->回调用户数据[XJS_EVENT_ENUM_TERMINATED], 引擎, 原因);
}

// P2-32 / xunjieso.h:162：无可用盘符、遍历未开始即失败——全仓此前从未触发此事件。
void 触发枚举失败(xjs_engine* 引擎) {
    const auto 回调 = reinterpret_cast<枚举失败回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_ENUM_FAILED]));
    if (回调 != nullptr) 回调(引擎->回调用户数据[XJS_EVENT_ENUM_FAILED], 引擎);
}

// 旧源 ENUM_PROGRESS：遍历进度提示线程约每 50ms 回调一次；返回非 0 = 宿主请求停止。
// 回调本身不持引擎锁（调用方已持写锁），宿主只应按参数刷新 UI。
std::thread 启动枚举进度线程(xjs_engine* 引擎, std::atomic<bool>& 结束) {
    const auto 回调 = reinterpret_cast<枚举进度回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_ENUM_PROGRESS]));
    if (回调 == nullptr) return {};
    void* 用户数据 = 引擎->回调用户数据[XJS_EVENT_ENUM_PROGRESS];
    return std::thread([引擎, 回调, 用户数据, &结束] {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_ENUM_PROGRESS);
        while (!结束.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (结束.load(std::memory_order_relaxed)) break;
            const char 盘符 = 引擎->当前枚举盘符.load(std::memory_order_relaxed);
            char 文本[2] = {盘符 != 0 ? 盘符 : '?', '\0'};
            const int 总数 = 引擎->当前枚举总数.load(std::memory_order_relaxed);
            const int 已处理 = 引擎->当前枚举已处理.load(std::memory_order_relaxed);
            if (回调(用户数据, 引擎, 文本, 总数, 已处理) != 0) {
                引擎->停止遍历请求.store(true, std::memory_order_relaxed);
            }
        }
    });
}

// 扫描可由设置页“重扫”单独触发：已关闭自动同步的根不能因为重扫又被登记/启动监听。
bool 盘符自动同步已开(xjs_engine* 引擎, const std::string& 键) {
    bool 开启 = true;
    (void)迅捷搜::引擎::盘符自动同步_取(引擎, 键, 开启);
    return 开启;
}


// D-150/D-152/D-163：Windows NTFS 固定盘走 $MFT 直读、其余固定/可移动盘走 U 盘枚举；
// POSIX 只接管整卷根 "/"。平台实现见 接口/Windows|Unix/扫描根枚举_平台.cpp，失败统一回退
// std::filesystem 递归。除 "C:\\" 外也接受 "C:"/"C:/"（语义同为卷根）。
// 卷根判定（"C:" / "C:\" / "C:/"）：文件夹根一律不算卷根。
bool 是卷根路径(const std::filesystem::path& 根) {
    // 不读 path::string()：Windows 的 string() 走 ANSI 代码页（路径含非本地编码字符会抛
    // system_error）；这里只需要比较盘符/分隔符，直接读 native()（Windows=wchar_t，POSIX=char）。
    const auto 文本 = 根.native();
    using 字符 = std::filesystem::path::value_type;
    return (文本.size() == 2 && 文本[1] == 字符(':')) ||
           (文本.size() == 3 && 文本[1] == 字符(':') &&
            (文本[2] == 字符('\\') || 文本[2] == 字符('/')));
}

bool 扫描根路径(xjs_engine* 引擎, std::unordered_map<std::string, std::int32_t>& 目录表,
                const std::filesystem::path& 根) {
    // D-150/D-152/D-163：平台卷根枚举（Windows MFT/U 盘，POSIX "/"）由专用平台 TU 承担；
    // 失败/非卷根统一回退 std::filesystem 递归，保证非提权/非 NTFS 仍可建库。
    if (尝试平台扫描根(引擎, 根)) return true;
    return 扫描一条根路径(引擎, 目录表, 根);
}

}  // namespace 迅捷搜::接口::数据库内部
