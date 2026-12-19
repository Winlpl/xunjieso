// 测试/tools/内存明细探针.cpp
// D-238：内存明细对账探针（纯 ABI，不链 xjs_biz —— 进程里只有被测 DLL 一份引擎代码）。
//
// 用法：xjs_mem_probe <dll路径> <xjs_db.dat路径> [SQL]
//   不给 SQL  → 只 Load，打印空闲态明细；
//   给了 SQL  → Load 后跑一次该查询（结果集仍存活），再打印一次，用来看结果集占了多少。
//
// 输出两段：
//   1) 引擎自报 xjs_db_GetMemorySizeString（分项 + 总占用 + 进程实际 + 未归类）
//   2) 探针自己用 psapi 采的 PrivateUsage / WorkingSetSize（独立来源，交叉核对）
// 铁律：Query(waitComplete=TRUE) 不能在创建引擎的线程调用（每次开独立线程）。
#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <thread>

#pragma comment(lib, "psapi.lib")

struct xjs_engine;
struct xjs_result;

typedef xjs_engine *(*xjs_Create_t)(void);
typedef void (*xjs_Destroy_t)(xjs_engine *);
typedef void (*xjs_sync_AllStop_t)(xjs_engine *, int);
typedef int (*xjs_db_Load_t)(xjs_engine *, const char *, int);
typedef int (*xjs_db_Clear_t)(xjs_engine *);
typedef int (*xjs_db_GetFileCount_t)(xjs_engine *);
typedef int (*xjs_db_GetFileCountEX_t)(xjs_engine *);
typedef long long (*xjs_db_GetMemorySize_t)(xjs_engine *);
typedef const char *(*xjs_db_GetMemorySizeString_t)(xjs_engine *);
typedef xjs_result *(*xjs_result_Create_t)(xjs_engine *);
typedef int (*xjs_result_Query_t)(xjs_result *, const char *, int, const char *, int);
typedef int (*xjs_result_GetCount_t)(xjs_result *);
typedef int (*xjs_result_Destroy_t)(xjs_result *);
typedef int (*xjs_SetCallback_t)(xjs_engine *, int, const void *);

namespace {

std::atomic<bool> g_加载完成{false};

void 加载完成回调(void *, xjs_engine *, int) { g_加载完成.store(true, std::memory_order_relaxed); }

void 采样进程(char *标题) {
    PROCESS_MEMORY_COUNTERS_EX 计数{};
    计数.cb = sizeof(计数);
    ::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&计数),
                           sizeof(计数));
    std::printf("[探针] %s 专用=%zu 工作集=%zu 峰值工作集=%zu\n", 标题,
                static_cast<std::size_t>(计数.PrivateUsage),
                static_cast<std::size_t>(计数.WorkingSetSize),
                static_cast<std::size_t>(计数.PeakWorkingSetSize));
}

}  // namespace

// CRT 窄 argv 是 ANSI(GBK)，xjs API 收 UTF-8；中文库路径必须在调用前转成 UTF-8。
static std::string 窄参数转UTF8(const char* 原始) {
    if (原始 == nullptr || *原始 == '\0') return {};
    const int 宽长度 = MultiByteToWideChar(CP_ACP, 0, 原始, -1, nullptr, 0);
    if (宽长度 <= 0) return {};
    std::wstring 宽(static_cast<std::size_t>(宽长度), L'\0');
    if (MultiByteToWideChar(CP_ACP, 0, 原始, -1, 宽.data(), 宽长度) <= 0) return {};
    const int 八长度 = WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (八长度 <= 0) return {};
    std::string 八(static_cast<std::size_t>(八长度), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), -1, 八.data(), 八长度, nullptr, nullptr) <= 0) {
        return {};
    }
    八.pop_back();
    return 八;
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // 崩溃前也要把进度打出来
    if (argc < 3) {
        std::printf("用法：xjs_mem_probe <dll> <db> [通配符查询词] [Clear+Load 轮数]\n");
        return 2;
    }
    const std::string 库路径 = 窄参数转UTF8(argv[2]);
    HMODULE 模块 = ::LoadLibraryA(argv[1]);
    if (模块 == nullptr) {
        std::printf("[探针] LoadLibrary 失败：%s (%lu)\n", argv[1], ::GetLastError());
        return 3;
    }
    auto 创建引擎 = reinterpret_cast<xjs_Create_t>(::GetProcAddress(模块, "xjs_Create"));
    auto 销毁引擎 = reinterpret_cast<xjs_Destroy_t>(::GetProcAddress(模块, "xjs_Destroy"));
    auto 全停同步 = reinterpret_cast<xjs_sync_AllStop_t>(::GetProcAddress(模块, "xjs_sync_AllStop"));
    auto 加载库 = reinterpret_cast<xjs_db_Load_t>(::GetProcAddress(模块, "xjs_db_Load"));
    auto 清空库 = reinterpret_cast<xjs_db_Clear_t>(::GetProcAddress(模块, "xjs_db_Clear"));
    auto 取文件数 = reinterpret_cast<xjs_db_GetFileCount_t>(::GetProcAddress(模块, "xjs_db_GetFileCount"));
    auto 取槽数 = reinterpret_cast<xjs_db_GetFileCountEX_t>(::GetProcAddress(模块, "xjs_db_GetFileCountEX"));
    auto 取内存 = reinterpret_cast<xjs_db_GetMemorySize_t>(::GetProcAddress(模块, "xjs_db_GetMemorySize"));
    auto 取内存文本 = reinterpret_cast<xjs_db_GetMemorySizeString_t>(
        ::GetProcAddress(模块, "xjs_db_GetMemorySizeString"));
    auto 创建结果 = reinterpret_cast<xjs_result_Create_t>(::GetProcAddress(模块, "xjs_result_Create"));
    auto 查询 = reinterpret_cast<xjs_result_Query_t>(::GetProcAddress(模块, "xjs_result_Query"));
    auto 取数量 = reinterpret_cast<xjs_result_GetCount_t>(::GetProcAddress(模块, "xjs_result_GetCount"));
    auto 销毁结果 = reinterpret_cast<xjs_result_Destroy_t>(::GetProcAddress(模块, "xjs_result_Destroy"));
    auto 设置回调 = reinterpret_cast<xjs_SetCallback_t>(::GetProcAddress(模块, "xjs_SetCallback"));
    if (创建引擎 == nullptr || 加载库 == nullptr || 取内存文本 == nullptr) {
        std::printf("[探针] 导出缺失\n");
        return 4;
    }

    采样进程(const_cast<char *>("Load 前"));
    const auto 起 = std::chrono::steady_clock::now();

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
        try {
            const bool 同步加载 = std::getenv("XJS_PROBE_SYNC") != nullptr;
            const int 载入返回 = 加载库(引擎, 库路径.c_str(), 同步加载 ? FALSE : TRUE);  // 环境变量可选同步：读原版库诊断用
            std::printf("[探针] Load 返回=%d\n", 载入返回);
        } catch (const std::exception& e) {
            std::printf("[探针] Load 抛出异常: %s\n", e.what());
        } catch (...) {
            std::printf("[探针] Load 抛出未知异常\n");
        }
        for (int 轮 = 0; 轮 < 600; ++轮) {  // 最长 30s：格式不兼容时原版不会回调，不能陪等 180s
            if (g_加载完成.load(std::memory_order_relaxed)) break;
            ::Sleep(50);
        }
        if (std::getenv("XJS_PROBE_NOSYNC") != nullptr && 全停同步 != nullptr) {
            全停同步(引擎, TRUE);  // 冻结数据集：两份 DLL 对照时杜绝 USN 增量搅动
        }
        const long long 载毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - 起)
                                     .count();
        ::Sleep(6000);  // 等异步加载状态位/后台收尾 + 同步空闲归还默认序暂存（5s 判闲）
        std::printf("[探针] Load 完成 %lldms 文件数=%d 槽数=%d\n", 载毫秒,
                    取文件数 != nullptr ? 取文件数(引擎) : -1,
                    取槽数 != nullptr ? 取槽数(引擎) : -1);
        std::printf("[引擎] 自报合计=%lld\n", 取内存 != nullptr ? 取内存(引擎) : -1);
        std::string 报告(取内存文本(引擎));  // 内部是线程缓冲，先拷再打印
        std::printf("[引擎] 明细：\n%s\n", 报告.c_str());
        采样进程(const_cast<char *>("Load 后空闲"));
        ::Sleep(6000);  // 再等一轮：让“空闲归还默认序暂存”跑完，取稳态口径
        if (const char* 空闲等待 = std::getenv("XJS_PROBE_IDLE_WAIT")) {
            const int 毫秒 = std::atoi(空闲等待);
            if (毫秒 > 0) {
                ::Sleep(static_cast<DWORD>(毫秒));  // 等同步空闲收缩（30 秒节流）跑一轮
            }
        }
        报告 = 取内存文本(引擎);
        std::printf("[引擎] 稳态明细：\n%s\n", 报告.c_str());
        采样进程(const_cast<char *>("稳态"));

        if (argc >= 4) {
            xjs_result *结果 = 创建结果 != nullptr ? 创建结果(引擎) : nullptr;
            if (结果 != nullptr) {
                int 指纹 = -1;
                std::thread 查询线程([&]() { 指纹 = 查询(结果, argv[3], 0, nullptr, TRUE); });
                查询线程.join();
                std::printf("[探针] 查询 指纹=%d 数量=%d\n", 指纹,
                            取数量 != nullptr ? 取数量(结果) : -1);
                std::printf("[引擎] 结果集存活时自报合计=%lld\n", 取内存(引擎));
                报告 = 取内存文本(引擎);
                std::printf("[引擎] 明细：\n%s\n", 报告.c_str());
                采样进程(const_cast<char *>("查询后（结果集存活）"));
                if (销毁结果 != nullptr) 销毁结果(结果);
                ::Sleep(1000);
                std::printf("[引擎] 释放结果集后自报合计=%lld\n", 取内存(引擎));
                报告 = 取内存文本(引擎);
                std::printf("[引擎] 明细：\n%s\n", 报告.c_str());
                采样进程(const_cast<char *>("释放结果集后"));
            }
        }
        if (argc >= 5 && 清空库 != nullptr) {
            const int 轮数 = std::atoi(argv[4]);
            for (int 轮 = 0; 轮 < 轮数; ++轮) {
                g_加载完成.store(false, std::memory_order_relaxed);
                清空库(引擎);
                加载库(引擎, 库路径.c_str(), TRUE);
                for (int 等 = 0; 等 < 1200 && !g_加载完成.load(std::memory_order_relaxed); ++等) {
                    ::Sleep(50);
                }
                ::Sleep(1500);
                std::printf("[探针] 第%d轮 Clear+Load 后：\n%s\n", 轮 + 1, 取内存文本(引擎));
            }
        }
        销毁引擎(引擎);
    });
    工作.join();
    采样进程(const_cast<char *>("销毁后"));
    std::fflush(stdout);
    return 退出码;
}
