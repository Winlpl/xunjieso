// 测试/tools/保存探针.cpp
// D-238：宿主退出“数据库保存失败”现场诊断探针（纯 ABI，不链 xjs_biz）。
//
// 用法：xjs_save_probe <dll路径> <源库路径> <保存目标路径>
//   1) 异步 Load 源库，等到文件数 > 0；
//   2) 调 xjs_db_Save 覆盖写 保存目标路径（同卷 .tmp + MoveFileEx 原子替换，与宿主退出同一条链路）；
//   3) 打印 BOOL / 错误码 / 错误文本 / 耗时 / 目标文件大小。
// 配合环境变量 XJS_SAVE_TRACE=1 可拿到“卡在哪个阶段”的分阶段日志（%TEMP%\xjs_save_trace.log）。
#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#pragma comment(lib, "psapi.lib")

struct xjs_engine;

typedef xjs_engine *(*xjs_Create_t)(void);
typedef void (*xjs_Destroy_t)(xjs_engine *);
typedef int (*xjs_db_Load_t)(xjs_engine *, const char *, int);
typedef int (*xjs_db_Save_t)(xjs_engine *, const char *);
typedef int (*xjs_db_GetFileCount_t)(xjs_engine *);
typedef int (*xjs_GetLastError_t)(xjs_engine *);
typedef const char *(*xjs_GetLastErrorMsg_t)(xjs_engine *);
typedef int (*xjs_SetCallback_t)(xjs_engine *, int, const void *);

namespace {

std::atomic<bool> g_加载完成{false};

void 加载完成回调(void *, xjs_engine *, int) { g_加载完成.store(true, std::memory_order_relaxed); }

void 采样进程(const char *标题) {
    PROCESS_MEMORY_COUNTERS_EX 计数{};
    计数.cb = sizeof(计数);
    ::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&计数),
                           sizeof(计数));
    std::printf("[探针] %s 专用=%zu 工作集=%zu\n", 标题,
                static_cast<std::size_t>(计数.PrivateUsage),
                static_cast<std::size_t>(计数.WorkingSetSize));
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        std::printf("用法：xjs_save_probe <dll> <源库> <保存目标>\n");
        return 2;
    }
    HMODULE 模块 = ::LoadLibraryA(argv[1]);
    if (模块 == nullptr) {
        std::printf("[探针] LoadLibrary 失败：%s (%lu)\n", argv[1], ::GetLastError());
        return 3;
    }
    std::printf("[探针] DLL 已加载 %p\n", reinterpret_cast<void *>(模块));
    std::fflush(stdout);
    auto 创建引擎 = reinterpret_cast<xjs_Create_t>(::GetProcAddress(模块, "xjs_Create"));
    auto 销毁引擎 = reinterpret_cast<xjs_Destroy_t>(::GetProcAddress(模块, "xjs_Destroy"));
    auto 加载库 = reinterpret_cast<xjs_db_Load_t>(::GetProcAddress(模块, "xjs_db_Load"));
    auto 保存库 = reinterpret_cast<xjs_db_Save_t>(::GetProcAddress(模块, "xjs_db_Save"));
    auto 取文件数 = reinterpret_cast<xjs_db_GetFileCount_t>(::GetProcAddress(模块, "xjs_db_GetFileCount"));
    auto 取错误 = reinterpret_cast<xjs_GetLastError_t>(::GetProcAddress(模块, "xjs_GetLastError"));
    auto 取错误文本 = reinterpret_cast<xjs_GetLastErrorMsg_t>(::GetProcAddress(模块, "xjs_GetLastErrorMsg"));
    auto 设置回调 = reinterpret_cast<xjs_SetCallback_t>(::GetProcAddress(模块, "xjs_SetCallback"));
    if (创建引擎 == nullptr || 加载库 == nullptr || 保存库 == nullptr) {
        std::printf("[探针] 导出缺失\n");
        return 4;
    }

    采样进程("Load 前");
    int 退出码 = 0;
    std::thread 工作([&]() {
        xjs_engine *引擎 = 创建引擎();
        if (引擎 == nullptr) {
            std::printf("[探针] 创建引擎失败\n");
            退出码 = 5;
            return;
        }
        if (设置回调 != nullptr) {
            设置回调(引擎, 2 /*XJS_EVENT_LOAD_COMPLETE*/,
                   reinterpret_cast<const void *>(&加载完成回调));
        }
        const auto 起 = std::chrono::steady_clock::now();
        std::printf("[探针] 调 Load：%s\n", argv[2]);
        std::fflush(stdout);
        int 载入结果 = 加载库(引擎, argv[2], TRUE);  // 异步
        std::printf("[探针] Load 已返回 %d\n", 载入结果);
        std::fflush(stdout);
        for (int 轮 = 0; 轮 < 7200; ++轮) {          // 最长 360s
            if (g_加载完成.load(std::memory_order_relaxed)) break;
            if (取文件数 != nullptr && 取文件数(引擎) > 0 && 轮 > 400) break;
            ::Sleep(50);
        }
        const long long 载毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - 起)
                                     .count();
        ::Sleep(2000);  // 等异步加载收尾
        std::printf("[探针] Load 状态=%d 完成=%d %lldms 文件数=%d\n", 载入结果,
                    g_加载完成.load() ? 1 : 0, 载毫秒,
                    取文件数 != nullptr ? 取文件数(引擎) : -1);
        采样进程("Load 后");

        const auto 保存起 = std::chrono::steady_clock::now();
        const int 保存结果 = 保存库(引擎, argv[3]);
        const long long 存毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - 保存起)
                                      .count();
        std::printf("[探针] Save 返回=%d 耗时=%lldms 错误码=%d 错误文本=%s\n", 保存结果, 存毫秒,
                    取错误 != nullptr ? 取错误(引擎) : -999,
                    取错误文本 != nullptr ? 取错误文本(引擎) : "(无)");
        采样进程("Save 后");

        WIN32_FILE_ATTRIBUTE_DATA 信息{};
        if (::GetFileAttributesExA(argv[3], GetFileExInfoStandard, &信息)) {
            const unsigned long long 大小 =
                (static_cast<unsigned long long>(信息.nFileSizeHigh) << 32) | 信息.nFileSizeLow;
            std::printf("[探针] 目标文件大小=%llu\n", 大小);
        } else {
            std::printf("[探针] 目标文件不存在\n");
        }

        // 复刻宿主 XjsEngineShutdown: Save 到 dbPath+".tmp"，成功后宿主再 MoveFileEx 覆盖正式库。
        if (argc >= 5) {
            const auto 移动起 = std::chrono::steady_clock::now();
            const BOOL 移动成功 = ::MoveFileExA(argv[3], argv[4],
                                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            const long long 移毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - 移动起)
                                        .count();
            std::printf("[探针] MoveFileEx %s -> %s 返回=%d 耗时=%lldms GetLastError=%lu\n", argv[3],
                        argv[4], 移动成功 ? 1 : 0, 移毫秒, ::GetLastError());
        }
        销毁引擎(引擎);
    });
    工作.join();
    采样进程("销毁后");
    std::fflush(stdout);
    return 退出码;
}
