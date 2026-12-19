// 测试/tools/空闲CPU诊断.cpp
// 用途：加载真实库并启动同步线程后，空转采样自身线程 CPU 与热点线程的指令指针，
// 用 dbghelp 还原符号 —— 定位"空闲却烧满一个核"的自旋点（D-227 现场工具）。
//
// 用法：xjs_idle_cpu_probe <db路径> [秒数=20]
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "../../xunjieso.h"
#include "../../引擎/引擎对象.h"  // 仅诊断工具：按 ID 直调同步更新器，绕开按路径查 ID 的走链开销

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "psapi.lib")

namespace {

constexpr DWORD k线程查询权限 = THREAD_QUERY_LIMITED_INFORMATION;
constexpr DWORD k线程上下文权限 = THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT;

std::vector<DWORD> 枚举线程() {
    std::vector<DWORD> 结果;
    const DWORD 本进程 = GetCurrentProcessId();
    HANDLE 快照 = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (快照 == INVALID_HANDLE_VALUE) {
        return 结果;
    }
    THREADENTRY32 项{};
    项.dwSize = sizeof(项);
    if (Thread32First(快照, &项)) {
        do {
            if (项.th32OwnerProcessID == 本进程) {
                结果.push_back(项.th32ThreadID);
            }
        } while (Thread32Next(快照, &项));
    }
    CloseHandle(快照);
    return 结果;
}

unsigned long long 取线程CPU毫秒明细(DWORD 线程ID, unsigned long long& 用户输出, unsigned long long& 内核输出) {
    HANDLE 句柄 = OpenThread(k线程查询权限, FALSE, 线程ID);
    if (句柄 == nullptr) {
        return 0;
    }
    FILETIME 创建{}, 退出{}, 内核{}, 用户{};
    unsigned long long 结果 = 0;
    if (GetThreadTimes(句柄, &创建, &退出, &内核, &用户)) {
        const auto 转毫秒 = [](const FILETIME& 值) {
            return (static_cast<unsigned long long>(值.dwHighDateTime) << 32 | 值.dwLowDateTime) / 10000;
        };
        const unsigned long long 内核值 = 转毫秒(内核);
        const unsigned long long 用户值 = 转毫秒(用户);
        结果 = 内核值 + 用户值;
        用户输出 = 用户值;
        内核输出 = 内核值;
    }
    CloseHandle(句柄);
    return 结果;
}

unsigned long long 取线程CPU毫秒(DWORD 线程ID) {
    unsigned long long 用户 = 0;
    unsigned long long 内核 = 0;
    return 取线程CPU毫秒明细(线程ID, 用户, 内核);
}

// CRT 的窄 argv 在中文 Windows 上是 ANSI(GBK)，xjs API 一律收 UTF-8。
// 不修正会把含中文的库路径按 UTF-8 解析成乱码，Load 直接报“文件打开失败(1)”。
std::string 窄参数转UTF8(const char* 原始) {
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
    八.pop_back();  // 去掉结尾的 NUL
    return 八;
}

std::string 符号化(HANDLE 进程, unsigned long long 地址, unsigned long long& 偏移, std::string& 模块) {
    alignas(SYMBOL_INFO) char 缓冲[sizeof(SYMBOL_INFO) + 512]{};
    auto* 符号 = reinterpret_cast<SYMBOL_INFO*>(缓冲);
    符号->SizeOfStruct = sizeof(SYMBOL_INFO);
    符号->MaxNameLen = 500;
    DWORD64 位移 = 0;
    std::string 名称;
    if (SymFromAddr(进程, 地址, &位移, 符号)) {
        名称 = 符号->Name;
        偏移 = 位移;
    } else {
        名称 = "???";
        偏移 = 0;
    }
    IMAGEHLP_MODULE64 模块信息{};
    模块信息.SizeOfStruct = sizeof(模块信息);
    if (SymGetModuleInfo64(进程, 地址, &模块信息)) {
        模块 = 模块信息.ModuleName;
    } else {
        模块 = "?";
    }
    return 名称;
}

// 线程入口地址（NtQueryInformationThread class 9；同进程内允许）
unsigned long long 取线程起始地址(DWORD 线程ID) {
    using 查询函数 = long(__stdcall*)(HANDLE, int, void*, unsigned long, unsigned long*);
    static 查询函数 查询 = [] {
        HMODULE 模块 = GetModuleHandleA("ntdll.dll");
        return 模块 ? reinterpret_cast<查询函数>(GetProcAddress(模块, "NtQueryInformationThread")) : nullptr;
    }();
    if (查询 == nullptr) {
        return 0;
    }
    HANDLE 句柄 = OpenThread(THREAD_QUERY_INFORMATION, FALSE, 线程ID);
    if (句柄 == nullptr) {
        return 0;
    }
    void* 地址 = nullptr;
    unsigned long 返回 = 0;
    查询(句柄, 9, &地址, sizeof(地址), &返回);
    CloseHandle(句柄);
    return reinterpret_cast<unsigned long long>(地址);
}

// 热点线程一次完整调用栈（定位自旋/阻塞的调用方）
void 打印调用栈(HANDLE 进程, DWORD 线程ID) {
    HANDLE 句柄 = OpenThread(THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 线程ID);
    if (句柄 == nullptr) {
        std::printf("    OpenThread 失败 %lu\n", GetLastError());
        return;
    }
    CONTEXT 上下文{};
    上下文.ContextFlags = CONTEXT_FULL;
    SuspendThread(句柄);
    if (!GetThreadContext(句柄, &上下文)) {
        ResumeThread(句柄);
        CloseHandle(句柄);
        return;
    }
    STACKFRAME64 帧{};
    帧.AddrPC.Offset = 上下文.Rip;
    帧.AddrPC.Mode = AddrModeFlat;
    帧.AddrStack.Offset = 上下文.Rsp;
    帧.AddrStack.Mode = AddrModeFlat;
    帧.AddrFrame.Offset = 上下文.Rbp;
    帧.AddrFrame.Mode = AddrModeFlat;
    for (int 层 = 0; 层 < 16; ++层) {
        unsigned long long 偏移 = 0;
        std::string 模块;
        const std::string 名称 = 符号化(进程, 帧.AddrPC.Offset, 偏移, 模块);
        std::printf("    #%02d %s!%s + 0x%llX\n", 层, 模块.c_str(), 名称.c_str(), 偏移);
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, 进程, 句柄, &帧, &上下文,
                         nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
            break;
        }
        if (帧.AddrPC.Offset == 0) {
            break;
        }
    }
    ResumeThread(句柄);
    CloseHandle(句柄);
}

int 运行删除基准(xjs_engine* 引擎, const char* 规格) {
    // 规格：文件:数量 / 目录:数量；父目录固定 C:\Windows\System32（直接子项多，适合压单文件删除）
    char 模式[16] = {};
    int 目标数 = 100;
    if (规格 != nullptr) std::sscanf(规格, "%15[^:]:%d", 模式, &目标数);
    const bool 删目录 = (std::strcmp(模式, "dir") == 0);
    const int 父ID = xjs_db_GetFileIdByPath(引擎, "C:\\Windows\\System32");
    if (父ID < 0) {
        std::printf("删除基准: 父目录未找到\n");
        return 1;
    }
    const int 直接文件数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_FILES);
    const int 直接目录数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_DIRS);
    std::printf("删除基准: 模式=%s 目标=%d 直接文件=%d 直接目录=%d\n",
                删目录 ? "目录" : "文件", 目标数, 直接文件数, 直接目录数);

    std::vector<std::int32_t> 目标;
    目标.reserve(static_cast<std::size_t>(目标数));
    if (!删目录) {
        std::vector<int> 子项(static_cast<std::size_t>(std::max(直接文件数, 0)));
        const int 取到 = xjs_db_GetChildrenIds(引擎, 父ID, FALSE, 子项.data(), 直接文件数);
        for (int i = 0; i < 取到 && static_cast<int>(目标.size()) < 目标数; ++i) {
            if (!xjs_db_IsDir(引擎, 子项[static_cast<std::size_t>(i)])) {
                目标.push_back(子项[static_cast<std::size_t>(i)]);
            }
        }
    } else {
        // GetChildrenIds 的直接子项当前只回文件；目录候选改为全 ID 扫一遍，按父路径筛直接子目录。
        const int 槽数 = xjs_db_GetFileCountEX(引擎);
        std::vector<int> 所有ID(static_cast<std::size_t>(std::max(槽数, 0)));
        const int 取到 = xjs_db_CopyAllFileId(引擎, 所有ID.data(), 槽数);
        所有ID.resize(static_cast<std::size_t>(取到 > 0 ? 取到 : 0));
        std::printf("删除基准: 全库 ID=%d\n", 取到);
        const std::string 父路径文本 = "C:\\Windows\\System32\\";  // GetParentDirectory 带尾反斜杠
        int 检查目录 = 0;
        int 打印 = 0;
        for (const int ID : 所有ID) {
            if (static_cast<int>(目标.size()) >= 目标数 * 4) break;  // 多收一些候选，后面再卡子树大小
            if (!xjs_db_IsDir(引擎, ID)) continue;
            const std::string 父 = xjs_db_GetParentDirectory(引擎, ID);
            if (打印 < 8) {
                std::printf("  目录父路径 ID=%d 父=[%s]\n", ID, 父.c_str());
                ++打印;
            }
            if (父 != 父路径文本) continue;
            ++检查目录;
            const int 子文件 = xjs_db_GetChildrenCount(引擎, ID, XJS_CHILDREN_DIRECT_FILES);
            const int 子树 = xjs_db_GetChildrenCount(引擎, ID, XJS_CHILDREN_TREE_ALL);
            if (检查目录 <= 5) std::printf("  目录候选 ID=%d 直接文件=%d 子树=%d\n", ID, 子文件, 子树);
            if (子树 < 500 || 子树 > 50000) continue;  // 大目录专项：整树 500~50000 行
            目标.push_back(ID);
            if (static_cast<int>(目标.size()) >= 目标数) break;
        }
        std::printf("删除基准: 检查目录=%d\n", 检查目录);
    }

    std::printf("删除基准: 实际目标=%zu\n", 目标.size());
    if (目标.empty()) return 2;
    if (引擎->同步更新器对象 == nullptr) {
        std::printf("删除基准: 同步更新器为空\n");
        return 3;
    }

    xjs_sync_ClearPerformanceText(引擎);
    int 成功 = 0;
    int 删除行 = 0;
    double 总毫秒 = 0.0;
    double 最长毫秒 = 0.0;
    for (const std::int32_t ID : 目标) {
        std::vector<std::int32_t> 被删除ID;
        被删除ID.reserve(256);
        LARGE_INTEGER 起, 止, 频率;
        QueryPerformanceFrequency(&频率);
        QueryPerformanceCounter(&起);
        引擎->锁.加写锁();
        const bool 成 = 引擎->同步更新器对象->删除子树(ID, 被删除ID);
        引擎->锁.解写锁();
        QueryPerformanceCounter(&止);
        const double 毫秒 = static_cast<double>(止.QuadPart - 起.QuadPart) * 1000.0 /
                            static_cast<double>(频率.QuadPart);
        总毫秒 += 毫秒;
        if (毫秒 > 最长毫秒) 最长毫秒 = 毫秒;
        if (成) ++成功;
        删除行 += static_cast<int>(被删除ID.size());
    }
    std::printf("删除基准: 成功=%d 删除行=%d 总=%.3fms 平均=%.3fus 最长=%.3fms\n",
                成功, 删除行, 总毫秒, 总毫秒 * 1000.0 / static_cast<double>(目标.size()), 最长毫秒);
    const char* 统计 = xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT);
    if (统计 != nullptr) std::printf("--- 同步统计 ---\n%s\n", 统计);
    return 0;
}

int 运行路径删除验证(xjs_engine* 引擎, const std::string& 保存路径, xjs_result* 结果, int 次数) {
    const int 父ID = xjs_db_GetFileIdByPath(引擎, "C:\\Windows\\System32");
    if (父ID < 0) {
        std::printf("删除验证: 父目录未找到\n");
        return 1;
    }
    const int 槽数 = xjs_db_GetFileCountEX(引擎);
    std::vector<int> 所有ID(static_cast<std::size_t>(std::max(槽数, 0)));
    const int 取到 = xjs_db_CopyAllFileId(引擎, 所有ID.data(), 槽数);
    所有ID.resize(static_cast<std::size_t>(取到 > 0 ? 取到 : 0));
    std::vector<int> 目标;
    const std::string 父路径文本 = "C:\\Windows\\System32\\";
    for (const int ID : 所有ID) {
        if (!xjs_db_IsDir(引擎, ID)) continue;
        if (xjs_db_GetParentDirectory(引擎, ID) != 父路径文本) continue;
        const int 子树 = xjs_db_GetChildrenCount(引擎, ID, XJS_CHILDREN_TREE_ALL);
        if (子树 < 500 || 子树 > 50000) continue;
        目标.push_back(ID);
        if (static_cast<int>(目标.size()) >= 次数) break;
    }
    if (目标.empty()) {
        std::printf("删除验证: 无合适候选\n");
        return 2;
    }
    std::vector<std::string> 路径表;
    路径表.reserve(目标.size());
    bool 内存通过 = true;
    int 前文件数 = xjs_db_GetFileCount(引擎);
    int 前结果数 = 结果 != nullptr ? xjs_result_GetCount(结果) : -1;
    for (const int 目标ID : 目标) {
        const std::string 路径 = xjs_db_GetPath(引擎, 目标ID);
        路径表.push_back(路径);
        const int 前目录数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_DIRS);
        const int 前子树 = xjs_db_GetChildrenCount(引擎, 目标ID, XJS_CHILDREN_TREE_ALL);
        std::printf("删除验证: 路径=[%s] ID=%d 全库=%d 结果=%d 父目录数=%d 子树=%d\n",
                    路径.c_str(), 目标ID, 前文件数, 前结果数, 前目录数, 前子树);
        const BOOL 成 = xjs_db_RemovePathEx(引擎, 路径.c_str(), TRUE, TRUE);
        for (int 等 = 0; 等 < 6000; ++等) {
            if (xjs_sync_GetPendingCount(引擎) == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const int 后ID = xjs_db_GetFileIdByPath(引擎, 路径.c_str());
        const char* 后路径 = xjs_db_GetPath(引擎, 目标ID);
        const int 后文件数 = xjs_db_GetFileCount(引擎);
        const int 后结果数 = 结果 != nullptr ? xjs_result_GetCount(结果) : -1;
        const int 后目录数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_DIRS);
        std::printf("删除验证: 删除=%d 后查ID=%d 后路径长=%zu 全库=%d(减%d) 结果=%d(减%d) 父目录数=%d(减%d)\n",
                    成 ? 1 : 0, 后ID, 后路径 != nullptr ? std::strlen(后路径) : 0,
                    后文件数, 前文件数 - 后文件数, 后结果数, 前结果数 - 后结果数,
                    后目录数, 前目录数 - 后目录数);
        内存通过 = 内存通过 && 成 && 后ID < 0 && (后路径 == nullptr || 后路径[0] == '\0') &&
                   (前文件数 - 后文件数) >= 前子树 &&
                   (结果 == nullptr || 后结果数 == 后文件数);
        前文件数 = 后文件数;
        前结果数 = 后结果数;
    }
    if (std::getenv("XJS_PROBE_VERIFY_FILE") != nullptr) {
        const int 直接文件数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_FILES);
        std::vector<int> 直接文件(static_cast<std::size_t>(std::max(直接文件数, 0)));
        const int 文件取到 = xjs_db_GetChildrenIds(引擎, 父ID, FALSE, 直接文件.data(), 直接文件数);
        int 文件ID = -1;
        for (int i = 0; i < 文件取到; ++i) {
            if (!xjs_db_IsDir(引擎, 直接文件[static_cast<std::size_t>(i)])) {
                文件ID = 直接文件[static_cast<std::size_t>(i)];
                break;
            }
        }
        if (文件ID >= 0) {
            const std::string 文件路径 = xjs_db_GetPath(引擎, 文件ID);
            路径表.push_back(文件路径);
            const int 文件前数 = xjs_db_GetFileCount(引擎);
            const int 结果前数 = 结果 != nullptr ? xjs_result_GetCount(结果) : -1;
            const int 父文件前数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_FILES);
            const BOOL 文件成 = xjs_db_RemovePathEx(引擎, 文件路径.c_str(), TRUE, TRUE);
            for (int 等 = 0; 等 < 6000; ++等) {
                if (xjs_sync_GetPendingCount(引擎) == 0) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            const int 文件后ID = xjs_db_GetFileIdByPath(引擎, 文件路径.c_str());
            const char* 文件后路径 = xjs_db_GetPath(引擎, 文件ID);
            const int 文件后数 = xjs_db_GetFileCount(引擎);
            const int 结果后数 = 结果 != nullptr ? xjs_result_GetCount(结果) : -1;
            const int 父文件后数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_FILES);
            std::printf("删除验证: 文件路径=[%s] ID=%d 删除=%d 后查ID=%d 后路径长=%zu 全库=%d(减%d) 结果=%d(减%d) 父文件数=%d(减%d)\n",
                        文件路径.c_str(), 文件ID, 文件成 ? 1 : 0, 文件后ID,
                        文件后路径 != nullptr ? std::strlen(文件后路径) : 0,
                        文件后数, 文件前数 - 文件后数, 结果后数, 结果前数 - 结果后数,
                        父文件后数, 父文件前数 - 父文件后数);
            内存通过 = 内存通过 && 文件成 && 文件后ID < 0 &&
                       (文件后路径 == nullptr || 文件后路径[0] == '\0') &&
                       (文件前数 - 文件后数) == 1 &&
                       (结果 == nullptr || 结果后数 == 文件后数) &&
                       (父文件前数 - 父文件后数) == 1;
            前文件数 = 文件后数;
            前结果数 = 结果后数;
        }
    }
    xjs_sync_AllStop(引擎, TRUE);
    const BOOL 保存 = xjs_db_Save(引擎, 保存路径.c_str());
    std::printf("删除验证: 保存=%d 路径=%s\n", 保存 ? 1 : 0, 保存路径.c_str());
    xjs_Destroy(引擎);
    if (!保存) return 3;
    xjs_engine* 复载 = xjs_Create();
    const int 复载码 = 复载 != nullptr ? xjs_db_Load(复载, 保存路径.c_str(), FALSE) : -1;
    bool 复载通过 = 复载码 == 0;
    if (复载通过) {
        for (const std::string& 路径 : 路径表) {
            if (xjs_db_GetFileIdByPath(复载, 路径.c_str()) >= 0) 复载通过 = false;
        }
    }
    const int 复载数 = 复载通过 ? xjs_db_GetFileCount(复载) : -1;
    std::printf("删除验证: 复载=%d 全库=%d 路径全无=%d\n", 复载码, 复载数, 复载通过 ? 1 : 0);
    const bool 通过 = 内存通过 && 复载通过 && 复载数 == 前文件数;
    std::printf("删除验证: %zu 次删除后 %s\n", 目标.size(), 通过 ? "通过" : "失败");
    if (复载 != nullptr) xjs_Destroy(复载);
    return 通过 ? 0 : 4;
}

}  // namespace

int main(int 参数数, char** 参数) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);  // PDB 里的中文符号按 UTF-8 输出
    // 附加模式（D-228 现场取证）：XJS_PROBE_PATH=<完整路径> 时查库里的行，做一次通配符搜索，
    // 验证"某路径下的文件到底有没有进库、搜不搜得到"。做完即退出，不启动同步。
    if (const char* 待查路径原始 = std::getenv("XJS_PROBE_PATH")) {
        if (参数数 < 2) {
            std::printf("用法: XJS_PROBE_PATH=<完整路径> xjs_idle_cpu_probe <db路径>\n");
            return 1;
        }
        // 中文路径不能走环境变量（窄字符会按 ANSI 转码变成乱码）：以 @ 开头表示
        // 从该文件读取 UTF-8 的路径文本。
        std::string 待查路径(待查路径原始);
        if (!待查路径.empty() && 待查路径.front() == '@') {
            FILE* 文件 = std::fopen(待查路径.c_str() + 1, "rb");
            if (文件 == nullptr) {
                std::printf("读路径文件失败: %s\n", 待查路径.c_str() + 1);
                return 1;
            }
            std::string 内容;
            char 缓冲[4096];
            std::size_t 长度 = 0;
            while ((长度 = std::fread(缓冲, 1, sizeof(缓冲), 文件)) > 0) {
                内容.append(缓冲, 长度);
            }
            std::fclose(文件);
            while (!内容.empty() && (内容.back() == '\n' || 内容.back() == '\r' || 内容.back() == ' ')) {
                内容.pop_back();
            }
            待查路径 = 内容;
        }
        xjs_engine* 查引擎 = xjs_Create();
        const std::string 库路径 = 窄参数转UTF8(参数[1]);
        const int 载码 = xjs_db_Load(查引擎, 库路径.c_str(), FALSE);
        std::printf("Load=%d 文件数=%lld\n", 载码, static_cast<long long>(xjs_db_GetFileCount(查引擎)));
        const int 行ID = xjs_db_GetFileIdByPath(查引擎, 待查路径.c_str());
        std::printf("按路径查行: ID=%d", 行ID);
        if (行ID >= 0) {
            std::printf(" 名=%s 编号=%lld 路径=%s", xjs_db_GetName(查引擎, 行ID),
                        static_cast<long long>(xjs_db_GetFileNumber(查引擎, 行ID)),
                        xjs_db_GetPath(查引擎, 行ID));
        }
        std::printf("\n");
        // 父目录是否在库（新增被拒的最常见原因）
        std::string 父路径(待查路径);
        const std::size_t 斜 = 父路径.find_last_of("\\/");
        std::string 文件名 = 斜 == std::string::npos ? 父路径 : 父路径.substr(斜 + 1);
        std::string 父 = 斜 == std::string::npos ? std::string() : 父路径.substr(0, 斜);
        const int 父ID = 父.empty() ? -1 : xjs_db_GetFileIdByPath(查引擎, 父.c_str());
        std::printf("父目录: ID=%d", 父ID);
        if (父ID >= 0) {
            std::printf(" 编号=%lld 路径=%s", static_cast<long long>(xjs_db_GetFileNumber(查引擎, 父ID)),
                        xjs_db_GetPath(查引擎, 父ID));
        } else {
            std::printf(" 路径=%s", 父.c_str());
        }
        std::printf("\n");
        // 再用通配符搜索验证"搜得到"，这是用户口径的最终标准
        xjs_result* 结果 = xjs_result_Create(查引擎);
        const char* 词 = 文件名.c_str();
        const int 指纹 = xjs_result_Query(结果, 词, 0, nullptr, FALSE);
        for (int 等 = 0; 等 < 3000 && 指纹 >= 0; ++等) {
            if (xjs_result_IsCompleted(结果, 指纹) == TRUE) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const int 命中 = 指纹 >= 0 ? xjs_result_GetCount(结果) : -1;
        std::printf("搜索 \"%s\": 指纹=%d 命中=%d\n", 词, 指纹, 命中);
        for (int i = 0; i < 命中 && i < 20 && 指纹 >= 0; ++i) {
            const int 命中ID = xjs_result_GetFileId(结果, i);
            std::printf("  [%d] ID=%d 路径=%s\n", i, 命中ID, xjs_db_GetPath(查引擎, 命中ID));
        }
        std::_Exit(0);
    }
    if (参数数 < 2) {
        std::printf("用法: xjs_idle_cpu_probe <db路径> [秒数]\n");
        return 1;
    }
    const std::string 库路径 = 窄参数转UTF8(参数[1]);
    const int 观测秒 = (参数数 >= 3) ? std::atoi(参数[2]) : 20;

    xjs_engine* 引擎 = xjs_Create();
    if (引擎 == nullptr) {
        std::printf("引擎创建失败\n");
        return 1;
    }
    std::printf("[1] 加载 %s ...\n", 库路径.c_str());
    int 码 = -1;
    try {
        码 = xjs_db_Load(引擎, 库路径.c_str(), FALSE);
    } catch (const std::exception& 异常) {
        std::printf("    Load 抛异常: %s\n", 异常.what());
        return 1;
    } catch (...) {
        std::printf("    Load 抛未知异常\n");
        return 1;
    }
    std::printf("    Load=%d 文件数=%lld\n", 码, static_cast<long long>(xjs_db_GetFileCount(引擎)));
    std::printf("[2] 启动同步 ...\n");
    // XJS_PROBE_NODRIVE=1：摘掉全部监控盘，只留消费线程空转 —— 隔离"纯轮询占用"
    if (std::getenv("XJS_PROBE_NODRIVE") != nullptr) {
        for (char 字母 : {'C', 'D', 'E', 'F'}) {
            xjs_sync_RemovePath(引擎, 字母);
        }
    }
    const BOOL 同步 = xjs_sync_Start(引擎);
    std::printf("    sync_Start=%d 监控盘=%s\n", 同步 ? 1 : 0, xjs_sync_GetMonitoredDrives(引擎));
    // 删除路径直测：XJS_PROBE_DELETE_BENCH=文件:100 / 目录:20；按 ID 直调更新器，绕开按路径查 ID 的走链成本。
    if (const char* 删除规格 = std::getenv("XJS_PROBE_DELETE_BENCH")) {
        运行删除基准(引擎, 删除规格);
        xjs_Destroy(引擎);
        return 0;
    }
    /* D-454：诊断开关 —— 强制开 C 盘自动同步 / 建一个「空词直读默认 500 万行」结果对象，
       复现宿主那条“同步变化 → 结果对象准备/完成文件变化”的开销。 */
    if (std::getenv("XJS_PROBE_DRIVE_C") != nullptr) {
        const BOOL 成 = xjs_sync_SetDriveAutoSync(引擎, "C:", TRUE);
        std::printf("    C盘同步=%d 活动盘=%s\n", 成 ? 1 : 0,
                    xjs_sync_GetActiveDrives(引擎) ? xjs_sync_GetActiveDrives(引擎) : "(空)");
    }
    xjs_result* 默认结果 = nullptr;
    if (std::getenv("XJS_PROBE_DEFAULT_RESULT") != nullptr) {
        默认结果 = xjs_result_Create(引擎);
        if (默认结果 != nullptr) {
            /* 与宿主同口径：订阅同步文件变化；XJS_PROBE_SORT 可指定排序字段（如“修改时间”），
               复现“排序键受影响 → 改库前摘行 / 改后重插”的结果对象开销。 */
            if (const char* 排序 = std::getenv("XJS_PROBE_SORT")) {
                xjs_result_SetSortField(默认结果, 排序, FALSE);
                std::printf("    默认结果排序=%s\n", xjs_result_GetSortField(默认结果));
            }
            xjs_result_SetSyncFileChange(默认结果, TRUE);
            const int 默认指纹 = xjs_result_Query(默认结果, "", 0, nullptr, FALSE);
            for (int 等 = 0; 等 < 6000 && 默认指纹 >= 0; ++等) {
                if (xjs_result_IsCompleted(默认结果, 默认指纹) == TRUE) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::printf("    默认结果: 指纹=%d 条数=%d 完成=%d\n", 默认指纹,
                        默认指纹 >= 0 ? xjs_result_GetCount(默认结果) : -1,
                        默认指纹 >= 0 ? int(xjs_result_IsCompleted(默认结果, 默认指纹)) : 0);
        }
    }
    if (std::getenv("XJS_PROBE_VERIFY_DELETE") != nullptr) {
        const std::string 保存路径 = 库路径 + ".after";
        int 次数 = std::atoi(std::getenv("XJS_PROBE_VERIFY_DELETE"));
        if (次数 < 1) 次数 = 1;
        if (次数 > 8) 次数 = 8;
        return 运行路径删除验证(引擎, 保存路径, 默认结果, 次数);
    }
    std::printf("[3] 空转 %d 秒后采样（待处理=%d）\n", 观测秒, xjs_sync_GetPendingCount(引擎));
    std::this_thread::sleep_for(std::chrono::seconds(观测秒));
    std::printf("    空转结束：待处理=%d\n", xjs_sync_GetPendingCount(引擎));
    // XJS_PROBE_WARM_CLEAR=1：首段空转只用来"热身"（目录编号索引惰性重建、盘符扫描等一次性
    // 成本），清空同步统计后再采样一个纯稳态窗口，避免一次性的 400ms 重建摊进平均值。
    if (std::getenv("XJS_PROBE_WARM_CLEAR") != nullptr) {
        int 窗口 = [] {
            const char* 值 = std::getenv("XJS_PROBE_WINDOW");
            return 值 != nullptr ? std::atoi(值) : 10;
        }();
        if (窗口 < 0) 窗口 = 0;
        if (窗口 > 3600) 窗口 = 3600;
        // ClearPerformanceText 拿不到写锁会静默不做事：间隔 50ms 清两次，第二次覆盖两次之间
        // 可能刚提交的事件；随后打印表头前 24 字节，让调用方一眼看出是否真的归零。
        xjs_sync_ClearPerformanceText(引擎);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        xjs_sync_ClearPerformanceText(引擎);
        const char* 统计文本 = xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT);
        std::string 表头 = 统计文本 != nullptr ? std::string(统计文本) : "(空)";
        const std::size_t 换行 = 表头.find_first_of("\r\n");
        if (换行 != std::string::npos) 表头.resize(换行);  // 只取第一行，避免按字节截断 UTF-8
        std::printf("[3b] 清空同步统计（表头：%s），稳态窗口 %d 秒（待处理=%d）\n",
                    表头.c_str(), 窗口, xjs_sync_GetPendingCount(引擎));
        std::this_thread::sleep_for(std::chrono::seconds(窗口));
        std::printf("    稳态窗口结束：待处理=%d\n", xjs_sync_GetPendingCount(引擎));
    }
    // D-228：同步过程中新建的文件到底搜不搜得到 —— 空转期结束后按词做一次通配符搜索，
    // 直接给出"命中数 + 路径"，把"进没进默认查询序/名字索引"这件事从推理变成事实。
    // XJS_PROBE_SEARCH=<词>（中文走 @<UTF-8文件>）
    if (const char* 搜索词原始 = std::getenv("XJS_PROBE_SEARCH")) {
        std::string 搜索词(搜索词原始);
        if (!搜索词.empty() && 搜索词.front() == '@') {
            FILE* 文件 = std::fopen(搜索词.c_str() + 1, "rb");
            if (文件 != nullptr) {
                std::string 内容;
                char 缓冲[4096];
                std::size_t 长度 = 0;
                while ((长度 = std::fread(缓冲, 1, sizeof(缓冲), 文件)) > 0) {
                    内容.append(缓冲, 长度);
                }
                std::fclose(文件);
                while (!内容.empty() && (内容.back() == '\n' || 内容.back() == '\r')) {
                    内容.pop_back();
                }
                搜索词 = 内容;
            }
        }
        xjs_result* 结果 = xjs_result_Create(引擎);
        const int 指纹 = 结果 != nullptr ? xjs_result_Query(结果, 搜索词.c_str(), 0, nullptr, FALSE) : -1;
        for (int 等 = 0; 等 < 3000 && 指纹 >= 0; ++等) {
            if (xjs_result_IsCompleted(结果, 指纹) == TRUE) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        const int 命中 = 指纹 >= 0 ? xjs_result_GetCount(结果) : -1;
        std::printf("[搜索] \"%s\" 指纹=%d 命中=%d 库内文件数=%lld\n", 搜索词.c_str(), 指纹, 命中,
                    static_cast<long long>(xjs_db_GetFileCount(引擎)));
        // 逐行核对：按 XJS_PROBE_VERIFY_PATH（@UTF-8 文件）给出的完整路径查库，看行到底在不在、
        // 行在但搜索不到 → 默认查询序/名字索引没更新；行不在 → 添加环节写漏了。
        if (const char* 核对原始 = std::getenv("XJS_PROBE_VERIFY_PATH")) {
            std::string 核对路径(核对原始);
            if (!核对路径.empty() && 核对路径.front() == '@') {
                FILE* 文件 = std::fopen(核对路径.c_str() + 1, "rb");
                if (文件 != nullptr) {
                    std::string 内容;
                    char 缓冲[4096];
                    std::size_t 长度 = 0;
                    while ((长度 = std::fread(缓冲, 1, sizeof(缓冲), 文件)) > 0) {
                        内容.append(缓冲, 长度);
                    }
                    std::fclose(文件);
                    while (!内容.empty() && (内容.back() == '\n' || 内容.back() == '\r')) {
                        内容.pop_back();
                    }
                    核对路径 = 内容;
                }
            }
            const int 核对ID = xjs_db_GetFileIdByPath(引擎, 核对路径.c_str());
            std::printf("[核对] 路径ID=%d 路径=%s\n", 核对ID, 核对路径.c_str());
            if (核对ID >= 0) {
                std::printf("[核对] 名=%s 库路径=%s\n", xjs_db_GetName(引擎, 核对ID),
                            xjs_db_GetPath(引擎, 核对ID));
            }
            // 默认列表（空词直读默认序）里有没有这一行：直接判定"默认查询序是否已归并"
            xjs_result* 全集 = xjs_result_Create(引擎);
            if (全集 != nullptr) {
                const int 全指纹 = xjs_result_Query(全集, "", 0, nullptr, FALSE);
                for (int 等 = 0; 等 < 3000 && 全指纹 >= 0; ++等) {
                    if (xjs_result_IsCompleted(全集, 全指纹) == TRUE) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                std::printf("[核对] 默认列表 指纹=%d 条数=%d\n", 全指纹,
                            全指纹 >= 0 ? xjs_result_GetCount(全集) : -1);
            }
        }
        for (int i = 0; i < 命中 && i < 20 && 指纹 >= 0; ++i) {
            const int 命中ID = xjs_result_GetFileId(结果, i);
            std::printf("  [%d] ID=%d 路径=%s\n", i, 命中ID, xjs_db_GetPath(引擎, 命中ID));
        }
        std::fflush(stdout);
    }

    // dbghelp 先初始化：线程入口与 RIP 都能立刻还原符号
    HANDLE 进程 = GetCurrentProcess();
    if (std::getenv("XJS_PROBE_NO_SAMPLE") != nullptr) {
        std::printf("[7] 同步性能统计：\n%s\n", xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT));
        std::fflush(stdout);
        std::_Exit(0);  // 诊断模式直接退出：绕过停止/销毁路径（该路径历史上会 0xC0000409）
    }
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    char 模块路径[MAX_PATH]{};
    GetModuleFileNameA(nullptr, 模块路径, MAX_PATH);
    std::string 目录(模块路径);
    const std::size_t 斜杠 = 目录.find_last_of("\\/");
    if (斜杠 != std::string::npos) {
        目录.resize(斜杠);
    }
    if (!SymInitialize(进程, 目录.c_str(), TRUE)) {  // 侵入式：枚举已加载模块并按 exe 目录找 PDB
        std::printf("    SymInitialize 失败 %lu\n", GetLastError());
    }
    SymRefreshModuleList(进程);

    // D-455：线程清单模式 —— 逐个打印本进程线程的入口符号与一次调用栈，
    // 用来认领"10Hz / 20Hz 空转线程"到底是谁（XJS_PROBE_LIST_THREADS=1）。
    if (std::getenv("XJS_PROBE_LIST_THREADS") != nullptr) {
        const auto 清单 = 枚举线程();
        std::printf("[线程清单] 共 %zu 个\n", 清单.size());
        for (const DWORD 编号 : 清单) {
            const unsigned long long 入口 = 取线程起始地址(编号);
            unsigned long long 偏移 = 0;
            std::string 模块;
            const std::string 名称 = 符号化(进程, 入口, 偏移, 模块);
            unsigned long long 用户 = 0;
            unsigned long long 内核 = 0;
            const unsigned long long CPU = 取线程CPU毫秒明细(编号, 用户, 内核);
            std::printf("\n[tid=%lu] CPU累计=%llums 入口=%s!%s+0x%llX\n", 编号, CPU, 模块.c_str(),
                        名称.c_str(), 偏移);
            if (编号 == GetCurrentThreadId()) {
                std::printf("    (当前线程：挂起自身会死锁，跳过调用栈)\n");
            } else {
                打印调用栈(进程, 编号);
            }
        }
        std::fflush(stdout);
        xjs_sync_AllStop(引擎, FALSE);
        xjs_Destroy(引擎);
        std::_Exit(0);
    }

    // 阶段 1：2 秒窗口内按线程 CPU 增量找出最热的线程
    auto 首轮 = 枚举线程();
    std::map<DWORD, unsigned long long> 起点;
    for (DWORD 编号 : 首轮) {
        起点[编号] = 取线程CPU毫秒(编号);
    }
    std::this_thread::sleep_for(std::chrono::seconds(2));
    struct 线程用量 {
        DWORD 编号;
        unsigned long long 增量;
        unsigned long long 用户;
        unsigned long long 内核;
    };
    std::vector<线程用量> 用量;
    for (DWORD 编号 : 首轮) {
        unsigned long long 用户 = 0;
        unsigned long long 内核 = 0;
        const unsigned long long 现在 = 取线程CPU毫秒明细(编号, 用户, 内核);
        用量.push_back({编号, 现在 - 起点[编号], 用户, 内核});
    }
    std::sort(用量.begin(), 用量.end(), [](const auto& 甲, const auto& 乙) { return 甲.增量 > 乙.增量; });
    std::printf("[4] 2 秒内线程 CPU 增量（前 6）：\n");
    for (std::size_t i = 0; i < 用量.size() && i < 6; ++i) {
        const unsigned long long 入口 = 取线程起始地址(用量[i].编号);
        unsigned long long 偏移 = 0;
        std::string 模块;
        const std::string 名称 = 符号化(进程, 入口, 偏移, 模块);
        std::printf("    tid=%lu  cpu=%llums（用户 %llums / 内核 %llums）  入口=%s!%s+0x%llX\n",
                    用量[i].编号, 用量[i].增量, 用量[i].用户, 用量[i].内核,
                    模块.c_str(), 名称.c_str(), 偏移);
    }
    if (用量.empty() || 用量.front().增量 < 100) {
        std::printf("    没有明显热点线程（<100ms/2s）\n");
        std::printf("[7] 同步性能统计：\n%s\n", xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT));
        xjs_sync_AllStop(引擎, FALSE);
        xjs_Destroy(引擎);
        return 0;
    }
    const DWORD 热点 = 用量.front().编号;

    // 阶段 2：对热点线程采样 200 次 RIP，统计函数直方图
    std::map<std::string, int> 直方图;
    std::map<std::string, unsigned long long> 首地址;
    for (int 样本 = 0; 样本 < 400; ++样本) {
        HANDLE 句柄 = OpenThread(k线程上下文权限, FALSE, 热点);
        if (句柄 != nullptr) {
            CONTEXT 上下文{};
            上下文.ContextFlags = CONTEXT_CONTROL;
            SuspendThread(句柄);
            if (GetThreadContext(句柄, &上下文)) {
                unsigned long long 偏移 = 0;
                std::string 模块;
                const std::string 名称 = 符号化(进程, 上下文.Rip, 偏移, 模块);
                const std::string 键 = 模块 + "!" + 名称 + "+0x0";
                char 键文本[512];
                std::snprintf(键文本, sizeof(键文本), "%s!%s+0x%llX", 模块.c_str(), 名称.c_str(), 偏移);
                ++直方图[键文本];
                首地址[键文本] = 上下文.Rip;
            }
            ResumeThread(句柄);
            CloseHandle(句柄);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::vector<std::pair<std::string, int>> 排序(直方图.begin(), 直方图.end());
    std::sort(排序.begin(), 排序.end(), [](const auto& 甲, const auto& 乙) { return 甲.second > 乙.second; });
    std::printf("[5] 热点 tid=%lu 的 RIP 直方图（前 12 / 400 样本）：\n", 热点);
    for (std::size_t i = 0; i < 排序.size() && i < 12; ++i) {
        std::printf("    %4d  %s\n", 排序[i].second, 排序[i].first.c_str());
    }
    if (std::getenv("XJS_PROBE_NO_STACK") == nullptr) {
        std::printf("[6] 热点线程调用栈：\n");
        打印调用栈(进程, 热点);
    }
    std::printf("[7] 同步性能统计：\n%s\n", xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT));

    SymCleanup(进程);
    xjs_sync_AllStop(引擎, FALSE);
    xjs_Destroy(引擎);
    return 0;
}
