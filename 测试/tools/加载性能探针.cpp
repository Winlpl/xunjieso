// 测试/tools/加载性能探针.cpp
// 本轮复核专用：量化「启动加载数据库很卡」——
//   1) Load 提交→LOAD_COMPLETE 墙钟；2) 加载后 15s 空闲窗的进程 CPU(内核+用户) 与墙钟比；
//   3) 同步事件 10~17 计数（识别 DOM-4 拦截/16 JSON 事件风暴）；4) 结束时 GetFileCount
//      （识别 DOM-3 误清库）与 GetScanProgress（识别 DOM-2 管理员重扫触发）。
// 用法：xjs_load_probe <dll> <db路径> [空闲秒数=15]
#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

struct xjs_engine;
struct xjs_result;

typedef xjs_engine *(*xjs_Create_t)(void);
typedef void (*xjs_Destroy_t)(xjs_engine *);
typedef int (*xjs_db_Load_t)(xjs_engine *, const char *, int);
typedef int (*xjs_db_GetFileCount_t)(xjs_engine *);
typedef double (*xjs_db_GetScanProgress_t)(xjs_engine *);
typedef BOOL (*xjs_SetCallback2_t)(xjs_engine *, int, const void *, void *);
typedef const char *(*xjs_sync_GetMonitoredDrives_t)(xjs_engine *);
typedef const char *(*xjs_db_GetPerformanceText_t)(xjs_engine *, int);
typedef BOOL (*xjs_db_SetPerformanceSwitch_t)(xjs_engine *, BOOL);
typedef int (*xjs_db_GetFileIdByPath_t)(xjs_engine *, const char *);
typedef const char *(*xjs_db_GetMemorySizeString_t)(xjs_engine *);

namespace {
std::atomic<int> g_计数[18];
std::atomic<bool> g_加载完成{false};
std::atomic<double> g_扫描进度{-2.0};

void 通用回调(void *用户, xjs_engine *, int 事件) {
    int 值 = 事件;
    (void)用户;
    if (值 >= 0 && 值 < 18) g_计数[值].fetch_add(1, std::memory_order_relaxed);
}
void 加载完成(void *, xjs_engine *, int) {
    g_加载完成.store(true, std::memory_order_release);
}
// 10~13：int(*)(void*, engine, const char* 路径)——第三参是路径指针不是事件号，
// 旧探针把指针当事件号比对导致计数恒 0。事件号经 userData 传入。
void 同步拦截(void *用户, xjs_engine *, const char *) {
    std::intptr_t 值 = reinterpret_cast<std::intptr_t>(用户);
    if (值 >= 0 && 值 < 18) g_计数[static_cast<std::size_t>(值)].fetch_add(1, std::memory_order_relaxed);
}
void 同步JSON(void *用户, xjs_engine *, const char *) {  // 16
    g_计数[16].fetch_add(1, std::memory_order_relaxed);
    (void)用户;
}
void 分区移除(void *用户, xjs_engine *, const char *) {  // 17
    g_计数[17].fetch_add(1, std::memory_order_relaxed);
    (void)用户;
}
}  // namespace

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 3) {
        std::printf("用法：xjs_load_probe <dll> <db> [空闲秒]\n");
        return 2;
    }
    const int 空闲秒 = argc >= 4 ? std::atoi(argv[3]) : 15;
    HMODULE 模块 = ::LoadLibraryA(argv[1]);
    if (!模块) { std::printf("LoadLibrary 失败 %lu\n", ::GetLastError()); return 3; }
    auto 创建 = reinterpret_cast<xjs_Create_t>(::GetProcAddress(模块, "xjs_Create"));
    auto 销毁 = reinterpret_cast<xjs_Destroy_t>(::GetProcAddress(模块, "xjs_Destroy"));
    auto 加载 = reinterpret_cast<xjs_db_Load_t>(::GetProcAddress(模块, "xjs_db_Load"));
    auto 行数 = reinterpret_cast<xjs_db_GetFileCount_t>(::GetProcAddress(模块, "xjs_db_GetFileCount"));
    auto 进度 = reinterpret_cast<xjs_db_GetScanProgress_t>(::GetProcAddress(模块, "xjs_db_GetScanProgress"));
    auto 设回调 = reinterpret_cast<xjs_SetCallback2_t>(::GetProcAddress(模块, "xjs_SetCallback"));
    if (!创建 || !加载 || !行数) { std::printf("导出缺失\n"); return 4; }

    xjs_engine *引擎 = 创建();
    if (!引擎) { std::printf("Create 失败\n"); return 5; }
    for (int 事件 = 6; 事件 <= 17; ++事件) {
        // 6/14/15 走 通用回调(void*,engine,int)；10~13/16/17 签名不同单独挂
        if (事件 == 16) 设回调(引擎, 16, reinterpret_cast<const void *>(&同步JSON), nullptr);
        else if (事件 == 17) 设回调(引擎, 17, reinterpret_cast<const void *>(&分区移除), nullptr);
        else if (事件 >= 10 && 事件 <= 13) 设回调(引擎, 事件, reinterpret_cast<const void *>(&同步拦截), reinterpret_cast<void *>(static_cast<std::intptr_t>(事件)));
        else 设回调(引擎, 事件, reinterpret_cast<const void *>(&通用回调), reinterpret_cast<void *>(static_cast<std::intptr_t>(事件)));
    }
    设回调(引擎, 2, reinterpret_cast<const void *>(&加载完成), nullptr);
    // 开性能统计开关：否则 加载/保存各阶段 采样全跳过（用户看到的"全 0 阶段统计"由此而来）
    auto 设统计开关 = reinterpret_cast<xjs_db_SetPerformanceSwitch_t>(
        ::GetProcAddress(模块, "xjs_db_SetPerformanceSwitch"));
    if (设统计开关) 设统计开关(引擎, TRUE);

    FILETIME 起创建{}, 起退出{}, 起内核{}, 起用户{};
    ::GetProcessTimes(::GetCurrentProcess(), &起创建, &起退出, &起内核, &起用户);
    auto 起钟 = std::chrono::steady_clock::now();
    const int 提交返回 = 加载(引擎, argv[2], 1);  // 异步
    std::printf("[探针] Load 提交返回=%d\n", 提交返回);
    while (!g_加载完成.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        g_扫描进度.store(进度 ? 进度(引擎) : -2.0);
    }
    auto 完钟 = std::chrono::steady_clock::now();
    const long long 加载毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(完钟 - 起钟).count();
    FILETIME 止创建{}, 止退出{}, 止内核{}, 止用户{};
    ::GetProcessTimes(::GetCurrentProcess(), &止创建, &止退出, &止内核, &止用户);
    auto 里程 = [](const FILETIME &a, const FILETIME &b) {
        return (static_cast<unsigned long long>(b.dwHighDateTime) << 32 | b.dwLowDateTime) -
               (static_cast<unsigned long long>(a.dwHighDateTime) << 32 | a.dwLowDateTime);
    };
    const double 加载CPU毫秒 = (里程(起内核, 止内核) + 里程(起用户, 止用户)) / 10000.0;
    std::printf("[探针] 加载耗时=%lldms 加载CPU=%.0fms 行数=%d\n", 加载毫秒, 加载CPU毫秒,
                行数(引擎));

    // 空闲窗：无宿主操作，看同步/补录线程干了多少活
    起钟 = std::chrono::steady_clock::now();
    ::GetProcessTimes(::GetCurrentProcess(), &起创建, &起退出, &起内核, &起用户);
    for (int i = 0; i < 空闲秒 * 10; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        g_扫描进度.store(进度 ? 进度(引擎) : -2.0);
    }
    完钟 = std::chrono::steady_clock::now();
    const long long 空闲毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(完钟 - 起钟).count();
    ::GetProcessTimes(::GetCurrentProcess(), &止创建, &止退出, &止内核, &止用户);
    const double 空闲CPU毫秒 = (里程(起内核, 止内核) + 里程(起用户, 止用户)) / 10000.0;
    std::printf("[探针] 空闲窗=%lldms 空闲CPU=%.0fms (CPU/墙钟=%.2f) 扫描进度=%.1f\n",
                空闲毫秒, 空闲CPU毫秒, 空闲CPU毫秒 / (空闲毫秒 ? 空闲毫秒 : 1), g_扫描进度.load());
    std::printf("[探针] 事件计数: 6终止=%d 7枚举失败=%d 10建=%d 11改=%d 12移=%d 13删=%d "
                "14同步启动=%d 15同步停止=%d 16同步后=%d 17分区移除=%d\n",
                g_计数[6].load(), g_计数[7].load(), g_计数[10].load(), g_计数[11].load(),
                g_计数[12].load(), g_计数[13].load(), g_计数[14].load(), g_计数[15].load(),
                g_计数[16].load(), g_计数[17].load());
    std::printf("[探针] 结束行数=%d (对比加载行数：骤降=清库触发)\n", 行数(引擎));
    auto 内存串 = reinterpret_cast<xjs_db_GetMemorySizeString_t>(
        ::GetProcAddress(模块, "xjs_db_GetMemorySizeString"));
    if (内存串) {
        const char *明细 = 内存串(引擎);
        std::printf("[探针] 内存分项:\n%s\n", 明细 ? 明细 : "(null)");
    }
    {
        PROCESS_MEMORY_COUNTERS_EX 计数{};
        计数.cb = sizeof(计数);
        if (::GetProcessMemoryInfo(::GetCurrentProcess(),
                                   reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&计数), sizeof(计数))) {
            std::printf("[探针] 进程内存: 提交=%lldK 工作集=%lldK 峰值提交=%lldK\n",
                        (long long)(计数.PrivateUsage / 1024),
                        (long long)(计数.WorkingSetSize / 1024),
                        (long long)(计数.PeakPagefileUsage / 1024));
        }
    }
    // 同步诊断：监视盘列表（空=自动恢复同步没拿到盘符/没启动）+ 加载阶段计时
    auto 监视盘 = reinterpret_cast<xjs_sync_GetMonitoredDrives_t>(
        ::GetProcAddress(模块, "xjs_sync_GetMonitoredDrives"));
    if (监视盘) {
        const char *盘 = 监视盘(引擎);
        std::printf("[探针] 监视盘=%s\n", 盘 ? 盘 : "(null)");
    }
    auto 加载统计 = reinterpret_cast<xjs_db_GetPerformanceText_t>(
        ::GetProcAddress(模块, "xjs_db_GetPerformanceText"));
    if (加载统计) {
        const char *统计 = 加载统计(引擎, 0);
        std::printf("[探针] 加载阶段统计:\n%s\n", 统计 ? 统计 : "(null)");
    }
    // 同步有效性实测：造一个新文件 → 等同步消化 → GetFileIdByPath 回查
    {
        auto 按路径查 = reinterpret_cast<xjs_db_GetFileIdByPath_t>(
            ::GetProcAddress(模块, "xjs_db_GetFileIdByPath"));
        char 测试文件[MAX_PATH];
        std::snprintf(测试文件, sizeof(测试文件), "C:\\xjs_probe\\sync_test_%lld.txt",
                      static_cast<long long>(::GetTickCount64()));
        HANDLE 文件 = ::CreateFileA(测试文件, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (文件 != INVALID_HANDLE_VALUE) {
            const char 内容[] = "sync probe";
            ::WriteFile(文件, 内容, sizeof(内容) - 1, nullptr, nullptr);
            ::CloseHandle(文件);
            int 找到 = -1;
            for (int 轮 = 0; 轮 < 30; ++轮) {  // 最多等 15s
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                找到 = 按路径查 ? 按路径查(引擎, 测试文件) : -1;
                if (找到 >= 0) break;
            }
            std::printf("[探针] 同步有效性: 新建 %s → GetFileIdByPath=%d (%s)\n", 测试文件,
                        找到, 找到 >= 0 ? "已入库✓" : "15秒未入库✗ 同步链路断");
            ::DeleteFileA(测试文件);
        }
    }
    销毁(引擎);
    ::FreeLibrary(模块);
    return 0;
}
