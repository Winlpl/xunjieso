// 平台/Unix/平台_POSIX.cpp
// Linux/macOS 共用的 POSIX 实现。差异（机器标识、平台名）由 平台/Linux、平台/macOS 各自提供。
// 阶段0：编码转换/路径语义/卷提供器（Linux /proc/mounts、macOS getmntinfo）/目录遍历/原子落盘/
//   内存映射/大页分配 可用；卷快速索引器（MFT 等价物）为显式桩；
//   Linux 变更监听已实现（inotify），macOS 变更监听已实现（FSEvents + dispatch_queue）；
//   图标（图标包 + Freedesktop 主题；macOS 另支持 .icns/.app 原生图标 + CoreTypes 通用兜底）、
//   用户活动（Linux recently-used.xbel；macOS com.apple.sharedfilelist 的 .sfl3/.sfl2，含最近应用）、别名来源（desktop.ini；macOS .app 显示名 + 目录 .localized）已真实实现。
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "POSIX属性.h"
#include "POSIX时间.h"
#include "POSIX系统内部挂载.h"
#include "Unicode大小写表.h"
#include "Unicode特殊大小写表.h"
#include <unistd.h>

#if defined(__linux__)
#include <poll.h>
#include <sys/inotify.h>
#include <sys/vfs.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#endif

#include <atomic>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include "../../工具/摘要.h"
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"
#include "平台_POSIX_卷内部.h"

namespace 迅捷搜::平台 {
class POSIX崩溃捕获器;
namespace {
POSIX崩溃捕获器* g_崩溃当前 = nullptr;

constexpr std::int64_t 纳秒到100纳秒 = 100;
constexpr std::int64_t Unix到1601秒 = 11644473600LL;

std::int64_t 转文件时间(const struct timespec& 时间) {
    return (static_cast<std::int64_t>(时间.tv_sec) + Unix到1601秒) * 10000000LL +
           static_cast<std::int64_t>(时间.tv_nsec) / 纳秒到100纳秒;
}

}  // namespace


// ============================================================================
// 1. 编码转换（Linux/macOS 的 wchar_t 是 UCS-4，按 UTF-8 互转）
// ============================================================================
class POSIX编码转换 final : public 编码转换 {
public:
    std::size_t 宽转窄(const wchar_t* 源, std::size_t 源字符数, std::string& 目标) const override {
        目标.clear();
        if (源 == nullptr) {
            return 0;
        }
        for (std::size_t i = 0; i < 源字符数; ++i) {
            const std::uint32_t 码点 = static_cast<std::uint32_t>(源[i]);
            if (码点 < 0x80) {
                目标.push_back(static_cast<char>(码点));
            } else if (码点 < 0x800) {
                目标.push_back(static_cast<char>(0xC0 | (码点 >> 6)));
                目标.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
            } else if (码点 < 0x10000) {
                目标.push_back(static_cast<char>(0xE0 | (码点 >> 12)));
                目标.push_back(static_cast<char>(0x80 | ((码点 >> 6) & 0x3F)));
                目标.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
            } else {
                目标.push_back(static_cast<char>(0xF0 | (码点 >> 18)));
                目标.push_back(static_cast<char>(0x80 | ((码点 >> 12) & 0x3F)));
                目标.push_back(static_cast<char>(0x80 | ((码点 >> 6) & 0x3F)));
                目标.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
            }
        }
        目标.push_back('\0');
        return 目标.size() - 1;
    }

    std::size_t 窄转宽(std::string_view 源, std::wstring& 目标) const override {
        目标.clear();
        std::size_t i = 0;
        while (i < 源.size()) {
            std::uint32_t 码点 = 0;
            const unsigned char 首 = static_cast<unsigned char>(源[i]);
            if (首 < 0x80) {
                码点 = 首;
                i += 1;
            } else if ((首 & 0xE0) == 0xC0 && i + 1 < 源.size()) {
                码点 = ((首 & 0x1F) << 6) | (static_cast<unsigned char>(源[i + 1]) & 0x3F);
                i += 2;
            } else if ((首 & 0xF0) == 0xE0 && i + 2 < 源.size()) {
                码点 = ((首 & 0x0F) << 12) | ((static_cast<unsigned char>(源[i + 1]) & 0x3F) << 6) |
                       (static_cast<unsigned char>(源[i + 2]) & 0x3F);
                i += 3;
            } else if ((首 & 0xF8) == 0xF0 && i + 3 < 源.size()) {
                码点 = ((首 & 0x07) << 18) | ((static_cast<unsigned char>(源[i + 1]) & 0x3F) << 12) |
                       ((static_cast<unsigned char>(源[i + 2]) & 0x3F) << 6) |
                       (static_cast<unsigned char>(源[i + 3]) & 0x3F);
                i += 4;
            } else {
                return 目标.size();  // 非法序列，已转换部分即为结果
            }
            目标.push_back(static_cast<wchar_t>(码点));
        }
        目标.push_back(L'\0');
        return 目标.size() - 1;
    }
};

// ============================================================================
// 4. 目录遍历器
// ============================================================================
class POSIX目录遍历器 final : public 目录遍历器 {
public:
    bool 枚举(std::string_view 目录, const std::function<bool(const 目录项&)>& 回调) override {
        if (目录.empty() || 回调 == nullptr) {
            return false;
        }
        DIR* 流 = ::opendir(std::string(目录).c_str());
        if (流 == nullptr) {
            return false;
        }
        // 父目录所在设备：子目录 st_dev 不同即嵌套挂载点。扫描 / 这种根时不能再钻进去，
        // 否则 /home、/media/usb 会被“根卷整盘”和“自己的卷”各建一份索引。
        struct stat 父状态{};
        const bool 有父设备 = ::stat(std::string(目录).c_str(), &父状态) == 0;
        const auto& 挂载点 = 取挂载点集合();
        bool 继续 = true;
        while (const dirent* 项 = ::readdir(流)) {
            if (!是目录项(项->d_name)) {
                continue;
            }
            const std::string 完整 = std::string(目录) + "/" + 项->d_name;
            Unix::文件状态 状态{};
            if (!Unix::取文件状态(完整.c_str(), false, 状态)) {
                continue;
            }
            目录项 结果项;
            结果项.名称 = 项->d_name;
            const bool 实际目录 = S_ISDIR(状态.基础.st_mode);
            const bool 是挂载点 = 实际目录 && 挂载点.count(完整) != 0;
#if defined(__APPLE__)
            const bool 包目录 = 实际目录 && Unix::是包目录名(项->d_name);
#else
            const bool 包目录 = false;
#endif
            结果项.是目录 = 实际目录 && !包目录;
            结果项.大小 = (结果项.是目录 || 包目录)
                              ? 0
                              : static_cast<std::uint64_t>(状态.基础.st_size);
            结果项.文件编号 = 0;  // POSIX 无 NTFS FILEID；编号由上层枚举器合成/路径入库分配路径托管号
            const std::uint32_t 属性 = Unix::文件属性位(完整, 状态.基础);
            结果项.属性 = 包目录 ? (属性 & ~std::uint32_t{0x10}) : 属性;
#if defined(__APPLE__)
            // 系统内部卷（/System/Volumes/*、/Volumes/.timemachine）不参与“我的电脑”，
            // 也不该被根卷遍历重复展开；标记为叶子，自身仍入库。
            if (实际目录 && 是系统内部挂载点(完整)) {
                结果项.属性 |= 0x400u;
            }
#endif
            if (实际目录 && (是挂载点 ||
                             (有父设备 && 状态.基础.st_dev != 父状态.st_dev))) {
                结果项.属性 |= 0x400u;  // 挂载点/跨设备：入库但不递归，交给自己的卷去扫
            }
            // X2：真实 birth time（statx btime）；不支持时为 0，不再用 st_ctim 冒充。
            结果项.创建时间 = Unix::创建时间FILETIME(状态);
            结果项.修改时间 = 转文件时间(Unix::修改时间(状态.基础));
            结果项.访问时间 = 转文件时间(Unix::访问时间(状态.基础));
            继续 = 回调(结果项);
            if (!继续) {
                break;
            }
        }
        ::closedir(流);
        return 继续;
    }
};

// ============================================================================
// 5. 卷快速索引器（阶段3：ext4 优化；阶段0 走全目录遍历由调用方决定）
// ============================================================================
class POSIX卷快速索引器 final : public 卷快速索引器 {
public:
    bool 可用(char 盘符) const override {
        (void)盘符;
        return false;
    }

    bool 枚举(char 盘符, const std::function<bool(const MFT记录&)>& 回调, bool 整载) override {
        (void)盘符;
        (void)回调;
        (void)整载;
        return false;
    }
};

// ============================================================================
// 7. 原子落盘器
// ============================================================================
class POSIX原子写出流 final : public 原子写出流 {
public:
    POSIX原子写出流(std::string 临时路径, std::string 正式路径)
        : m_临时路径(std::move(临时路径)), m_正式路径(std::move(正式路径)) {}

    ~POSIX原子写出流() override { 放弃(); }

    void 重置句柄(int 句柄) { m_句柄 = 句柄; }

    bool 写(const void* 数据, std::size_t 字节数) override {
        if (m_句柄 < 0) {
            return false;
        }
        const unsigned char* 游标 = static_cast<const unsigned char*>(数据);
        std::size_t 剩余 = 字节数;
        while (剩余 > 0) {
            const ssize_t 实写 = ::write(m_句柄, 游标, 剩余);
            if (实写 <= 0) {
                return false;
            }
            游标 += 实写;
            剩余 -= static_cast<std::size_t>(实写);
            m_已写 += static_cast<std::uint64_t>(实写);
        }
        return true;
    }

    bool 提交(std::string* 错误) override {
        if (m_句柄 < 0) {
            if (错误 != nullptr) {
                *错误 = "临时文件未打开";
            }
            return false;
        }
        bool 成功 = ::fsync(m_句柄) == 0;
        ::close(m_句柄);
        m_句柄 = -1;
        if (!成功) {
            ::unlink(m_临时路径.c_str());
            m_已清理 = true;
            if (错误 != nullptr) {
                *错误 = "临时文件落盘失败";
            }
            return false;
        }
        if (::rename(m_临时路径.c_str(), m_正式路径.c_str()) != 0) {
            ::unlink(m_临时路径.c_str());
            m_已清理 = true;
            if (错误 != nullptr) {
                *错误 = "原子替换失败";
            }
            return false;
        }
        // rename 已成功：正式文件此刻就是新内容，临时文件已不存在。从这里起任何失败
        // 都不得再 unlink（否则可能误删正式文件）；返回假只表示「重命名未确认持久化」，
        // 调用方可安全重试整次保存。
        m_已清理 = true;
        // 目录 fsync：保证 rename 本身持久化
        const std::size_t 斜杠 = m_正式路径.find_last_of('/');
        const std::string 目录 = 斜杠 == std::string::npos ? "." : m_正式路径.substr(0, 斜杠);
        const int 目录句柄 = ::open(目录.c_str(), O_RDONLY | O_DIRECTORY);
        if (目录句柄 < 0) {
            if (错误 != nullptr) {
                *错误 = "目录落盘无法确认（打开目录失败）";
            }
            return false;
        }
        int 目录落盘结果 = 0;
        do {
            目录落盘结果 = ::fsync(目录句柄);
        } while (目录落盘结果 != 0 && errno == EINTR);
        const int 目录落盘错误 = errno;
        ::close(目录句柄);
        if (目录落盘结果 != 0 && !目录落盘错误可忽略(目录落盘错误)) {
            if (错误 != nullptr) {
                *错误 = "目录落盘失败（重命名可能未持久化）";
            }
            return false;
        }
        return true;
    }

    void 放弃() override {
        if (m_句柄 >= 0) {
            ::close(m_句柄);
            m_句柄 = -1;
        }
        if (!m_已清理 && !m_临时路径.empty()) {
            ::unlink(m_临时路径.c_str());
            m_已清理 = true;
        }
    }

private:
    std::string m_临时路径;
    std::string m_正式路径;
    int m_句柄 = -1;
    std::uint64_t m_已写 = 0;
    bool m_已清理 = false;
};

bool 目录落盘错误可忽略(int 错误码) {
    // 只有「文件系统本身不支持对目录 fsync」可以当成功；EIO/ENOSPC/EDQUOT 这类
    // 说明重命名可能没落盘，必须让调用方知道（否则保存会假报成功）。
    return 错误码 == EINVAL || 错误码 == ENOTSUP || 错误码 == EOPNOTSUPP || 错误码 == ENOSYS;
}

class POSIX原子落盘器 final : public 原子落盘器 {
public:
    std::unique_ptr<原子写出流> 开始(const std::string& 目标路径, std::string* 错误) override {
        if (目标路径.empty()) {
            if (错误 != nullptr) {
                *错误 = "目标路径为空";
            }
            return nullptr;
        }
        // 唯一临时名 + O_EXCL：固定 "<目标>.tmp" 会被预先放置的符号链接劫持——
        // O_TRUNC 直接把链接指向的任意文件截断，rename 还会把链接本身搬成正式文件。
        // O_EXCL 遇到任何已存在路径（含符号链接）一律失败，换序号重试即可；
        // 失败只报错误，不触碰任何已有文件。
        static std::atomic<std::uint32_t> 序号{0};
        int 句柄 = -1;
        std::string 临时;
        for (int 尝试 = 0; 尝试 < 64 && 句柄 < 0; ++尝试) {
            const std::uint32_t 本次 = 序号.fetch_add(1, std::memory_order_relaxed);
            临时 = 目标路径 + ".tmp." + std::to_string(static_cast<long long>(::getpid())) + "." +
                   std::to_string(本次);
            句柄 = ::open(临时.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
            if (句柄 < 0 && errno != EEXIST) {
                break;
            }
        }
        if (句柄 < 0) {
            if (错误 != nullptr) {
                *错误 = "无法创建临时文件";
            }
            return nullptr;
        }
        auto 流 = std::make_unique<POSIX原子写出流>(临时, 目标路径);
        流->重置句柄(句柄);
        return 流;
    }
};

// ============================================================================
// 8. 内存映射文件
// ============================================================================
class POSIX内存映射文件 final : public 内存映射文件 {
public:
    ~POSIX内存映射文件() override { 关闭(); }

    bool 打开(const std::string& 路径, std::string* 错误) override {
        关闭();
        m_文件 = ::open(路径.c_str(), O_RDONLY);
        if (m_文件 < 0) {
            if (错误 != nullptr) {
                *错误 = "打开文件失败";
            }
            return false;
        }
        struct stat 状态{};
        if (::fstat(m_文件, &状态) != 0 || 状态.st_size <= 0) {
            关闭();
            if (错误 != nullptr) {
                *错误 = "文件为空或取大小失败";
            }
            return false;
        }
        m_长度 = static_cast<std::size_t>(状态.st_size);
        m_数据 = ::mmap(nullptr, m_长度, PROT_READ, MAP_PRIVATE, m_文件, 0);
        if (m_数据 == MAP_FAILED) {
            m_数据 = nullptr;
            关闭();
            if (错误 != nullptr) {
                *错误 = "映射视图失败";
            }
            return false;
        }
        return true;
    }

    const void* 数据() const override { return m_数据; }
    std::size_t 长度() const override { return m_长度; }

    void 关闭() override {
        if (m_数据 != nullptr) {
            ::munmap(m_数据, m_长度);
            m_数据 = nullptr;
        }
        if (m_文件 >= 0) {
            ::close(m_文件);
            m_文件 = -1;
        }
        m_长度 = 0;
    }

private:
    int m_文件 = -1;
    void* m_数据 = nullptr;
    std::size_t m_长度 = 0;
};

// ============================================================================
// 9. 大页分配器
// ============================================================================
class POSIX大页分配器 final : public 大页分配器 {
public:
    void* 分配(std::size_t 字节数, bool 允许大页) override {
        // mmap/madvise/计数全部收口在 平台/内存 的 申请大块。
        return 内存::申请大块(字节数, 允许大页);
    }

    void 释放(void* 指针, std::size_t 字节数) override {
        内存::释放大块(指针, 字节数);
    }

    bool 归还页(void* 指针, std::size_t 字节数) override {
        return 内存::归还大块页(指针, 字节数);
    }

    bool 提交页(void* 指针, std::size_t 字节数) override {
        return 内存::提交大块页(指针, 字节数);
    }
};

// ============================================================================
// 14. 崩溃捕获器（POSIX 致命信号 → 固定格式转储 + ABI 回调）
// 旧源 崩溃捕获（Windows VEH/MiniDump 的等价降级：POSIX 无 MiniDump，
// 只写信号号/地址，且回调收到 nullptr，调用方不得按 _EXCEPTION_POINTERS 解引用）
// ============================================================================
class POSIX崩溃捕获器 final : public 崩溃捕获器 {
public:
    void 启用(bool 启用内部保护, 异常回调 回调) override {
        (void)启用内部保护;
        m_回调 = 回调;
        if (m_已安装) {
            return;
        }
        const char* 家 = std::getenv("HOME");
        m_日志路径 = (家 == nullptr || *家 == '\0') ? "/tmp/xunjieso_crash.log"
                                                     : std::string(家) + "/.xunjieso_crash.log";
        struct sigaction 动作 {};
        动作.sa_sigaction = &静态处理;
        动作.sa_flags = SA_SIGINFO;
        sigemptyset(&动作.sa_mask);
        for (std::size_t i = 0; i < 信号数; ++i) {
            if (::sigaction(信号表[i], &动作, &m_旧动作[i]) == 0) {
                m_已装[i] = true;
            } else {
                std::memset(&m_旧动作[i], 0, sizeof(m_旧动作[i]));
            }
        }
        m_已安装 = true;
        g_崩溃当前 = this;
    }

    void 停用() override {
        if (m_已安装) {
            for (std::size_t i = 0; i < 信号数; ++i) {
                if (m_已装[i]) {
                    ::sigaction(信号表[i], &m_旧动作[i], nullptr);
                    m_已装[i] = false;
                }
            }
            m_已安装 = false;
        }
        if (g_崩溃当前 == this) {
            g_崩溃当前 = nullptr;
        }
        m_回调 = nullptr;
    }

private:
    static constexpr std::size_t 信号数 = 5;
    static constexpr int 信号表[信号数] = {SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL};

    static void 写固定(int 描述符, const char* 文本, std::size_t 长度) {
        while (长度 > 0) {
            const ssize_t 写入 = ::write(描述符, 文本, 长度);
            if (写入 <= 0) {
                break;
            }
            文本 += 写入;
            长度 -= static_cast<std::size_t>(写入);
        }
    }

    static void 静态处理(int 信号, siginfo_t* 信息, void*) {
        POSIX崩溃捕获器* 实例 = g_崩溃当前;
        if (实例 == nullptr) {
            ::signal(信号, SIG_DFL);
            ::raise(信号);
            return;
        }
        const int 描述符 = ::open(实例->m_日志路径.c_str(),
                                  O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
        if (描述符 >= 0) {
            char 缓冲[192] = {};
            const int 长度 = std::snprintf(缓冲, sizeof(缓冲), "signal=%d address=%p\\n", 信号,
                                         信息 == nullptr ? nullptr : 信息->si_addr);
            if (长度 > 0) {
                写固定(描述符, 缓冲, static_cast<std::size_t>(长度));
            }
            ::close(描述符);
        }
        if (实例->m_回调 != nullptr) {
            // POSIX 没有 _EXCEPTION_POINTERS；按 ABI 语义传 nullptr，返回值 1 表示已处理
            const long long 已处理 = 实例->m_回调(nullptr);
            if (已处理 != 0) {
                ::_exit(128 + 信号);
            }
        }
        ::signal(信号, SIG_DFL);
        ::raise(信号);
    }

    异常回调 m_回调 = nullptr;
    bool m_已安装 = false;
    bool m_已装[信号数] {};
    std::string m_日志路径;
    struct sigaction m_旧动作[信号数] {};
};

// ============================================================================
// 工厂
// ============================================================================
std::unique_ptr<编码转换> 创建编码转换() { return std::make_unique<POSIX编码转换>(); }
std::unique_ptr<目录遍历器> 创建目录遍历器() { return std::make_unique<POSIX目录遍历器>(); }
std::unique_ptr<卷快速索引器> 创建卷快速索引器() { return std::make_unique<POSIX卷快速索引器>(); }
std::unique_ptr<原子落盘器> 创建原子落盘器() { return std::make_unique<POSIX原子落盘器>(); }
std::unique_ptr<内存映射文件> 创建内存映射文件() { return std::make_unique<POSIX内存映射文件>(); }
std::unique_ptr<大页分配器> 创建大页分配器() { return std::make_unique<POSIX大页分配器>(); }
std::unique_ptr<崩溃捕获器> 创建崩溃捕获器() { return std::make_unique<POSIX崩溃捕获器>(); }

int 取盘符卷类型(char 盘符字母) {
    (void)盘符字母;
    return 0;  // POSIX 无盘符概念
}

bool 可打开卷句柄(char 盘符字母) {
    (void)盘符字母;
    return false;  // POSIX 无 USN/卷句柄权限口径
}

// ---- 同步监听辅助（与 Windows 侧同名接口的 POSIX 桩）----
bool 监控键是目录(const std::string& 键) {
    (void)键;
    return true;  // POSIX 监听根全部是目录级
}

bool 监听键模式冲突(const std::string& 已有键, const std::string& 新键) {
    (void)已有键;
    (void)新键;
    return false;  // POSIX 只有目录监听一种方式
}

bool 监控键需要盘符断点(const std::string& 键) {
    (void)键;
    return false;  // POSIX 无 USN 断点
}

bool 卷USN断点有效(char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号) {
    (void)盘符字母;
    (void)会话编号;
    (void)起点编号;
    return true;
}

恢复监听键结果 恢复监听键判定(const std::string& 文本, std::string& 规范键) {
    // POSIX 路径监听复用同一张“盘符数组”：只接受绝对路径，重启后按原路径恢复。
    // 目录已被删除时不再登记（否则每次启动都尝试建一个必然失败的监视），并清掉库内
    // 这条失效记录；临时无权限也按失效处理，避免反复重试。
    if (文本.empty() || 文本.front() != '/') {
        return 恢复监听键结果::忽略;
    }
    基础文件信息 监听信息{};
    if (!读取基础文件信息(文本, 监听信息) || !监听信息.是目录) {
        return 恢复监听键结果::失效;
    }
    规范键 = 文本;
    return 恢复监听键结果::有效;
}

int 自动恢复同步延迟毫秒() {
    return 0;  // POSIX 不做首屏延迟恢复
}

bool 枚举自动监听盘(std::vector<std::string>& 盘符列表) {
    (void)盘符列表;
    // POSIX 没有盘符：没有登记路径时不默认监听整机根目录（inotify 递归建监视会撞
    // max_user_watches，而且文件夹索引本身是静态快照）。需要实时同步请显式 AddPathEx。
    return false;
}

std::vector<std::string> 枚举系统已关联后缀() {
    return {};  // POSIX 无系统文件关联后缀表
}

bool 本地编码转UTF8(const char* 源, int 长度, std::string& 输出) {
    输出.clear();
    if (长度 <= 0) {
        return true;
    }
    // POSIX 侧没有「系统 ANSI 代码页」这个概念：内容实际都是 UTF-8，走到这条的只有零星
    // 坏字节，按 Latin-1 单字节映射成 UTF-8（记录为平台差异 D-091），绝不整段按 GBK 重解。
    for (int 位置 = 0; 位置 < 长度; ++位置) {
        const unsigned char 字节 = static_cast<unsigned char>(源[位置]);
        if (字节 < 0x80) {
            输出 += static_cast<char>(字节);
        } else {
            输出 += static_cast<char>(0xC0 | (字节 >> 6));
            输出 += static_cast<char>(0x80 | (字节 & 0x3F));
        }
    }
    return true;
}

void 本地编码对齐窗口(const char*, std::int64_t, std::int64_t,
                    std::int64_t&, std::int64_t&) noexcept {
    // POSIX 非法多字节只按 Latin-1 单字节映射，不做双字节对齐，
    // 避免把正常 UTF-8 误判成 GBK。
}

bool 规范盘符键(char 盘符, std::string& 输出) {
    // POSIX 没有盘符：只接受根 '/'（目录级监听根由平台层解释）。
    if (盘符 == '/') {
        输出 = "/";
        return true;
    }
    return false;
}

bool 规范监控路径(const char* 路径, std::string& 输出) {
    if (路径 == nullptr || *路径 == '\0') return false;
    std::string_view 文本(路径);
    if (文本.front() != '/') return false;
    while (文本.size() > 1 && 文本.back() == '/') {
        文本.remove_suffix(1);
    }
    输出.assign(文本);
    return true;
}

bool 路径需要补齐(const std::string& 键) {
    (void)键;
    return true;
}

int 监听键卷类型(const std::string& 键) {
    (void)键;
    return 3;  // POSIX 无盘符卷类型：按固定盘口径（与旧接口层默认值一致）
}

bool 进程是管理员() {
    return false;  // POSIX 不做管理员闸门；权限判定由平台层自己处理
}

bool 卷支持USN(char 盘符字母) {
    (void)盘符字母;
    return false;  // POSIX 无 USN
}

std::uint32_t 取卷存在位图() {
    auto 提供器 = 创建卷提供器();
    return 提供器 ? 提供器->取卷位图() : 0;  // 无盘符：按挂载顺序映射 A~Z 槽位
}

bool 平台使用USN同步() { return false; }

bool 进程已提权() { return false; }

bool 本地时间(const std::time_t* 秒, std::tm& 输出) {
    return 秒 != nullptr && ::localtime_r(秒, &输出) != nullptr;
}

bool 读取环境变量(const char* 名称, std::string& 值) {
    值.clear();
    if (名称 == nullptr || *名称 == '\0') return false;
    const char* 原值 = std::getenv(名称);
    if (原值 == nullptr) return false;
    值.assign(原值);
    return true;
}

std::string 系统盘别名值() { return "/"; }

std::string 当前用户名() {
    std::string 值;
    if (读取环境变量("USER", 值)) return 值;
    return {};
}

std::vector<std::string> 枚举默认扫描根() { return {"/"}; }

std::string_view 默认快捷方式后缀预设() {
#if defined(__APPLE__)
    return "WEBLOC";
#else
    return "DESKTOP";
#endif
}

std::string_view 默认程序后缀预设() {
#if defined(__APPLE__)
    return "APP,DMG,PKG,COMMAND,SH,BIN";
#else
    return "ELF,SH,APPIMAGE,DEB,RPM,BIN,RUN";
#endif
}

std::string_view 默认压缩包后缀预设() {
    return "RAR,ZIP,ZIPX,7Z,ISO,IMG,ISZ,CAB,ARJ,ACE,ALZ,UUE,TAR,GZ,GZIP,TGZ,TPZ,BZIP2,BZ2,BZ,TBZ,"
           "XPI,WIM,SWM,XAR,DEB,DMG,HFS,CPIO,LZMA,LZMA86,SPLIT,001";
}

std::vector<默认黑名单组> 平台默认黑名单组() {
#if defined(__APPLE__)
    return {
        {"*/$RECYCLE.BIN/*;*/System Volume Information/*;*/.Trash/*;*/.Trashes/*;"
         "*/.Spotlight-V100/*;*/.fseventsd/*;*/.DocumentRevisions-V100/*;"
         "*/.TemporaryItems/*;*/.vol/*",
         "回收站与系统卷"},
        {"/System/*;*/Applications/*.app/Contents/*;*/Library/Caches/*;*/Library/Logs/*;"
         "*/Library/Containers/*;*/Library/Group Containers/*;"
         "*/Library/Saved Application State/*;*/Library/WebKit/*;*/Library/HTTPStorages/*;"
         "*/Library/Cookies/*;*/Library/Safari/*;*/Library/CoreSpotlight/*;"
         "*/Library/Developer/*;*/Library/CloudStorage/*",
         "macOS 系统与用户缓存"},
        {"/private/var/*;/private/tmp/*;/usr/lib/*;/usr/libexec/*;/usr/share/man/*;"
         "/usr/share/locale/*;/usr/share/zoneinfo/*;/usr/share/fonts/*;/usr/share/icons/*;"
         "/usr/share/terminfo/*",
         "系统运行与组件目录"},
        {"*/Backups.backupdb/*;*/*.backupbundle/*;*/*.sparsebundle/*",
         "备份与磁盘映像"},
        {"*/Library/Application Support/MobileSync/Backup/*;"
         "*/Library/Application Support/iPhone Simulator/*",
         "备份与游戏库目录"},
    };
#else
    return {
        {"/proc/*;/sys/*;/dev/*;/run/*;/tmp/*;/var/tmp/*;/lost+found/*",
         "系统运行与临时目录"},
        {"/var/cache/*;/var/log/*;/var/spool/*;/var/backups/*;/var/lib/snapd/*;"
         "/var/lib/flatpak/*;/var/lib/docker/*;/var/lib/lxc/*;/var/lib/lxd/*;"
         "/var/lib/libvirt/*;/var/lib/mysql/*;/var/lib/postgresql/*;/var/lib/mongodb/*;"
         "/var/lib/redis/*",
         "系统缓存与数据目录"},
        {"/usr/lib/*;/usr/lib32/*;/usr/lib64/*;/usr/libx32/*;/usr/libexec/*;"
         "/usr/share/man/*;/usr/share/locale/*;/usr/share/zoneinfo/*;/usr/share/fonts/*;"
         "/usr/share/icons/*;/usr/share/terminfo/*",
         "系统库与文档目录"},
        {"*/.cache/*;*/.local/share/Trash/*;*/.var/app/*;*/snap/*",
         "用户缓存与回收站"},
        {"*/.local/share/Steam/steamapps/*;*/.steam/steam/steamapps/*",
         "游戏库目录"},
    };
#endif
}

bool 卷是NTFS(char 盘符字母) {
    (void)盘符字母;
    return false;
}

bool 规范文件夹监听根(const std::string& 原始路径, std::string& 规范路径) {
    if (原始路径.empty() || 原始路径.front() != '/') return false;
    std::string_view 视图(原始路径);
    while (视图.size() > 1 && 视图.back() == '/') {
        视图.remove_suffix(1);
    }
    规范路径.assign(视图);
    return !规范路径.empty();
}

bool 是应用包目录名(std::string_view 名称) {
    return Unix::是包目录名(名称);
}

namespace {
bool 同ASCII后缀(std::string_view 名, std::string_view 后缀) {
    if (名.size() <= 后缀.size()) return false;
    const std::size_t 起点 = 名.size() - 后缀.size();
    for (std::size_t i = 0; i < 后缀.size(); ++i) {
        unsigned char 甲 = static_cast<unsigned char>(名[起点 + i]);
        unsigned char 乙 = static_cast<unsigned char>(后缀[i]);
        if (甲 >= 'A' && 甲 <= 'Z') 甲 = static_cast<unsigned char>(甲 - 'A' + 'a');
        if (乙 >= 'A' && 乙 <= 'Z') 乙 = static_cast<unsigned char>(乙 - 'A' + 'a');
        if (甲 != 乙) return false;
    }
    return true;
}
}  // namespace

bool 是应用文件名(std::string_view 文件名) {
#if defined(__APPLE__)
    return 同ASCII后缀(文件名, ".app");
#elif defined(__linux__)
    return 同ASCII后缀(文件名, ".desktop");
#else
    (void)文件名;
    return false;
#endif
}

bool 监听键同卷(const std::string& 键, char 大写字母, const std::string& 根路径) {
    if (!根路径.empty()) {
        return 键 == 根路径 ||
               (键.size() > 根路径.size() && 键.compare(0, 根路径.size(), 根路径) == 0 &&
                键[根路径.size()] == '/');
    }
    if (键.size() < 2 || 键[1] != ':') return false;
    return std::toupper(static_cast<unsigned char>(键[0])) == 大写字母;
}

}  // namespace 迅捷搜::平台
