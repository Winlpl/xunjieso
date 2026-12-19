// 平台/Windows/入口_Windows.cpp
// Windows DLL 入口：DllMain。业务初始化在 入口/入口_main.cpp（平台无关）。
#include <windows.h>

#include "../../入口/入口_main.h"

BOOL WINAPI DllMain(HINSTANCE 模块句柄, DWORD 调用原因, LPVOID 保留) {
    (void)保留;
    switch (调用原因) {
        case DLL_PROCESS_ATTACH: {
            // 本 DLL 不创建线程，禁用线程级通知可省下每次线程创建的调用开销
            ::DisableThreadLibraryCalls(模块句柄);
            迅捷搜::入口::进程启动();
            break;
        }
        case DLL_PROCESS_DETACH:
            迅捷搜::入口::进程退出();
            break;
        default:
            break;
    }
    return TRUE;
}
