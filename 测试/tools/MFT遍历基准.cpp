// 测试/tools/MFT遍历基准.cpp
// 独立基准：直接调用引擎 MFT 原版库 MFT遍历::枚举NTFS的MFT，遍历本机所有 NTFS 盘。
//
// 目的：给 MFT 遍历速度优化提供可重复的基线。回调内只做文件/目录计数，
// 不做建库/索引/UTF-8 转换，避免把下游成本混进来。
// 默认参数与生产 平台/Windows/卷MFT_Windows.cpp 的 MFT卷::枚举 对齐：
//   流式 64MB、4 个在飞读、跳过已删除/空闲记录、无缓冲直读。
//
// 用法（需要管理员；项目内 CMake 目标已带 requireAdministrator 清单）：
//   xjs_mft_bench [选项]
//   --passes N          每卷重复 N 轮，默认 1
//   --whole             整卷 MFT 一次读入内存（默认流式）
//   --buffered          关闭 FILE_FLAG_NO_BUFFERING 直读
//   --no-skip-free      不按 $MFT $BITMAP 跳过空闲记录段
//   --no-skip-deleted   不跳过已删除记录
//   --no-file-ext-names 不把扩展记录的文件名合并回基记录（含目录）
//   --no-dir-ext-names  不把没有可用主名的目录扩展名合并回基记录
//   --no-file-ext-size  不把扩展记录里的 $DATA 大小合并回基记录
//   --inflight N        顺序读在飞数，默认 4
//   --buffer-mb N       流式缓冲 MB，默认 64
//   --volume C,D        只跑指定盘（逗号分隔，可写 C: / C:\）
//   --help              显示帮助
#include "mft遍历.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace {

// 统一走窄输出（源文件 /utf-8，控制台 CP65001）：避免 wprintf/printf 混用导致流方向错乱。
std::string 宽转UTF8(const std::wstring& 值) {
    if (值.empty()) {
        return {};
    }
    const int 需要 = ::WideCharToMultiByte(CP_UTF8, 0, 值.c_str(), static_cast<int>(值.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (需要 <= 0) {
        return {};
    }
    std::string 输出(static_cast<std::size_t>(需要), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 值.c_str(), static_cast<int>(值.size()), 输出.data(), 需要,
                          nullptr, nullptr);
    return 输出;
}

struct 卷信息 {
    wchar_t 字母 = 0;
    std::wstring 根;    // 盘根，如 C:\（注意注释末尾不能留反斜杠）
    std::wstring 卷标;
};

struct 运行选项 {
    int 轮数 = 1;
    bool 整卷读入 = false;
    bool 无缓冲 = true;
    bool 跳空闲 = true;
    bool 跳删除 = true;
    bool 合并文件扩展名 = true;
    bool 合并目录扩展名 = true;
    bool 合并扩展数据大小 = true;
    int 在飞 = 4;
    unsigned 缓冲MB = 64;
    std::wstring 指定卷;  // 空 = 全部 NTFS 盘
    std::wstring 输出文件;
};

// 回调只做计数：有效主记录再分文件/目录；扩展记录和已删除记录单独计数，便于对账。
struct 记录计数 {
    std::uint64_t 访问 = 0;
    std::uint64_t 有效 = 0;
    std::uint64_t 文件 = 0;
    std::uint64_t 目录 = 0;
    std::uint64_t 扩展 = 0;
    std::uint64_t 已删除 = 0;
    std::uint64_t 其他 = 0;
};

bool __declspec(noinline) __stdcall 计数回调(void* 上下文, const MFT遍历::记录信息& 信息,
                                             int, int) {
    auto* 计数 = static_cast<记录计数*>(上下文);
    ++计数->访问;
    if (!信息.在用) {
        ++计数->已删除;
        return true;
    }
    if (信息.是扩展记录) {
        ++计数->扩展;
        return true;
    }
    if (!信息.有效记录) {
        ++计数->其他;
    }
    ++计数->有效;
    if (信息.是目录) {
        ++计数->目录;
    } else {
        ++计数->文件;
    }
    return true;
}

bool 进程已提权() {
    HANDLE 令牌 = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &令牌) == 0) {
        return false;
    }
    TOKEN_ELEVATION 提升{};
    DWORD 返回长 = 0;
    const bool 已提升 =
        ::GetTokenInformation(令牌, TokenElevation, &提升, sizeof(提升), &返回长) != 0 &&
        提升.TokenIsElevated != 0;
    ::CloseHandle(令牌);
    return 已提升;
}

bool 含指定卷(const std::wstring& 指定, wchar_t 字母) {
    if (指定.empty()) {
        return true;
    }
    for (const wchar_t 字符 : 指定) {
        if (std::towupper(字符) == 字母) {
            return true;
        }
    }
    return false;
}

// 只列可读的本地 NTFS 卷；网络盘/光驱不适用 $MFT 直读。
std::vector<卷信息> 枚举NTFS卷(const std::wstring& 指定卷) {
    std::vector<卷信息> 卷列表;
    for (wchar_t 字母 = L'A'; 字母 <= L'Z'; ++字母) {
        if (!含指定卷(指定卷, 字母)) {
            continue;
        }
        std::wstring 根(1, 字母);
        根 += L":\\";
        const DWORD 类型 = ::GetDriveTypeW(根.c_str());
        if (类型 != DRIVE_FIXED && 类型 != DRIVE_REMOVABLE && 类型 != DRIVE_RAMDISK) {
            continue;
        }

        WCHAR 卷标[MAX_PATH]{};
        WCHAR 文件系统[64]{};
        if (::GetVolumeInformationW(根.c_str(), 卷标, static_cast<DWORD>(std::size(卷标)), nullptr,
                                    nullptr, nullptr, 文件系统,
                                    static_cast<DWORD>(std::size(文件系统))) == 0) {
            continue;
        }
        if (_wcsicmp(文件系统, L"NTFS") != 0) {
            continue;
        }
        卷信息 信息;
        信息.字母 = 字母;
        信息.根 = 根;
        信息.卷标 = 卷标;
        卷列表.push_back(std::move(信息));
    }
    return 卷列表;
}

void 打印帮助() {
    std::printf(
        "MFT 遍历基准（需要管理员）\n"
        "  xjs_mft_bench [--passes N] [--whole] [--buffered] [--no-skip-free]\n"
        "                [--no-skip-deleted] [--no-file-ext-names] [--no-dir-ext-names]\n"
        "                [--no-file-ext-size] [--inflight N] [--buffer-mb N] [--out 结果.txt]\n"
        "                [--volume C,D] [--help]\n");
}

bool 解析整数(const std::wstring& 文本, int 下限, int 上限, int& 输出) {
    if (文本.empty()) {
        return false;
    }
    wchar_t* 结束 = nullptr;
    const long 值 = std::wcstol(文本.c_str(), &结束, 10);
    if (结束 == 文本.c_str() || *结束 != L'\0' || 值 < 下限 || 值 > 上限) {
        return false;
    }
    输出 = static_cast<int>(值);
    return true;
}

bool 解析参数(int argc, wchar_t** argv, 运行选项& 选项) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring 参数 = argv[i];
        if (参数 == L"--help" || 参数 == L"-h") {
            打印帮助();
            std::exit(0);
        } else if (参数 == L"--whole") {
            选项.整卷读入 = true;
        } else if (参数 == L"--buffered") {
            选项.无缓冲 = false;
        } else if (参数 == L"--no-skip-free") {
            选项.跳空闲 = false;
        } else if (参数 == L"--no-skip-deleted") {
            选项.跳删除 = false;
        } else if (参数 == L"--no-file-ext-names") {
            选项.合并文件扩展名 = false;
        } else if (参数 == L"--no-dir-ext-names") {
            选项.合并目录扩展名 = false;
        } else if (参数 == L"--no-file-ext-size") {
            选项.合并扩展数据大小 = false;
        } else if (参数 == L"--passes" || 参数 == L"--inflight" || 参数 == L"--buffer-mb" ||
                   参数 == L"--volume" || 参数 == L"--out") {
            if (i + 1 >= argc) {
                std::printf("[失败] %s 缺少参数值\n", 宽转UTF8(std::wstring(argv[i])).c_str());
                return false;
            }
            const std::wstring 值 = argv[++i];
            if (参数 == L"--out") {
                选项.输出文件 = 值;
            } else if (参数 == L"--volume") {
                for (const wchar_t 字符 : 值) {
                    if (std::iswalpha(字符)) {
                        选项.指定卷.push_back(static_cast<wchar_t>(std::towupper(字符)));
                    }
                }
                if (选项.指定卷.empty()) {
                    std::printf("[失败] --volume 没有有效盘符\n");
                    return false;
                }
            } else if (参数 == L"--passes") {
                if (!解析整数(值, 1, 100, 选项.轮数)) {
                    std::printf("[失败] --passes 需为 1..100\n");
                    return false;
                }
            } else if (参数 == L"--inflight") {
                if (!解析整数(值, 1, 64, 选项.在飞)) {
                    std::printf("[失败] --inflight 需为 1..64\n");
                    return false;
                }
            } else {
                int 缓冲MB = 0;
                if (!解析整数(值, 1, 4096, 缓冲MB)) {
                    std::printf("[失败] --buffer-mb 需为 1..4096\n");
                    return false;
                }
                选项.缓冲MB = static_cast<unsigned>(缓冲MB);
            }
        } else {
            std::printf("[失败] 未知参数：%s\n", 宽转UTF8(参数).c_str());
            打印帮助();
            return false;
        }
    }
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);

    运行选项 选项;
    if (!解析参数(argc, argv, 选项)) {
        return 1;
    }
    if (!选项.输出文件.empty()) {
        FILE* 文件 = nullptr;
        if (_wfreopen_s(&文件, 选项.输出文件.c_str(), L"w", stdout) != 0) {
            std::printf("[失败] 无法写输出文件\n");
            return 1;
        }
    }
    if (!进程已提权()) {
        std::printf("[警告] 当前进程未提权，直接读卷很可能返回 Access denied；请用管理员运行。\n");
    }

    const auto 卷列表 = 枚举NTFS卷(选项.指定卷);
    if (卷列表.empty()) {
        std::printf("[失败] 没有找到可用的本地 NTFS 卷。\n");
        return 2;
    }

    std::printf("[环境] 已提权=%s 卷数=%llu 轮数=%d 模式=%s 在飞=%d 缓冲=%uMB 无缓冲=%s "
                "跳空闲=%s 跳删除=%s 合并文件扩展名=%s 合并目录扩展名=%s 合并扩展大小=%s\n",
                进程已提权() ? "是" : "否",
                static_cast<unsigned long long>(卷列表.size()), 选项.轮数,
                选项.整卷读入 ? "整卷读入" : "流式", 选项.在飞, 选项.缓冲MB,
                选项.无缓冲 ? "是" : "否", 选项.跳空闲 ? "是" : "否",
                选项.跳删除 ? "是" : "否", 选项.合并文件扩展名 ? "是" : "否",
                选项.合并目录扩展名 ? "是" : "否", 选项.合并扩展数据大小 ? "是" : "否");

    double 总秒 = 0.0;
    std::uint64_t 总记录 = 0;
    std::uint64_t 总容量 = 0;
    std::uint64_t 总有效 = 0;
    std::uint64_t 总文件 = 0;
    std::uint64_t 总目录 = 0;
    std::uint64_t 总访问 = 0;
    std::uint64_t 总扩展 = 0;
    std::uint64_t 总删除 = 0;
    std::size_t 成功轮次 = 0;
    std::size_t 失败轮次 = 0;

    for (const 卷信息& 卷 : 卷列表) {
        std::printf("\n[卷 %s] %s\n", 宽转UTF8(卷.根).c_str(),
                    卷.卷标.empty() ? "(无卷标)" : 宽转UTF8(卷.卷标).c_str());
        std::printf("       开始遍历...\n");
        std::fflush(stdout);

        for (int 轮 = 1; 轮 <= 选项.轮数; ++轮) {
            MFT遍历::枚举选项 枚举;
            枚举.整表载入内存 = 选项.整卷读入;
            枚举.跳过已删除 = 选项.跳删除;
            枚举.跳过空闲段 = 选项.跳空闲;
            枚举.在飞读取数 = 选项.在飞;
            枚举.流缓冲字节 = 选项.缓冲MB * 1024u * 1024u;
            枚举.无缓冲读 = 选项.无缓冲;
            枚举.包含数据运行 = false;
            枚举.合并扩展文件名 = 选项.合并文件扩展名;
            枚举.合并扩展目录名 = 选项.合并目录扩展名;
            枚举.合并扩展数据大小 = 选项.合并扩展数据大小;
            枚举.捕获原始记录 = false;

            MFT遍历::枚举选项::枚举统计 统计{};
            枚举.统计 = &统计;
            记录计数 计数{};

            IO_COUNTERS 读前{};
            ::GetProcessIoCounters(::GetCurrentProcess(), &读前);
            const auto 开始 = std::chrono::steady_clock::now();
            const bool 成功 =
                MFT遍历::枚举NTFS的MFT(卷.字母, &计数, &计数回调, 枚举);
            const auto 结束 = std::chrono::steady_clock::now();
            IO_COUNTERS 读后{};
            ::GetProcessIoCounters(::GetCurrentProcess(), &读后);
            const std::uint64_t 读次数 = 读后.ReadOperationCount - 读前.ReadOperationCount;
            const std::uint64_t 读字节 = 读后.ReadTransferCount - 读前.ReadTransferCount;
            const double 秒 =
                std::chrono::duration_cast<std::chrono::microseconds>(结束 - 开始).count() /
                1000000.0;

            总秒 += 秒;
            总记录 += 统计.记录总数;
            总容量 += 统计.记录容量;
            总有效 += 计数.有效;
            总文件 += 计数.文件;
            总目录 += 计数.目录;
            总访问 += 计数.访问;
            总扩展 += 计数.扩展;
            总删除 += 计数.已删除;
            if (成功) {
                ++成功轮次;
            } else {
                ++失败轮次;
            }

            const double 记录吞吐 =
                秒 > 0.0 ? static_cast<double>(统计.记录总数) / 秒 : 0.0;
            const double 容量吞吐 =
                秒 > 0.0 ? static_cast<double>(统计.记录容量) / 秒 : 0.0;

            std::printf(
                "  [%s 第%d轮] %.3f s  记录=%llu  容量=%llu  吞吐=%.0f 条/s (容量 %.0f 条/s)\n"
                "             访问=%llu  有效=%llu  文件=%llu  目录=%llu  扩展=%llu  删除=%llu  "
                "其他=%llu\n"
                "             跳过空闲=%llu (段=%llu)  跳过删除=%llu  读失败=%llu  USA失败=%llu  "
                "解析失败=%llu  回调中止=%llu  位图失败=%llu\n"
                "             属性列表失败=%llu 属性列表无效=%llu 受影响记录=%llu  "
                "扩展读失败=%llu 扩展USA失败=%llu 扩展签名失败=%llu 扩展属性未找到=%llu 无效扩展引用=%llu\n"
                "             IO读次数=%llu  IO读字节=%.1f MB\n",
                成功 ? "成功" : "失败", 轮, 秒,
                static_cast<unsigned long long>(统计.记录总数),
                static_cast<unsigned long long>(统计.记录容量), 记录吞吐, 容量吞吐,
                static_cast<unsigned long long>(计数.访问),
                static_cast<unsigned long long>(计数.有效),
                static_cast<unsigned long long>(计数.文件),
                static_cast<unsigned long long>(计数.目录),
                static_cast<unsigned long long>(计数.扩展),
                static_cast<unsigned long long>(计数.已删除),
                static_cast<unsigned long long>(计数.其他),
                static_cast<unsigned long long>(统计.空闲记录跳过),
                static_cast<unsigned long long>(统计.空闲段数量),
                static_cast<unsigned long long>(统计.已删除跳过),
                static_cast<unsigned long long>(统计.读取失败块),
                static_cast<unsigned long long>(统计.修复失败数),
                static_cast<unsigned long long>(统计.解析失败数),
                static_cast<unsigned long long>(统计.回调中止数),
                static_cast<unsigned long long>(统计.位图读取失败),
                static_cast<unsigned long long>(统计.属性列表读取失败),
                static_cast<unsigned long long>(统计.属性列表无效),
                static_cast<unsigned long long>(统计.属性列表失败记录数),
                static_cast<unsigned long long>(统计.扩展读取失败),
                static_cast<unsigned long long>(统计.扩展修复失败),
                static_cast<unsigned long long>(统计.扩展签名无效),
                static_cast<unsigned long long>(统计.扩展属性缺失),
                static_cast<unsigned long long>(统计.无效扩展引用),
                static_cast<unsigned long long>(读次数),
                static_cast<double>(读字节) / (1024.0 * 1024.0));

            if (!成功) {
                std::printf("             库统计：%s\n",
                            宽转UTF8(MFT遍历::取最近枚举统计文本()).c_str());
            }
            std::fflush(stdout);
        }
    }

    const double 平均记录吞吐 = 总秒 > 0.0 ? static_cast<double>(总记录) / 总秒 : 0.0;
    const double 平均容量吞吐 = 总秒 > 0.0 ? static_cast<double>(总容量) / 总秒 : 0.0;
    std::printf(
        "\n[总计] 卷=%llu 成功轮次=%llu 失败轮次=%llu 总耗时=%.3f s  总记录=%llu  总容量=%llu\n"
        "        访问=%llu  有效=%llu  文件=%llu  目录=%llu  扩展=%llu  删除=%llu\n"
        "        合计吞吐=%.0f 条/s (容量 %.0f 条/s)\n",
        static_cast<unsigned long long>(卷列表.size()),
        static_cast<unsigned long long>(成功轮次),
        static_cast<unsigned long long>(失败轮次), 总秒,
        static_cast<unsigned long long>(总记录), static_cast<unsigned long long>(总容量),
        static_cast<unsigned long long>(总访问), static_cast<unsigned long long>(总有效),
        static_cast<unsigned long long>(总文件), static_cast<unsigned long long>(总目录),
        static_cast<unsigned long long>(总扩展), static_cast<unsigned long long>(总删除),
        平均记录吞吐, 平均容量吞吐);

    PROCESS_MEMORY_COUNTERS_EX 内存{};
    if (::GetProcessMemoryInfo(::GetCurrentProcess(),
                               reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&内存),
                               static_cast<DWORD>(sizeof(内存))) != 0) {
        std::printf("[内存] 峰值工作集=%.1f MB  结束工作集=%.1f MB  峰值私有=%.1f MB\n",
                    static_cast<double>(内存.PeakWorkingSetSize) / (1024.0 * 1024.0),
                    static_cast<double>(内存.WorkingSetSize) / (1024.0 * 1024.0),
                    static_cast<double>(内存.PeakPagefileUsage) / (1024.0 * 1024.0));
    }
    return 失败轮次 == 0 ? 0 : 3;
}
