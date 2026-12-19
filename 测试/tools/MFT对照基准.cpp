// 测试/tools/MFT对照基准.cpp
// 独立对照基准：直接使用外部对照实现里的 ws::ntfs::MftReader，
// 按与 xjs_mft_bench 相同的口径统计文件/目录数量、耗时和内存。
//
// 约束：
//   - 只读卷，不写入、不建索引、不转换 UTF-8；
//   - 单线程顺序遍历；readsInFlight 只是同一线程上的重叠 I/O 槽位，不是线程池；
//   - 默认参数用对照实现的出厂值：4 MB 块、4 路读、跳空闲记录段；
//   - 每卷每轮重新打开 MftReader，计时包含打开卷、定位 MFT、读位图与遍历解析。
//
// 用法（需要管理员；项目内 CMake 目标已带 requireAdministrator 清单）：
//   xjs_mft_compare_bench [选项]
//   --passes N          每卷重复 N 轮，默认 1
//   --inflight N        顺序读在飞数，默认 4（实现内部最小 2）
//   --no-skip-free      不按 $MFT 的 $BITMAP 跳过空闲记录段
//   --volume C,D        只跑指定盘（逗号分隔，可写 C: / C:\）
//   --help              显示帮助
#include "Ntfs.h"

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
    std::wstring 根;  // 盘根，例如 C 盘的 C:
    std::wstring 卷标;
};

struct 运行选项 {
    int 轮数 = 1;
    int 在飞 = 4;
    bool 跳空闲 = true;
    std::wstring 指定卷;
    std::wstring 输出文件;  // 可选：把结果同时落到 UTF-8 文件，便于提权进程回收输出
};

// 与 xjs_mft_bench 的计数回调保持同一口径：
// 有效主记录 = inUse && baseRecord == 0，再按 directory 分文件/目录。
struct 记录计数 {
    std::uint64_t 访问 = 0;
    std::uint64_t 有效 = 0;
    std::uint64_t 文件 = 0;
    std::uint64_t 目录 = 0;
    std::uint64_t 扩展 = 0;
    std::uint64_t 已删除 = 0;
    std::uint64_t 解析失败 = 0;
};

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
        "MFT 对照基准（需要管理员）\n"
        "  xjs_mft_compare_bench [--passes N] [--inflight N] [--no-skip-free]\n"
        "                        [--volume C,D] [--out 结果文件] [--help]\n");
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
        } else if (参数 == L"--no-skip-free") {
            选项.跳空闲 = false;
        } else if (参数 == L"--passes" || 参数 == L"--inflight" || 参数 == L"--volume" ||
                   参数 == L"--out") {
            if (i + 1 >= argc) {
                std::printf("[失败] %s 缺少参数值\n", 宽转UTF8(std::wstring(argv[i])).c_str());
                return false;
            }
            const std::wstring 值 = argv[++i];
            if (参数 == L"--volume") {
                for (const wchar_t 字符 : 值) {
                    if (std::iswalpha(字符)) {
                        选项.指定卷.push_back(static_cast<wchar_t>(std::towupper(字符)));
                    }
                }
                if (选项.指定卷.empty()) {
                    std::printf("[失败] --volume 没有有效盘符\n");
                    return false;
                }
            } else if (参数 == L"--out") {
                if (值.empty()) {
                    std::printf("[失败] --out 不能为空\n");
                    return false;
                }
                选项.输出文件 = 值;
            } else if (参数 == L"--passes") {
                if (!解析整数(值, 1, 100, 选项.轮数)) {
                    std::printf("[失败] --passes 需为 1..100\n");
                    return false;
                }
            } else {
                if (!解析整数(值, 2, 64, 选项.在飞)) {
                    std::printf("[失败] --inflight 需为 2..64\n");
                    return false;
                }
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
            std::printf("[失败] 无法写入结果文件：%s\n", 宽转UTF8(选项.输出文件).c_str());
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

    std::printf("[环境] 已提权=%s 卷数=%llu 轮数=%d 模式=流式 在飞=%d 块=4MB 无缓冲=是 "
                "跳空闲=%s 跳删除=否\n",
                进程已提权() ? "是" : "否",
                static_cast<unsigned long long>(卷列表.size()), 选项.轮数, 选项.在飞,
                选项.跳空闲 ? "是" : "否");

    double 总秒 = 0.0;
    std::uint64_t 总记录 = 0;
    std::uint64_t 总容量 = 0;
    std::uint64_t 总有效 = 0;
    std::uint64_t 总文件 = 0;
    std::uint64_t 总目录 = 0;
    std::uint64_t 总访问 = 0;
    std::uint64_t 总扩展 = 0;
    std::uint64_t 总删除 = 0;
    std::uint64_t 总解析失败 = 0;
    std::size_t 成功轮次 = 0;
    std::size_t 失败轮次 = 0;

    for (const 卷信息& 卷 : 卷列表) {
        std::printf("\n[卷 %s] %s\n", 宽转UTF8(卷.根).c_str(),
                    卷.卷标.empty() ? "(无卷标)" : 宽转UTF8(卷.卷标).c_str());
        std::printf("       开始遍历...\n");
        std::fflush(stdout);

        for (int 轮 = 1; 轮 <= 选项.轮数; ++轮) {
            ws::ntfs::ReadOptions 读选项;
            读选项.readsInFlight = 选项.在飞;
            读选项.skipFree = 选项.跳空闲;

            ws::ntfs::MftReader 读取器(std::wstring(1, 卷.字母) + L":", 读选项);
            if (!读取器.valid()) {
                std::printf("  [失败 第%d轮] 打开 MFT 失败：%s\n", 轮,
                            宽转UTF8(读取器.error()).c_str());
                ++失败轮次;
                continue;
            }

            记录计数 计数;
            ws::ntfs::FileRecord 记录;
            IO_COUNTERS 读前{};
            ::GetProcessIoCounters(::GetCurrentProcess(), &读前);
            const auto 开始 = std::chrono::steady_clock::now();
            while (读取器.next()) {
                for (std::size_t i = 0; i < 读取器.blockRecords(); ++i) {
                    ++计数.访问;
                    if (!读取器.parse(i, 记录)) {
                        ++计数.解析失败;
                        continue;
                    }
                    if (!记录.inUse) {
                        ++计数.已删除;
                        continue;
                    }
                    if (记录.baseRecord != 0) {
                        ++计数.扩展;
                        continue;
                    }
                    ++计数.有效;
                    if (记录.directory) {
                        ++计数.目录;
                    } else {
                        ++计数.文件;
                    }
                }
            }
            const auto 结束 = std::chrono::steady_clock::now();
            IO_COUNTERS 读后{};
            ::GetProcessIoCounters(::GetCurrentProcess(), &读后);
            const std::uint64_t 读次数 = 读后.ReadOperationCount - 读前.ReadOperationCount;
            const std::uint64_t 读字节 = 读后.ReadTransferCount - 读前.ReadTransferCount;
            const double 秒 =
                std::chrono::duration_cast<std::chrono::microseconds>(结束 - 开始).count() /
                1000000.0;

            const std::uint64_t 记录容量 = 读取器.recordCount();
            const std::uint64_t 跳过记录 = 读取器.geometry().recordSize == 0
                                                ? 0
                                                : 读取器.bytesSkipped() / 读取器.geometry().recordSize;
            const std::uint64_t 已读记录 = 计数.访问;
            const std::uint64_t 记录总数 = 已读记录;
            const double 记录吞吐 = 秒 > 0.0 ? static_cast<double>(记录总数) / 秒 : 0.0;

            总秒 += 秒;
            总记录 += 记录总数;
            总容量 += 记录容量;
            总有效 += 计数.有效;
            总文件 += 计数.文件;
            总目录 += 计数.目录;
            总访问 += 计数.访问;
            总扩展 += 计数.扩展;
            总删除 += 计数.已删除;
            总解析失败 += 计数.解析失败;
            if (读取器.valid()) {
                ++成功轮次;
            } else {
                ++失败轮次;
            }

            std::printf(
                "  [%s 第%d轮] %.3f s  访问=%llu  容量=%llu  吞吐=%.0f 条/s\n"
                "             有效=%llu  文件=%llu  目录=%llu  扩展=%llu  删除=%llu  解析失败=%llu\n"
                "             跳过空闲=%llu (约 %llu 条)  MFT=%.1f MB  区段=%llu  位图记录=%u  "
                "位图字节=%llu\n"
                "             位图说明=%s\n"
                "             IO读次数=%llu  IO读字节=%.1f MB\n",
                读取器.valid() ? "成功" : "失败", 轮, 秒,
                static_cast<unsigned long long>(记录总数),
                static_cast<unsigned long long>(记录容量), 记录吞吐,
                static_cast<unsigned long long>(计数.有效),
                static_cast<unsigned long long>(计数.文件),
                static_cast<unsigned long long>(计数.目录),
                static_cast<unsigned long long>(计数.扩展),
                static_cast<unsigned long long>(计数.已删除),
                static_cast<unsigned long long>(计数.解析失败),
                static_cast<unsigned long long>(读取器.bytesSkipped()),
                static_cast<unsigned long long>(跳过记录),
                static_cast<double>(读取器.bytes()) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(读取器.extentCount()),
                static_cast<unsigned>(读取器.bitmapRecord()),
                static_cast<unsigned long long>(读取器.bitmap().size()),
                宽转UTF8(读取器.bitmapNote()).c_str(),
                static_cast<unsigned long long>(读次数),
                static_cast<double>(读字节) / (1024.0 * 1024.0));
            if (!读取器.bitmap().empty()) {
                const auto& 位图 = 读取器.bitmap();
                auto 字节 = [](std::byte 值) { return std::to_integer<unsigned>(值); };
                std::printf("             位图头=%02X %02X %02X %02X %02X %02X %02X %02X  位图尾=%02X %02X %02X %02X\n",
                            字节(位图[0]), 字节(位图[1]), 字节(位图[2]), 字节(位图[3]),
                            字节(位图[4]), 字节(位图[5]), 字节(位图[6]), 字节(位图[7]),
                            字节(位图[位图.size() - 4]), 字节(位图[位图.size() - 3]),
                            字节(位图[位图.size() - 2]), 字节(位图[位图.size() - 1]));
            }
            if (!读取器.valid()) {
                std::printf("             读取错误：%s\n", 宽转UTF8(读取器.error()).c_str());
            }
            std::fflush(stdout);
        }
    }

    const double 平均记录吞吐 = 总秒 > 0.0 ? static_cast<double>(总记录) / 总秒 : 0.0;
    std::printf(
        "\n[总计] 卷=%llu 成功轮次=%llu 失败轮次=%llu 总耗时=%.3f s  总记录=%llu  总容量=%llu\n"
        "        访问=%llu  有效=%llu  文件=%llu  目录=%llu  扩展=%llu  删除=%llu  解析失败=%llu\n"
        "        合计吞吐=%.0f 条/s\n",
        static_cast<unsigned long long>(卷列表.size()),
        static_cast<unsigned long long>(成功轮次),
        static_cast<unsigned long long>(失败轮次), 总秒,
        static_cast<unsigned long long>(总记录), static_cast<unsigned long long>(总容量),
        static_cast<unsigned long long>(总访问), static_cast<unsigned long long>(总有效),
        static_cast<unsigned long long>(总文件), static_cast<unsigned long long>(总目录),
        static_cast<unsigned long long>(总扩展), static_cast<unsigned long long>(总删除),
        static_cast<unsigned long long>(总解析失败), 平均记录吞吐);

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
