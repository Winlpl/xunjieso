// 测试/tools/同步空闲占用.cpp
// 用途：只加载真实数据库（不保存），等同步队列清空后，按线程量出
//       「CPU 时间增量 + 上下文切换增量 + 当前等待状态」，定位后台文件同步的空闲占用。
//       数据源 NtQuerySystemInformation(SystemProcessInformation)（每个线程自带 ContextSwitches）。
// 用法：xjs_sync_idle <dll> <db路径> [稳态秒数=30] [--序列] [--变更=<秒>] [--变更目录=<目录>]
//   例：xjs_sync_idle xunjieso.dll xjs_db.dat 30
// 说明：全程只调 xjs_db_Load(同步) / xjs_sync_Start / 只读查询，退出前 AllStop+Destroy，
//       不调用 xjs_db_Save —— 库文件不会被改写。
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <winternl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

struct xjs_engine;

using 创建型 = xjs_engine* (*)(void);
using 销毁型 = void (*)(xjs_engine*);
using 加载型 = int (*)(xjs_engine*, const char*, int);
using 行数型 = int (*)(xjs_engine*);
using 行数EX型 = int (*)(xjs_engine*);
using 待处理型 = int (*)(xjs_engine*);
using 同步开始型 = BOOL (*)(xjs_engine*);
using 同步停止型 = void (*)(xjs_engine*, BOOL);
using 移盘型 = BOOL (*)(xjs_engine*, char);
using 状态型 = int (*)(xjs_engine*);
using 统计型 = const char* (*)(xjs_engine*, int);
using 盘表型 = const char* (*)(xjs_engine*);

using 查询系统信息型 = NTSTATUS(NTAPI*)(int, void*, unsigned long, unsigned long*);

constexpr int k系统进程信息 = 5;
constexpr NTSTATUS k长度不足 = static_cast<NTSTATUS>(0xC0000004L);

// SDK 把线程的 ContextSwitches 放在 SYSTEM_THREAD_INFORMATION 的 Reserved3；
// 这里按真实布局重声明，名字直观、读取安全（x64 下 size = 72 字节）。
struct 线程系统项 {
    LARGE_INTEGER 内核时间;
    LARGE_INTEGER 用户时间;
    LARGE_INTEGER 创建时间;
    unsigned long 等待时间;
    void* 起始地址;
    CLIENT_ID 客户标识;
    long 优先级;
    long 基础优先级;
    unsigned long 上下文切换;
    unsigned long 线程状态;
    unsigned long 等待原因;
};
static_assert(sizeof(线程系统项) == 80, "SYSTEM_THREAD_INFORMATION 布局与 SDK 不一致");

struct 线程快照 {
    unsigned long tid;
    unsigned long long 内核100ns = 0;
    unsigned long long 用户100ns = 0;
    unsigned long long 切换 = 0;
    unsigned long 状态 = 0;
    unsigned long 等待原因 = 0;
    void* 起始地址 = nullptr;
};

std::string 宽转UTF8(const std::wstring& 宽) {
    if (宽.empty()) {
        return {};
    }
    const int 长度 = ::WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), static_cast<int>(宽.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (长度 <= 0) {
        return {};
    }
    std::string 八(static_cast<std::size_t>(长度), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), static_cast<int>(宽.size()), 八.data(), 长度,
                          nullptr, nullptr);
    return 八;
}

std::string 窄参转UTF8(const char* 原始) {
    if (原始 == nullptr || *原始 == '\0') {
        return {};
    }
    const int 宽长度 = ::MultiByteToWideChar(CP_ACP, 0, 原始, -1, nullptr, 0);
    if (宽长度 <= 0) {
        return {};
    }
    std::wstring 宽(static_cast<std::size_t>(宽长度), L'\0');
    if (::MultiByteToWideChar(CP_ACP, 0, 原始, -1, 宽.data(), 宽长度) <= 0) {
        return {};
    }
    宽.pop_back();
    return 宽转UTF8(宽);
}

std::wstring UTF8转宽(const std::string& 八) {
    if (八.empty()) {
        return {};
    }
    const int 长度 = ::MultiByteToWideChar(CP_UTF8, 0, 八.c_str(), static_cast<int>(八.size()),
                                           nullptr, 0);
    if (长度 <= 0) {
        return {};
    }
    std::wstring 宽(static_cast<std::size_t>(长度), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, 八.c_str(), static_cast<int>(八.size()), 宽.data(), 长度);
    return 宽;
}

const char* 状态名(unsigned long 状态) {
    switch (状态) {
        case 0: return "初始化";
        case 1: return "就绪";
        case 2: return "运行";
        case 3: return "备用";
        case 4: return "终止";
        case 5: return "等待";
        case 6: return "转换";
        default: return "?";
    }
}

const char* 等待名(unsigned long 原因) {
    switch (原因) {
        case 0: return "执行体";
        case 1: return "空闲页";
        case 2: return "页面调入";
        case 3: return "池分配";
        case 4: return "延迟执行(sleep)";
        case 5: return "挂起";
        case 6: return "用户请求(Wait)";
        case 11: return "延迟执行(sleep)";
        case 13: return "用户请求(Wait)";
        case 15: return "队列";
        case 18: return "虚拟内存";
        case 19: return "页面换出";
        case 26: return "内核";
        case 30: return "时间片用完";
        case 33: return "让出执行";
        case 37: return "线程ID告警";
        default: return "其它";
    }
}

unsigned long long 转100ns(const LARGE_INTEGER& 值) {
    return static_cast<unsigned long long>(值.QuadPart);
}

std::string 起始模块名(void* 地址) {
    if (地址 == nullptr) {
        return "?";
    }
    HMODULE 模块 = nullptr;
    if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(地址), &模块)) {
        return "非模块";
    }
    wchar_t 路径[MAX_PATH] = {};
    if (!::GetModuleFileNameW(模块, 路径, MAX_PATH)) {
        return "?";
    }
    const wchar_t* 名 = std::wcsrchr(路径, L'\\');
    return 宽转UTF8(名 != nullptr ? 名 + 1 : 路径);
}

std::string 符号名(void* 地址) {
    if (地址 == nullptr) {
        return {};
    }
    alignas(SYMBOL_INFO) char 缓冲[sizeof(SYMBOL_INFO) + 512]{};
    auto* 符号 = reinterpret_cast<SYMBOL_INFO*>(缓冲);
    符号->SizeOfStruct = sizeof(SYMBOL_INFO);
    符号->MaxNameLen = 500;
    DWORD64 位移 = 0;
    if (!::SymFromAddr(::GetCurrentProcess(), reinterpret_cast<DWORD64>(地址), &位移, 符号)) {
        return {};
    }
    char 文本[640];
    std::snprintf(文本, sizeof(文本), "%s+0x%llX", 符号->Name,
                  static_cast<unsigned long long>(位移));
    return 文本;
}

// 线程 Win32 入口地址：NtQueryInformationThread(ThreadQuerySetWin32StartAddress = 9)。
// 不用 SYSTEM_THREAD_INFORMATION.StartAddress —— 那条字段在部分系统版本上恒为 0。
void* 取线程入口(unsigned long tid) {
    using 查询线程型 = NTSTATUS(NTAPI*)(HANDLE, int, void*, unsigned long, unsigned long*);
    static 查询线程型 查询 = [] {
        HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll != nullptr ? reinterpret_cast<查询线程型>(
                                      ::GetProcAddress(ntdll, "NtQueryInformationThread"))
                                : nullptr;
    }();
    if (查询 == nullptr) {
        return nullptr;
    }
    HANDLE 线程 = ::OpenThread(THREAD_QUERY_INFORMATION, FALSE, tid);
    if (线程 == nullptr) {
        return nullptr;
    }
    void* 地址 = nullptr;
    unsigned long 返回 = 0;
    查询(线程, 9, &地址, sizeof(地址), &返回);
    ::CloseHandle(线程);
    return 地址;
}

// 抓一次线程调用栈并符号化（最多 20 帧）。SuspendThread 只包住取上下文与回走，
// 用后立刻 Resume；抓不到就静默跳过（对系统线程可能失败）。
void 打印线程栈(unsigned long tid, int 最多帧 = 20) {
    const HANDLE 线程 = ::OpenThread(
        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (线程 == nullptr) {
        std::printf("    (OpenThread 失败 %lu)\n", ::GetLastError());
        return;
    }
    if (::SuspendThread(线程) == static_cast<DWORD>(-1)) {
        std::printf("    (SuspendThread 失败 %lu)\n", ::GetLastError());
        ::CloseHandle(线程);
        return;
    }
    CONTEXT 上下文{};
    上下文.ContextFlags = CONTEXT_FULL;
    if (!::GetThreadContext(线程, &上下文)) {
        std::printf("    (GetThreadContext 失败 %lu)\n", ::GetLastError());
        ::ResumeThread(线程);
        ::CloseHandle(线程);
        return;
    }
    STACKFRAME64 帧{};
    帧.AddrPC.Offset = 上下文.Rip;
    帧.AddrPC.Mode = AddrModeFlat;
    帧.AddrFrame.Offset = 上下文.Rbp;
    帧.AddrFrame.Mode = AddrModeFlat;
    帧.AddrStack.Offset = 上下文.Rsp;
    帧.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 最多帧; ++i) {
        if (!::StackWalk64(IMAGE_FILE_MACHINE_AMD64, ::GetCurrentProcess(), 线程, &帧, &上下文,
                           nullptr, ::SymFunctionTableAccess64, ::SymGetModuleBase64, nullptr)) {
            break;
        }
        const unsigned long long 地址 = static_cast<unsigned long long>(帧.AddrPC.Offset);
        if (地址 == 0) {
            break;
        }
        std::printf("    #%02d %s!%s\n", i, 起始模块名(reinterpret_cast<void*>(地址)).c_str(),
                    符号名(reinterpret_cast<void*>(地址)).c_str());
    }
    ::ResumeThread(线程);
    ::CloseHandle(线程);
}

// 一次全系统线程快照，只保留本进程；返回 false = 查询失败。
bool 取线程快照(查询系统信息型 查询, std::vector<线程快照>* 输出, unsigned long long* 查询耗时微秒) {
    输出->clear();
    const DWORD 本进程 = ::GetCurrentProcessId();
    unsigned long 缓冲大小 = 1u << 20;
    std::vector<unsigned char> 缓冲;
    LARGE_INTEGER 频率{};
    ::QueryPerformanceFrequency(&频率);
    LARGE_INTEGER 起{};
    ::QueryPerformanceCounter(&起);
    for (int 尝试 = 0; 尝试 < 8; ++尝试) {
        缓冲.resize(缓冲大小);
        unsigned long 实需 = 0;
        const NTSTATUS 状态 = 查询(k系统进程信息, 缓冲.data(), 缓冲大小, &实需);
        if (状态 == k长度不足) {
            缓冲大小 = (实需 > 缓冲大小 ? 实需 : 缓冲大小) * 2;
            continue;
        }
        if (状态 < 0) {
            if (查询耗时微秒 != nullptr) {
                LARGE_INTEGER 止{};
                ::QueryPerformanceCounter(&止);
                *查询耗时微秒 = static_cast<unsigned long long>(
                    (止.QuadPart - 起.QuadPart) * 1000000.0 / static_cast<double>(频率.QuadPart));
            }
            return false;
        }
        const unsigned char* 游标 = 缓冲.data();
        while (true) {
            const auto* 进程项 = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(游标);
            if (reinterpret_cast<unsigned long long>(进程项->UniqueProcessId) == 本进程) {
                const auto* 线程 = reinterpret_cast<const 线程系统项*>(
                    游标 + sizeof(SYSTEM_PROCESS_INFORMATION));
                for (unsigned long i = 0; i < 进程项->NumberOfThreads; ++i, ++线程) {
                    线程快照 项;
                    项.tid = static_cast<unsigned long>(
                        reinterpret_cast<uintptr_t>(线程->客户标识.UniqueThread));
                    项.内核100ns = 转100ns(线程->内核时间);
                    项.用户100ns = 转100ns(线程->用户时间);
                    项.切换 = 线程->上下文切换;
                    项.状态 = 线程->线程状态;
                    项.等待原因 = 线程->等待原因;
                    项.起始地址 = 线程->起始地址;
                    输出->push_back(项);
                }
                break;
            }
            if (进程项->NextEntryOffset == 0) {
                break;
            }
            游标 += 进程项->NextEntryOffset;
        }
        if (查询耗时微秒 != nullptr) {
            LARGE_INTEGER 止{};
            ::QueryPerformanceCounter(&止);
            *查询耗时微秒 = static_cast<unsigned long long>(
                (止.QuadPart - 起.QuadPart) * 1000000.0 / static_cast<double>(频率.QuadPart));
        }
        return true;
    }
    return false;
}

}  // namespace

int main(int 参数数, char** 参数) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    ::SetConsoleOutputCP(CP_UTF8);
    if (参数数 < 3) {
        std::printf("用法：xjs_sync_idle <dll> <db路径> [稳态秒数=30] [--序列]\n");
        return 2;
    }
    const int 稳态秒默认 = 30;
    int 稳态秒 = 稳态秒默认;
    int 变更间隔秒 = 0;
    std::string 变更目录 = "xjs_sync_idle_probe";   /* 默认落当前目录，可用 --变更目录=<目录> 覆盖 */
    std::string 仅盘;
    bool 要序列 = false;
    const std::string 变更前缀 = "--变更=";
    const std::string 变更目录前缀 = "--变更目录=";
    for (int i = 3; i < 参数数; ++i) {
        const std::string 参 = 窄参转UTF8(参数[i]);
        if (参 == "--序列") {
            要序列 = true;
        } else if (参.rfind("--only=", 0) == 0) {
            仅盘 = 参.substr(7);
        } else if (参.rfind(变更目录前缀, 0) == 0) {
            变更目录 = 参.substr(变更目录前缀.size());
        } else if (参.rfind(变更前缀, 0) == 0) {
            变更间隔秒 = std::atoi(参.c_str() + 变更前缀.size());
        } else if (!参.empty() && 参[0] >= '0' && 参[0] <= '9') {
            稳态秒 = std::atoi(参.c_str());
        }
    }
    if (稳态秒 <= 0) {
        稳态秒 = 稳态秒默认;
    }

    std::wstring DLL路径 = UTF8转宽(窄参转UTF8(参数[1]));
    HMODULE 模块 = ::LoadLibraryW(DLL路径.c_str());
    if (模块 == nullptr) {
        std::printf("LoadLibrary 失败 %lu: %s\n", ::GetLastError(), 参数[1]);
        return 3;
    }
    auto 创建 = reinterpret_cast<创建型>(::GetProcAddress(模块, "xjs_Create"));
    auto 销毁 = reinterpret_cast<销毁型>(::GetProcAddress(模块, "xjs_Destroy"));
    auto 加载 = reinterpret_cast<加载型>(::GetProcAddress(模块, "xjs_db_Load"));
    auto 行数 = reinterpret_cast<行数型>(::GetProcAddress(模块, "xjs_db_GetFileCount"));
    auto 行数EX = reinterpret_cast<行数EX型>(::GetProcAddress(模块, "xjs_db_GetFileCountEX"));
    auto 待处理 = reinterpret_cast<待处理型>(::GetProcAddress(模块, "xjs_sync_GetPendingCount"));
    auto 同步开始 = reinterpret_cast<同步开始型>(::GetProcAddress(模块, "xjs_sync_Start"));
    auto 同步停止 = reinterpret_cast<同步停止型>(::GetProcAddress(模块, "xjs_sync_AllStop"));
    auto 移盘 = reinterpret_cast<移盘型>(::GetProcAddress(模块, "xjs_sync_RemovePath"));
    auto 状态 = reinterpret_cast<状态型>(::GetProcAddress(模块, "xjs_db_GetEngineState"));
    auto 统计 = reinterpret_cast<统计型>(::GetProcAddress(模块, "xjs_sync_GetPerformanceText"));
    auto 盘表 = reinterpret_cast<盘表型>(::GetProcAddress(模块, "xjs_sync_GetMonitoredDrives"));
    if (创建 == nullptr || 销毁 == nullptr || 加载 == nullptr || 行数 == nullptr ||
        待处理 == nullptr) {
        std::printf("导出缺失\n");
        return 4;
    }

    xjs_engine* 引擎 = 创建();
    if (引擎 == nullptr) {
        std::printf("Create 失败\n");
        return 5;
    }

    const std::string 库路径 = 窄参转UTF8(参数[2]);
    std::printf("[1] 加载（同步、只读，不保存）：%s\n", 库路径.c_str());
    LARGE_INTEGER 频率{};
    ::QueryPerformanceFrequency(&频率);
    LARGE_INTEGER 起{};
    ::QueryPerformanceCounter(&起);
    const int 载码 = 加载(引擎, 库路径.c_str(), FALSE);
    LARGE_INTEGER 止{};
    ::QueryPerformanceCounter(&止);
    const long long 加载毫秒 = static_cast<long long>(
        (止.QuadPart - 起.QuadPart) * 1000.0 / static_cast<double>(频率.QuadPart));
    std::printf("    Load=%d 行数=%d", 载码, 行数(引擎));
    if (行数EX != nullptr) {
        std::printf("（含空槽 %d）", 行数EX(引擎));
    }
    std::printf(" 用时=%lldms\n", 加载毫秒);
    if (载码 != 0) {
        std::printf("加载失败，退出\n");
        销毁(引擎);
        return 6;
    }

    if (同步开始 != nullptr) {
        const BOOL 成 = 同步开始(引擎);
        std::printf("[2] sync_Start=%d 监控盘=%s\n", 成 ? 1 : 0,
                    盘表 != nullptr ? 盘表(引擎) : "(未知)");
    }
    // --only=E,F：只保留这些盘监听（其它盘 RemovePath，只影响内存属性表，本程序不保存库）。
    // 不给这个参数就保持库里的全部盘，和宿主行为一致。
    if (移盘 != nullptr && !仅盘.empty()) {
        std::printf("[2b] 只保留监听盘 [%s] ...\n", 仅盘.c_str());
        std::string 盘表副本 = 盘表 != nullptr ? 盘表(引擎) : "";
        for (char 盘 = 'A'; 盘 <= 'Z'; ++盘) {
            const std::string 模式 = std::string("\"") + 盘 + ":\"";
            if (盘表副本.find(模式) != std::string::npos && 仅盘.find(盘) == std::string::npos) {
                const BOOL 成 = 移盘(引擎, 盘);
                std::printf("    移除 %c: %d\n", 盘, 成 ? 1 : 0);
            }
        }
        std::printf("    剩余盘=%s\n", 盘表 != nullptr ? 盘表(引擎) : "(未知)");
    }

    // 等同步队列清空：连续 5 次 200ms 都为 0 视为同步完成（打印等待期间的消费总量）。
    std::printf("[3] 等同步队列清空 ...\n");
    const auto 等起 = std::chrono::steady_clock::now();
    int 连续零 = 0;
    int 最大待处理 = 0;
    while (true) {
        const int 当前 = 待处理(引擎);
        最大待处理 = (当前 > 最大待处理) ? 当前 : 最大待处理;
        if (当前 == 0) {
            ++连续零;
            if (连续零 >= 5) {
                break;
            }
        } else {
            连续零 = 0;
        }
        if (std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - 等起).count() > 600) {
            std::printf("    等待超过 600 秒，强制进入测量\n");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    const long long 等毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - 等起).count();
    std::printf("    同步完成：等待=%lldms 最大待处理=%d 当前待处理=%d 库状态=%d\n",
                等毫秒, 最大待处理, 待处理(引擎), 状态 != nullptr ? 状态(引擎) : -1);
    if (统计 != nullptr) {
        const char* 文本 = 统计(引擎, 0);
        if (文本 != nullptr) {
            // 导出返回的可能是内部临时串的 c_str()，先复制再分段 printf，避免悬垂。
            std::string 副本(文本);
            std::printf("--- 同步统计 ---\n%s\n", 副本.c_str());
        }
    }

    // 取 NtQuerySystemInformation
    查询系统信息型 查询 = reinterpret_cast<查询系统信息型>(::GetProcAddress(
        ::GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (查询 == nullptr) {
        std::printf("NtQuerySystemInformation 不可用\n");
        销毁(引擎);
        return 7;
    }

    std::vector<线程快照> 前;
    unsigned long long 查询微秒 = 0;
    if (!取线程快照(查询, &前, &查询微秒)) {
        std::printf("线程快照失败\n");
        销毁(引擎);
        return 8;
    }
    FILETIME 起创建{}, 起退出{}, 起内核{}, 起用户{};
    ::GetProcessTimes(::GetCurrentProcess(), &起创建, &起退出, &起内核, &起用户);
    PROCESS_MEMORY_COUNTERS_EX 起内存{};
    起内存.cb = sizeof(起内存);
    ::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&起内存),
                           sizeof(起内存));
    IO_COUNTERS 起IO{};
    ::GetProcessIoCounters(::GetCurrentProcess(), &起IO);

    // [3b] 零星变更注入：独立线程按固定节奏新建一个文件（不中途删除，窗口结束统一清理），
    //      用来量“用户零星下载/编辑文件”时引擎消费 USN 事件的开销。
    //      注入线程不在前面那份线程快照里，因此不会出现在 [7] 差值表中；它本身以 sleep 为主，
    //      只让进程级 CPU 带千分之一量级的偏差。
    std::thread 变更线程;
    std::atomic<bool> 停止变更{false};
    std::vector<std::wstring> 变更留下的文件;
    if (变更间隔秒 > 0) {
        const std::wstring 变更目录宽 = UTF8转宽(变更目录);
        ::CreateDirectoryW(变更目录宽.c_str(), nullptr);
        std::printf("[3b] 变更注入：每 %d 秒在 %s 新建一个文件\n", 变更间隔秒, 变更目录.c_str());
        变更线程 = std::thread([&变更目录宽, 变更间隔秒, &停止变更, &变更留下的文件]() {
            int 序号 = 0;
            while (!停止变更.load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::seconds(变更间隔秒));
                if (停止变更.load(std::memory_order_relaxed)) break;
                wchar_t 短名[64] = {};
                std::swprintf(短名, 64, L"\\零星_%06d.tmp", 序号++);
                const std::wstring 全路径 = 变更目录宽 + 短名;
                HANDLE 句柄 = ::CreateFileW(全路径.c_str(), GENERIC_WRITE, 0, nullptr,
                                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (句柄 != INVALID_HANDLE_VALUE) {
                    const char 内容[] = "xjs-churn";
                    DWORD 已写 = 0;
                    ::WriteFile(句柄, 内容, sizeof(内容) - 1, &已写, nullptr);
                    ::CloseHandle(句柄);
                    变更留下的文件.push_back(全路径);
                }
            }
        });
    }

    std::printf("[4] 稳态采样 %d 秒（快照耗时 %lluµs，本快照线程数 %zu）\n", 稳态秒,
                static_cast<unsigned long long>(查询微秒), 前.size());

    // 可选：每秒一次快照的时间序列（定位周期性心跳；采样自身开销单列）。
    std::vector<unsigned long long> 序列切换;
    std::vector<unsigned long long> 序列CPUns;
    std::vector<unsigned long long> 序列采样微秒;
    std::vector<线程快照> 上次 = 前;
    std::vector<线程快照> 本次;
    for (int 秒 = 0; 秒 < 稳态秒; ++秒) {
        if (要序列) {
            const auto 拍起 = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            unsigned long long 本查询微秒 = 0;
            if (取线程快照(查询, &本次, &本查询微秒)) {
                unsigned long long 切换 = 0;
                unsigned long long CPU100ns = 0;
                std::map<unsigned long, 线程快照> 旧表;
                for (const auto& 项 : 上次) 旧表[项.tid] = 项;
                for (const auto& 项 : 本次) {
                    const auto 旧 = 旧表.find(项.tid);
                    if (旧 == 旧表.end()) continue;
                    切换 += 项.切换 - 旧->second.切换;
                    CPU100ns += (项.内核100ns + 项.用户100ns) -
                                (旧->second.内核100ns + 旧->second.用户100ns);
                }
                序列切换.push_back(切换);
                序列CPUns.push_back(CPU100ns);
                序列采样微秒.push_back(本查询微秒);
                上次.swap(本次);
            }
            (void)拍起;
        } else {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }

    std::vector<线程快照> 后;
    unsigned long long 后查询微秒 = 0;
    if (!取线程快照(查询, &后, &后查询微秒)) {
        后 = 上次;
    }
    FILETIME 止创建{}, 止退出{}, 止内核{}, 止用户{};
    ::GetProcessTimes(::GetCurrentProcess(), &止创建, &止退出, &止内核, &止用户);
    PROCESS_MEMORY_COUNTERS_EX 止内存{};
    止内存.cb = sizeof(止内存);
    ::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&止内存),
                           sizeof(止内存));
    IO_COUNTERS 止IO{};
    ::GetProcessIoCounters(::GetCurrentProcess(), &止IO);

    auto 里程 = [](const FILETIME& 甲, const FILETIME& 乙) -> unsigned long long {
        return (static_cast<unsigned long long>(乙.dwHighDateTime) << 32 | 乙.dwLowDateTime) -
               (static_cast<unsigned long long>(甲.dwHighDateTime) << 32 | 甲.dwLowDateTime);
    };
    const unsigned long long 用户增量 = 里程(起用户, 止用户);
    const unsigned long long 内核增量 = 里程(起内核, 止内核);
    const double 总CPU毫秒 = static_cast<double>(用户增量 + 内核增量) / 10000.0;
    const double CPU百分比 = 稳态秒 > 0 ? 总CPU毫秒 / (static_cast<double>(稳态秒) * 1000.0) * 100.0 : 0.0;

    std::map<unsigned long, 线程快照> 旧表;
    for (const auto& 项 : 前) 旧表[项.tid] = 项;
    struct 差值 {
        unsigned long tid = 0;
        unsigned long long CPU100ns = 0;
        unsigned long long 切换 = 0;
        void* 起始地址 = nullptr;
        unsigned long 状态 = 0;
        unsigned long 等待原因 = 0;
        std::string 模块;
    };
    std::vector<差值> 差值表;
    unsigned long long 进程切换 = 0;
    for (const auto& 项 : 后) {
        const auto 旧 = 旧表.find(项.tid);
        if (旧 == 旧表.end()) continue;
        差值 差;
        差.tid = 项.tid;
        差.CPU100ns = (项.内核100ns + 项.用户100ns) - (旧->second.内核100ns + 旧->second.用户100ns);
        差.切换 = 项.切换 - 旧->second.切换;
        差.起始地址 = 取线程入口(项.tid);
        差.状态 = 项.状态;
        差.等待原因 = 项.等待原因;
        差.模块 = 起始模块名(差.起始地址);
        const std::string 入口符号 = 符号名(差.起始地址);
        if (!入口符号.empty()) {
            差.模块 += "!" + 入口符号;
        }
        差值表.push_back(差);
        进程切换 += 差.切换;
    }
    std::sort(差值表.begin(), 差值表.end(),
              [](const 差值& 甲, const 差值& 乙) { return 甲.CPU100ns > 乙.CPU100ns; });

    std::printf("[5] 进程级：CPU=%.3f%%（用户 %.1fms / 内核 %.1fms，共 %.1fms / %d 秒）\n",
                CPU百分比, static_cast<double>(用户增量) / 10000.0,
                static_cast<double>(内核增量) / 10000.0, 总CPU毫秒, 稳态秒);
    const unsigned long 本探针线程 = ::GetCurrentThreadId();
    unsigned long long 本探针CPU100ns = 0;
    for (const auto& 差 : 差值表) {
        if (差.tid == 本探针线程) {
            本探针CPU100ns = 差.CPU100ns;
            break;
        }
    }
    const double 扣除后毫秒 = 总CPU毫秒 - static_cast<double>(本探针CPU100ns) / 10000.0;
    const double 扣除后百分比 = 稳态秒 > 0 ? 扣除后毫秒 / (static_cast<double>(稳态秒) * 1000.0) * 100.0 : 0.0;
    std::printf("    扣除本探针主线程（每秒一次全系统快照）后：CPU=%.3f%%（%.1fms / %d 秒）\n",
                扣除后百分比, 扣除后毫秒, 稳态秒);
    char 切换行[256];
    std::snprintf(切换行, sizeof(切换行),
                  "[6] 进程级：上下文切换 = %llu 次（%.2f 次/秒），IO 读 %.0f 次 / 写 %.0f 次\n",
                  static_cast<unsigned long long>(进程切换),
                  static_cast<double>(进程切换) / static_cast<double>(稳态秒),
                  static_cast<double>(止IO.ReadOperationCount - 起IO.ReadOperationCount),
                  static_cast<double>(止IO.WriteOperationCount - 起IO.WriteOperationCount));
    std::printf("%s", 切换行);
    std::printf("    内存：私有 %.1fMB → %.1fMB，工作集 %.1fMB → %.1fMB\n",
                static_cast<double>(起内存.PrivateUsage) / 1048576.0,
                static_cast<double>(止内存.PrivateUsage) / 1048576.0,
                static_cast<double>(起内存.WorkingSetSize) / 1048576.0,
                static_cast<double>(止内存.WorkingSetSize) / 1048576.0);

    // 入口符号：PDB 搜索路径优先 exe 目录（同目录放 xunjieso.pdb 即可解析引擎线程）
    char 自身路径[MAX_PATH]{};
    ::GetModuleFileNameA(nullptr, 自身路径, MAX_PATH);
    std::string 自身目录(自身路径);
    const std::size_t 斜杠位 = 自身目录.find_last_of("\\/");
    if (斜杠位 != std::string::npos) {
        自身目录.resize(斜杠位);
    }
    ::SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    if (!::SymInitialize(::GetCurrentProcess(), 自身目录.c_str(), TRUE)) {
        std::printf("    （符号初始化失败 %lu：线程栈只显示模块名）\n", ::GetLastError());
    }

    std::printf("[7] 线程明细（按 CPU 增量降序）：\n");
    std::printf("    %-8s %-18s %-11s %-9s %-8s %-8s %-8s %s\n", "TID", "模块", "CPU增量", "切换增量",
                "切换/秒", "均CPU(µs)", "状态", "等待原因");
    for (const auto& 差 : 差值表) {
        if (差.CPU100ns == 0 && 差.切换 == 0) continue;
        const double CPU毫秒 = static_cast<double>(差.CPU100ns) / 10000.0;
        const double 平均微秒 = 差.切换 > 0 ? (CPU毫秒 * 1000.0) / static_cast<double>(差.切换) : 0.0;
        std::printf("    %-8lu %-18s %10.3fms %10llu %9.2f %8.1f %-8s %s\n", 差.tid,
                    差.tid == 本探针线程 ? "[本探针主线程]" : 差.模块.c_str(),
                    CPU毫秒, static_cast<unsigned long long>(差.切换),
                    static_cast<double>(差.切换) / static_cast<double>(稳态秒), 平均微秒,
                    状态名(差.状态), 等待名(差.等待原因));
    }
    for (const auto& 差 : 差值表) {
        if (差.tid == 本探针线程 || 差.CPU100ns == 0 || 差.切换 == 0) continue;
        std::printf("[7b] 最热引擎线程 tid=%lu（%.3fms / %llu 次切换）的调用栈：\n", 差.tid,
                    static_cast<double>(差.CPU100ns) / 10000.0,
                    static_cast<unsigned long long>(差.切换));
        打印线程栈(差.tid);
        break;
    }

    if (要序列 && !序列切换.empty()) {
        std::printf("[8] 每秒心跳序列（切换次数 / CPU毫秒 / 采样耗时µs）：\n    ");
        for (std::size_t i = 0; i < 序列切换.size(); ++i) {
            if (i > 0 && i % 5 == 0) std::printf("\n    ");
            std::printf("%llu/%.2f/%llu  ", static_cast<unsigned long long>(序列切换[i]),
                        static_cast<double>(序列CPUns[i]) / 10000.0,
                        static_cast<unsigned long long>(序列采样微秒[i]));
        }
        std::printf("\n");
    }

    std::printf("[9] 同步统计（稳态窗口结束）：\n");
    if (统计 != nullptr) {
        const char* 文本 = 统计(引擎, 0);
        if (文本 != nullptr) {
            std::string 副本(文本);
            std::printf("%s\n", 副本.c_str());
        } else {
            std::printf("(空)\n");
        }
    } else {
        std::printf("(导出缺失)\n");
    }

    // 先停注入线程，再统计/清理：join 保证「变更留下的文件」对主线程可见。
    停止变更.store(true, std::memory_order_relaxed);
    if (变更线程.joinable()) 变更线程.join();
    if (!变更留下的文件.empty()) {
        for (const auto& 路径 : 变更留下的文件) ::DeleteFileW(路径.c_str());
        std::printf("    变更注入：窗口内共新建 %zu 个文件，已全部清理\n", 变更留下的文件.size());
    }

    if (同步停止 != nullptr) {
        同步停止(引擎, FALSE);
    }
    销毁(引擎);
    std::printf("[10] 已销毁引擎（未保存数据库）\n");
    return 0;
}
