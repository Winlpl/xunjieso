// 平台/Windows/平台_Windows_崩溃.cpp
// 从 平台_Windows.cpp 拆出：首个 VEH + 未处理异常过滤器。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <strsafe.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "../平台.h"

namespace 迅捷搜::平台 {

// ============================================================================
// 14. 崩溃捕获器（首个 VEH + 未处理异常过滤器）
// ============================================================================
class Windows崩溃捕获器 final : public 崩溃捕获器 {
public:
    void 启用(bool 启用内部保护, 异常回调 回调) override {
        当前实例 = this;
        m_回调 = 回调;
        // 旧源 API:203-208 + vpkg_异常捕获.cpp:315-331：捕获Try 控制 VEH 安装，
        // 未处理过滤器始终安装；自定义回调为空时走内置默认处理。
        if (启用内部保护 && m_veh == nullptr) {
            m_veh = ::AddVectoredExceptionHandler(1, &静态VEH);
        }
        if (m_旧过滤器 == nullptr) {
            m_旧过滤器 = ::SetUnhandledExceptionFilter(&静态未处理);
        }
    }

    void 停用() override {
        if (m_veh != nullptr) {
            ::RemoveVectoredExceptionHandler(m_veh);
            m_veh = nullptr;
        }
        if (m_旧过滤器 != nullptr) {
            ::SetUnhandledExceptionFilter(m_旧过滤器);
            m_旧过滤器 = nullptr;
        }
        m_回调 = nullptr;
        if (当前实例 == this) {
            当前实例 = nullptr;
        }
    }

private:
    static LONG CALLBACK 静态VEH(PEXCEPTION_POINTERS 信息) {
        if (当前实例 == nullptr) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        if (当前实例->m_回调 != nullptr) {
            long long 结果 = 当前实例->m_回调(信息);
            if (结果 != 0) {
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        } else {
            内置默认处理(信息);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    static LONG WINAPI 静态未处理(PEXCEPTION_POINTERS 信息) {
        if (当前实例 == nullptr) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        if (当前实例->m_回调 != nullptr) {
            long long 结果 = 当前实例->m_回调(信息);
            if (结果 != 0) {
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        } else {
            内置默认处理(信息);
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // P1-6 旧源 API:246-352 内置默认处理：白名单静默放行；其余写
    // xunjieso_捕获崩溃N.txt + 弹框 + 复制到剪贴板；全程只用 WinAPI 与栈缓冲。
    static void 内置默认处理(PEXCEPTION_POINTERS 信息) noexcept {
        if (信息 == nullptr || 信息->ExceptionRecord == nullptr) {
            return;
        }
        const DWORD 异常码 = 信息->ExceptionRecord->ExceptionCode;
        // MSVC C++ 异常（first-chance，多半会被 catch 接住）、线程命名探测：
        // 静默交还正常 EH 分发，绝不写文件/弹框。
        if (异常码 == 0xE06D7363u || 异常码 == 0x406D1388u ||
            异常码 == 0x406D7368u) {
            return;
        }
        // 软件断点、单步、浮点/整数除零、精度溢出、OutputDebugString：
        // 原版放行（不弹框），但仍记录现场。
        bool 放行 = false;
        switch (异常码) {
            case 0x80000003u:  // 软件断点
            case 0x80000004u:  // 单步执行
            case 0xC000008Eu:  // 浮点除零
            case 0xC0000090u:  // 浮点溢出
            case 0xC0000091u:  // 浮点下溢
            case 0x40010006u:  // OutputDebugStringW
            case 0x4001000Au:  // OutputDebugStringA
                放行 = true;
                break;
            default:
                break;
        }

        static LONG volatile 计数 = 0;
        const LONG 序号 = ::InterlockedIncrement(&计数);
        static thread_local bool 已进入 = false;
        if (已进入) {
            return;  // 处理现场再次崩溃：直接放弃，避免递归
        }
        已进入 = true;

        const DWORD 线程ID = ::GetCurrentThreadId();
        WCHAR 模块名[MAX_PATH] = L"?";
        HMODULE 模块 = nullptr;
        if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCWSTR>(信息->ExceptionRecord->ExceptionAddress),
                                 &模块)) {
            ::GetModuleFileNameW(模块, 模块名, MAX_PATH);
        }

        WCHAR 异常信息[512] = L"";
        ::FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                         nullptr, 异常码, 0, 异常信息, 512, nullptr);
        WCHAR 异常模块[MAX_PATH] = L"?";
        if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCWSTR>(信息->ExceptionRecord->ExceptionAddress),
                                 &模块)) {
            ::GetModuleFileNameW(模块, 异常模块, MAX_PATH);
        }

        // 调用栈：模块名+偏移，最多 30 帧。
        WCHAR 调用栈[3072] = L"";
        void* 帧[30] = {nullptr};
        const USHORT 帧数 = ::RtlCaptureStackBackTrace(1, 30, 帧, nullptr);
        for (USHORT i = 0; i < 帧数 && i < 30; ++i) {
            HMODULE 帧模块 = nullptr;
            WCHAR 帧模块名[MAX_PATH] = L"?";
            if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     reinterpret_cast<LPCWSTR>(帧[i]), &帧模块)) {
                ::GetModuleFileNameW(帧模块, 帧模块名, MAX_PATH);
            }
            const auto 偏移 = reinterpret_cast<std::uintptr_t>(帧[i]) -
                               reinterpret_cast<std::uintptr_t>(帧模块);
            WCHAR 一行[512];
            ::StringCchPrintfW(一行, 512, L"#%02u %s+0x%llX\r\n", i,
                               reinterpret_cast<LPCTSTR>(帧模块名),
                               static_cast<unsigned long long>(偏移));
            ::StringCchCatW(调用栈, 3072, 一行);
        }

        WCHAR 错误文本[8192];
        ::StringCchPrintfW(
            错误文本, 8192,
            L"线程ID: %lu\r\n异常信息: %s（0x%08lX）\r\n异常模块: %s\r\n"
            L"出错位置: 0x%p\r\n\r\n调用栈信息: \r\n%s",
            线程ID, 异常信息, 异常码, 异常模块,
            信息->ExceptionRecord->ExceptionAddress, 调用栈);

        // exe 同目录 xunjieso_捕获崩溃N.txt（UTF-8）
        WCHAR 目录[MAX_PATH] = L"";
        ::GetModuleFileNameW(nullptr, 目录, MAX_PATH);
        WCHAR* 斜杠 = ::wcsrchr(目录, L'\\');
        if (斜杠 != nullptr) {
            *(斜杠 + 1) = L'\0';
        } else {
            ::StringCchCopyW(目录, MAX_PATH, L".\\");
        }
        WCHAR 文件名[MAX_PATH];
        ::StringCchPrintfW(文件名, MAX_PATH, L"%sxunjieso_捕获崩溃%ld.txt", 目录, 序号);

        char UTF8[16384] = {};
        const int UTF8字节 = ::WideCharToMultiByte(CP_UTF8, 0, 错误文本, -1, UTF8,
                                                  static_cast<int>(sizeof(UTF8) - 1),
                                                  nullptr, nullptr);
        if (UTF8字节 > 0) {
            HANDLE 文件 = ::CreateFileW(文件名, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (文件 != INVALID_HANDLE_VALUE) {
                DWORD 写入 = 0;
                ::WriteFile(文件, UTF8, static_cast<DWORD>(UTF8字节 - 1), &写入, nullptr);
                ::CloseHandle(文件);
            }
        }

        if (!放行) {
            ::MessageBoxW(nullptr, 错误文本, L"点击确定后复制",
                          MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
            if (::OpenClipboard(nullptr)) {
                ::EmptyClipboard();
                const std::size_t 字符数 = ::wcslen(错误文本) + 1;
                HGLOBAL 内存 = ::GlobalAlloc(GMEM_MOVEABLE, 字符数 * sizeof(WCHAR));
                if (内存 != nullptr) {
                    void* 目标 = ::GlobalLock(内存);
                    if (目标 != nullptr) {
                        ::memcpy(目标, 错误文本, 字符数 * sizeof(WCHAR));
                        ::GlobalUnlock(内存);
                        if (::SetClipboardData(CF_UNICODETEXT, 内存) == nullptr) {
                            ::GlobalFree(内存);
                        }
                    } else {
                        ::GlobalFree(内存);
                    }
                }
                ::CloseClipboard();
            }
        }
    }

    static Windows崩溃捕获器* 当前实例;
    void* m_veh = nullptr;
    异常回调 m_回调 = nullptr;
    LPTOP_LEVEL_EXCEPTION_FILTER m_旧过滤器 = nullptr;
};

Windows崩溃捕获器* Windows崩溃捕获器::当前实例 = nullptr;

std::unique_ptr<崩溃捕获器> 创建崩溃捕获器() { return std::make_unique<Windows崩溃捕获器>(); }

}  // namespace 迅捷搜::平台
