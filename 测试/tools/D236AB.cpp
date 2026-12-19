// 测试/tools/D236AB.cpp
// D-236 ④⑤ 的引擎级 A/B 实测探针（用户要求：每项必须实测有价值才采纳）。
//
// 用法：D236AB <dll路径> <xjs_db.dat路径> <查询号1|2|3>
//   通过 LoadLibrary 加载指定 DLL（旧 .bak / 新构建同一工具逐项对照，216 导出同 ABI）。
//   进程内 mimalloc 会保留已释放段——**每次调用只跑一条查询**，Δ 才干净：
//     1 GROUP BY Size                —— ④ 数值单列紧凑化（旧：通用路径 104B/行键对象）
//     2 ORDER BY Path LIMIT 100      —— ⑤ 流式 top-K（旧：全量 string 键缓存）
//     3 ORDER BY size DESC LIMIT 50  —— ⑤ 整数键流式堆（旧：全量 8B 键 + partial_sort）
//   逐 5ms 轮询进程提交内存（PrivateUsage）取峰值，输出 耗时/Δ提交峰值/结果行数。
// 注意：Query 的 waitComplete 只能在非主线程用 —— 引擎序列跑在工作线程里；
//       路径必须全 ASCII（DLL 按 UTF-8 解析，GBK 中文路径会触发 filesystem 异常）。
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
struct xjs_result;

typedef xjs_engine *(*xjs_Create_t)(void);
typedef void (*xjs_Destroy_t)(xjs_engine *);
typedef int (*xjs_db_Load_t)(xjs_engine *, const char *, int);
typedef xjs_result *(*xjs_result_Create_t)(xjs_engine *);
typedef int (*xjs_result_Query_t)(xjs_result *, const char *, int, const char *, BOOL);
typedef int (*xjs_result_GetCount_t)(xjs_result *);
typedef const char *(*xjs_db_GetMemorySizeString_t)(xjs_engine *);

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

struct 查询结果 {
    long long 耗时毫秒 = 0;
    std::size_t 提交峰值 = 0;
    int 行数 = 0;
};

// 跑一条查询：工作线程 Query(waitComplete=TRUE)，主线程轮询提交内存峰值
查询结果 跑查询(xjs_result_Create_t 创建结果, xjs_result_Query_t 查询,
              xjs_result_GetCount_t 取数量, xjs_engine *引擎, const char *SQL) {
    xjs_result *结果 = 创建结果(引擎);
    查询结果 报告;
    std::atomic<std::size_t> 峰值{提交内存()};
    std::atomic<bool> 停止{false};
    std::thread 采样线程(内存采样循环, &峰值, &停止);
    const auto 起 = std::chrono::steady_clock::now();
    std::thread 查询线程([&]() {
        查询(结果, SQL, 2 /*SQL语句*/, nullptr, TRUE);
    });
    查询线程.join();
    报告.耗时毫秒 =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - 起)
            .count();
    停止.store(true, std::memory_order_relaxed);
    采样线程.join();
    报告.提交峰值 = 峰值.load(std::memory_order_relaxed);
    报告.行数 = 取数量(结果);
    return 报告;
}

}  // namespace

int main(int argc, char **argv) {
    std::printf("[D236AB 启动 argc=%d]\n", argc);
    std::fflush(stdout);
    if (argc < 4) {
        std::printf("用法：D236AB <dll路径> <xjs_db.dat路径> <查询号1|2|3>\n");
        return 2;
    }
    HMODULE 模块 = LoadLibraryA(argv[1]);
    if (模块 == nullptr) {
        std::printf("LoadLibrary 失败: %s (%lu)\n", argv[1], GetLastError());
        return 3;
    }
    std::printf("[DLL 已加载]\n");
    std::fflush(stdout);
    const auto 创建引擎 = reinterpret_cast<xjs_Create_t>(GetProcAddress(模块, "xjs_Create"));
    const auto 销毁引擎 = reinterpret_cast<xjs_Destroy_t>(GetProcAddress(模块, "xjs_Destroy"));
    const auto 加载库 = reinterpret_cast<xjs_db_Load_t>(GetProcAddress(模块, "xjs_db_Load"));
    const auto 创建结果 =
        reinterpret_cast<xjs_result_Create_t>(GetProcAddress(模块, "xjs_result_Create"));
    const auto 查询 = reinterpret_cast<xjs_result_Query_t>(GetProcAddress(模块, "xjs_result_Query"));
    const auto 取数量 =
        reinterpret_cast<xjs_result_GetCount_t>(GetProcAddress(模块, "xjs_result_GetCount"));
    const auto 内存文本 = reinterpret_cast<xjs_db_GetMemorySizeString_t>(
        GetProcAddress(模块, "xjs_db_GetMemorySizeString"));
    if (创建引擎 == nullptr || 加载库 == nullptr || 查询 == nullptr || 创建结果 == nullptr ||
        取数量 == nullptr) {
        std::printf("导出缺失\n");
        return 4;
    }

    // 引擎序列放工作线程（waitComplete 主线程会被拦截）；全线 try/catch 防 ABI 异常越界
    std::thread 工作([&]() {
        try {
            xjs_engine *引擎 = 创建引擎();
            std::printf("[xjs_Create 返回 %p]\n", (void *)引擎);
            std::fflush(stdout);
            if (引擎 == nullptr) {
                return;
            }
            const auto 起载 = std::chrono::steady_clock::now();
            加载库(引擎, argv[2], TRUE);  // 异步加载（同步路径在探针进程内崩）
            // 轮询等待数据库就绪：提交内存越过 300MB 视为行区已进内存
            for (int 轮 = 0; 轮 < 600; ++轮) {
                Sleep(100);
                if (轮 > 10 && 提交内存() > 300ull * 1024 * 1024) {
                    break;
                }
            }
            std::printf("[DLL=%s]\n", argv[1]);
            std::printf("  加载: 耗时 %lldms\n",
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - 起载)
                            .count());
            if (内存文本 != nullptr) {
                std::printf("  引擎自报内存: %s\n", 内存文本(引擎));
            }
            const std::size_t 基线 = 提交内存();
            std::printf("  基线提交: %.1fMB\n", static_cast<double>(基线) / 1048576.0);

            struct 查询项 {
                const char *名称;
                const char *SQL;
            };
            const 查询项 列表[] = {
                {"GROUP BY Size(数值稠密)", "SELECT size, count(*) FROM alltable GROUP BY size"},
                {"ORDER BY Path LIMIT 100(字符串键)",
                 "SELECT path FROM alltable WHERE IsDir=0 ORDER BY Path LIMIT 100"},
                {"ORDER BY size DESC LIMIT 50(整数键)",
                 "SELECT fname FROM alltable ORDER BY size DESC LIMIT 50"},
            };
            const int 选择 = std::atoi(argv[3]);
            const 查询项 &项 = 列表[选择 >= 1 && 选择 <= 3 ? 选择 - 1 : 0];
            查询结果 报告 = 跑查询(创建结果, 查询, 取数量, 引擎, 项.SQL);
            std::printf("  %-36s 耗时 %6lldms 提交峰值 %7.1fMB (Δ%7.1fMB) 行数 %d\n",
                        项.名称, 报告.耗时毫秒,
                        static_cast<double>(报告.提交峰值) / 1048576.0,
                        static_cast<double>(报告.提交峰值 > 基线 ? 报告.提交峰值 - 基线 : 0) /
                            1048576.0,
                        报告.行数);
            销毁引擎(引擎);
        } catch (const std::exception &e) {
            std::printf("[异常] %s\n", e.what());
            std::fflush(stdout);
        }
    });
    工作.join();
    return 0;
}
