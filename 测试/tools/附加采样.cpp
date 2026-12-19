// 测试/tools/附加采样.cpp
// 用途：对「已在运行的进程」的指定线程做栈采样（不改宿主、不注入 DLL），
// 统计该线程在每个采样点停在哪个调用栈上 —— 用来定位"窗口出来了却卡 N 秒"卡在哪。
//
// 用法：xjs_attach_sample <PID> <线程ID> [采样毫秒=6000]
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "psapi.lib")

namespace {

std::string 符号化(HANDLE 进程, DWORD64 地址, std::string& 模块) {
    alignas(SYMBOL_INFO) char 缓冲[sizeof(SYMBOL_INFO) + 512]{};
    auto* 符号 = reinterpret_cast<SYMBOL_INFO*>(缓冲);
    符号->SizeOfStruct = sizeof(SYMBOL_INFO);
    符号->MaxNameLen = 500;
    DWORD64 位移 = 0;
    std::string 名称 = "???";
    if (SymFromAddr(进程, 地址, &位移, 符号)) {
        名称 = 符号->Name;
        名称 += "+0x";
        char 十六[32];
        std::snprintf(十六, sizeof(十六), "%llX", static_cast<unsigned long long>(位移));
        名称 += 十六;
    } else {
        char 十六[64];
        std::snprintf(十六, sizeof(十六), "0x%llX", static_cast<unsigned long long>(地址));
        名称 = 十六;
    }
    IMAGEHLP_MODULE64 信息{};
    信息.SizeOfStruct = sizeof(信息);
    模块 = SymGetModuleInfo64(进程, 地址, &信息) ? 信息.ModuleName : "?";
    return 名称;
}

std::string 采一帧(HANDLE 进程, HANDLE 线程, int 深度) {
    CONTEXT 上下文{};
    上下文.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(线程) == static_cast<DWORD>(-1)) return "挂起失败";
    if (!GetThreadContext(线程, &上下文)) { ResumeThread(线程); return "取上下文失败"; }
    STACKFRAME64 帧{};
    帧.AddrPC.Offset = 上下文.Rip;
    帧.AddrPC.Mode = AddrModeFlat;
    帧.AddrStack.Offset = 上下文.Rsp;
    帧.AddrStack.Mode = AddrModeFlat;
    帧.AddrFrame.Offset = 上下文.Rbp;
    帧.AddrFrame.Mode = AddrModeFlat;
    std::string 文本;
    for (int 层 = 0; 层 < 深度; ++层) {
        std::string 模块;
        const std::string 名 = 符号化(进程, 帧.AddrPC.Offset, 模块);
        if (层 != 0) 文本 += " <- ";
        文本 += 模块;
        文本 += "!";
        文本 += 名;
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, 进程, 线程, &帧, &上下文, nullptr,
                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
            break;
        }
        if (帧.AddrPC.Offset == 0) break;
    }
    ResumeThread(线程);
    return 文本;
}

}  // namespace

namespace {
DWORD g_目标进程 = 0;
DWORD g_找到线程 = 0;

BOOL CALLBACK 找窗口(HWND 窗口, LPARAM) {
    DWORD 进程ID = 0;
    DWORD 线程ID = GetWindowThreadProcessId(窗口, &进程ID);
    if (进程ID != g_目标进程 || !IsWindowVisible(窗口)) return TRUE;
    wchar_t 标题[256] = {};
    GetWindowTextW(窗口, 标题, 256);
    if (标题[0] == 0) return TRUE;          // 跳过隐藏/工具窗
    if (GetWindowLongW(窗口, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    g_找到线程 = 线程ID;
    return FALSE;                            // 取第一个可见有标题的顶层窗 = 主窗
}
}  // namespace

int main(int 参数数, char** 参数) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    if (参数数 < 2) {
        std::printf("用法: xjs_attach_sample <PID> [线程ID=0自动找主窗] [采样毫秒=6000] [栈深度=8]\n");
        return 1;
    }
    const DWORD 进程ID = static_cast<DWORD>(std::strtoul(参数[1], nullptr, 10));
    DWORD 线程ID = (参数数 >= 3) ? static_cast<DWORD>(std::strtoul(参数[2], nullptr, 10)) : 0;
    if (线程ID == 0) {
        g_目标进程 = 进程ID;
        EnumWindows(找窗口, 0);
        线程ID = g_找到线程;
        if (线程ID == 0) {
            std::printf("没找到 PID=%lu 的可见主窗口，请显式传线程ID\n", 进程ID);
            return 1;
        }
        std::printf("自动定位主窗线程: %lu\n", 线程ID);
    }
    const int 采样毫秒 = 参数数 >= 4 ? std::atoi(参数[3]) : 6000;
    const int 栈深度 = 参数数 >= 5 ? std::atoi(参数[4]) : 8;

    HANDLE 进程 = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, 进程ID);
    if (进程 == nullptr) {
        std::printf("OpenProcess 失败 %lu（需要管理员且同会话）\n", GetLastError());
        return 1;
    }
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_ANYTHING);
    // bInvade=TRUE：枚举目标进程已加载模块；xunjieso.pdb 放在宿主目录或配置 _NT_SYMBOL_PATH
    if (!SymInitialize(进程, nullptr, TRUE)) {
        std::printf("SymInitialize 失败 %lu\n", GetLastError());
        return 1;
    }

    HANDLE 线程 = OpenThread(THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT,
                             FALSE, 线程ID);
    if (线程 == nullptr) {
        std::printf("OpenThread 失败 %lu\n", GetLastError());
        return 1;
    }
    std::map<std::string, int> 栈频次;
    const auto 起点 = std::chrono::steady_clock::now();
    int 样本数 = 0;
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - 起点).count() < 采样毫秒) {
        ++栈频次[采一帧(进程, 线程, 栈深度)];
        ++样本数;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::printf("线程 %lu 采样 %d 次，按栈聚合（前 6）：\n", 线程ID, 样本数);
    std::vector<std::pair<std::string, int>> 排序(栈频次.begin(), 栈频次.end());
    std::sort(排序.begin(), 排序.end(),
              [](const auto& 甲, const auto& 乙) { return 甲.second > 乙.second; });
    for (std::size_t i = 0; i < 排序.size() && i < 6; ++i) {
        std::printf("  [%3d/%d] %s\n", 排序[i].second, 样本数, 排序[i].first.c_str());
    }
    CloseHandle(线程);
    SymCleanup(进程);
    CloseHandle(进程);
    return 0;
}
