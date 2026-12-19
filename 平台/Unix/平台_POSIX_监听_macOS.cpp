// 平台/Unix/平台_POSIX_监听_macOS.cpp
// macOS FSEvents 变更监听；Linux inotify 实现见 平台_POSIX_监听_Linux.cpp。
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"
#include "../../工具/线程类型.h"

namespace 迅捷搜::平台 {

class POSIX变更监听器 final : public 变更监听器 {
public:
    ~POSIX变更监听器() override { 停止(); }

    bool 启动(char 盘符, const 变更断点& 起始,
              const std::function<bool(const 变更事件&)>& 回调, std::string* 错误) override {
        if (盘符 != '/' && 盘符 != 'A') {
            if (错误 != nullptr) {
                *错误 = "POSIX 变更监听只接受根路径 /（目录级监听请用 启动路径）";
            }
            return false;
        }
        return 启动路径("/", 起始, 回调, 错误);
    }

    bool 启动路径(std::string_view 根路径, const 变更断点& 起始,
                 const std::function<bool(const 变更事件&)>& 回调, std::string* 错误) override {
        (void)起始;
        停止();
        if (根路径.empty() || 根路径.front() != '/') {
            if (错误 != nullptr) {
                *错误 = "变更监听根路径必须是绝对路径";
            }
            return false;
        }
        const std::string 根(根路径);
        struct stat 根信息 {};
        if (::stat(根.c_str(), &根信息) != 0 || !S_ISDIR(根信息.st_mode)) {
            if (错误 != nullptr) {
                *错误 = "变更监听根路径不存在或不是目录";
            }
            return false;
        }
        /* FSEvents 返回的是 **真实路径**（/tmp → /private/tmp、/var → /private/var）。
           监听根却可能是用户给的符号链接路径；不折回原前缀，同步消费者按路径查库
           会永远查不到（ScanPath 实时入库在 macOS 上恒失败）。启动时记一份真实根，
           回调里只在确有前缀关系时把事件路径换回用户根的口径。 */
        std::string 真实根;
        if (char* 解析 = ::realpath(根.c_str(), nullptr); 解析 != nullptr) {
            真实根 = 解析;
            ::free(解析);
        }
        CFStringRef 根串 = CFStringCreateWithCString(kCFAllocatorDefault, 根.c_str(),
                                                    kCFStringEncodingUTF8);
        if (根串 == nullptr) {
            if (错误 != nullptr) {
                *错误 = "FSEvents 根路径转 CFString 失败";
            }
            return false;
        }
        const void* 路径值[1] = {根串};
        CFArrayRef 路径表 = CFArrayCreate(kCFAllocatorDefault, 路径值, 1, &kCFTypeArrayCallBacks);
        CFRelease(根串);
        if (路径表 == nullptr) {
            if (错误 != nullptr) {
                *错误 = "FSEvents 监听路径数组创建失败";
            }
            return false;
        }
        FSEventStreamContext 上下文{};
        上下文.info = this;
        const FSEventStreamCreateFlags 创建标志 =
            kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer |
            kFSEventStreamCreateFlagWatchRoot;
        m_流 = FSEventStreamCreate(kCFAllocatorDefault, &FSEvents回调, &上下文, 路径表,
                                  kFSEventStreamEventIdSinceNow, 0.3, 创建标志);
        CFRelease(路径表);
        if (m_流 == nullptr) {
            if (错误 != nullptr) {
                *错误 = "FSEvents 流创建失败";
            }
            return false;
        }
        m_队列 = dispatch_queue_create("com.xjs.fsevents", DISPATCH_QUEUE_SERIAL);
        if (m_队列 == nullptr) {
            FSEventStreamInvalidate(m_流);
            FSEventStreamRelease(m_流);
            m_流 = nullptr;
            if (错误 != nullptr) {
                *错误 = "FSEvents 队列创建失败";
            }
            return false;
        }
        m_回调 = 回调;
        m_根 = 根;
        m_真实根 = std::move(真实根);
        m_运行.store(true, std::memory_order_release);
        FSEventStreamSetDispatchQueue(m_流, m_队列);
        if (!FSEventStreamStart(m_流)) {
            m_运行.store(false, std::memory_order_release);
            停止();
            if (错误 != nullptr) {
                *错误 = "FSEvents 启动失败";
            }
            return false;
        }
        m_已启动.store(true, std::memory_order_release);
        return true;
    }

    void 停止() override {
        m_运行.store(false, std::memory_order_acq_rel);
        if (m_流 != nullptr) {
            if (m_已启动.exchange(false, std::memory_order_acq_rel)) {
                FSEventStreamStop(m_流);
            }
            FSEventStreamInvalidate(m_流);
            FSEventStreamRelease(m_流);
            m_流 = nullptr;
        }
        if (m_队列 != nullptr) {
            // 失效后仍可能有已排队的回调；排空后再释放队列，避免回调摸到已销毁的 this。
            dispatch_sync_f(m_队列, nullptr, &POSIX变更监听器::空队列任务);
#if !OS_OBJECT_USE_OBJC
            dispatch_release(m_队列);
#endif
            m_队列 = nullptr;
        }
        m_回调 = nullptr;
        m_根.clear();
        m_真实根.clear();
    }

    bool 正在运行() const override {
        return m_运行.load(std::memory_order_acquire) &&
               m_已启动.load(std::memory_order_acquire);
    }
    变更断点 当前位置() const override { return {}; }

private:
    static void 空队列任务(void*) {}

    /* FSEvents 的真实路径 → 用户启动监听时给的根前缀。只在前缀边界完整匹配时替换，
       不把 `/private/tmp2` 误折成 `/tmp2`。 */
    std::string 折回用户根(const std::string& 路径) const {
        if (m_真实根.empty() || m_根.empty() || 路径 == m_真实根) {
            return 路径 == m_真实根 ? m_根 : 路径;
        }
        if (路径.size() > m_真实根.size() &&
            路径.compare(0, m_真实根.size(), m_真实根) == 0 &&
            路径[m_真实根.size()] == '/') {
            return m_根 + 路径.substr(m_真实根.size());
        }
        return 路径;
    }

    static void FSEvents回调(ConstFSEventStreamRef, void* 上下文, std::size_t 数量,
                            void* 路径表, const FSEventStreamEventFlags 标志[],
                            const FSEventStreamEventId 编号[]) {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DIR_WATCH);
        auto* 自身 = static_cast<POSIX变更监听器*>(上下文);
        if (自身 == nullptr || !自身->m_运行.load(std::memory_order_acquire)) {
            return;
        }
        char** 路径 = static_cast<char**>(路径表);
        // 监听根自身已经不在磁盘上（卷卸载 / 根目录被删）：FSEvents 仍会把子树里的每个
        // 子项补成 ItemRemoved，若逐条消费等于绕过宿主的“拔出后移除该盘索引”开关。
        // 这里整批不再产出行级删除；卷根是否清索引由盘变化 17 决定，普通目录根由重扫
        // 对账的“根缺失”分支处理。
        if (自身->m_根 != "/") {
            struct stat 根信息 {};
            if (::lstat(自身->m_根.c_str(), &根信息) != 0) {
                return;
            }
        }
        for (std::size_t i = 0; i < 数量 && 路径 != nullptr; ++i) {
            if (路径[i] == nullptr) {
                continue;
            }
            const std::string 路径文本(路径[i]);
            const std::string 事件路径 = 自身->折回用户根(路径文本);
            const FSEventStreamEventFlags 事件标志 = 标志[i];
            if ((事件标志 & (kFSEventStreamEventFlagMustScanSubDirs |
                            kFSEventStreamEventFlagUserDropped |
                            kFSEventStreamEventFlagKernelDropped |
                            kFSEventStreamEventFlagEventIdsWrapped |
                            kFSEventStreamEventFlagRootChanged |
                            kFSEventStreamEventFlagMount |
                            kFSEventStreamEventFlagUnmount)) != 0) {
                // D-411：事件被合并/丢弃、或根卷发生变化（挂载/卸载/根改路径）时，
                // FSEvents 自己已经无法给出逐条差异。发显式“需要重扫”让调用方按根子树
                // 重新对账，不能用一条“修改”冒充（那只改根目录一行，补不回丢失区间）。
                (void)自身->发事件(变更类型::需要重扫, 自身->m_根, {}, true, 0);
                continue;
            }
            变更类型 类型 = 变更类型::修改;
            if ((事件标志 & kFSEventStreamEventFlagItemRemoved) != 0) {
                类型 = 变更类型::删除;
            } else if ((事件标志 & kFSEventStreamEventFlagItemRenamed) != 0) {
                类型 = 变更类型::重命名;
            } else if ((事件标志 & kFSEventStreamEventFlagItemCreated) != 0) {
                类型 = 变更类型::新建;
            } else if ((事件标志 & (kFSEventStreamEventFlagItemModified |
                                    kFSEventStreamEventFlagItemInodeMetaMod |
                                    kFSEventStreamEventFlagItemChangeOwner |
                                    kFSEventStreamEventFlagItemXattrMod |
                                    kFSEventStreamEventFlagItemFinderInfoMod)) == 0) {
                continue;
            }
            std::uint64_t 文件编号 = 0;
            struct stat 信息 {};
            if (::lstat(路径文本.c_str(), &信息) == 0) {
                文件编号 = static_cast<std::uint64_t>(信息.st_ino);
            } else if (类型 == 变更类型::重命名) {
                // FSEvents 的 rename 会给旧路径一条“已不存在”的记录；按删除处理，
                // 新路径那条仍走重命名，调用方可按 inode/路径补新行。
                类型 = 变更类型::删除;
            }
            const bool 目录 = (事件标志 & kFSEventStreamEventFlagItemIsDir) != 0 &&
                             (事件标志 & kFSEventStreamEventFlagItemIsSymlink) == 0;
            (void)自身->发事件(类型, 事件路径, {}, 目录, 文件编号);
        }
        (void)编号;
    }

    bool 发事件(变更类型 类型, const std::string& 新路径, const std::string& 旧路径,
                bool 目录, std::uint64_t 文件编号) {
        if (!m_回调) {
            return true;
        }
        变更事件 事件;
        事件.类型 = 类型;
        事件.盘符 = '/';
        事件.文件编号 = 文件编号;
        事件.名称 = 新路径;
        事件.旧名称 = 旧路径;
        事件.属性 = 目录 ? 0x10u : 0u;
        return m_回调(事件);
    }

    FSEventStreamRef m_流 = nullptr;
    dispatch_queue_t m_队列 = nullptr;
    std::atomic<bool> m_运行{false};
    std::atomic<bool> m_已启动{false};
    std::function<bool(const 变更事件&)> m_回调;
    std::string m_根;
    std::string m_真实根;
};

std::unique_ptr<变更监听器> 创建变更监听器() { return std::make_unique<POSIX变更监听器>(); }

}  // namespace 迅捷搜::平台

#endif

