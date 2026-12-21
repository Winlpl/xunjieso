// 测试/引擎并发审查测试.cpp
// 批次 B（B2 搜索代次令牌 / B3 结果回调表无锁读写）的确定性复现与验收用例。
//
//   R6（B2）：搜索线程在自己的事件回调里重入 Query —— 旧线程收尾必须只在自己那一代
//             复位状态。用「收尾前钩子」让旧线程在收尾前重入 Query 并确定性地停住
//             （不用 sleep 制造竞争），放行后断言新一代的 正在搜索 / 当前结果指针
//             不被旧线程清掉。改前红、改后绿。
//   R7（B3）：结果回调表由 SetCallback 无锁写、搜索线程/图标线程无锁读。
//             行为契约断言（SetCallback(PROCESS,nullptr) 后不再收到、恢复后重新收到）
//             + 多线程压测（1 写 + 4 读，跑满 3 秒）。
//             压测的可判定结论 = 「配对一致性」：SetCallback 一次写入的是
//             （函数, 用户数据）这一对，而读侧分两次读这两个字段；读侧若拿到
//             不同次写入拼出来的配对，即数据竞争实锤（无 ASAN 也能取证）。
//
// 编译：cmake --build build/windows-x64 --config Release --target xjs_concurrency_audit
// 运行：build\windows-x64\测试\Release\xjs_concurrency_audit.exe
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"
#include "../结果/结果对象.h"
#include "../工具/线程类型.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

// 当前进程号：临时夹具目录带 PID，避免并发跑 ctest 或多实例同时运行时互相删除夹具。
long 当前进程号() {
#ifdef _WIN32
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(getpid());
#endif
}

// 按真实时间等待条件成立（超时返回 false）。不再用固定次数的 yield 计数：
// 单核/高负载 CI 上 40000 次 yield 可能不到 1ms 就耗完，搜索线程尚未跑到就被误判超时。
template <typename 谓词>
bool 等待条件(谓词 条件, int 超时毫秒 = 20000) {
    const auto 截止 = std::chrono::steady_clock::now() + std::chrono::milliseconds(超时毫秒);
    while (!条件()) {
        if (std::chrono::steady_clock::now() >= 截止) {
            return false;
        }
        std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// ── 测试钩子：搜索线程收尾前回调 ─────────────────────────────────────────
// 引擎侧 `搜索收尾前钩子` 默认空实现（见 引擎/引擎对象.h）。用例把它装上，
// 让**搜索线程自己**在收尾前重入 Query —— 这正是报告 B2 描述的时序：
// 宿主在 COMPLETE 等事件回调里发起下一轮 Query，旧线程跳过 join、清引擎状态、
// 起新线程，回调返回后再无条件复位一次。不用 sleep 制造竞争窗口。
struct 收尾闸门 {
    std::atomic<int> 已到达{0};
    std::atomic<bool> 放行甲{false};   // 放行旧线程（第一轮）收尾
    std::atomic<bool> 放行乙{false};   // 放行第二轮收尾
    std::atomic<int> 第二轮指纹{0};
    std::atomic<bool> 重入已发起{false};
    std::atomic<bool> 销毁被拒{false};
    xjs_engine* 引擎 = nullptr;
    xjs_result* 结果乙 = nullptr;
};

void 收尾前钩子(void* 用户数据, int /*代次*/) {
    auto* 闸门 = static_cast<收尾闸门*>(用户数据);
    if (闸门 == nullptr || 闸门->引擎 == nullptr || 闸门->结果乙 == nullptr) {
        return;
    }
    const int 第几次 = 闸门->已到达.fetch_add(1, std::memory_order_acq_rel);
    if (第几次 == 0) {
        // 搜索线程内销毁引擎必须被入口拒绝（否则本线程继续访问已 delete 的 engine）。
        // 这里只验错误码，不真的销毁；拒绝后引擎仍可继续下一轮 Query。
        xjs_Destroy(闸门->引擎);
        闸门->销毁被拒.store(xjs_GetLastError(闸门->引擎) == XJS_ERROR_THREAD_FORBIDDEN,
                             std::memory_order_release);
        // 旧线程（第一轮）：在收尾前重入 Query —— 宿主在事件回调里发起下一轮的等价时序。
        // 旧线程跳过 join、清引擎状态、起新线程。
        const int 指纹 = xjs_result_Query(闸门->结果乙, "*.txt", 0, nullptr, FALSE);
        闸门->第二轮指纹.store(指纹, std::memory_order_release);
        闸门->重入已发起.store(true, std::memory_order_release);
        // 确定性地停在这里，直到主线程放行（忙等 + 让出，不引入 sleep 竞争）。
        while (!闸门->放行甲.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        return;
    }
    // 第二轮：停在它自己的收尾前 —— 这样主线程可以在「旧线程收尾已跑完、
    // 新一代尚未收尾」的确定时刻断言新一代状态（若等第二轮跑完，它自己的收尾
    // 本来就该清状态，那不是缺陷）。
    while (!闸门->放行乙.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
}

// ── R6：B2 搜索代次令牌 ─────────────────────────────────────────────────
void 测试搜索代次令牌() {
    std::printf("\n=== R6 搜索代次令牌（搜索线程回调内重入 Query）===\n");

    namespace fs = std::filesystem;
    std::error_code 错误;
    const fs::path 根 =
        fs::temp_directory_path() / ("xjs_r6_fixture_" + std::to_string(当前进程号()));
    fs::remove_all(根, 错误);
    fs::create_directories(根, 错误);
    for (int i = 0; i < 64; ++i) {
        std::ofstream(根 / ("f" + std::to_string(i) + ".txt")) << "x";
    }

    std::string 转义;
    for (const char 字符 : 根.string()) {
        if (字符 == '\\' || 字符 == '"') 转义.push_back('\\');
        转义.push_back(字符);
    }
    const std::string 路径JSON = "[\"" + 转义 + "\"]";

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "R6 引擎创建");
    if (引擎 == nullptr) return;
    断言(xjs_db_ScanPath(引擎, 路径JSON.c_str(), FALSE) == TRUE, "R6 扫描夹具入库");
    断言(xjs_db_GetFileCount(引擎) > 0, "R6 库非空");

    xjs_result* 结果甲 = xjs_result_Create(引擎);
    xjs_result* 结果乙 = xjs_result_Create(引擎);
    断言(结果甲 != nullptr && 结果乙 != nullptr, "R6 两个结果对象创建");
    if (结果甲 == nullptr || 结果乙 == nullptr) {
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }

    收尾闸门 闸门;
    闸门.引擎 = 引擎;
    闸门.结果乙 = 结果乙;
    引擎->搜索收尾前钩子 = &收尾前钩子;
    引擎->搜索收尾前钩子用户数据 = &闸门;

    // 第一轮：异步发起；它的收尾会重入第二轮 Query，然后被闸门卡住。
    const int 指纹甲 = xjs_result_Query(结果甲, "*.txt", 0, nullptr, FALSE);
    断言(指纹甲 > 0, "R6 第一轮 Query 返回有效指纹");
    // 抓住第一轮自己的任务控制/任务组（B2 补：每轮独立，旧代不得被新一轮重置）。
    const auto 第一轮任务 = 引擎->当前搜索任务;
    const auto 第一轮任务组 = 引擎->搜索任务组;

    // 等旧线程确定性地到达「收尾前」并已完成重入（按真实时间等待，不用固定 yield 次数）。
    等待条件([&] { return 闸门.重入已发起.load(std::memory_order_acquire); });
    const bool 已重入 = 闸门.重入已发起.load(std::memory_order_acquire);
    const int 指纹乙 = 闸门.第二轮指纹.load(std::memory_order_acquire);
    std::printf("[R6] 旧线程到达收尾前并重入=%d 第二轮指纹=%d（期望 1 / >0）\n",
                已重入 ? 1 : 0, 指纹乙);
    断言(已重入, "R6 旧线程应在收尾前完成重入 Query（钩子生效）");
    断言(指纹乙 > 0, "R6 重入的第二轮 Query 应返回有效指纹");
    断言(闸门.销毁被拒.load(std::memory_order_acquire),
         "R6 搜索线程内销毁引擎应被拒绝（XJS_ERROR_THREAD_FORBIDDEN），不得 delete 仍在使用的引擎");

    // B2 补：每轮任务控制/任务组独立 —— 旧代保持「已放弃/已取消」，不被新一轮重置复活。
    // （改前两者是引擎唯一一份，重入 Query 会把旧代 已放弃 清回 false，旧扫描线程继续扫全库。）
    断言(第一轮任务 != nullptr && 第一轮任务组 != nullptr, "R6 第一轮任务控制/任务组有效");
    断言(第一轮任务 != nullptr && 第一轮任务->已放弃.load(std::memory_order_relaxed),
         "R6 旧代任务应保持已放弃（每轮独立，不被新一轮重置）");
    断言(引擎->当前搜索任务 != 第一轮任务, "R6 新一轮应持有独立的任务控制");
    断言(引擎->搜索任务组 != 第一轮任务组, "R6 新一轮应持有独立的任务组");

    // 旧线程此刻还没复位任何状态：新一代（第二轮）应处于「正在搜索」。
    const BOOL 放行前搜索中 = xjs_IsSearching(引擎);
    xjs_result* 放行前对象 = xjs_GetCurrentSearchObject(引擎);
    std::printf("[R6] 放行前 IsSearching=%d 当前对象=%s（期望 1 / 乙）\n",
                放行前搜索中 ? 1 : 0,
                放行前对象 == 结果乙 ? "乙" : (放行前对象 == nullptr ? "空" : "其它"));
    断言(放行前搜索中 == TRUE, "R6 放行前新一代应处于搜索中");
    断言(放行前对象 == 结果乙, "R6 放行前当前搜索对象应是第二轮的乙");

    // 放行旧线程，让它跑完收尾（改前：这里会无条件复位新一代的状态）。
    闸门.放行甲.store(true, std::memory_order_release);

    // 等第二轮也到达它自己的「收尾前」——此刻旧线程的收尾必然已经跑完
    // （旧线程被放行后立即执行收尾并退出），而新一代还没收尾，是断言的确定时刻。
    等待条件([&] { return 闸门.已到达.load(std::memory_order_acquire) >= 2; });
    const int 到达次数 = 闸门.已到达.load(std::memory_order_acquire);
    std::printf("[R6] 旧线程已收尾、第二轮停在收尾前：钩子到达=%d（期望 >=2）\n", 到达次数);
    断言(到达次数 >= 2, "R6 第二轮应已到达收尾前（旧线程收尾已跑完）");

    // 关键断言：旧线程收尾不得覆盖新一代的状态。
    const BOOL 搜索中 = xjs_IsSearching(引擎);
    xjs_result* 当前对象 = xjs_GetCurrentSearchObject(引擎);
    std::printf("[R6] 旧线程收尾后 IsSearching=%d 当前对象=%s（期望 1 / 乙）\n",
                搜索中 ? 1 : 0, 当前对象 == 结果乙 ? "乙" : (当前对象 == nullptr ? "空" : "其它"));
    断言(搜索中 == TRUE, "R6 旧线程收尾不得清掉新一代的「正在搜索」");
    断言(当前对象 == 结果乙, "R6 旧线程收尾不得清掉新一代的「当前搜索对象」");

    // 放行第二轮，让它正常收尾。
    闸门.放行乙.store(true, std::memory_order_release);
    等待条件([&] { return xjs_result_IsCompleted(结果乙, 指纹乙) == TRUE; });
    断言(xjs_result_IsCompleted(结果乙, 指纹乙) == TRUE, "R6 第二轮应正常完成");
    断言(xjs_result_GetCount(结果乙) > 0, "R6 第二轮应有命中结果");

    // 收尾：摘钩子，停搜索，销毁。
    引擎->搜索收尾前钩子 = nullptr;
    引擎->搜索收尾前钩子用户数据 = nullptr;
    xjs_result_CancelSearch(结果乙, 指纹乙, TRUE);
    xjs_Destroy(引擎);
    fs::remove_all(根, 错误);
}

// ── R7：B3 结果回调表无锁读写 ───────────────────────────────────────────
struct 回调计数 {
    std::atomic<int> 收到{0};
};

// 两个可区分的 (函数, 用户数据) 配对。SetCallback 一次写入的是「函数 + 用户数据」这一对，
// 而读侧（搜索结果集的事件方法 → 接口层包装 lambda）是分两次读这两个字段的。
// 读侧观测到的配对若不是 SetCallback 某一次调用的完整一对，就是数据竞争的实锤。
// 校验只做指针比较、**不解引用**，因此撕裂本身不会让用例崩在未定义行为上，
// 而是变成一个可计数、可断言的确定结论（无 ASAN 时也能取证）。
static 回调计数 g_数据甲;
static 回调计数 g_数据乙;
static std::atomic<std::uint64_t> g_撕裂配对{0};

int XJS_CALL 过程回调甲(void* 用户数据, xjs_engine* /*引擎*/, xjs_result* /*结果*/,
                       const char* /*搜索词*/) {
    if (用户数据 != &g_数据甲) {
        g_撕裂配对.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    g_数据甲.收到.fetch_add(1, std::memory_order_relaxed);
    return 0;  // XJS_SEARCH_PROCESS_CONTINUE
}

int XJS_CALL 过程回调乙(void* 用户数据, xjs_engine* /*引擎*/, xjs_result* /*结果*/,
                       const char* /*搜索词*/) {
    if (用户数据 != &g_数据乙) {
        g_撕裂配对.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    g_数据乙.收到.fetch_add(1, std::memory_order_relaxed);
    return 0;  // XJS_SEARCH_PROCESS_CONTINUE
}

int XJS_CALL 过程回调(void* 用户数据, xjs_engine* /*引擎*/, xjs_result* /*结果*/,
                     const char* /*搜索词*/) {
    auto* 计数 = static_cast<回调计数*>(用户数据);
    if (计数 != nullptr) {
        计数->收到.fetch_add(1, std::memory_order_relaxed);
    }
    return 0;  // XJS_SEARCH_PROCESS_CONTINUE
}

void 测试回调表并发() {
    std::printf("\n=== R7 结果回调表并发读写 ===\n");

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "R7 引擎创建");
    if (引擎 == nullptr) return;

    xjs_result* 结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr, "R7 结果对象创建");
    if (结果 == nullptr) {
        xjs_Destroy(引擎);
        return;
    }

    // 行为契约：注册后能收到 PROCESS；注销后不再收到；恢复后重新收到。
    回调计数 计数;
    断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS,
                              reinterpret_cast<const void*>(&过程回调), &计数) == TRUE,
         "R7 注册 PROCESS 回调");
    for (int i = 0; i < 100; ++i) {
        结果->对象.事件_搜索过程(1, "k", static_cast<std::size_t>(i), i);
    }
    const int 收到甲 = 计数.收到.load();
    std::printf("[R7] 注册后触发 100 次，收到=%d（期望 100）\n", 收到甲);
    断言(收到甲 == 100, "R7 注册后应收到全部 PROCESS 回调");

    断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS, nullptr, nullptr) == TRUE,
         "R7 注销 PROCESS 回调");
    for (int i = 0; i < 100; ++i) {
        结果->对象.事件_搜索过程(1, "k", static_cast<std::size_t>(i), i);
    }
    const int 收到乙 = 计数.收到.load();
    std::printf("[R7] 注销后触发 100 次，累计收到=%d（期望仍为 100）\n", 收到乙);
    断言(收到乙 == 100, "R7 注销后不得再收到 PROCESS 回调");

    断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS,
                              reinterpret_cast<const void*>(&过程回调), &计数) == TRUE,
         "R7 恢复 PROCESS 回调");
    for (int i = 0; i < 100; ++i) {
        结果->对象.事件_搜索过程(1, "k", static_cast<std::size_t>(i), i);
    }
    const int 收到丙 = 计数.收到.load();
    std::printf("[R7] 恢复后触发 100 次，累计收到=%d（期望 200）\n", 收到丙);
    断言(收到丙 == 200, "R7 恢复后应重新收到 PROCESS 回调");

    // 多线程压测：1 个写线程高频 SetCallback（注销 / 甲配对 / 乙配对 三态轮转），
    // N 个读线程持续触发 PROCESS。
    // 断言两条：① 读侧不得观测到撕裂配对（函数与用户数据不是同一次 SetCallback 的一对）；
    //         ② 跑满 3 秒无崩溃（并发读写 std::function / 裸槽位是 UB，ASAN 下会直接报）。
    constexpr int 读线程数 = 4;
    std::atomic<bool> 停止{false};
    std::atomic<std::uint64_t> 读次数{0};
    std::atomic<std::uint64_t> 写次数{0};
    g_撕裂配对.store(0, std::memory_order_relaxed);

    std::vector<std::thread> 读线程;
    for (int i = 0; i < 读线程数; ++i) {
        读线程.emplace_back([&] {
            std::uint64_t 本地 = 0;
            while (!停止.load(std::memory_order_acquire)) {
                结果->对象.事件_搜索过程(1, "k", static_cast<std::size_t>(本地), 0);
                ++本地;
            }
            读次数.fetch_add(本地, std::memory_order_relaxed);
        });
    }
    std::thread 写线程([&] {
        std::uint64_t 本地 = 0;
        while (!停止.load(std::memory_order_acquire)) {
            const int 态 = static_cast<int>(本地 % 3);
            if (态 == 0) {
                xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS, nullptr, nullptr);
            } else if (态 == 1) {
                xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS,
                                       reinterpret_cast<const void*>(&过程回调甲), &g_数据甲);
            } else {
                xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS,
                                       reinterpret_cast<const void*>(&过程回调乙), &g_数据乙);
            }
            ++本地;
        }
        写次数.fetch_add(本地, std::memory_order_relaxed);
    });

    std::this_thread::sleep_for(std::chrono::seconds(3));
    停止.store(true, std::memory_order_release);
    写线程.join();
    for (auto& 线程 : 读线程) {
        线程.join();
    }

    const std::uint64_t 撕裂 = g_撕裂配对.load(std::memory_order_relaxed);
    std::printf("[R7] 压测 3 秒：写=%llu 次 读=%llu 次 撕裂配对=%llu（期望 0）\n",
                static_cast<unsigned long long>(写次数.load()),
                static_cast<unsigned long long>(读次数.load()),
                static_cast<unsigned long long>(撕裂));
    断言(写次数.load() > 0 && 读次数.load() > 0, "R7 压测应确实跑起来");
    断言(撕裂 == 0, "R7 读侧不得观测到撕裂的（函数, 用户数据）配对");

    // 读路径单线程吞吐（B3 在读侧多一次 std::shared_ptr 原子 load；无回调时多一次掩码
    // 原子 load）。量「未注册回调」与「已注册回调」两种热路径的单线程耗时，供前后对比；
    // 只作诊断输出、不参与断言。
    {
        // ① 未注册回调（宿主默认态）：事件方法应尽早返回。
        xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS, nullptr, nullptr);
        const int 轮数 = 2000000;
        const auto 起 = std::chrono::steady_clock::now();
        for (int i = 0; i < 轮数; ++i) {
            结果->对象.事件_搜索过程(1, "k", static_cast<std::size_t>(i), 0);
        }
        const auto 止 = std::chrono::steady_clock::now();
        const double 空转纳秒 =
            std::chrono::duration<double, std::nano>(止 - 起).count() / 轮数;

        // ② 已注册回调：事件方法要取快照并调用宿主函数。
        回调计数 探针计数;
        xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS,
                              reinterpret_cast<const void*>(&过程回调), &探针计数);
        const auto 起2 = std::chrono::steady_clock::now();
        for (int i = 0; i < 轮数; ++i) {
            结果->对象.事件_搜索过程(1, "k", static_cast<std::size_t>(i), 0);
        }
        const auto 止2 = std::chrono::steady_clock::now();
        const double 有回调纳秒 =
            std::chrono::duration<double, std::nano>(止2 - 起2).count() / 轮数;

        std::printf("[R7] 读路径单线程 %d 次：未注册=%.2f ns/次 已注册=%.2f ns/次\n",
                    轮数, 空转纳秒, 有回调纳秒);
        xjs_result_SetCallback(结果, XJS_RESULT_EVENT_PROCESS, nullptr, nullptr);
    }

    xjs_Destroy(引擎);
}

// ── R8：B2 补丁 —— 旧代收尾事件迟到，不得复位新一代状态 ──────────────────
// SDK 契约（xunjieso.h:1353）：新 Query 覆盖旧任务时，旧任务的 [搜索完成] 仍会触发，
// 但 discarded=TRUE。B2 的搜索线程尾部守卫拦不住这条「事件侧」的迟到收尾：旧代
// 完成事件仍会按老实现把同一结果对象上的 是否正在搜索 / 计时 / 完成指纹 清掉，
// 把正在跑的新一代写成「已完成」。本用例直接驱动事件方法验证守卫。
struct 完成观测 {
    std::atomic<int> 次数{0};
    std::atomic<int> 被丢弃次数{0};
};

void XJS_CALL 完成回调观测(void* 用户数据, xjs_engine* /*引擎*/, xjs_result* /*结果*/,
                          int /*指纹*/, const char* /*搜索词*/, BOOL 被丢弃) {
    auto* 观测 = static_cast<完成观测*>(用户数据);
    if (观测 == nullptr) {
        return;
    }
    观测->次数.fetch_add(1, std::memory_order_relaxed);
    if (被丢弃) {
        观测->被丢弃次数.fetch_add(1, std::memory_order_relaxed);
    }
}

void 测试旧代收尾事件() {
    std::printf("\n=== R8 旧代完成/失败事件不得复位新一代状态 ===\n");

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "R8 引擎创建");
    if (引擎 == nullptr) return;

    xjs_result* 结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr, "R8 结果对象创建");
    if (结果 == nullptr) {
        xjs_Destroy(引擎);
        return;
    }

    // 用真实指纹发生器造出「旧代 / 新一代」两个指纹（不真的起搜索，避免时序概率）。
    const std::int32_t 旧指纹 =
        结果->对象.m_用户输入.写内容("旧", 迅捷搜::查询::搜索类型::通配符, std::string());
    const std::int32_t 新指纹 =
        结果->对象.m_用户输入.写内容("新", 迅捷搜::查询::搜索类型::通配符, std::string());
    断言(旧指纹 > 0 && 新指纹 > 旧指纹, "R8 两代指纹应单调自增");

    完成观测 观测;
    断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_COMPLETE,
                              reinterpret_cast<const void*>(&完成回调观测), &观测) == TRUE,
         "R8 注册 COMPLETE 回调");

    std::vector<std::int32_t> 空ID;
    迅捷搜::SQL::SQL输出列表 空SQL;

    // 新一代在跑：Query 起线程前就把 是否正在搜索 置真。
    结果->对象.是否正在搜索.store(true, std::memory_order_relaxed);
    结果->对象.事件_搜索完成(空ID, 旧指纹, 空SQL);
    std::printf("[R8] 旧代完成后：搜索中=%d 宿主收到=%d 丢弃=%d（期望 1 / 1 / 1）\n",
                结果->对象.是否正在搜索.load() ? 1 : 0, 观测.次数.load(),
                观测.被丢弃次数.load());
    断言(结果->对象.是否正在搜索.load(), "R8 旧代完成事件不得清掉新一代的「正在搜索」");
    断言(观测.次数.load() == 1, "R8 旧代完成事件仍须通知宿主（SDK 契约）");
    断言(观测.被丢弃次数.load() == 1, "R8 旧代完成事件必须携带 discarded=TRUE");

    // 旧代迟到收尾也不得把完成指纹写回旧值（真实时序：旧线程比新一代还晚完成）。
    结果->对象.m_用户输入.置搜索完成指纹(旧指纹);
    断言(!结果->对象.m_用户输入.是否搜索完成(新指纹), "R8 旧代不得覆盖新一代完成指纹");

    // 新一代自己的完成事件仍按原口径收尾。
    结果->对象.事件_搜索完成(空ID, 新指纹, 空SQL);
    断言(!结果->对象.是否正在搜索.load(), "R8 新一代完成事件应正常收尾");
    断言(观测.次数.load() == 2 && 观测.被丢弃次数.load() == 1,
         "R8 新一代完成事件 discarded=FALSE");
    结果->对象.m_用户输入.置搜索完成指纹(新指纹);
    断言(结果->对象.m_用户输入.是否搜索完成(新指纹), "R8 新一代完成指纹正常写入");
    // 更晚到的旧代收尾：新一代已完成后再写旧指纹，也不能把完成态改回去。
    结果->对象.m_用户输入.置搜索完成指纹(旧指纹);
    断言(结果->对象.m_用户输入.是否搜索完成(新指纹), "R8 旧代迟到不得覆盖新一代完成指纹");

    // 失败事件同口径：旧代迟到不得清新一代，新一代自己的失败正常收尾。
    结果->对象.是否正在搜索.store(true, std::memory_order_relaxed);
    结果->对象.事件_搜索失败(旧指纹, "{}");
    断言(结果->对象.是否正在搜索.load(), "R8 旧代失败事件不得清掉新一代的「正在搜索」");
    结果->对象.事件_搜索失败(新指纹, "{}");
    断言(!结果->对象.是否正在搜索.load(), "R8 新一代失败事件应正常收尾");

    xjs_result_SetCallback(结果, XJS_RESULT_EVENT_COMPLETE, nullptr, nullptr);
    xjs_Destroy(引擎);
}

// ── R9：公开 API 线程类型门禁（D-474）────────────────────────────────────
struct 搜索线程门禁观测 {
    std::atomic<int> 到达{0};
    std::atomic<int> 完成{0};
    std::atomic<int> 线程类型{0};
    std::atomic<int> 失败数{0};
    std::atomic<int> 重置结果允许{0};
};

void XJS_CALL 搜索线程门禁回调(void* 用户数据, xjs_engine* 引擎, xjs_result* 结果,
                              int /*指纹*/, const char* /*搜索词*/, BOOL /*被丢弃*/) {
    auto* 观测 = static_cast<搜索线程门禁观测*>(用户数据);
    if (观测 == nullptr || 引擎 == nullptr || 结果 == nullptr) {
        return;
    }
    if (观测->到达.fetch_add(1, std::memory_order_acq_rel) != 0) {
        return;
    }
    观测->线程类型.store(xjs_GetCurrentThreadType(引擎), std::memory_order_relaxed);
    int 失败 = 0;
    auto 取错 = [&]() { return xjs_GetLastError(引擎); };
    auto 清错 = [&]() { xjs_ClearLastError(引擎); };
    auto 应拒绝假 = [&](auto&& 调用) {
        清错();
        const bool 返回 = 调用();
        if (返回 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    };
    auto 应拒绝无返回 = [&](auto&& 调用) {
        清错();
        调用();
        if (取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    };

    // 写库 / 改引擎状态 / 生命周期：全部显式拒绝并置 73。
    应拒绝假([&] { return xjs_db_SetPerformanceSwitch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetScanPerformanceSwitch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetDefaultQuerySave(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetParentSizeSync(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetMetaText(引擎, "r9", "v") != FALSE; });
    应拒绝假([&] { return xjs_db_DelMeta(引擎, "r9") != FALSE; });
    应拒绝假([&] { return xjs_db_SetFileReadLimitJSON(引擎, "{}") != FALSE; });
    应拒绝假([&] { return xjs_db_Save(引擎, "r9.dat") != FALSE; });
    应拒绝假([&] { return xjs_db_ScanPath(引擎, "[]", FALSE) != FALSE; });
    应拒绝假([&] { return xjs_db_Clear(引擎) != FALSE; });
    应拒绝假([&] { return xjs_db_RemovePath(引擎, "r9") != 0; });
    应拒绝假([&] { return xjs_db_SetAlias(引擎, 1, "r9") != FALSE; });
    应拒绝假([&] { return xjs_filter_SetFilterJSON(引擎, "[]", FALSE, FALSE) != FALSE; });
    应拒绝假([&] { return xjs_sync_AddPath(引擎, 'C') != FALSE; });
    应拒绝假([&] { return xjs_sync_SetAutoStart(引擎, FALSE) != FALSE; });
    应拒绝假([&] { return xjs_sync_SetDriveWatch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_sync_SetPerformanceSwitch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_SetCallback(引擎, XJS_EVENT_LOAD_START, nullptr, nullptr) != FALSE; });
    应拒绝假([&] { return xjs_Lock(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_Unlock(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_result_Destroy(结果) != FALSE; });
    应拒绝无返回([&] { xjs_db_ClearPerformanceText(引擎); });
    应拒绝无返回([&] { xjs_db_ClearScanPerformanceText(引擎); });
    应拒绝无返回([&] { xjs_sync_Pause(引擎, TRUE); });
    应拒绝无返回([&] { xjs_sync_AllStop(引擎, FALSE); });
    应拒绝无返回([&] { xjs_sync_ClearPerformanceText(引擎); });
    应拒绝无返回([&] { xjs_result_SetSortField(结果, "文件名", TRUE); });

    清错();
    const int 加载状态 = xjs_db_Load(引擎, "r9.dat", FALSE);
    if (加载状态 != XJS_LOAD_THREAD_FORBIDDEN || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    清错();
    const int 移除数 = xjs_result_RemoveFileId(结果, nullptr, 0);
    if (移除数 != 0 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;

    // 搜索完成回调（搜索线程本体）里 ResetFileId 是 SDK 典型用法，必须放行（不置 73）。
    清错();
    const int 重置数 = xjs_result_ResetFileId(结果, nullptr, 0);
    const int 重置后错误 = 取错();
    if (重置数 != 0 || 重置后错误 == XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    观测->重置结果允许.store(重置后错误 == 0 ? 1 : 0, std::memory_order_relaxed);

    观测->失败数.store(失败, std::memory_order_release);
    观测->完成.store(1, std::memory_order_release);
}

void 测试搜索线程门禁() {
    std::printf("\n=== R9a 搜索线程本体回调内公开 API 门禁 ===\n");

    namespace fs = std::filesystem;
    std::error_code 错误;
    const fs::path 根 =
        fs::temp_directory_path() / ("xjs_r9_fixture_" + std::to_string(当前进程号()));
    fs::remove_all(根, 错误);
    fs::create_directories(根, 错误);
    for (int i = 0; i < 8; ++i) {
        std::ofstream(根 / ("r9_" + std::to_string(i) + ".txt")) << "x";
    }
    std::string 转义;
    for (const char 字符 : 根.string()) {
        if (字符 == '\\' || 字符 == '"') 转义.push_back('\\');
        转义.push_back(字符);
    }
    const std::string 路径JSON = "[\"" + 转义 + "\"]";

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "R9a 引擎创建");
    if (引擎 == nullptr) return;
    if (xjs_db_ScanPath(引擎, 路径JSON.c_str(), FALSE) != TRUE) {
        断言(false, "R9a 扫描夹具入库");
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }
    xjs_result* 结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr, "R9a 结果对象创建");
    if (结果 == nullptr) {
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }
    搜索线程门禁观测 观测;
    断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_COMPLETE,
                              reinterpret_cast<const void*>(&搜索线程门禁回调), &观测) == TRUE,
         "R9a 注册 COMPLETE 回调");
    const int 指纹 = xjs_result_Query(结果, "*.txt", 0, nullptr, FALSE);
    断言(指纹 > 0, "R9a 发起搜索");
    等待条件([&] { return 观测.完成.load(std::memory_order_acquire) != 0; });
    等待条件([&] { return xjs_result_IsCompleted(结果, 指纹) == TRUE; });
    断言(观测.完成.load(std::memory_order_acquire) == 1, "R9a COMPLETE 回调应执行完成");
    断言(xjs_result_IsCompleted(结果, 指纹) == TRUE, "R9a 搜索应完成");
    std::printf("[R9a] 回调到达=%d 线程类型=%d 失败项=%d ResetFileId放行=%d\n",
                观测.到达.load(), 观测.线程类型.load(), 观测.失败数.load(),
                观测.重置结果允许.load());
    断言(观测.到达.load() == 1, "R9a COMPLETE 回调应到达一次");
    断言(观测.线程类型.load() == XJS_THREAD_SEARCH, "R9a 回调线程类型应为 XJS_THREAD_SEARCH");
    断言(观测.失败数.load() == 0, "R9a 搜索线程本体回调内所有写/锁/销毁导出应返回拒绝并置 73");
    断言(观测.重置结果允许.load() == 1, "R9a 搜索线程本体内 xjs_result_ResetFileId 应放行");

    xjs_result_SetCallback(结果, XJS_RESULT_EVENT_COMPLETE, nullptr, nullptr);
    xjs_result_Destroy(结果);
    xjs_Destroy(引擎);
    fs::remove_all(根, 错误);
}

void 测试并行工作线程与内部线程门禁() {
    std::printf("\n=== R9b 搜索并行工作线程 / 其他内部线程门禁 ===\n");

    namespace fs = std::filesystem;
    std::error_code 错误;
    const fs::path 根 =
        fs::temp_directory_path() / ("xjs_r9b_fixture_" + std::to_string(当前进程号()));
    fs::remove_all(根, 错误);
    fs::create_directories(根, 错误);
    std::ofstream(根 / "r9b.txt") << "x";
    std::string 转义;
    for (const char 字符 : 根.string()) {
        if (字符 == '\\' || 字符 == '"') 转义.push_back('\\');
        转义.push_back(字符);
    }
    const std::string 路径JSON = "[\"" + 转义 + "\"]";

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "R9b 引擎创建");
    if (引擎 == nullptr) return;
    if (xjs_db_ScanPath(引擎, 路径JSON.c_str(), FALSE) != TRUE) {
        断言(false, "R9b 扫描夹具入库");
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }
    xjs_result* 结果 = xjs_result_Create(引擎);
    xjs_result* 删除结果 = xjs_result_Create(引擎);
    xjs_result* 删除线程结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr && 删除结果 != nullptr && 删除线程结果 != nullptr,
         "R9b 三个结果对象创建");
    if (结果 == nullptr || 删除结果 == nullptr || 删除线程结果 == nullptr) {
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }

    int 工作线程失败 = 0;
    int 内部线程失败 = 0;
    int 删除线程失败 = 0;
    int 工作线程类型 = 0;

    // 模拟搜索线程池并行工作线程：TLS=XJS_THREAD_SEARCH，但不是引擎的搜索线程本体。
    std::thread 搜索工作线程([&] {
        迅捷搜::工具::线程类型::作用域 守卫(XJS_THREAD_SEARCH);
        工作线程类型 = xjs_GetCurrentThreadType(引擎);
        auto 取错 = [&]() { return xjs_GetLastError(引擎); };
        auto 清错 = [&]() { xjs_ClearLastError(引擎); };

        清错();
        const int 查询 = xjs_result_Query(结果, "*.txt", 0, nullptr, FALSE);
        if (查询 != -1 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const BOOL 取消 = xjs_result_CancelSearch(结果, 1, FALSE);
        if (取消 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const BOOL 销毁结果 = xjs_result_Destroy(结果);
        if (销毁结果 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        xjs_result_SetSortField(结果, "文件名", TRUE);
        if (取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const int 移除数 = xjs_result_RemoveFileId(结果, nullptr, 0);
        if (移除数 != 0 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const int 重置数 = xjs_result_ResetFileId(结果, nullptr, 0);
        if (重置数 != 0 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const BOOL 开关 = xjs_db_SetPerformanceSwitch(引擎, TRUE);
        if (开关 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const BOOL 元数据 = xjs_db_SetMetaText(引擎, "r9", "v");
        if (元数据 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const BOOL 加锁 = xjs_Lock(引擎, FALSE);
        if (加锁 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        清错();
        const BOOL 解锁 = xjs_Unlock(引擎, FALSE);
        if (解锁 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;

        // 并行工作线程回调内销毁引擎会 UAF，必须拒绝；引擎保持存活。
        清错();
        xjs_Destroy(引擎);
        if (取错() != XJS_ERROR_THREAD_FORBIDDEN) ++工作线程失败;
    });
    搜索工作线程.join();

    // 其他内部线程（如文件同步线程 CHANGE 回调）：waitComplete/waitStop=TRUE 拒绝；
    // 写库/销毁引擎拒绝；结果对象 Destroy 仍按 D-217/D-223 放行。
    std::thread 同步线程([&] {
        迅捷搜::工具::线程类型::作用域 守卫(XJS_THREAD_FILE_SYNC);
        auto 取错 = [&]() { return xjs_GetLastError(引擎); };
        auto 清错 = [&]() { xjs_ClearLastError(引擎); };

        清错();
        const int 查询 = xjs_result_Query(结果, "*.txt", 0, nullptr, TRUE);
        if (查询 != -1 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++内部线程失败;

        清错();
        const BOOL 取消 = xjs_result_CancelSearch(结果, 1, TRUE);
        if (取消 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++内部线程失败;

        清错();
        const BOOL 销毁结果 = xjs_result_Destroy(删除结果);
        if (销毁结果 != TRUE) ++内部线程失败;

        清错();
        const BOOL 元数据 = xjs_db_SetMetaText(引擎, "r9", "v");
        if (元数据 != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++内部线程失败;

        清错();
        xjs_Destroy(引擎);
        if (取错() != XJS_ERROR_THREAD_FORBIDDEN) ++内部线程失败;
    });
    同步线程.join();

    // 结果删除线程自身回调内再销毁结果会重复入待删除队列（double-free），拒绝并置 73。
    std::thread 删除线程([&] {
        迅捷搜::工具::线程类型::作用域 守卫(XJS_THREAD_RESULT_DELETE);
        xjs_ClearLastError(引擎);
        const BOOL 销毁结果 = xjs_result_Destroy(删除线程结果);
        if (销毁结果 != FALSE || xjs_GetLastError(引擎) != XJS_ERROR_THREAD_FORBIDDEN) ++删除线程失败;
    });
    删除线程.join();

    std::printf("[R9b] 工作线程类型=%d 工作线程失败项=%d 同步线程失败项=%d 删除线程失败项=%d\n",
                工作线程类型, 工作线程失败, 内部线程失败, 删除线程失败);
    断言(工作线程类型 == XJS_THREAD_SEARCH, "R9b TLS 线程类型应为 XJS_THREAD_SEARCH");
    断言(工作线程失败 == 0, "R9b 搜索并行工作线程内写库/结果API/锁/销毁应拒绝并置 73");
    断言(内部线程失败 == 0, "R9b 同步线程内 wait 重入/写库/销毁应拒绝并置 73，结果 Destroy 放行");
    断言(删除线程失败 == 0, "R9b 结果删除线程内 Destroy 结果应拒绝并置 73");
    // 工作线程内 xjs_Destroy 被拒后引擎与结果仍存活且可继续使用。
    断言(xjs_IsSearching(引擎) == FALSE, "R9b 引擎应仍存活");
    断言(xjs_result_IsEffective(结果) == TRUE, "R9b 结果对象应仍有效");

    xjs_Destroy(引擎);
    fs::remove_all(根, 错误);
}

// ── R9c/R9d：宿主回调持引擎读/写锁期间公开 API 门禁（D-475）──────────────
struct 锁回调观测 {
    xjs_engine* 引擎 = nullptr;
    xjs_result* 结果 = nullptr;
    xjs_result* 搜索中结果 = nullptr;
    xjs_result* 普通结果 = nullptr;
    int 回调次数 = 0;
    int 读锁中 = 0;
    int 写锁中 = 0;
    int 失败 = 0;
};

// 回调内统一验证：所有可能自锁/互等/滞留外层锁的公开入口都必须显式拒绝并置 73；
// 只读接口与“销毁未在搜索中的结果”（D-217/D-223 既有语义）必须继续放行。
int 检查持锁回调拒绝(xjs_engine* 引擎, xjs_result* 结果,
                    xjs_result* 搜索中结果, xjs_result* 普通结果) {
    int 失败 = 0;
    auto 取错 = [&]() { return xjs_GetLastError(引擎); };
    auto 清错 = [&]() { xjs_ClearLastError(引擎); };
    auto 应拒绝假 = [&](auto&& 调用) {
        清错();
        const bool 返回 = 调用();
        if (返回 || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    };
    auto 应拒绝无返回 = [&](auto&& 调用) {
        清错();
        调用();
        if (取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    };

    // 写库/元数据/配置/筛选器/回调表/生命周期。
    应拒绝假([&] { return xjs_db_SetPerformanceSwitch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetScanPerformanceSwitch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetDefaultQuerySave(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetParentSizeSync(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_db_SetMetaText(引擎, "r9x", "v") != FALSE; });
    应拒绝假([&] { return xjs_db_DelMeta(引擎, "r9x") != FALSE; });
    应拒绝假([&] { return xjs_db_SetFileReadLimitJSON(引擎, "{}") != FALSE; });
    应拒绝假([&] { return xjs_db_Save(引擎, "r9x_save.dat") != FALSE; });
    应拒绝假([&] { return xjs_db_ScanPath(引擎, "[]", FALSE) != FALSE; });
    应拒绝假([&] { return xjs_db_Clear(引擎) != FALSE; });
    应拒绝假([&] { return xjs_db_RemovePath(引擎, "Z:\\r9x_missing") != 0; });
    应拒绝假([&] { return xjs_db_RemovePathEx(引擎, "Z:\\r9x_missing", TRUE, TRUE) != 0; });
    应拒绝假([&] { return xjs_db_AddExcludedDir(引擎, "Z:\\r9x_excluded") != FALSE; });
    应拒绝假([&] { return xjs_db_RemoveExcludedDir(引擎, "Z:\\r9x_excluded") != FALSE; });
    应拒绝假([&] { return xjs_db_SetAlias(引擎, 1, "r9x") != FALSE; });
    应拒绝假([&] { return xjs_alias_SetAliasJSON(引擎, "{\"Z\":\"r9x\"}", FALSE, FALSE) != FALSE; });
    应拒绝假([&] { return xjs_db_AddField(引擎, "r9x字段", "int") != FALSE; });
    应拒绝假([&] { return xjs_db_AllRating(引擎, 1, 1) != 0; });
    应拒绝假([&] { return xjs_filter_SetFilterJSON(引擎, "[]", FALSE, FALSE) != FALSE; });
    应拒绝假([&] { return xjs_SetCallback(引擎, XJS_EVENT_LOAD_START, nullptr, nullptr) != FALSE; });

    // 同步状态/启停（读锁回调里停线程、join、等锁会互等）。
    应拒绝假([&] { return xjs_sync_AddPath(引擎, 'Z') != FALSE; });
    应拒绝假([&] { return xjs_sync_RemovePath(引擎, 'Z') != FALSE; });
    应拒绝假([&] { return xjs_sync_AddPathEx(引擎, "Z:\\r9x") != FALSE; });
    应拒绝假([&] { return xjs_sync_RemovePathEx(引擎, "Z:\\r9x") != FALSE; });
    应拒绝假([&] { return xjs_sync_Start(引擎) != FALSE; });
    应拒绝无返回([&] { xjs_sync_Pause(引擎, TRUE); });
    应拒绝无返回([&] { xjs_sync_AllStop(引擎, FALSE); });
    应拒绝假([&] { return xjs_sync_SetDriveAutoSync(引擎, "Z:\\", TRUE) != FALSE; });
    应拒绝无返回([&] { xjs_sync_ClearPerformanceText(引擎); });
    应拒绝假([&] { return xjs_sync_SetAutoStart(引擎, FALSE) != FALSE; });
    应拒绝假([&] { return xjs_sync_SetDriveWatch(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_sync_SetPerformanceSwitch(引擎, TRUE) != FALSE; });

    // 正时清零（会抢写锁）。
    应拒绝无返回([&] { xjs_db_ClearPerformanceText(引擎); });
    应拒绝无返回([&] { xjs_db_ClearScanPerformanceText(引擎); });

    // 手工锁：外层回调锁上下文中禁止再加/解（会自等或滞留外层锁）。
    应拒绝假([&] { return xjs_Lock(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_Lock(引擎, FALSE) != FALSE; });
    应拒绝假([&] { return xjs_Unlock(引擎, TRUE) != FALSE; });
    应拒绝假([&] { return xjs_Unlock(引擎, FALSE) != FALSE; });

    // 结果对象：等待/取消等待/排序/删行会 join 或改搜索态。
    清错();
    if (xjs_result_Query(结果, "*.txt", 0, nullptr, TRUE) != -1 ||
        取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    if (xjs_IsWriteLock(引擎) == TRUE) {
        // 写锁回调内 waitComplete=FALSE 也会在停旧搜索时无条件 join 旧线程（可能正等读锁）。
        清错();
        if (xjs_result_Query(结果, "*.txt", 0, nullptr, FALSE) != -1 ||
            取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    }
    应拒绝假([&] { return xjs_result_CancelSearch(结果, 1, TRUE) != FALSE; });
    // 无论 waitStop 真假都会先取 搜索线程锁，持锁回调内统一拒绝并置 73。
    应拒绝假([&] { return xjs_result_CancelSearch(结果, 1, FALSE) != FALSE; });
    应拒绝无返回([&] { xjs_result_SetSortField(结果, "文件名", TRUE); });
    应拒绝假([&] { return xjs_result_RemoveFileId(结果, nullptr, 0) != 0; });
    应拒绝假([&] { return xjs_result_Destroy(搜索中结果) != FALSE; });

    // 加载/销毁引擎：加载返回 -7 并置 73；销毁拒绝后引擎仍存活。
    清错();
    if (xjs_db_Load(引擎, "r9x_load.dat", FALSE) != XJS_LOAD_THREAD_FORBIDDEN ||
        取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    应拒绝无返回([&] { xjs_Destroy(引擎); });

    // 放行项：只读接口继续放行；销毁未在搜索中的普通结果仅只读锁回调放行
    // （D-217/D-223）；写锁回调内 Destroy 会等 搜索线程锁，与写锁互等，必须拒绝。
    清错();
    if (xjs_db_GetFileCount(引擎) < 0 || 取错() == XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    if (xjs_IsWriteLock(引擎) == TRUE) {
        清错();
        if (xjs_result_Destroy(普通结果) != FALSE || 取错() != XJS_ERROR_THREAD_FORBIDDEN) ++失败;
    } else {
        清错();
        if (xjs_result_Destroy(普通结果) != TRUE) ++失败;
    }
    return 失败;
}

int XJS_CALL 读锁门禁遍历回调(xjs_engine* 引擎, int /*fileId*/, void* 用户数据,
                              void* /*param2*/, void* /*param3*/) {
    auto* 观测 = static_cast<锁回调观测*>(用户数据);
    if (观测 == nullptr || 观测->回调次数 != 0) {
        return XJS_TRAVERSE_STOP;
    }
    ++观测->回调次数;
    观测->读锁中 = xjs_IsReadLock(引擎) == TRUE ? 1 : 0;
    观测->写锁中 = xjs_IsWriteLock(引擎) == TRUE ? 1 : 0;
    观测->失败 = 检查持锁回调拒绝(引擎, 观测->结果, 观测->搜索中结果, 观测->普通结果);
    return XJS_TRAVERSE_STOP;
}

int XJS_CALL 写锁门禁变化回调(void* 用户数据, xjs_engine* 引擎, xjs_result* /*结果*/,
                              BOOL /*是否重置表项*/) {
    auto* 观测 = static_cast<锁回调观测*>(用户数据);
    if (观测 == nullptr || 观测->回调次数 != 0) {
        return 1;
    }
    ++观测->回调次数;
    观测->读锁中 = xjs_IsReadLock(引擎) == TRUE ? 1 : 0;
    观测->写锁中 = xjs_IsWriteLock(引擎) == TRUE ? 1 : 0;
    观测->失败 = 检查持锁回调拒绝(引擎, 观测->结果, 观测->搜索中结果, 观测->普通结果);
    return 1;
}

void 测试回调持锁门禁() {
    std::printf("\n=== R9c 宿主回调持引擎读锁公开 API 门禁 ===\n");

    namespace fs = std::filesystem;
    std::error_code 错误;
    const fs::path 根 =
        fs::temp_directory_path() / ("xjs_r9c_fixture_" + std::to_string(当前进程号()));
    fs::remove_all(根, 错误);
    fs::create_directories(根 / "sub", 错误);
    std::ofstream(根 / "a.txt") << "x";
    std::ofstream(根 / "sub" / "b.txt") << "x";
    std::string 转义;
    for (const char 字符 : 根.string()) {
        if (字符 == '\\' || 字符 == '"') 转义.push_back('\\');
        转义.push_back(字符);
    }
    const std::string 路径JSON = "[\"" + 转义 + "\"]";

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "R9c 引擎创建");
    if (引擎 == nullptr) return;
    if (xjs_db_ScanPath(引擎, 路径JSON.c_str(), FALSE) != TRUE) {
        断言(false, "R9c 扫描夹具入库");
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }

    const int 文件数 = xjs_db_GetFileCount(引擎);
    std::vector<int> 全部ID(文件数 > 0 ? 文件数 : 1);
    const int 复制数 = xjs_db_CopyAllFileId(引擎, 全部ID.data(), static_cast<int>(全部ID.size()));
    int 文件ID = -1;
    for (int i = 0; i < 复制数; ++i) {
        if (xjs_db_IsDir(引擎, 全部ID[static_cast<std::size_t>(i)]) == FALSE) {
            文件ID = 全部ID[static_cast<std::size_t>(i)];
            break;
        }
    }
    const int 根目录ID = 文件ID >= 0 ? xjs_db_GetRootDirectoryId(引擎, 文件ID) : -1;
    断言(文件ID >= 0 && 根目录ID >= 0 && xjs_db_IsDir(引擎, 根目录ID) == TRUE,
         "R9c 夹具目录/文件ID有效");

    xjs_result* 结果 = xjs_result_Create(引擎);
    xjs_result* 搜索中结果 = xjs_result_Create(引擎);
    xjs_result* 普通结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr && 搜索中结果 != nullptr && 普通结果 != nullptr,
         "R9c 三个结果对象创建");
    if (结果 == nullptr || 搜索中结果 == nullptr || 普通结果 == nullptr) {
        xjs_Destroy(引擎);
        fs::remove_all(根, 错误);
        return;
    }
    if (文件ID >= 0) {
        const int 初始ID[1] = {文件ID};
        断言(xjs_result_ResetFileId(结果, 初始ID, 1) == 1, "R9c 结果预装一行");
    }
    xjs_result_SetSortField(结果, "文件大小", FALSE);
    搜索中结果->对象.是否正在搜索.store(true, std::memory_order_relaxed);

    锁回调观测 观测;
    观测.引擎 = 引擎;
    观测.结果 = 结果;
    观测.搜索中结果 = 搜索中结果;
    观测.普通结果 = 普通结果;
    const int 遍历数 = 根目录ID >= 0
        ? xjs_db_TraverseChildrenIds(引擎, 根目录ID, TRUE, 读锁门禁遍历回调, &观测, nullptr, nullptr)
        : 0;
    std::printf("[R9c] 遍历数=%d 回调=%d 读锁=%d 写锁=%d 失败项=%d\n",
                遍历数, 观测.回调次数, 观测.读锁中, 观测.写锁中, 观测.失败);
    断言(遍历数 > 0 && 观测.回调次数 == 1, "R9c 读锁回调应被同步触发一次");
    断言(观测.读锁中 == 1 && 观测.写锁中 == 0, "R9c 回调上下文应持引擎读锁");
    断言(观测.失败 == 0, "R9c 读锁回调内写/锁/等待/销毁引擎应拒绝并置 73，只读与销毁普通结果放行");
    断言(xjs_result_GetSortField(结果) != nullptr &&
             std::strcmp(xjs_result_GetSortField(结果), "文件大小") == 0,
         "R9c 被拒的 SetSortField 不得改排序状态");
    断言(xjs_result_GetCount(结果) == 1, "R9c 被拒的 RemoveFileId 不得改结果行");
    断言(xjs_result_IsEffective(搜索中结果) == TRUE, "R9c 搜索中结果被拒销毁后仍有效");

    // 回调结束后引擎仍存活，正常手工加锁/升级/解锁序列应放行且无锁泄漏。
    xjs_ClearLastError(引擎);
    const BOOL 加读 = xjs_Lock(引擎, TRUE);
    const BOOL 升级写 = 加读 ? xjs_Lock(引擎, FALSE) : FALSE;
    const int 锁内计数 = 升级写 ? xjs_db_GetFileCount(引擎) : -1;
    const BOOL 解读 = 升级写 ? xjs_Unlock(引擎, FALSE) : FALSE;
    const BOOL 解写 = 加读 ? xjs_Unlock(引擎, TRUE) : FALSE;
    const int 锁后错误 = xjs_GetLastError(引擎);
    断言(加读 == TRUE && 升级写 == TRUE && 锁内计数 >= 0 && 解读 == TRUE && 解写 == TRUE &&
             锁后错误 == 0 && xjs_IsReadLock(引擎) == FALSE && xjs_IsWriteLock(引擎) == FALSE,
         "R9c 回调外手工加读锁→升级写锁→解锁配对正常且无残留");

    // 结束搜索中标记后可正常销毁。
    搜索中结果->对象.是否正在搜索.store(false, std::memory_order_relaxed);
    xjs_result_Destroy(搜索中结果);
    xjs_result_Destroy(结果);
    xjs_Destroy(引擎);
    fs::remove_all(根, 错误);

    std::printf("\n=== R9d 宿主回调持引擎写锁公开 API 门禁 ===\n");
    const fs::path 根2 =
        fs::temp_directory_path() / ("xjs_r9d_fixture_" + std::to_string(当前进程号()));
    fs::remove_all(根2, 错误);
    fs::create_directories(根2, 错误);
    std::ofstream(根2 / "r9d_delete.txt") << "x";
    转义.clear();
    for (const char 字符 : 根2.string()) {
        if (字符 == '\\' || 字符 == '"') 转义.push_back('\\');
        转义.push_back(字符);
    }
    const std::string 路径JSON2 = "[\"" + 转义 + "\"]";

    xjs_engine* 引擎2 = xjs_Create();
    断言(引擎2 != nullptr, "R9d 引擎创建");
    if (引擎2 == nullptr) return;
    if (xjs_db_ScanPath(引擎2, 路径JSON2.c_str(), FALSE) != TRUE) {
        断言(false, "R9d 扫描夹具入库");
        xjs_Destroy(引擎2);
        fs::remove_all(根2, 错误);
        return;
    }
    const int 文件数2 = xjs_db_GetFileCount(引擎2);
    std::vector<int> 全部ID2(文件数2 > 0 ? 文件数2 : 1);
    const int 复制数2 = xjs_db_CopyAllFileId(引擎2, 全部ID2.data(), static_cast<int>(全部ID2.size()));
    int 删除ID = -1;
    for (int i = 0; i < 复制数2; ++i) {
        if (xjs_db_IsDir(引擎2, 全部ID2[static_cast<std::size_t>(i)]) == FALSE) {
            删除ID = 全部ID2[static_cast<std::size_t>(i)];
            break;
        }
    }
    std::string 删除路径;
    if (删除ID >= 0) {
        const char* 路径文本 = xjs_db_GetPath(引擎2, 删除ID);
        删除路径 = 路径文本 != nullptr ? 路径文本 : "";
    }
    断言(删除ID >= 0 && !删除路径.empty(), "R9d 夹具文件ID/路径有效");

    xjs_result* 结果2 = xjs_result_Create(引擎2);
    xjs_result* 搜索中结果2 = xjs_result_Create(引擎2);
    xjs_result* 普通结果2 = xjs_result_Create(引擎2);
    断言(结果2 != nullptr && 搜索中结果2 != nullptr && 普通结果2 != nullptr,
         "R9d 三个结果对象创建");
    if (结果2 == nullptr || 搜索中结果2 == nullptr || 普通结果2 == nullptr) {
        xjs_Destroy(引擎2);
        fs::remove_all(根2, 错误);
        return;
    }
    if (删除ID >= 0) {
        const int 初始ID[1] = {删除ID};
        断言(xjs_result_ResetFileId(结果2, 初始ID, 1) == 1, "R9d 结果预装待删文件");
    }
    xjs_result_SetSortField(结果2, "文件大小", FALSE);
    搜索中结果2->对象.是否正在搜索.store(true, std::memory_order_relaxed);

    锁回调观测 观测2;
    观测2.引擎 = 引擎2;
    观测2.结果 = 结果2;
    观测2.搜索中结果 = 搜索中结果2;
    观测2.普通结果 = 普通结果2;
    断言(xjs_result_SetCallback(结果2, XJS_RESULT_EVENT_CHANGE,
                              reinterpret_cast<const void*>(&写锁门禁变化回调), &观测2) == TRUE,
         "R9d 注册 CHANGE 回调");
    const int 删除数 = 删除路径.empty()
        ? 0
        : xjs_db_RemovePathEx(引擎2, 删除路径.c_str(), TRUE, TRUE);
    std::printf("[R9d] 删除数=%d 回调=%d 读锁=%d 写锁=%d 失败项=%d\n",
                删除数, 观测2.回调次数, 观测2.读锁中, 观测2.写锁中, 观测2.失败);
    断言(删除数 == 1 && 观测2.回调次数 == 1, "R9d RemovePathEx 应触发一次结果 CHANGE 回调");
    断言(观测2.写锁中 == 1 && 观测2.读锁中 == 0, "R9d 回调上下文应持引擎写锁");
    断言(观测2.失败 == 0, "R9d 写锁回调内写/锁/搜索/取消/销毁引擎与任意结果销毁应拒绝并置 73，只读放行");
    断言(xjs_result_GetSortField(结果2) != nullptr &&
             std::strcmp(xjs_result_GetSortField(结果2), "文件大小") == 0,
         "R9d 被拒的 SetSortField 不得改排序状态");
    断言(xjs_result_IsEffective(搜索中结果2) == TRUE, "R9d 搜索中结果被拒销毁后仍有效");
    断言(xjs_result_IsEffective(普通结果2) == TRUE, "R9d 写锁回调内被拒销毁的普通结果仍有效");
    断言(xjs_db_IsDir(引擎2, 全部ID2[0]) == TRUE || xjs_db_GetFileCount(引擎2) >= 0,
         "R9d 被拒销毁引擎后引擎仍存活");

    搜索中结果2->对象.是否正在搜索.store(false, std::memory_order_relaxed);
    xjs_result_Destroy(搜索中结果2);
    xjs_result_Destroy(普通结果2);
    xjs_result_Destroy(结果2);
    xjs_Destroy(引擎2);
    fs::remove_all(根2, 错误);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== 引擎并发审查测试 ===\n");
    测试搜索代次令牌();
    测试回调表并发();
    测试旧代收尾事件();
    测试搜索线程门禁();
    测试并行工作线程与内部线程门禁();
    测试回调持锁门禁();
    std::printf("\n=== %d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}
