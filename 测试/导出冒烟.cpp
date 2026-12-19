// 测试/导出冒烟.cpp
// 阶段0 出口验证：DLL 可加载 + 全部导出逐一命中 + 已实现接口按契约可用。
// 不依赖 gtest（gtest 随阶段1引入）；本程序同时充当 x86/x64 导出表核对工具。
#include <windows.h>

#include <cstdio>

#include "导出名单.h"

// x86 的 ABI 是 __stdcall（xunjieso.h 的 XJS_CALL）；测试侧的函数指针必须同约定，
// 否则栈不平衡会直接崩溃。x64 无修饰，宏为空。
#if defined(_M_IX86)
#define XJS_SMOKE_CALL __stdcall
#else
#define XJS_SMOKE_CALL
#endif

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

}  // namespace

int wmain(int 参数个数, wchar_t** 参数) {
    if (参数个数 < 2) {
        std::printf("用法: 导出冒烟 <xunjieso.dll>\n");
        return 2;
    }

    HMODULE 模块 = ::LoadLibraryW(参数[1]);
    if (模块 == nullptr) {
        std::printf("[失败] LoadLibrary 错误码 %lu\n", ::GetLastError());
        return 1;
    }

    std::printf("导出名单数量: %d\n", 迅捷搜测试::导出名单数量);
    for (int i = 0; i < 迅捷搜测试::导出名单数量; ++i) {
        const char* 名 = 迅捷搜测试::导出名单[i];
        if (::GetProcAddress(模块, 名) == nullptr) {
            std::printf("[失败] 缺少导出: %s\n", 名);
            ++g_失败;
        }
    }

    using 创建型 = void* (XJS_SMOKE_CALL *)();
    using 销毁型 = void (XJS_SMOKE_CALL *)(void*);
    using 文本型 = const char* (XJS_SMOKE_CALL *)();
    using 错误码型 = int (XJS_SMOKE_CALL *)(void*);
    using 锁型 = int (XJS_SMOKE_CALL *)(void*, int);
    using 判定型 = int (XJS_SMOKE_CALL *)(void*);
    using 回调型 = int (XJS_SMOKE_CALL *)(void*, int, const void*, void*);

    auto 创建 = 取函数<创建型>(模块, "xjs_Create");
    auto 销毁 = 取函数<销毁型>(模块, "xjs_Destroy");
    auto 版本 = 取函数<文本型>(模块, "xjs_GetVersion");
    auto 错误码 = 取函数<错误码型>(模块, "xjs_GetLastError");
    auto 加锁 = 取函数<锁型>(模块, "xjs_Lock");
    auto 解锁 = 取函数<锁型>(模块, "xjs_Unlock");
    auto 读锁判定 = 取函数<判定型>(模块, "xjs_IsReadLock");
    auto 写锁判定 = 取函数<判定型>(模块, "xjs_IsWriteLock");
    auto 置回调 = 取函数<回调型>(模块, "xjs_SetCallback");
    auto 清错 = 取函数<void (XJS_SMOKE_CALL*)(void*)>(模块, "xjs_ClearLastError");

    检查(创建 != nullptr && 销毁 != nullptr && 版本 != nullptr, "引擎基础导出可取址");
    if (创建 == nullptr) {
        std::printf("失败项 %d\n", g_失败);
        return 1;
    }

    void* 引擎 = 创建();
    检查(引擎 != nullptr, "xjs_Create 返回非空句柄");

    const char* 版本文本 = 版本();
    检查(版本文本 != nullptr && 版本文本[0] != '\0', "xjs_GetVersion 非空文本");
    std::printf("版本: %s\n", 版本文本 == nullptr ? "(null)" : 版本文本);

    检查(加锁(引擎, 1) != 0, "xjs_Lock 读锁");
    检查(读锁判定(引擎) != 0, "xjs_IsReadLock 读锁内为真");
    检查(加锁(引擎, 0) != 0, "xjs_Lock 读锁升级写锁");
    检查(写锁判定(引擎) != 0, "xjs_IsWriteLock 升级后为真");
    检查(解锁(引擎, 0) != 0, "xjs_Unlock 解写锁");
    检查(读锁判定(引擎) != 0, "升级解除后仍持读锁");
    检查(解锁(引擎, 1) != 0, "xjs_Unlock 解读锁");
    检查(读锁判定(引擎) == 0, "解读锁后不再持读锁");

    检查(置回调(引擎, 1, nullptr, nullptr) != 0, "xjs_SetCallback 合法事件");
    检查(置回调(引擎, 8, nullptr, nullptr) != 0, "xjs_SetCallback 支持 LOAD_FAILED(8)");
    检查(置回调(引擎, 18, nullptr, nullptr) != 0, "xjs_SetCallback 支持 PARTITION_ADDED(18)");
    检查(置回调(引擎, 99, nullptr, nullptr) == 0, "xjs_SetCallback 非法事件返回 FALSE");
    检查(错误码(引擎) == 10, "非法回调事件错误码 = XJS_ERROR_UNKNOWN_CALLBACK(10)");
    检查(清错 != nullptr, "xjs_ClearLastError 可取址");
    if (清错 != nullptr) {
        清错(引擎);
        检查(错误码(引擎) == 0, "xjs_ClearLastError 清零错误码");
    }

    销毁(引擎);
    ::FreeLibrary(模块);

    if (g_失败 == 0) {
        std::printf("通过：%d 个导出全部命中，已实现接口按契约可用\n", 迅捷搜测试::导出名单数量);
        return 0;
    }
    std::printf("失败项 %d\n", g_失败);
    return 1;
}
