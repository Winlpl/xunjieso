// 测试/公开API契约测试.cpp
// 针对 2026-11-28 公开 API 完善项的 DLL 级契约测试（不链 xjs_biz，直接加载真实 DLL）：
//   1) xjs_ClearLastError 已导出，且只清当前线程错误码；
//   2) 成功调用不会自动清错误码（旧契约保持），显式清零后为 0；
//   3) XJS_EVENT_LOAD_FAILED(8) 可注册，异步加载坏库时先触发失败事件、再触发 LOAD_COMPLETE(0)；
//   4) 失败事件携带 loadState/errorCode/errorText，宿主可区分“空库成功”与“加载失败”。
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "../xunjieso.h"

namespace {

int g_失败 = 0;

void 检查(bool 条件, const char* 说明) {
    if (!条件) {
        std::printf("[失败] %s\n", 说明);
        ++g_失败;
    }
}

template <typename T>
T 取函数(HMODULE 模块, const char* 名) {
    return reinterpret_cast<T>(::GetProcAddress(模块, 名));
}

struct 加载事件 {
    std::atomic<int> 序号{0};
    std::atomic<int> 失败序号{0};
    std::atomic<int> 完成序号{0};
    std::atomic<int> 加载状态{0};
    std::atomic<int> 错误码{0};
    std::atomic<int> 完成文件数{-1};
    std::atomic<bool> 已失败{false};
    std::atomic<bool> 已完成{false};
    std::string 错误文本;  // 只在失败回调线程写，完成回调 release 后主线程读
};

void XJS_CALL 加载失败回调(void* 用户, xjs_engine* /*引擎*/, int 加载状态, int 错误码, const char* 错误文本) {
    auto* 事件 = static_cast<加载事件*>(用户);
    事件->加载状态.store(加载状态, std::memory_order_relaxed);
    事件->错误码.store(错误码, std::memory_order_relaxed);
    if (错误文本 != nullptr) {
        事件->错误文本 = 错误文本;
    }
    事件->失败序号.store(++事件->序号, std::memory_order_seq_cst);
    事件->已失败.store(true, std::memory_order_release);
}

void XJS_CALL 加载完成回调(void* 用户, xjs_engine* /*引擎*/, int 文件数) {
    auto* 事件 = static_cast<加载事件*>(用户);
    事件->完成文件数.store(文件数, std::memory_order_relaxed);
    事件->完成序号.store(++事件->序号, std::memory_order_seq_cst);
    事件->已完成.store(true, std::memory_order_release);
}

std::string 宽路径转UTF8(const std::wstring& 宽) {
    if (宽.empty()) return {};
    const int 长度 = ::WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (长度 <= 1) return {};
    std::string 出(static_cast<std::size_t>(长度 - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), -1, 出.data(), 长度, nullptr, nullptr);
    return 出;
}

}  // namespace

int wmain(int 参数个数, wchar_t** 参数) {
    if (参数个数 < 2) {
        std::printf("用法: 公开API契约测试 <xunjieso.dll>\n");
        return 2;
    }

    HMODULE 模块 = ::LoadLibraryW(参数[1]);
    if (模块 == nullptr) {
        std::printf("[失败] LoadLibrary 错误码 %lu\n", ::GetLastError());
        return 1;
    }

    using 创建型 = xjs_engine* (XJS_CALL*)();
    using 销毁型 = void (XJS_CALL*)(xjs_engine*);
    using 版本型 = const char* (XJS_CALL*)();
    using 取错型 = int (XJS_CALL*)(xjs_engine*);
    using 清错型 = void (XJS_CALL*)(xjs_engine*);
    using 回调型 = BOOL (XJS_CALL*)(xjs_engine*, int, const void*, void*);
    using 加载型 = int (XJS_CALL*)(xjs_engine*, const char*, BOOL);
    using 状态型 = int (XJS_CALL*)(xjs_engine*);

    auto 创建 = 取函数<创建型>(模块, "xjs_Create");
    auto 销毁 = 取函数<销毁型>(模块, "xjs_Destroy");
    auto 版本 = 取函数<版本型>(模块, "xjs_GetVersion");
    auto 取错 = 取函数<取错型>(模块, "xjs_GetLastError");
    auto 清错 = 取函数<清错型>(模块, "xjs_ClearLastError");
    auto 置回调 = 取函数<回调型>(模块, "xjs_SetCallback");
    auto 加载 = 取函数<加载型>(模块, "xjs_db_Load");
    auto 状态 = 取函数<状态型>(模块, "xjs_db_GetEngineState");

    检查(创建 != nullptr && 销毁 != nullptr && 版本 != nullptr && 取错 != nullptr, "引擎基础导出可取址");
    检查(清错 != nullptr, "xjs_ClearLastError 已导出");
    检查(置回调 != nullptr && 加载 != nullptr && 状态 != nullptr, "回调/加载/状态导出可取址");
    if (创建 == nullptr || 清错 == nullptr || 置回调 == nullptr || 加载 == nullptr) {
        std::printf("失败项 %d\n", g_失败);
        ::FreeLibrary(模块);
        return 1;
    }

    xjs_engine* 引擎 = 创建();
    检查(引擎 != nullptr, "xjs_Create 返回非空句柄");
    if (引擎 == nullptr) {
        std::printf("失败项 %d\n", g_失败);
        ::FreeLibrary(模块);
        return 1;
    }

    // ---- 1) 非法回调事件置 10；成功调用不清零；ClearLastError 清零 ----
    检查(置回调(引擎, 99, nullptr, nullptr) == FALSE, "非法回调事件返回 FALSE");
    检查(取错(引擎) == 10, "非法回调事件错误码 = 10");
    检查(版本() != nullptr, "xjs_GetVersion 成功");
    检查(取错(引擎) == 10, "成功调用不会自动清零旧错误码");
    清错(引擎);
    检查(取错(引擎) == 0, "xjs_ClearLastError 清零当前线程错误码");

    // ---- P3-2（2026-12-10 拍板保留）：错误码是进程级 thread_local，同线程多引擎共享 ----
    {
        xjs_engine* 第二引擎 = 创建();
        检查(第二引擎 != nullptr, "P3-2 第二引擎创建");
        清错(引擎);
        清错(第二引擎);
        检查(置回调(引擎, 99, nullptr, nullptr) == FALSE, "P3-2 引擎甲置非法回调");
        检查(取错(第二引擎) == 10, "P3-2 同线程错误码跨引擎共享（当前保留口径）");
        销毁(第二引擎);
    }

    // ---- 2) 事件 8/19 合法；9 仍非法 ----
    检查(置回调(引擎, XJS_EVENT_LOAD_FAILED, nullptr, nullptr) != FALSE, "XJS_EVENT_LOAD_FAILED(8) 合法");
    检查(置回调(引擎, XJS_EVENT_SYNC_ERROR, nullptr, nullptr) != FALSE, "XJS_EVENT_SYNC_ERROR(19) 合法");
    检查(置回调(引擎, 9, nullptr, nullptr) == FALSE, "事件 9 仍非法");

    // ---- 3) 异步加载坏库：LOAD_FAILED 先于 LOAD_COMPLETE(0) ----
    wchar_t 临时目录[MAX_PATH] = {};
    if (::GetTempPathW(MAX_PATH, 临时目录) == 0) {
        检查(false, "GetTempPathW 失败");
    } else {
        wchar_t 临时文件[MAX_PATH] = {};
        if (::GetTempFileNameW(临时目录, L"xjs", 0, 临时文件) == 0) {
            检查(false, "GetTempFileNameW 失败");
        } else {
            HANDLE 文件 = ::CreateFileW(临时文件, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
            if (文件 == INVALID_HANDLE_VALUE) {
                检查(false, "创建临时坏库失败");
            } else {
                const char 垃圾[128] = {};
                DWORD 写入 = 0;
                ::WriteFile(文件, 垃圾, sizeof(垃圾), &写入, nullptr);
                ::CloseHandle(文件);
                检查(写入 == sizeof(垃圾), "写入临时坏库 128 字节");

                加载事件 事件;
                检查(置回调(引擎, XJS_EVENT_LOAD_FAILED,
                             reinterpret_cast<const void*>(&加载失败回调), &事件) != FALSE,
                     "注册 LOAD_FAILED 回调");
                检查(置回调(引擎, XJS_EVENT_LOAD_COMPLETE,
                             reinterpret_cast<const void*>(&加载完成回调), &事件) != FALSE,
                     "注册 LOAD_COMPLETE 回调");

                const int 提交 = 加载(引擎, 宽路径转UTF8(临时文件).c_str(), TRUE);
                检查(提交 == XJS_LOAD_OK, "坏库异步加载已提交");

                for (int i = 0; i < 200 && !事件.已完成.load(std::memory_order_acquire); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
                }
                检查(事件.已完成.load(std::memory_order_acquire), "异步加载在 5 秒内收口");
                检查(事件.已失败.load(std::memory_order_acquire), "异步加载失败触发 LOAD_FAILED");
                检查(事件.加载状态.load(std::memory_order_relaxed) > 0 &&
                      事件.加载状态.load(std::memory_order_relaxed) <= 8,
                      "LOAD_FAILED 的 loadState 为 1..8");
                检查(事件.错误码.load(std::memory_order_relaxed) != 0, "LOAD_FAILED 携带非零错误码");
                检查(!事件.错误文本.empty(), "LOAD_FAILED 携带错误文本");
                检查(事件.完成文件数.load(std::memory_order_relaxed) == 0,
                      "失败后仍触发 LOAD_COMPLETE(fileCount=0)");
                检查(事件.失败序号.load(std::memory_order_relaxed) <
                          事件.完成序号.load(std::memory_order_relaxed),
                      "LOAD_FAILED 先于 LOAD_COMPLETE");
                检查(状态(引擎) == XJS_DB_STATE_IDLE, "失败收口后引擎状态 = IDLE");

                std::printf("[LOAD_FAILED] state=%d error=%d text=%s\n",
                            事件.加载状态.load(std::memory_order_relaxed),
                            事件.错误码.load(std::memory_order_relaxed),
                            事件.错误文本.c_str());
            }
            ::DeleteFileW(临时文件);
        }
    }

    销毁(引擎);
    ::FreeLibrary(模块);

    if (g_失败 == 0) {
        std::printf("全部通过\n");
        return 0;
    }
    std::printf("失败项 %d\n", g_失败);
    return 1;
}
