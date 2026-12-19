// 测试/tools/同步时效.cpp
// 用途：加载真实库 → 启动同步 → 在监控盘新建文件 → 计时等它进库 → 再按路径/名称搜索。
// 验证端到端「新建文件 1 秒内可搜到」，同时打印同步性能统计（含每盘 USN 诊断行）。
//
// 用法：xjs_sync_latency <db路径> <目标目录，如 D:\xjs_probe\> [文件名]
//   需要管理员权限（USN 读 journal 的前提）。
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <string>
#include <thread>

#include "../../xunjieso.h"

// XJS_TEST_AFTER=1：注册一个空转的 16 事件回调，用来对比“宿主注册/未注册同步后回调”
// 两条路径的真实耗时（JSON 组装 + 重进读锁是否值得跳过）。
static INT XJS_CALL 空转同步后回调(void*, xjs_engine*, const char*) { return 0; }

// CRT 窄 argv 是 ANSI(GBK)，xjs API 收 UTF-8；中文库路径必须转码后再 Load。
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

int main(int 参数数, char** 参数) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    if (参数数 < 3) {
        std::printf("用法: xjs_sync_latency <db路径> <目标目录(D:\\xjs_probe\\)> [文件名]\n");
        return 1;
    }
    const std::string 库路径 = 窄参数转UTF8(参数[1]);
    std::string 目录 = 参数[2];
    if (!目录.empty() && 目录.back() != '\\' && 目录.back() != '/') 目录.push_back('\\');
    std::string 目录UTF8 = 窄参数转UTF8(参数[2]);
    if (!目录UTF8.empty() && 目录UTF8.back() != '\\' && 目录UTF8.back() != '/') 目录UTF8.push_back('\\');
    char 名称[160] = {};
    if (参数数 >= 4) {
        std::snprintf(名称, sizeof(名称), "%s", 参数[3]);
    } else {
        std::snprintf(名称, sizeof(名称), "xjs_sync_%lld.txt",
                      static_cast<long long>(std::time(nullptr)));
    }

    xjs_engine* 引擎 = xjs_Create();
    if (引擎 == nullptr) {
        std::printf("引擎创建失败\n");
        return 1;
    }
    if (std::getenv("XJS_TEST_AFTER") != nullptr) {
        xjs_SetCallback(引擎, XJS_EVENT_SYNC_AFTER,
                        reinterpret_cast<const void*>(&空转同步后回调), nullptr);
    }
    int 码 = -1;
    try {
        码 = xjs_db_Load(引擎, 库路径.c_str(), FALSE);
    } catch (const std::exception& 异常) {
        std::printf("Load 抛异常: %s\n", 异常.what());
        return 1;
    }
    std::printf("Load=%d 文件数=%lld\n", 码,
                static_cast<long long>(xjs_db_GetFileCount(引擎)));
    if (码 != 0) return 1;

    switch (::GetDriveTypeA(目录.substr(0, 2).c_str())) {
        case DRIVE_FIXED: break;
        default: std::printf("警告: %s 不是固定盘，USN 监控可能不生效\n", 目录.c_str()); break;
    }

    const BOOL 同步 = xjs_sync_Start(引擎);
    std::printf("sync_Start=%d 监控盘=%s\n", 同步 ? 1 : 0, xjs_sync_GetMonitoredDrives(引擎));
    // XJS_TEST_WAIT=<毫秒>：先让补录回放排空再建文件，测「稳态实时时延」而不是补录队列时延。
    if (const char* 等待 = std::getenv("XJS_TEST_WAIT")) {
        const int 毫秒 = std::atoi(等待);
        if (毫秒 > 0) {
            std::printf("先等 %dms 排空补录，当前待处理=%d\n", 毫秒, xjs_sync_GetPendingCount(引擎));
            std::this_thread::sleep_for(std::chrono::milliseconds(毫秒));
            std::printf("等待结束，待处理=%d\n", xjs_sync_GetPendingCount(引擎));
        }
    }

    // XJS_TEST_EMPTY=1：复现宿主 WM_LOAD_COMPLETE 里的 XjsSearchAll()——空搜索词默认查询。
    // 这一步跑在宿主 UI 线程上，耗时多少直接等于「窗口出来后卡多久」。
    if (std::getenv("XJS_TEST_EMPTY") != nullptr) {
        xjs_result* 空结果 = xjs_result_Create(引擎);
        const auto 空查询起点 = std::chrono::steady_clock::now();
        const int 空指纹 = xjs_result_Query(空结果, "", 0, nullptr, FALSE);
        int 空命中 = 0;
        for (int 等 = 0; 等 < 6000 && 空指纹 >= 0; ++等) {
            if (xjs_result_IsCompleted(空结果, 空指纹) == TRUE) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (空指纹 >= 0) 空命中 = xjs_result_GetCount(空结果);
        const auto 空耗时 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - 空查询起点)
                                .count();
        std::printf("空搜索词默认查询: 指纹=%d 命中=%d 耗时=%lldms\n", 空指纹, 空命中,
                    static_cast<long long>(空耗时));
    }

    // XJS_TEST_LOCK=1：量化「回放/风暴期间，UI 侧读锁接口被写锁挡住多久」。
    // 宿主启动卡顿的判定线：GetFileCount 若被挡数百 ms~秒级，UI 必然表现为"窗口卡住"。
    if (std::getenv("XJS_TEST_LOCK") != nullptr) {
        std::int64_t 最大 = 0;
        std::int64_t 合计 = 0;
        int 次数 = 200;
        for (int i = 0; i < 次数; ++i) {
            const auto 起 = std::chrono::steady_clock::now();
            (void)xjs_db_GetFileCount(引擎);
            const auto 毫 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - 起).count();
            合计 += 毫;
            if (毫 > 最大) 最大 = 毫;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::printf("读锁等待: 次数=%d 平均=%lldms 最大=%lldms\n", 次数,
                    static_cast<long long>(合计 / 次数), static_cast<long long>(最大));
    }

    // XJS_TEST_WILD=1：复现用户现场——搜索框输入 "*"（通配符全匹配）。命中应为全库行数。
    if (std::getenv("XJS_TEST_WILD") != nullptr) {
        for (const char* 词 : {"*", "", "a*"}) {
            xjs_result* 结果 = xjs_result_Create(引擎);
            const auto 起 = std::chrono::steady_clock::now();
            const int 指纹 = xjs_result_Query(结果, 词, 0, nullptr, FALSE);
            for (int 等 = 0; 等 < 6000 && 指纹 >= 0; ++等) {
                if (xjs_result_IsCompleted(结果, 指纹) == TRUE) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            const int 命中 = 指纹 >= 0 ? xjs_result_GetCount(结果) : -1;
            const auto 毫 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - 起).count();
            std::printf("查询 \"%s\": 指纹=%d 命中=%d 耗时=%lldms\n", 词, 指纹, 命中,
                        static_cast<long long>(毫));
        }
    }

    const std::string 完整 = 目录 + 名称;
    const std::string 完整UTF8 = 目录UTF8 + 名称;
    const auto 起点 = std::chrono::steady_clock::now();
    HANDLE 文件 = ::CreateFileA(完整.c_str(), GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (文件 == INVALID_HANDLE_VALUE) {
        std::printf("创建失败 err=%lu 路径=%s\n", ::GetLastError(), 完整UTF8.c_str());
        return 1;
    }
    ::CloseHandle(文件);
    std::printf("已创建 %s\n", 完整UTF8.c_str());

    int 行ID = -1;
    int 耗时毫秒 = -1;
    for (int 等 = 0; 等 < 3000; ++等) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        行ID = xjs_db_GetFileIdByPath(引擎, 完整UTF8.c_str());
        if (行ID >= 0) {
            耗时毫秒 = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - 起点).count());
            break;
        }
    }
    std::printf("按路径查: ID=%d 进库耗时=%dms\n", 行ID, 耗时毫秒);

    xjs_result* 结果 = xjs_result_Create(引擎);
    // 查询口径用「文件名主干」：原版搜索把扩展名的点当分隔符，带 ".txt" 的整名不会命中。
    std::string 主干 = 名称;
    const std::size_t 点 = 主干.find_last_of('.');
    if (点 != std::string::npos && 点 > 0) 主干.erase(点);
    // 连续轮询到「搜得到」为止：进库 ≠ 可搜索，默认查询序/名字池归并有延迟，
    // 用户口径的达标线是「新建文件多久能在结果里看到」。
    const auto 搜索起点 = std::chrono::steady_clock::now();
    int 指纹 = -1;
    int 命中 = 0;
    int 可搜毫秒 = -1;
    for (int 轮 = 0; 轮 < 100; ++轮) {
        指纹 = xjs_result_Query(结果, 主干.c_str(), 0, nullptr, FALSE);
        for (int 等 = 0; 等 < 100 && 指纹 >= 0; ++等) {
            if (xjs_result_IsCompleted(结果, 指纹) == TRUE) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        命中 = 指纹 >= 0 ? xjs_result_GetCount(结果) : -1;
        if (命中 > 0) {
            可搜毫秒 = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - 搜索起点).count());
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::printf("搜索 \"%s\": 指纹=%d 命中=%d 可搜耗时=%dms\n", 主干.c_str(), 指纹, 命中, 可搜毫秒);

    // XJS_TEST_STORM=<N>：探针内部造 N 个文件再全删，避免外部 PowerShell 删除进程
    // 与 Defender 抢占导致“等待写锁”被误计为引擎锁竞争；用于删除风暴 CPU 口径。
    if (const char* 风暴数量文本 = std::getenv("XJS_TEST_STORM")) {
        const int 风暴数量 = std::atoi(风暴数量文本);
        if (风暴数量 > 0 && 风暴数量 <= 100000) {
            const auto 等待排空 = [引擎](int 上限毫秒) {
                const auto 起 = std::chrono::steady_clock::now();
                int 待处理 = -1;
                while (std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - 起).count() < 上限毫秒) {
                    待处理 = xjs_sync_GetPendingCount(引擎);
                    if (待处理 == 0) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                return 待处理;
            };
            std::printf("风暴测试：创建 %d 个文件\n", 风暴数量);
            const auto 创建起 = std::chrono::steady_clock::now();
            int 创建成功 = 0;
            for (int i = 0; i < 风暴数量; ++i) {
                char 风暴名[64];
                std::snprintf(风暴名, sizeof(风暴名), "xjs_storm_%05d.tmp", i);
                const std::string 路径 = 目录 + 风暴名;
                HANDLE 句柄 = ::CreateFileA(路径.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (句柄 != INVALID_HANDLE_VALUE) {
                    ::CloseHandle(句柄);
                    ++创建成功;
                }
            }
            const auto 创建耗时 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - 创建起).count();
            const int 创建后待处理 = 等待排空(120000);
            std::printf("风暴创建：成功=%d 耗时=%lldms 排空后待处理=%d\n", 创建成功,
                        static_cast<long long>(创建耗时), 创建后待处理);

            std::printf("风暴测试：删除 %d 个文件\n", 风暴数量);
            const auto 删除起 = std::chrono::steady_clock::now();
            int 删除成功 = 0;
            for (int i = 0; i < 风暴数量; ++i) {
                char 风暴名[64];
                std::snprintf(风暴名, sizeof(风暴名), "xjs_storm_%05d.tmp", i);
                const std::string 路径 = 目录 + 风暴名;
                if (::DeleteFileA(路径.c_str()) != FALSE) ++删除成功;
            }
            const auto 删除耗时 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - 删除起).count();
            const int 删除后待处理 = 等待排空(120000);
            std::printf("风暴删除：成功=%d 耗时=%lldms 排空后待处理=%d\n", 删除成功,
                        static_cast<long long>(删除耗时), 删除后待处理);
            // 队列归零 ≠ USN 已读完整段 journal：再等一小段，让最后一批删除事件进队列并消费。
            int 收尾毫秒 = 5000;
            if (const char* 收尾文本 = std::getenv("XJS_TEST_STORM_SETTLE")) {
                const int 值 = std::atoi(收尾文本);
                if (值 >= 0 && 值 <= 60000) 收尾毫秒 = 值;
            }
            if (收尾毫秒 > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(收尾毫秒));
                std::printf("风暴收尾：再等 %dms，待处理=%d\n", 收尾毫秒,
                            xjs_sync_GetPendingCount(引擎));
            }
        }
    }

    // XJS_TEST_LINGER=<毫秒>：达标后继续监听一段时间，给外部批量造/删文件留出观测窗口。
    if (const char* 停留 = std::getenv("XJS_TEST_LINGER")) {
        const int 毫秒 = std::atoi(停留);
        if (毫秒 > 0) {
            std::printf("继续监听 %dms，待处理=%d\n", 毫秒, xjs_sync_GetPendingCount(引擎));
            std::this_thread::sleep_for(std::chrono::milliseconds(毫秒));
        }
    }

    std::printf("待处理=%d\n", xjs_sync_GetPendingCount(引擎));
    std::printf("同步性能统计:\n%s\n", xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT));

    const int 退出码 = (行ID >= 0 || 命中 > 0) ? 0 : 2;
    std::_Exit(退出码);
}
