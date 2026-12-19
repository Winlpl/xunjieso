// 测试/tools/D237AB.cpp
// D-237 实测采纳复核的纯 ABI 探针（不链 xjs_biz：进程内只有被测 DLL 一份引擎代码）。
//
// 用法：D237AB <dll路径> <xjs_db.dat路径> <模式> [参数]
//   q1        GROUP BY size（数值单列稠密组）
//   q2        ORDER BY Path LIMIT 100（文本键 + LIMIT，流式 top-K）
//   q3        ORDER BY size DESC LIMIT 50（整数键 + LIMIT）
//   q4        SELECT fname FROM alltable LIMIT 10（空 WHERE：候选集=全库，验证窄化去拷贝）
//   q5        WHERE Size BETWEEN ...（BETWEEN 编译期展开）
//   sql <文件>任意 SQL（UTF-8 文本文件，首行即语句）
//   save <输出>Load 后 xjs_db_Save，采样整段提交峰值（镜像行区平铺）
//   clear     Query 空词（默认序全量）后 xjs_result_Clear(releaseMemory=TRUE)，采样回落
//   removepath <路径>   Load 后 xjs_db_RemovePath 壁钟
//   pathid <路径> <次数> Load 后 xjs_db_GetFileIdByPath 反复计时
//   repeat <qid> <n>    同查询连跑 n 次（泄漏回归：末次峰值增长）
//
// 输出单行：[D237] dll=.. mode=.. time=..ms base=..MB peak=..MB delta=..MB count=..
//            hash=..（结果逐位校验：行数+前 100 行全部字段值的 64 位哈希）
// 铁律：路径必须全 ASCII（DLL 按 UTF-8 解析）；Query 的 waitComplete 只能从非主线程调。
#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "psapi.lib")

struct xjs_engine;
struct xjs_result;

typedef xjs_engine *(*xjs_Create_t)(void);
typedef void (*xjs_Destroy_t)(xjs_engine *);
typedef int (*xjs_db_Load_t)(xjs_engine *, const char *, int);
typedef int (*xjs_db_Save_t)(xjs_engine *, const char *);
typedef int (*xjs_db_GetFileCount_t)(xjs_engine *);
typedef long long (*xjs_db_GetMemorySize_t)(xjs_engine *);
typedef const char *(*xjs_db_GetMemorySizeString_t)(xjs_engine *);
typedef int (*xjs_db_RemovePath_t)(xjs_engine *, const char *);
typedef int (*xjs_db_GetFileIdByPath_t)(xjs_engine *, const char *);
typedef void (*xjs_sync_AllStop_t)(xjs_engine *, int);
typedef int (*xjs_sync_SetAutoStart_t)(xjs_engine *, int);
typedef int (*xjs_sync_AddPath_t)(xjs_engine *, char);
typedef int (*xjs_sync_Start_t)(xjs_engine *);
typedef int (*xjs_sync_IsRunning_t)(xjs_engine *);
typedef int (*xjs_sync_GetPendingCount_t)(xjs_engine *);
typedef const char *(*xjs_sync_GetMonitoredDrives_t)(xjs_engine *);
typedef int (*xjs_db_Clear_t)(xjs_engine *);
typedef int (*xjs_db_AddField_t)(xjs_engine *, const char *, const char *);
typedef int (*xjs_db_ScanPath_t)(xjs_engine *, const char *, int);
typedef int (*xjs_db_StopScan_t)(xjs_engine *);
typedef double (*xjs_db_GetScanProgress_t)(xjs_engine *);
typedef int (*xjs_db_GetEngineState_t)(xjs_engine *);
typedef const char *(*xjs_db_GetEnabledFields_t)(xjs_engine *);
typedef xjs_result *(*xjs_result_Create_t)(xjs_engine *);
typedef int (*xjs_result_Query_t)(xjs_result *, const char *, int, const char *, int);
typedef int (*xjs_result_GetCount_t)(xjs_result *);
typedef int (*xjs_result_GetFileId_t)(xjs_result *, int);
typedef int (*xjs_result_GetSQLFieldCount_t)(xjs_result *);
typedef int (*xjs_result_GetSQLRowCount_t)(xjs_result *);
typedef int (*xjs_result_GetSQLFieldType_t)(xjs_result *, int);
typedef const char *(*xjs_result_GetSQLTextValue_t)(xjs_result *, int, int);
typedef long long (*xjs_result_GetSQLInt64Value_t)(xjs_result *, int, int);
typedef int (*xjs_result_GetSQLIntValue_t)(xjs_result *, int, int);
typedef int (*xjs_result_Clear_t)(xjs_result *, int);
typedef int (*xjs_result_Destroy_t)(xjs_result *);
typedef void (*xjs_result_SetSortField_t)(xjs_result *, const char *, int);
typedef int (*xjs_SetCallback_t)(xjs_engine *, int, const void *);
typedef const char *(*xjs_GetLastErrorMsg_t)(xjs_engine *);
typedef int (*xjs_GetLastError_t)(xjs_engine *);
typedef const char *(*xjs_result_GetSQLErrorMessage_t)(xjs_result *);

std::atomic<bool> g_加载完成{false};

void 加载完成回调(void *, xjs_engine *, int) {
    g_加载完成.store(true, std::memory_order_relaxed);
}

namespace {

std::size_t 提交内存() {
    PROCESS_MEMORY_COUNTERS_EX 计数{};
    计数.cb = sizeof(计数);
    GetProcessMemoryInfo(GetCurrentProcess(),
                         reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&计数), sizeof(计数));
    return static_cast<std::size_t>(计数.PrivateUsage);
}

void 内存采样循环(std::atomic<std::size_t> *峰值, std::atomic<bool> *停止) {
    std::size_t 最大 = 0;
    while (!停止->load(std::memory_order_relaxed)) {
        const std::size_t 现在 = 提交内存();
        if (现在 > 最大) {
            最大 = 现在;
            峰值->store(最大, std::memory_order_relaxed);
        }
        Sleep(5);
    }
}

const char *SQL文本(int 号) {
    switch (号) {
        case 1: return "SELECT size, count(*) FROM alltable GROUP BY size";
        case 2: return "SELECT path FROM alltable WHERE IsDir=0 ORDER BY Path LIMIT 100";
        case 3: return "SELECT fname FROM alltable ORDER BY size DESC LIMIT 50";
        case 4: return "SELECT fname FROM alltable LIMIT 10";
        case 5: return "SELECT fname FROM alltable WHERE Size BETWEEN 1000 AND 2000 LIMIT 10";
        case 6: return "SELECT fname, count(*) FROM alltable GROUP BY fname";
        case 7: return "SELECT count(*) FROM alltable WHERE size < 0";
        default: return nullptr;
    }
}

struct 导出接口 {
    xjs_Create_t 创建引擎 = nullptr;
    xjs_Destroy_t 销毁引擎 = nullptr;
    xjs_db_Load_t 加载库 = nullptr;
    xjs_db_Save_t 保存库 = nullptr;
    xjs_db_GetFileCount_t 取文件数 = nullptr;
    xjs_db_GetMemorySize_t 取内存 = nullptr;
    xjs_db_GetMemorySizeString_t 取内存文本 = nullptr;
    xjs_db_RemovePath_t 移除路径 = nullptr;
    xjs_db_GetFileIdByPath_t 按路径取ID = nullptr;
    xjs_sync_AllStop_t 同步全停 = nullptr;
    xjs_sync_SetAutoStart_t 同步自动启动 = nullptr;
    xjs_sync_AddPath_t 同步加盘 = nullptr;
    xjs_sync_Start_t 同步启动 = nullptr;
    xjs_sync_IsRunning_t 同步运行 = nullptr;
    xjs_sync_GetPendingCount_t 待处理 = nullptr;
    xjs_sync_GetMonitoredDrives_t 取盘符 = nullptr;
    xjs_db_Clear_t 清库 = nullptr;
    xjs_db_AddField_t 加字段 = nullptr;
    xjs_db_ScanPath_t 扫描路径 = nullptr;
    xjs_db_StopScan_t 停扫描 = nullptr;
    xjs_db_GetScanProgress_t 扫描进度 = nullptr;
    xjs_db_GetEngineState_t 引擎状态 = nullptr;
    xjs_db_GetEnabledFields_t 启用字段 = nullptr;
    xjs_result_Create_t 创建结果 = nullptr;
    xjs_result_Query_t 查询 = nullptr;
    xjs_result_GetCount_t 取数量 = nullptr;
    xjs_result_GetFileId_t 取文件ID = nullptr;
    xjs_result_GetSQLFieldCount_t 取字段数 = nullptr;
    xjs_result_GetSQLRowCount_t 取SQL行数 = nullptr;
    xjs_result_GetSQLFieldType_t 取字段类型 = nullptr;
    xjs_result_GetSQLTextValue_t 取文本值 = nullptr;
    xjs_result_GetSQLInt64Value_t 取长整值 = nullptr;
    xjs_result_GetSQLIntValue_t 取整值 = nullptr;
    xjs_result_Clear_t 清空结果 = nullptr;
    xjs_result_Destroy_t 销毁结果 = nullptr;
    xjs_result_SetSortField_t 设置排序 = nullptr;
    xjs_SetCallback_t 设置回调 = nullptr;
    xjs_GetLastErrorMsg_t 取错误文本 = nullptr;
    xjs_GetLastError_t 取错误码 = nullptr;
    xjs_result_GetSQLErrorMessage_t 取SQL错误 = nullptr;
};

int 加载并等待(导出接口 &接口, xjs_engine *引擎, const char *库路径) {
    if (接口.设置回调 != nullptr) {
        g_加载完成.store(false, std::memory_order_relaxed);
        接口.设置回调(引擎, 2 /*XJS_EVENT_LOAD_COMPLETE*/,
                    reinterpret_cast<const void *>(&加载完成回调));
    }
    接口.加载库(引擎, 库路径, TRUE);  // 异步：同步加载路径在探针进程内不稳
    for (int 轮 = 0; 轮 < 2400; ++轮) {  // 最长 120s
        if (g_加载完成.load(std::memory_order_relaxed)) {
            return 0;
        }
        if (接口.取文件数 != nullptr && 接口.取文件数(引擎) > 0 && 轮 > 200) {
            return 0;  // 回调未注册或丢事件时的兜底（10s 后文件数已就绪）
        }
        Sleep(50);
    }
    return -1;
}

std::uint64_t 文本字节哈希(const char *文本) {
    std::uint64_t 哈希 = 1469598103934665603ull;
    if (文本 == nullptr) return 0;
    for (const char *游 = 文本; *游 != '\0'; ++游) {
        哈希 ^= static_cast<std::uint64_t>(static_cast<unsigned char>(*游));
        哈希 *= 1099511628211ull;
    }
    return 哈希;
}

std::uint64_t 结果哈希(导出接口 &接口, xjs_result *结果) {
    std::uint64_t 哈希 = 1469598103934665603ull;
    auto 折 = [&](std::uint64_t 值) {
        哈希 ^= 值;
        哈希 *= 1099511628211ull;
    };
    const int 行数 = 接口.取SQL行数 != nullptr ? 接口.取SQL行数(结果) : -1;
    const int 字段数 = 接口.取字段数 != nullptr ? 接口.取字段数(结果) : -1;
    折(static_cast<std::uint64_t>(行数));
    折(static_cast<std::uint64_t>(接口.取数量(结果)));
    折(static_cast<std::uint64_t>(字段数));
    const int 取行 = 行数 > 100 ? 100 : (行数 > 0 ? 行数 : 0);
    for (int 行 = 0; 行 < 取行; ++行) {
        折(static_cast<std::uint64_t>(接口.取文件ID(结果, 行)));
        for (int 列 = 0; 列 < (字段数 > 0 ? 字段数 : 0); ++列) {
            const int 类型 = 接口.取字段类型 != nullptr ? 接口.取字段类型(结果, 列) : 0;
            if (类型 == 2 || 类型 == 3) {
                折(static_cast<std::uint64_t>(
                    接口.取长整值 != nullptr ? 接口.取长整值(结果, 列, 行) : 0));
            } else if (类型 == 1) {
                const char *文本 =
                    接口.取文本值 != nullptr ? 接口.取文本值(结果, 列, 行) : nullptr;
                折(文本 != nullptr ? std::strlen(文本) : 0ull);
                折(文本字节哈希(文本));
            }
        }
    }
    return 哈希;
}

}  // namespace

int main(int argc, char **argv) {
    std::printf("[D237 启动 argc=%d]\n", argc);
    std::fflush(stdout);
    if (argc < 4) {
        std::printf("用法：D237AB <dll> <db> <q1|q2|q3|q4|q5|sql|save|clear|removepath|pathid|repeat> [参数]\n");
        return 2;
    }
    HMODULE 模块 = LoadLibraryA(argv[1]);
    if (模块 == nullptr) {
        std::printf("[D237] LoadLibrary failed: %s (%lu)\n", argv[1], GetLastError());
        return 3;
    }
    导出接口 接口;
    接口.创建引擎 = reinterpret_cast<xjs_Create_t>(GetProcAddress(模块, "xjs_Create"));
    接口.销毁引擎 = reinterpret_cast<xjs_Destroy_t>(GetProcAddress(模块, "xjs_Destroy"));
    接口.加载库 = reinterpret_cast<xjs_db_Load_t>(GetProcAddress(模块, "xjs_db_Load"));
    接口.保存库 = reinterpret_cast<xjs_db_Save_t>(GetProcAddress(模块, "xjs_db_Save"));
    接口.取文件数 = reinterpret_cast<xjs_db_GetFileCount_t>(GetProcAddress(模块, "xjs_db_GetFileCount"));
    接口.取内存 = reinterpret_cast<xjs_db_GetMemorySize_t>(GetProcAddress(模块, "xjs_db_GetMemorySize"));
    接口.取内存文本 = reinterpret_cast<xjs_db_GetMemorySizeString_t>(
        GetProcAddress(模块, "xjs_db_GetMemorySizeString"));
    接口.移除路径 = reinterpret_cast<xjs_db_RemovePath_t>(GetProcAddress(模块, "xjs_db_RemovePath"));
    接口.按路径取ID = reinterpret_cast<xjs_db_GetFileIdByPath_t>(
        GetProcAddress(模块, "xjs_db_GetFileIdByPath"));
    接口.同步全停 = reinterpret_cast<xjs_sync_AllStop_t>(GetProcAddress(模块, "xjs_sync_AllStop"));
    接口.同步自动启动 = reinterpret_cast<xjs_sync_SetAutoStart_t>(
        GetProcAddress(模块, "xjs_sync_SetAutoStart"));
    接口.同步加盘 = reinterpret_cast<xjs_sync_AddPath_t>(GetProcAddress(模块, "xjs_sync_AddPath"));
    接口.同步启动 = reinterpret_cast<xjs_sync_Start_t>(GetProcAddress(模块, "xjs_sync_Start"));
    接口.同步运行 = reinterpret_cast<xjs_sync_IsRunning_t>(GetProcAddress(模块, "xjs_sync_IsRunning"));
    接口.待处理 = reinterpret_cast<xjs_sync_GetPendingCount_t>(
        GetProcAddress(模块, "xjs_sync_GetPendingCount"));
    接口.取盘符 = reinterpret_cast<xjs_sync_GetMonitoredDrives_t>(
        GetProcAddress(模块, "xjs_sync_GetMonitoredDrives"));
    接口.清库 = reinterpret_cast<xjs_db_Clear_t>(GetProcAddress(模块, "xjs_db_Clear"));
    接口.加字段 = reinterpret_cast<xjs_db_AddField_t>(GetProcAddress(模块, "xjs_db_AddField"));
    接口.扫描路径 = reinterpret_cast<xjs_db_ScanPath_t>(GetProcAddress(模块, "xjs_db_ScanPath"));
    接口.停扫描 = reinterpret_cast<xjs_db_StopScan_t>(GetProcAddress(模块, "xjs_db_StopScan"));
    接口.扫描进度 = reinterpret_cast<xjs_db_GetScanProgress_t>(
        GetProcAddress(模块, "xjs_db_GetScanProgress"));
    接口.引擎状态 = reinterpret_cast<xjs_db_GetEngineState_t>(
        GetProcAddress(模块, "xjs_db_GetEngineState"));
    接口.启用字段 = reinterpret_cast<xjs_db_GetEnabledFields_t>(
        GetProcAddress(模块, "xjs_db_GetEnabledFields"));
    接口.创建结果 = reinterpret_cast<xjs_result_Create_t>(GetProcAddress(模块, "xjs_result_Create"));
    接口.查询 = reinterpret_cast<xjs_result_Query_t>(GetProcAddress(模块, "xjs_result_Query"));
    接口.取数量 = reinterpret_cast<xjs_result_GetCount_t>(GetProcAddress(模块, "xjs_result_GetCount"));
    接口.取文件ID = reinterpret_cast<xjs_result_GetFileId_t>(GetProcAddress(模块, "xjs_result_GetFileId"));
    接口.取字段数 = reinterpret_cast<xjs_result_GetSQLFieldCount_t>(
        GetProcAddress(模块, "xjs_result_GetSQLFieldCount"));
    接口.取SQL行数 = reinterpret_cast<xjs_result_GetSQLRowCount_t>(
        GetProcAddress(模块, "xjs_result_GetSQLRowCount"));
    接口.取字段类型 = reinterpret_cast<xjs_result_GetSQLFieldType_t>(
        GetProcAddress(模块, "xjs_result_GetSQLFieldType"));
    接口.取文本值 = reinterpret_cast<xjs_result_GetSQLTextValue_t>(
        GetProcAddress(模块, "xjs_result_GetSQLTextValue"));
    接口.取长整值 = reinterpret_cast<xjs_result_GetSQLInt64Value_t>(
        GetProcAddress(模块, "xjs_result_GetSQLInt64Value"));
    接口.取整值 = reinterpret_cast<xjs_result_GetSQLIntValue_t>(
        GetProcAddress(模块, "xjs_result_GetSQLIntValue"));
    接口.清空结果 = reinterpret_cast<xjs_result_Clear_t>(GetProcAddress(模块, "xjs_result_Clear"));
    接口.销毁结果 = reinterpret_cast<xjs_result_Destroy_t>(GetProcAddress(模块, "xjs_result_Destroy"));
    接口.设置排序 = reinterpret_cast<xjs_result_SetSortField_t>(
        GetProcAddress(模块, "xjs_result_SetSortField"));
    接口.设置回调 = reinterpret_cast<xjs_SetCallback_t>(GetProcAddress(模块, "xjs_SetCallback"));
    接口.取错误文本 = reinterpret_cast<xjs_GetLastErrorMsg_t>(GetProcAddress(模块, "xjs_GetLastErrorMsg"));
    接口.取错误码 = reinterpret_cast<xjs_GetLastError_t>(GetProcAddress(模块, "xjs_GetLastError"));
    接口.取SQL错误 = reinterpret_cast<xjs_result_GetSQLErrorMessage_t>(
        GetProcAddress(模块, "xjs_result_GetSQLErrorMessage"));
    if (接口.创建引擎 == nullptr || 接口.加载库 == nullptr || 接口.查询 == nullptr ||
        接口.创建结果 == nullptr || 接口.取数量 == nullptr) {
        std::printf("[D237] export missing\n");
        return 4;
    }

    std::string 模式 = argv[3];
    std::string 参数 = argc >= 5 ? argv[4] : "";
    const char *库路径 = argv[2];

    std::thread 工作([&]() {
        xjs_engine *引擎 = 接口.创建引擎();
        if (引擎 == nullptr) {
            std::printf("[D237] create failed\n");
            return;
        }
        // SQL-005 测试隔离：测量/查询模式必须在 Load 之前关闭自动恢复同步，
        // 否则 LOAD_COMPLETE 后的同步线程会先改库，GROUP BY 结果无法作为基线。
        // D-233/renameprobe 依赖真实同步，保留自动启动，由模式自己 Start。
        const bool 需要自动同步 = 模式 == "renameprobe" || 模式 == "d233";
        if (!需要自动同步 && 接口.同步自动启动 != nullptr) {
            const int 设 = 接口.同步自动启动(引擎, FALSE);
            std::printf("[D237] 隔离 auto_sync=%d\n", 设);
        }
        const auto 起载 = std::chrono::steady_clock::now();
        if (加载并等待(接口, 引擎, 库路径) != 0) {
            std::printf("[D237] load timeout\n");
        }
        const long long 载毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - 起载)
                                     .count();
        if (接口.同步全停 != nullptr) {
            接口.同步全停(引擎, FALSE);  // 隔离测量：别让自动恢复同步在后台改库
        }
        Sleep(2000);  // LOAD_COMPLETE 触发后状态收尾（异步加载状态位清零）
        const std::size_t 基线 = 提交内存();
        const long long 库内存 = 接口.取内存 != nullptr ? 接口.取内存(引擎) : -1;
        std::printf("[D237] dll=%s load=%lldms base=%.1fMB dbmem=%lld\n", argv[1], 载毫秒,
                    static_cast<double>(基线) / 1048576.0, 库内存);
        std::fflush(stdout);

        auto 计时峰值 = [&](auto &&动作) {
            std::atomic<std::size_t> 峰值{基线};
            std::atomic<bool> 停止{false};
            std::thread 采样(内存采样循环, &峰值, &停止);
            const auto 起 = std::chrono::steady_clock::now();
            动作();
            const long long 毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - 起)
                                       .count();
            停止.store(true, std::memory_order_relaxed);
            采样.join();
            return std::make_pair(毫秒, 峰值.load(std::memory_order_relaxed));
        };

        if (模式 == "save") {
            const char *输出 = 参数.empty() ? "C:\\xjs_ab\\save_out.dat" : 参数.c_str();
            auto 报告 = 计时峰值([&]() {
                if (接口.保存库 != nullptr) 接口.保存库(引擎, 输出);
            });
            const std::size_t 后 = 提交内存();
            std::printf("[D237] dll=%s mode=save time=%lldms base=%.1fMB peak=%.1fMB delta=%.1fMB after=%.1fMB\n",
                        argv[1], 报告.first, static_cast<double>(基线) / 1048576.0,
                        static_cast<double>(报告.second) / 1048576.0,
                        static_cast<double>(报告.second - 基线) / 1048576.0,
                        static_cast<double>(后) / 1048576.0);
        } else if (模式 == "clear") {
            xjs_result *结果 = 接口.创建结果(引擎);
            std::atomic<std::size_t> 查询峰值{基线};
            std::atomic<bool> 停止{false};
            std::thread 采样(内存采样循环, &查询峰值, &停止);
            const auto 起查 = std::chrono::steady_clock::now();
            std::thread 查询线程([&]() {
                接口.查询(结果, "", 0, nullptr, TRUE);  // 空词 = 默认序全量
            });
            查询线程.join();
            const long long 查毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - 起查)
                                         .count();
            停止.store(true, std::memory_order_relaxed);
            采样.join();
            const std::size_t 查询后 = 提交内存();
            const int 数量 = 接口.取数量(结果);
            const std::size_t 清空前 = 提交内存();
            auto 清空报告 = 计时峰值([&]() {
                if (接口.清空结果 != nullptr) 接口.清空结果(结果, TRUE);
            });
            Sleep(1500);  // mimalloc 段保留需要一点时间归还
            const std::size_t 清空后 = 提交内存();
            std::printf("[D237] dll=%s mode=clear q=%lldms count=%d base=%.1fMB qpeak=%.1fMB preclear=%.1fMB postclear=%.1fMB drop=%.1fMB\n",
                        argv[1], 查毫秒, 数量, static_cast<double>(基线) / 1048576.0,
                        static_cast<double>(查询峰值.load()) / 1048576.0,
                        static_cast<double>(清空前) / 1048576.0,
                        static_cast<double>(清空后) / 1048576.0,
                        static_cast<double>(清空前 - 清空后) / 1048576.0);
        } else if (模式 == "clear2") {
            // 非默认序结果：空词全量 → 再按"文件大小"降序重排（强制 m_等待查询ID 自有副本），
            // 然后 Clear(TRUE) 观察副本态归还。单纯空词默认序结果不持有副本，测不出 19MB。
            xjs_result *结果 = 接口.创建结果(引擎);
            const auto 起查 = std::chrono::steady_clock::now();
            std::thread 查询线程([&]() {
                接口.查询(结果, "", 0, nullptr, TRUE);
            });
            查询线程.join();
            const long long 查毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - 起查)
                                         .count();
            const int 数量 = 接口.取数量(结果);
            const std::size_t 排序前 = 提交内存();
            std::thread 排序线程([&]() {
                if (接口.设置排序 != nullptr) 接口.设置排序(结果, "文件大小", FALSE);
            });
            排序线程.join();
            const std::size_t 排序后 = 提交内存();
            const std::size_t 清空前 = 提交内存();
            const auto 起清 = std::chrono::steady_clock::now();
            if (接口.清空结果 != nullptr) 接口.清空结果(结果, TRUE);
            const long long 清毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - 起清)
                                         .count();
            Sleep(1500);
            const std::size_t 清空后 = 提交内存();
            std::printf("[D237] dll=%s mode=clear2 q=%lldms sortDelta=%.1fMB preclear=%.1fMB postclear=%.1fMB drop=%.1fMB cleartime=%lldms count=%d\n",
                        argv[1], 查毫秒,
                        static_cast<double>(排序后 - 排序前) / 1048576.0,
                        static_cast<double>(清空前) / 1048576.0,
                        static_cast<double>(清空后) / 1048576.0,
                        static_cast<double>(清空前 - 清空后) / 1048576.0, 清毫秒, 数量);
        } else if (模式 == "idle") {
            // 空闲回落：跑一次全量 GROUP BY（把默认序/分组暂存都建起来）→ 峰值 → 空闲 5 分钟后回落
            const int 分钟 = argc >= 5 ? std::atoi(argv[4]) : 5;
            const char *查体 = argc >= 6 ? argv[5] : "q1";
            xjs_result *结果 = 接口.创建结果(引擎);
            std::atomic<std::size_t> 峰值{基线};
            std::atomic<bool> 停止{false};
            std::thread 采样(内存采样循环, &峰值, &停止);
            if (std::strcmp(查体, "none") != 0) {
                const char *SQL = std::strcmp(查体, "q2") == 0
                                      ? "SELECT path FROM alltable WHERE IsDir=0 ORDER BY Path LIMIT 100"
                                      : "SELECT size, count(*) FROM alltable GROUP BY size";
                std::thread 查询线程([&]() {
                    接口.查询(结果, SQL, 2, nullptr, TRUE);
                });
                查询线程.join();
            }
            接口.销毁结果(结果);
            Sleep(static_cast<DWORD>(分钟) * 60000UL);
            停止.store(true, std::memory_order_relaxed);
            采样.join();
            const std::size_t 空闲后 = 提交内存();
            const long long 库内存 = 接口.取内存 != nullptr ? 接口.取内存(引擎) : -1;
            std::printf("[D237] dll=%s mode=idle min=%d base=%.1fMB peak=%.1fMB after=%.1fMB fall=%.1fMB dbmem=%lld\n",
                        argv[1], 分钟, static_cast<double>(基线) / 1048576.0,
                        static_cast<double>(峰值.load()) / 1048576.0,
                        static_cast<double>(空闲后) / 1048576.0,
                        static_cast<double>(峰值.load() - 空闲后) / 1048576.0, 库内存);
        } else if (模式 == "churn") {
            // 查询/结果生命周期 churn：反复建结果 → 各查询 → 销毁，观察长跑内存增长与崩溃
            const int 分钟 = argc >= 6 ? std::atoi(argv[5]) : 10;
            std::atomic<std::size_t> 峰值{基线};
            std::atomic<bool> 停止{false};
            std::thread 采样(内存采样循环, &峰值, &停止);
            const char *查询们[] = {
                "SELECT size, count(*) FROM alltable GROUP BY size",
                "SELECT path FROM alltable WHERE IsDir=0 ORDER BY Path LIMIT 100",
                "SELECT fname FROM alltable ORDER BY size DESC LIMIT 50",
                "SELECT fname FROM alltable LIMIT 10",
                "SELECT fname, path, size FROM alltable ORDER BY size DESC, fname ASC LIMIT 20"};
            const auto 起 = std::chrono::steady_clock::now();
            long long 轮次 = 0, 失败 = 0;
            while (std::chrono::duration_cast<std::chrono::minutes>(
                       std::chrono::steady_clock::now() - 起)
                       .count() < 分钟) {
                for (const char *SQL : 查询们) {
                    xjs_result *结果 = 接口.创建结果(引擎);
                    std::thread 查询线程([&]() { 接口.查询(结果, SQL, 2, nullptr, TRUE); });
                    查询线程.join();
                    if (接口.取SQL行数 == nullptr || 接口.取SQL行数(结果) <= 0) ++失败;
                    接口.销毁结果(结果);
                }
                ++轮次;
                if (轮次 % 20 == 0) {
                    std::printf("[D237] churn round=%lld mem=%.1fMB dbmem=%lld\n", 轮次,
                                static_cast<double>(提交内存()) / 1048576.0,
                                接口.取内存 != nullptr ? 接口.取内存(引擎) : -1);
                    std::fflush(stdout);
                }
            }
            停止.store(true, std::memory_order_relaxed);
            采样.join();
            const std::size_t 后 = 提交内存();
            std::printf("[D237] dll=%s mode=churn min=%d rounds=%lld fail=%lld base=%.1fMB peak=%.1fMB after=%.1fMB growth=%.1fMB dbmem=%lld\n",
                        argv[1], 分钟, 轮次, 失败, static_cast<double>(基线) / 1048576.0,
                        static_cast<double>(峰值.load()) / 1048576.0,
                        static_cast<double>(后) / 1048576.0,
                        static_cast<double>(后 - 基线) / 1048576.0,
                        接口.取内存 != nullptr ? 接口.取内存(引擎) : -1);
        } else if (模式 == "renameprobe") {
            // D-233 实机探针：真实文件跨目录 rename / 覆盖式 rename，验证 USN 补建与 API 重命名的
            // 新行大小/时间真实、父目录账目迁移、旧行不残留。路径全 ASCII。
            auto 写文件 = [](const char *路径, int 字节数) {
                std::ofstream 文件(路径, std::ios::binary | std::ios::trunc);
                std::string 块(4096, 'x');
                for (int 写 = 0; 写 < 字节数; 写 += 4096) {
                    文件.write(块.data(), (字节数 - 写) < 4096 ? (字节数 - 写) : 4096);
                }
            };
            auto 取行 = [&](const char *路径, long long *大小, long long *修改, std::string *父) -> int {
                const int ID = 接口.按路径取ID != nullptr ? 接口.按路径取ID(引擎, 路径) : -1;
                if (ID < 0) return -1;
                char SQL[256];
                std::snprintf(SQL, sizeof(SQL),
                              "SELECT size, modtime, parentpath FROM alltable WHERE ID = %d", ID);
                xjs_result *结果 = 接口.创建结果(引擎);
                std::thread 查询线程([&]() { 接口.查询(结果, SQL, 2, nullptr, TRUE); });
                查询线程.join();
                const int 行数 = 接口.取SQL行数 != nullptr ? 接口.取SQL行数(结果) : 0;
                if (行数 > 0) {
                    if (大小 != nullptr) *大小 = 接口.取长整值 != nullptr ? 接口.取长整值(结果, 0, 0) : 0;
                    if (修改 != nullptr) *修改 = 接口.取长整值 != nullptr ? 接口.取长整值(结果, 1, 0) : 0;
                    if (父 != nullptr) {
                        const char *文本 = 接口.取文本值 != nullptr ? 接口.取文本值(结果, 2, 0) : "";
                        *父 = 文本 != nullptr ? 文本 : "";
                    }
                }
                接口.销毁结果(结果);
                return 行数 > 0 ? ID : -1;
            };
            CreateDirectoryA("C:\\xjs_rename_probe", nullptr);
            CreateDirectoryA("C:\\xjs_rename_probe\\src", nullptr);
            CreateDirectoryA("C:\\xjs_rename_probe\\dst", nullptr);
            DeleteFileW(L"C:\\xjs_rename_probe\\src\\a.bin");
            DeleteFileW(L"C:\\xjs_rename_probe\\dst\\a.bin");
            DeleteFileW(L"C:\\xjs_rename_probe\\dst\\b.bin");
            DeleteFileW(L"C:\\xjs_rename_probe\\src\\c.bin");
            const char *盘符 = 接口.取盘符 != nullptr ? 接口.取盘符(引擎) : "";
            std::printf("[D237] 实机 库盘符=%s\n", 盘符 != nullptr ? 盘符 : "");
            if (接口.同步加盘 != nullptr && (盘符 == nullptr || std::strstr(盘符, "C:") == nullptr)) {
                const int 加 = 接口.同步加盘(引擎, 'C');
                std::printf("[D237] 实机 加盘C=%d err=%d %s\n", 加,
                            接口.取错误码 != nullptr ? 接口.取错误码(引擎) : -1,
                            接口.取错误文本 != nullptr ? 接口.取错误文本(引擎) : "");
            }
            if (接口.同步启动 != nullptr) {
                const int 启 = 接口.同步启动(引擎);
                std::printf("[D237] 实机 启动=%d err=%d %s\n", 启,
                            接口.取错误码 != nullptr ? 接口.取错误码(引擎) : -1,
                            接口.取错误文本 != nullptr ? 接口.取错误文本(引擎) : "");
            }
            Sleep(3000);
            std::printf("[D237] 实机 同步态 running=%d pending=%d\n",
                        接口.同步运行 != nullptr ? 接口.同步运行(引擎) : -1,
                        接口.待处理 != nullptr ? 接口.待处理(引擎) : -1);
            int 失分 = 0;
            long long 大小 = -1, 修改 = -1;
            std::string 父;
            // A. 新建文件入库
            写文件("C:\\xjs_rename_probe\\src\\a.bin", 1048576);
            Sleep(3000);
            int ID = 取行("C:\\xjs_rename_probe\\src\\a.bin", &大小, &修改, &父);
            std::printf("[D237] 实机A 新建 src\\a.bin id=%d size=%lld mod=%lld parent=%s %s\n", ID, 大小,
                        修改, 父.c_str(), (ID >= 0 && 大小 == 1048576 && 修改 > 0) ? "OK" : "FAIL");
            if (!(ID >= 0 && 大小 == 1048576 && 修改 > 0)) ++失分;
            // B. 跨目录重命名
            if (!MoveFileW(L"C:\\xjs_rename_probe\\src\\a.bin", L"C:\\xjs_rename_probe\\dst\\a.bin")) {
                std::printf("[D237] 实机B MoveFile 失败 err=%lu\n", GetLastError());
                ++失分;
            }
            Sleep(3000);
            const int 旧ID = 取行("C:\\xjs_rename_probe\\src\\a.bin", nullptr, nullptr, nullptr);
            大小 = -1; 修改 = -1; 父.clear();
            ID = 取行("C:\\xjs_rename_probe\\dst\\a.bin", &大小, &修改, &父);
            std::printf("[D237] 实机B 跨目录重命名 旧行=%d 新行=%d size=%lld mod=%lld parent=%s %s\n",
                        旧ID, ID, 大小, 修改, 父.c_str(),
                        (旧ID < 0 && ID >= 0 && 大小 == 1048576 && 修改 > 0 &&
                         父 == "C:\\xjs_rename_probe\\dst")
                            ? "OK"
                            : "FAIL");
            if (!(旧ID < 0 && ID >= 0 && 大小 == 1048576 && 修改 > 0 &&
                  父 == "C:\\xjs_rename_probe\\dst"))
                ++失分;
            // C. 覆盖式重命名（目标已存在，内容被替换）
            写文件("C:\\xjs_rename_probe\\dst\\b.bin", 524288);
            Sleep(2000);
            写文件("C:\\xjs_rename_probe\\src\\c.bin", 716800);
            Sleep(2000);
            if (!MoveFileExW(L"C:\\xjs_rename_probe\\src\\c.bin", L"C:\\xjs_rename_probe\\dst\\b.bin",
                             MOVEFILE_REPLACE_EXISTING)) {
                std::printf("[D237] 实机C MoveFileEx 失败 err=%lu\n", GetLastError());
                ++失分;
            }
            Sleep(3000);
            const int 幽灵 = 取行("C:\\xjs_rename_probe\\src\\c.bin", nullptr, nullptr, nullptr);
            大小 = -1; 修改 = -1; 父.clear();
            ID = 取行("C:\\xjs_rename_probe\\dst\\b.bin", &大小, &修改, &父);
            std::printf("[D237] 实机C 覆盖式重命名 幽灵行=%d 目标 id=%d size=%lld mod=%lld %s\n", 幽灵,
                        ID, 大小, 修改,
                        (幽灵 < 0 && ID >= 0 && 大小 == 716800 && 修改 > 0) ? "OK" : "FAIL");
            if (!(幽灵 < 0 && ID >= 0 && 大小 == 716800 && 修改 > 0)) ++失分;
            std::printf("[D237] dll=%s mode=renameprobe 失分=%d\n", argv[1], 失分);
            if (接口.同步全停 != nullptr) 接口.同步全停(引擎, TRUE);
        } else if (模式 == "d233") {
            // D-233 实机：用 ScanPath 只扫一个小子树（避免 188MB 库缺盘符属性 → 全盘重扫），
            // 扫描完成后引擎自动起同步；随后真实建文件/跨目录 rename/覆盖 rename，查库里行。
            auto 写文件 = [](const char *路径, int 字节数) {
                std::ofstream 文件(路径, std::ios::binary | std::ios::trunc);
                std::string 块(4096, 'x');
                for (int 写 = 0; 写 < 字节数; 写 += 4096) {
                    文件.write(块.data(), (字节数 - 写) < 4096 ? (字节数 - 写) : 4096);
                }
            };
            auto 取行 = [&](const char *路径, long long *大小, long long *修改, std::string *父) -> int {
                const int ID = 接口.按路径取ID != nullptr ? 接口.按路径取ID(引擎, 路径) : -1;
                if (ID < 0) return -1;
                char SQL[256];
                std::snprintf(SQL, sizeof(SQL),
                              "SELECT size, modtime, parentpath FROM alltable WHERE ID = %d", ID);
                xjs_result *结果 = 接口.创建结果(引擎);
                std::thread 查询线程([&]() { 接口.查询(结果, SQL, 2, nullptr, TRUE); });
                查询线程.join();
                const int 行数 = 接口.取SQL行数 != nullptr ? 接口.取SQL行数(结果) : 0;
                if (行数 > 0) {
                    if (大小 != nullptr) *大小 = 接口.取长整值 != nullptr ? 接口.取长整值(结果, 0, 0) : 0;
                    if (修改 != nullptr) *修改 = 接口.取长整值 != nullptr ? 接口.取长整值(结果, 1, 0) : 0;
                    if (父 != nullptr) {
                        const char *文本 = 接口.取文本值 != nullptr ? 接口.取文本值(结果, 2, 0) : "";
                        *父 = 文本 != nullptr ? 文本 : "";
                    }
                }
                接口.销毁结果(结果);
                return 行数 > 0 ? ID : -1;
            };
            CreateDirectoryA("C:\\xjs_d233", nullptr);
            CreateDirectoryA("C:\\xjs_d233\\src", nullptr);
            CreateDirectoryA("C:\\xjs_d233\\dst", nullptr);
            DeleteFileW(L"C:\\xjs_d233\\src\\a.bin");
            DeleteFileW(L"C:\\xjs_d233\\dst\\a.bin");
            DeleteFileW(L"C:\\xjs_d233\\dst\\b.bin");
            DeleteFileW(L"C:\\xjs_d233\\src\\c.bin");
            char 路径[64];
            for (int i = 0; i < 200; ++i) {
                std::snprintf(路径, sizeof(路径), "C:\\xjs_d233\\seed%03d.bin", i);
                写文件(路径, 4096);
            }
            const int 基线行 = 接口.取文件数 != nullptr ? 接口.取文件数(引擎) : -1;
            std::printf("[D237] d233 基线行=%d 字段=%s\n", 基线行,
                        接口.启用字段 != nullptr ? 接口.启用字段(引擎) : "");
            const int 扫 = 接口.扫描路径 != nullptr
                                 ? 接口.扫描路径(引擎, "[\"C:\\\\xjs_d233\\\\\"]", FALSE)
                                 : -1;
            std::printf("[D237] d233 ScanPath=%d err=%d %s\n", 扫,
                        接口.取错误码 != nullptr ? 接口.取错误码(引擎) : -1,
                        接口.取错误文本 != nullptr ? 接口.取错误文本(引擎) : "");
            double 进度 = -1;
            int 全盘 = 0;
            for (int 轮 = 0; 轮 < 60; ++轮) {
                Sleep(500);
                if (接口.取文件数 != nullptr) {
                    const int 数 = 接口.取文件数(引擎);
                    if (数 > 基线行 + 50000) {
                        全盘 = 1;
                        if (接口.停扫描 != nullptr) 接口.停扫描(引擎);
                        break;
                    }
                }
                进度 = 接口.扫描进度 != nullptr ? 接口.扫描进度(引擎) : -1;
                if (进度 >= 100.0) break;
            }
            const int 数 = 接口.取文件数 != nullptr ? 接口.取文件数(引擎) : -1;
            std::printf("[D237] d233 扫描完 进度=%.1f 全盘=%d 行=%d 状态=%d 盘符=%s running=%d 字段=%s\n",
                        进度, 全盘, 数, 接口.引擎状态 != nullptr ? 接口.引擎状态(引擎) : -1,
                        接口.取盘符 != nullptr ? 接口.取盘符(引擎) : "",
                        接口.同步运行 != nullptr ? 接口.同步运行(引擎) : -1,
                        接口.启用字段 != nullptr ? 接口.启用字段(引擎) : "");
            if (全盘) {
                std::printf("[D237] d233 ABORT：ScanPath 被当成盘符根 → 全盘重扫，已 StopScan\n");
            } else {
                int 失分 = 0;
                long long 大小 = -1, 修改 = -1;
                std::string 父;
                写文件("C:\\xjs_d233\\src\\a.bin", 1048576);
                Sleep(3000);
                int ID = 取行("C:\\xjs_d233\\src\\a.bin", &大小, &修改, &父);
                std::printf("[D237] d233 A 新建 id=%d size=%lld mod=%lld %s\n", ID, 大小, 修改,
                            (ID >= 0 && 大小 == 1048576 && 修改 > 0) ? "OK" : "FAIL");
                if (!(ID >= 0 && 大小 == 1048576 && 修改 > 0)) ++失分;
                if (!MoveFileW(L"C:\\xjs_d233\\src\\a.bin", L"C:\\xjs_d233\\dst\\a.bin")) {
                    std::printf("[D237] d233 B MoveFile err=%lu\n", GetLastError());
                    ++失分;
                }
                Sleep(3000);
                const int 旧ID = 取行("C:\\xjs_d233\\src\\a.bin", nullptr, nullptr, nullptr);
                大小 = -1; 修改 = -1; 父.clear();
                ID = 取行("C:\\xjs_d233\\dst\\a.bin", &大小, &修改, &父);
                std::printf("[D237] d233 B 跨目录 旧=%d 新=%d size=%lld mod=%lld parent=%s %s\n", 旧ID,
                            ID, 大小, 修改, 父.c_str(),
                            (旧ID < 0 && ID >= 0 && 大小 == 1048576 && 修改 > 0 &&
                             父 == "C:\\xjs_d233\\dst")
                                ? "OK"
                                : "FAIL");
                if (!(旧ID < 0 && ID >= 0 && 大小 == 1048576 && 修改 > 0 &&
                      父 == "C:\\xjs_d233\\dst"))
                    ++失分;
                写文件("C:\\xjs_d233\\dst\\b.bin", 524288);
                Sleep(2000);
                写文件("C:\\xjs_d233\\src\\c.bin", 716800);
                Sleep(2000);
                if (!MoveFileExW(L"C:\\xjs_d233\\src\\c.bin", L"C:\\xjs_d233\\dst\\b.bin",
                                 MOVEFILE_REPLACE_EXISTING)) {
                    std::printf("[D237] d233 C MoveFileEx err=%lu\n", GetLastError());
                    ++失分;
                }
                Sleep(3000);
                const int 幽灵 = 取行("C:\\xjs_d233\\src\\c.bin", nullptr, nullptr, nullptr);
                大小 = -1; 修改 = -1; 父.clear();
                ID = 取行("C:\\xjs_d233\\dst\\b.bin", &大小, &修改, &父);
                std::printf("[D237] d233 C 覆盖 幽灵=%d 目标=%d size=%lld mod=%lld %s\n", 幽灵, ID,
                            大小, 修改, (幽灵 < 0 && ID >= 0 && 大小 == 716800 && 修改 > 0) ? "OK" : "FAIL");
                if (!(幽灵 < 0 && ID >= 0 && 大小 == 716800 && 修改 > 0)) ++失分;
                std::printf("[D237] dll=%s mode=d233 失分=%d\n", argv[1], 失分);
            }
            if (接口.同步全停 != nullptr) 接口.同步全停(引擎, TRUE);
        } else if (模式 == "removepath") {
            const long long 前 = 接口.取文件数 != nullptr ? 接口.取文件数(引擎) : -1;
            auto 报告 = 计时峰值([&]() {
                if (接口.移除路径 != nullptr) 接口.移除路径(引擎, 参数.c_str());
            });
            const long long 后 = 接口.取文件数 != nullptr ? 接口.取文件数(引擎) : -1;
            std::printf("[D237] dll=%s mode=removepath path=%s time=%lldms base=%.1fMB peak=%.1fMB countBefore=%lld countAfter=%lld\n",
                        argv[1], 参数.c_str(), 报告.first,
                        static_cast<double>(基线) / 1048576.0,
                        static_cast<double>(报告.second) / 1048576.0, 前, 后);
        } else if (模式 == "pathid") {
            const int 次数 = argc >= 6 ? std::atoi(argv[5]) : 10;
            int 命中 = -1;
            auto 报告 = 计时峰值([&]() {
                for (int i = 0; i < 次数; ++i) {
                    命中 = 接口.按路径取ID != nullptr ? 接口.按路径取ID(引擎, 参数.c_str()) : -1;
                }
            });
            std::printf("[D237] dll=%s mode=pathid path=%s n=%d hit=%d time=%lldms avg=%.2fms delta=%.1fMB\n",
                        argv[1], 参数.c_str(), 次数, 命中, 报告.first,
                        static_cast<double>(报告.first) / (次数 > 0 ? 次数 : 1),
                        static_cast<double>(报告.second - 基线) / 1048576.0);
        } else if (模式 == "sqlsum") {
            std::ifstream 文件(参数.c_str(), std::ios::binary);
            std::string SQL;
            std::getline(文件, SQL);
            xjs_result *结果 = 接口.创建结果(引擎);
            std::thread 查询线程([&]() { 接口.查询(结果, SQL.c_str(), 2, nullptr, TRUE); });
            查询线程.join();
            const int 行数 = 接口.取SQL行数(结果);
            long long 合计 = 0;
            for (int 行 = 0; 行 < 行数; ++行) {
                合计 += 接口.取长整值 != nullptr ? 接口.取长整值(结果, 0, 行) : 0;
            }
            std::printf("[D237] dll=%s mode=sqlsum rows=%d sum=%lld\n", argv[1], 行数, 合计);
        } else if (模式 == "sqldump") {
            std::ifstream 文件(参数.c_str(), std::ios::binary);
            std::string SQL;
            std::getline(文件, SQL);
            xjs_result *结果 = 接口.创建结果(引擎);
            std::thread 查询线程([&]() { 接口.查询(结果, SQL.c_str(), 2, nullptr, TRUE); });
            查询线程.join();
            const int 行数 = 接口.取SQL行数(结果);
            const int 字段数 = 接口.取字段数(结果);
            std::FILE *输出 = std::fopen((argc >= 6 ? argv[5] : "C:\\xjs_ab\\dump.txt"), "wb");
            for (int 行 = 0; 行 < 行数; ++行) {
                for (int 列 = 0; 列 < 字段数; ++列) {
                    const int 类型 = 接口.取字段类型 != nullptr ? 接口.取字段类型(结果, 列) : 0;
                    if (类型 == 1) {
                        const char *文本 = 接口.取文本值 != nullptr
                                                ? 接口.取文本值(结果, 列, 行)
                                                : "";
                        std::fprintf(输出, "%s", 文本 != nullptr ? 文本 : "");
                    } else {
                        std::fprintf(输出, "%lld",
                                     接口.取长整值 != nullptr ? 接口.取长整值(结果, 列, 行) : 0);
                    }
                    std::fputc(列 + 1 < 字段数 ? '\t' : '\n', 输出);
                }
            }
            std::fclose(输出);
            std::printf("[D237] dll=%s mode=sqldump rows=%d fields=%d out=%s\n", argv[1], 行数,
                        字段数, argc >= 6 ? argv[5] : "C:\\xjs_ab\\dump.txt");
        } else {
            int 查询号 = 0;
            std::string SQL;
            if (模式 == "sqlsort" || 模式 == "sqlsortafter") {
                std::ifstream 文件(参数.c_str(), std::ios::binary);
                std::string 行;
                if (std::getline(文件, 行)) SQL = 行;
            } else if (模式 == "sql" || 模式 == "multi") {
                std::ifstream 文件(参数.c_str(), std::ios::binary);
                std::string 行;
                if (std::getline(文件, 行)) SQL = 行;
            } else if (模式.size() == 2 && 模式[0] == 'q') {
                查询号 = std::atoi(模式.c_str() + 1);
                const char *固定 = SQL文本(查询号);
                SQL = 固定 != nullptr ? 固定 : "";
            } else if (模式 == "repeat") {
                查询号 = 参数.empty() ? 1 : std::atoi(参数.c_str());
                const char *固定 = SQL文本(查询号);
                SQL = 固定 != nullptr ? 固定 : "";
            }
            if (SQL.empty()) {
                std::printf("[D237] empty sql\n");
                return;
            }
            const int 重复 = 模式 == "repeat" && argc >= 6 ? std::atoi(argv[5]) : 1;
            const int 查询类型 = (模式 == "multi") ? -2 : 2;  // -2=多重搜索, 2=SQL
            std::string 筛选配置;
            const char *筛选 = nullptr;
            if (模式 == "multi" || 模式 == "sql") {
                // 范围条件 SearchFilterConfig：从 scope.json 读，触发父链范围预过滤
                std::ifstream sf("C:\\xjsp2\\scope.json", std::ios::binary);
                if (sf) {
                    std::getline(sf, 筛选配置);
                    if (!筛选配置.empty()) 筛选 = 筛选配置.c_str();
                }
            }
            if (模式 == "multi") {
                // 预热：空词默认序全量查询，构建引擎 默认查询序（多重搜索 stage0 扫描源）
                xjs_result *预热 = 接口.创建结果(引擎);
                std::thread 预热线程([&]() { 接口.查询(预热, "", 0, nullptr, TRUE); });
                预热线程.join();
                if (接口.销毁结果 != nullptr) 接口.销毁结果(预热);
            }
            std::size_t 最大峰值 = 基线;
            long long 总毫秒 = 0;
            int 数量 = 0;
            int 行数 = 0;
            std::int64_t 首值 = 0;
            std::uint64_t 哈希 = 0;
            for (int 轮 = 0; 轮 < 重复; ++轮) {
                xjs_result *结果 = 接口.创建结果(引擎);
                if (模式 == "sqlsort" && 接口.设置排序 != nullptr) {
                    接口.设置排序(结果, "文件评分", 0);  // 宿主窗口默认：文件评分降序
                }
                std::atomic<std::size_t> 峰值{基线};
                std::atomic<bool> 停止{false};
                std::thread 采样(内存采样循环, &峰值, &停止);
                const auto 起 = std::chrono::steady_clock::now();
                int 指纹 = -1;
                for (int 试 = 0; 试 < 3; ++试) {
                    // Query(waitComplete=TRUE) 不能在创建引擎的线程调用 —— 每次换独立线程
                    std::thread 查询线程([&]() {
                        指纹 = 接口.查询(结果, SQL.c_str(), 查询类型, 筛选, TRUE);
                    });
                    查询线程.join();
                    if (指纹 >= 0) break;
                    Sleep(500);
                }
                总毫秒 += std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - 起)
                             .count();
                停止.store(true, std::memory_order_relaxed);
                采样.join();
                if (轮 == 0 && 指纹 < 0) {
                    std::printf("[D237] query failed fp=%d code=%d err=%s sqlerr=%s\n", 指纹,
                                接口.取错误码 != nullptr ? 接口.取错误码(引擎) : -1,
                                接口.取错误文本 != nullptr ? 接口.取错误文本(引擎) : "?",
                                接口.取SQL错误 != nullptr ? 接口.取SQL错误(结果) : "?");
                }
                if (峰值.load() > 最大峰值) 最大峰值 = 峰值.load();
                if (模式 == "sqlsortafter" && 接口.设置排序 != nullptr) {
                    const auto 排起 = std::chrono::steady_clock::now();
                    接口.设置排序(结果, "文件评分", 0);
                    const long long 排毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now() - 排起)
                                                  .count();
                    std::printf("[D237] sqlsortafter 文件评分降序=%lldms count_after=%d\n", 排毫秒,
                                接口.取数量(结果));
                    std::fflush(stdout);
                }
                数量 = 接口.取数量(结果);
                行数 = 接口.取SQL行数 != nullptr ? 接口.取SQL行数(结果) : -1;
                首值 = (行数 > 0 && 接口.取字段数 != nullptr && 接口.取字段数(结果) > 0 &&
                        接口.取长整值 != nullptr)
                           ? 接口.取长整值(结果, 0, 0)
                           : 0;
                哈希 = 结果哈希(接口, 结果);
                if (接口.清空结果 != nullptr) 接口.清空结果(结果, TRUE);
                if (接口.销毁结果 != nullptr) 接口.销毁结果(结果);
                Sleep(200);
                std::printf("[D237] repeat round=%d mem=%.1fMB\n", 轮 + 1,
                            static_cast<double>(提交内存()) / 1048576.0);
                std::fflush(stdout);
            }
            std::printf("[D237] dll=%s mode=%s sql=\"%s\" time=%lldms base=%.1fMB peak=%.1fMB delta=%.1fMB count=%d rows=%d val0=%lld hash=%016llx\n",
                        argv[1], 模式.c_str(), SQL.c_str(), 总毫秒,
                        static_cast<double>(基线) / 1048576.0,
                        static_cast<double>(最大峰值) / 1048576.0,
                        static_cast<double>(最大峰值 - 基线) / 1048576.0, 数量,
                        行数, static_cast<long long>(首值),
                        static_cast<unsigned long long>(哈希));
        }
        接口.销毁引擎(引擎);
    });
    工作.join();
    return 0;
}
