// 测试/tools/MFT扩展名合并核对.cpp
// 仅用于真盘核对：比较「基记录合并扩展文件名」与「不合并文件扩展名、由顺序流自行归并」
// 两种模式产出的逻辑名称/大小/目录标志是否完全一致。
//
// 注意：本工具比较的是 MFT 回调层的逻辑结果，不建索引、不落盘到被测卷。
// 用法（管理员）：
//   xjs_mft_name_check --volume E,F [--out 结果.txt]
#include "mft遍历.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

constexpr std::uint64_t 记录号掩码 = 0x0000FFFFFFFFFFFFull;

std::string 宽转UTF8(const std::wstring& 值) {
    if (值.empty()) return {};
    const int 需要 = ::WideCharToMultiByte(CP_UTF8, 0, 值.c_str(), static_cast<int>(值.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (需要 <= 0) return {};
    std::string 输出(static_cast<std::size_t>(需要), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 值.c_str(), static_cast<int>(值.size()), 输出.data(), 需要,
                          nullptr, nullptr);
    return 输出;
}

std::uint64_t 混入(std::uint64_t 哈希, std::uint64_t 值) {
    哈希 ^= 值;
    哈希 *= 1099511628211ull;
    return 哈希;
}

// 名称键 = 基记录号 + 父引用 + 命名空间 + UTF-16 名称。
// 用集合去重，专门消除「基记录合并出的扩展名」与「扩展记录自己回调」的重复项。
std::uint64_t 名称哈希(const MFT遍历::文件名信息& 名项, std::uint64_t 基记录号) {
    std::uint64_t 哈希 = 1469598103934665603ull;
    哈希 = 混入(哈希, 基记录号);
    哈希 = 混入(哈希, 名项.父目录引用);
    哈希 = 混入(哈希, 名项.命名空间);
    for (const wchar_t 字符 : 名项.名称) {
        const std::uint16_t 码 = static_cast<std::uint16_t>(字符);
        哈希 = 混入(哈希, 码 & 0xFFu);
        哈希 = 混入(哈希, 码 >> 8);
    }
    return 哈希;
}

struct 摘要 {
    std::unordered_set<std::uint64_t> 名称键;
    std::unordered_set<std::uint64_t> 名称键_命名空间[4];  // 0..3，定位差异来源
    std::vector<std::uint64_t> 大小;  // 按基记录号索引，保存最大值
    std::vector<std::uint8_t> 目录;   // 按基记录号索引，0/1
    std::vector<std::uint8_t> 基目录;       // 基记录是目录
    std::vector<std::uint8_t> 基有非DOS名;  // 基记录自身至少一个非 DOS 名
    std::vector<std::uint8_t> 基有名;       // 基记录自身至少一个名字
    std::vector<std::uint8_t> 扩展目录记录;  // 扩展记录头目录位
    std::vector<std::uint8_t> 扩展有名;     // 扩展记录自身至少一个名字
    std::uint64_t 回调 = 0;
    std::uint64_t 有效 = 0;
    std::uint64_t 文件 = 0;
    std::uint64_t 目录数 = 0;
    std::uint64_t 扩展 = 0;
    std::uint64_t 扩展目录 = 0;  // 扩展记录头自身目录位（审计用）
    std::uint64_t 名称和 = 0;
    std::uint64_t 名称异或 = 0;

    void 预留(std::size_t 记录数) {
        名称键.reserve(记录数 / 2 + 1024);
        大小.reserve(记录数);
        目录.reserve(记录数);
    }

    std::uint64_t 大小和() const {
        std::uint64_t 和 = 0;
        for (const auto 值 : 大小) 和 += 值;
        return 和;
    }
    std::uint64_t 大小异或() const {
        std::uint64_t 值 = 0;
        for (const auto 项 : 大小) 值 ^= 项;
        return 值;
    }
    std::uint64_t 目录和() const {
        std::uint64_t 和 = 0;
        for (const auto 项 : 目录) 和 += 项;
        return 和;
    }
};

bool __stdcall 汇总回调(void* 上下文, const MFT遍历::记录信息& 信息, int, int) {
    auto* 摘要指针 = static_cast<摘要*>(上下文);
    ++摘要指针->回调;
    if (!信息.在用) return true;

    const std::uint64_t 基记录号 =
        信息.是扩展记录 ? (信息.基记录 & 记录号掩码) : (信息.文件编号 & 记录号掩码);
    if (信息.是扩展记录) {
        ++摘要指针->扩展;
        if (信息.是目录) ++摘要指针->扩展目录;
    } else {
        ++摘要指针->有效;
        if (信息.是目录) ++摘要指针->目录数;
        else ++摘要指针->文件;
    }

    const std::size_t 下标 = static_cast<std::size_t>(基记录号);
    if (下标 >= 摘要指针->大小.size()) {
        摘要指针->大小.resize(下标 + 1, 0);
        摘要指针->目录.resize(下标 + 1, 0);
        摘要指针->基目录.resize(下标 + 1, 0);
        摘要指针->基有非DOS名.resize(下标 + 1, 0);
        摘要指针->基有名.resize(下标 + 1, 0);
        摘要指针->扩展目录记录.resize(下标 + 1, 0);
        摘要指针->扩展有名.resize(下标 + 1, 0);
    }
    if (!信息.是扩展记录 && 信息.是目录) {
        摘要指针->目录[下标] = 1;
        摘要指针->基目录[下标] = 1;
    }
    if (信息.是扩展记录 && 信息.是目录) 摘要指针->扩展目录记录[下标] = 1;
    if (!信息.文件名列表.empty()) {
        if (信息.是扩展记录) 摘要指针->扩展有名[下标] = 1;
        else 摘要指针->基有名[下标] = 1;
    }
    if (!信息.是扩展记录 && 信息.是目录) {
        for (const auto& 名项 : 信息.文件名列表) {
            if (名项.命名空间 != 2) {
                摘要指针->基有非DOS名[下标] = 1;
                break;
            }
        }
    }
    if (信息.有匿名数据 && 信息.匿名数据大小 > 摘要指针->大小[下标]) {
        摘要指针->大小[下标] = 信息.匿名数据大小;
    }

    for (const auto& 名项 : 信息.文件名列表) {
        const std::uint64_t 键 = 名称哈希(名项, 基记录号);
        摘要指针->名称键.insert(键);
        if (名项.命名空间 < 4) 摘要指针->名称键_命名空间[名项.命名空间].insert(键);
    }
    return true;
}

void 统计扩展目录(摘要& 摘要对象) {
    std::uint64_t 基目录数 = 0;
    std::uint64_t 基仅DOS = 0;
    std::uint64_t 基仅DOS有扩展名 = 0;
    std::uint64_t 基有扩展名 = 0;
    std::uint64_t 扩展目录数 = 0;
    std::uint64_t 扩展目录有名 = 0;
    std::uint64_t 基目录扩展位为0 = 0;
    const std::size_t 数 = 摘要对象.基目录.size();
    for (std::size_t i = 0; i < 数; ++i) {
        if (摘要对象.基目录[i]) {
            ++基目录数;
            if (!摘要对象.基有非DOS名[i]) {
                ++基仅DOS;
                if (摘要对象.扩展有名[i]) ++基仅DOS有扩展名;
                if (摘要对象.扩展目录记录[i]) ++基目录扩展位为0;
            }
            if (摘要对象.扩展有名[i]) ++基有扩展名;
        }
        if (摘要对象.扩展目录记录[i]) ++扩展目录数;
        if (摘要对象.扩展目录记录[i] && 摘要对象.扩展有名[i]) ++扩展目录有名;
    }
    std::printf("  [扩展目录统计] 基目录=%llu 基仅DOS名=%llu 基仅DOS且有扩展名=%llu "
                "基目录带扩展名=%llu 扩展目录位=%llu 扩展目录有名=%llu 基目录但扩展位=%llu\n",
                static_cast<unsigned long long>(基目录数),
                static_cast<unsigned long long>(基仅DOS),
                static_cast<unsigned long long>(基仅DOS有扩展名),
                static_cast<unsigned long long>(基有扩展名),
                static_cast<unsigned long long>(扩展目录数),
                static_cast<unsigned long long>(扩展目录有名),
                static_cast<unsigned long long>(基目录扩展位为0));
}


void 统计名称汇总(摘要& 摘要对象) {
    摘要对象.名称和 = 0;
    摘要对象.名称异或 = 0;
    for (const auto 键 : 摘要对象.名称键) {
        摘要对象.名称和 += 键;
        摘要对象.名称异或 ^= 键;
    }
}

bool 跑一遍(wchar_t 盘符, bool 合并文件扩展名, bool 合并扩展数据大小, 摘要& 输出, double& 秒) {
    MFT遍历::枚举选项 选项;
    选项.整表载入内存 = false;
    选项.跳过已删除 = true;   // 已删除记录不参与名称/大小核对
    选项.跳过空闲段 = false;  // 核对时全量读，避免任何跳段影响
    选项.在飞读取数 = 4;
    选项.流缓冲字节 = 64u * 1024u * 1024u;
    选项.无缓冲读 = true;
    选项.包含数据运行 = false;
    选项.合并扩展文件名 = 合并文件扩展名;
    选项.合并扩展数据大小 = 合并扩展数据大小;
    选项.捕获原始记录 = false;

    MFT遍历::枚举选项::枚举统计 统计{};
    选项.统计 = &统计;
    输出 = 摘要{};
    输出.预留(4096);

    const auto 开始 = std::chrono::steady_clock::now();
    const bool 成功 = MFT遍历::枚举NTFS的MFT(盘符, &输出, &汇总回调, 选项);
    const auto 结束 = std::chrono::steady_clock::now();
    秒 = std::chrono::duration_cast<std::chrono::microseconds>(结束 - 开始).count() / 1000000.0;
    统计名称汇总(输出);
    return 成功;
}

bool 解析卷(const std::wstring& 文本, std::vector<wchar_t>& 输出) {
    输出.clear();
    for (const wchar_t 字符 : 文本) {
        if (std::iswalpha(字符)) {
            输出.push_back(static_cast<wchar_t>(std::towupper(字符)));
        }
    }
    return !输出.empty();
}

std::wstring 卷根(wchar_t 字母) {
    std::wstring 根(1, 字母);
    根 += L":\\";
    return 根;
}

void 打印差异(const wchar_t* 名称, std::uint64_t 甲, std::uint64_t 乙) {
    std::printf("  %s：合并=%llu  不合并=%llu  %s\n", 宽转UTF8(名称).c_str(),
                static_cast<unsigned long long>(甲), static_cast<unsigned long long>(乙),
                甲 == 乙 ? "一致" : "不一致");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);

    std::wstring 卷参数;
    std::wstring 输出文件;
    for (int i = 1; i < argc; ++i) {
        const std::wstring 参数 = argv[i];
        if (参数 == L"--help" || 参数 == L"-h") {
            std::printf("xjs_mft_name_check --volume E,F [--out 结果.txt]\n");
            return 0;
        }
        if (i + 1 >= argc) {
            std::printf("[失败] %s 缺少参数值\n", 宽转UTF8(参数).c_str());
            return 1;
        }
        const std::wstring 值 = argv[++i];
        if (参数 == L"--volume") 卷参数 = 值;
        else if (参数 == L"--out") 输出文件 = 值;
        else {
            std::printf("[失败] 未知参数：%s\n", 宽转UTF8(参数).c_str());
            return 1;
        }
    }
    std::vector<wchar_t> 卷列表;
    if (!解析卷(卷参数, 卷列表)) {
        std::printf("[失败] 请用 --volume E,F 指定卷\n");
        return 1;
    }
    if (!输出文件.empty()) {
        FILE* 文件 = nullptr;
        if (_wfreopen_s(&文件, 输出文件.c_str(), L"w", stdout) != 0) {
            std::printf("[失败] 无法写结果文件\n");
            return 1;
        }
    }

    bool 全部一致 = true;
    for (const wchar_t 字母 : 卷列表) {
        const std::wstring 根 = 卷根(字母);
        std::printf("\n[卷 %s]\n", 宽转UTF8(根).c_str());
        std::fflush(stdout);

        摘要 合并;
        摘要 不合并;
        double 合并秒 = 0;
        double 不合并秒 = 0;

        if (!跑一遍(字母, true, true, 合并, 合并秒)) {
            std::printf("  [失败] 合并模式枚举失败\n");
            全部一致 = false;
            continue;
        }
        std::printf("  合并模式：%.3f s 回调=%llu 有效=%llu 文件=%llu 目录=%llu 扩展=%llu 扩展目录=%llu "
                    "名称键=%zu\n", 合并秒,
                    static_cast<unsigned long long>(合并.回调),
                    static_cast<unsigned long long>(合并.有效),
                    static_cast<unsigned long long>(合并.文件),
                    static_cast<unsigned long long>(合并.目录数),
                    static_cast<unsigned long long>(合并.扩展),
                    static_cast<unsigned long long>(合并.扩展目录), 合并.名称键.size());
        std::fflush(stdout);

        if (!跑一遍(字母, false, false, 不合并, 不合并秒)) {
            std::printf("  [失败] 不合并模式枚举失败\n");
            全部一致 = false;
            continue;
        }
        std::printf("  不合并模式：%.3f s 回调=%llu 有效=%llu 文件=%llu 目录=%llu 扩展=%llu 扩展目录=%llu "
                    "名称键=%zu\n", 不合并秒,
                    static_cast<unsigned long long>(不合并.回调),
                    static_cast<unsigned long long>(不合并.有效),
                    static_cast<unsigned long long>(不合并.文件),
                    static_cast<unsigned long long>(不合并.目录数),
                    static_cast<unsigned long long>(不合并.扩展),
                    static_cast<unsigned long long>(不合并.扩展目录), 不合并.名称键.size());

        const bool 名称一致 = 合并.名称键.size() == 不合并.名称键.size() &&
                             合并.名称和 == 不合并.名称和 &&
                             合并.名称异或 == 不合并.名称异或;
        const bool 大小一致 = 合并.大小和() == 不合并.大小和() &&
                             合并.大小异或() == 不合并.大小异或();
        const bool 目录一致 = 合并.目录和() == 不合并.目录和();
        const bool 计数一致 = 合并.回调 == 不合并.回调 && 合并.有效 == 不合并.有效 &&
                             合并.文件 == 不合并.文件 && 合并.目录数 == 不合并.目录数 &&
                             合并.扩展 == 不合并.扩展;
        全部一致 = 全部一致 && 名称一致 && 大小一致 && 目录一致 && 计数一致;

        std::printf("  [命名空间分布]\n");
        统计扩展目录(合并);
        for (int ns = 0; ns < 4; ++ns)
        {
            std::uint64_t 合并和 = 0, 合并异或 = 0, 不合并和 = 0, 不合并异或 = 0;
            for (const auto 键 : 合并.名称键_命名空间[ns]) { 合并和 += 键; 合并异或 ^= 键; }
            for (const auto 键 : 不合并.名称键_命名空间[ns]) { 不合并和 += 键; 不合并异或 ^= 键; }
            std::printf("    ns=%d 合并=%zu 不合并=%zu 和一致=%d 异或一致=%d\n", ns,
                        合并.名称键_命名空间[ns].size(), 不合并.名称键_命名空间[ns].size(),
                        int(合并和 == 不合并和), int(合并异或 == 不合并异或));
        }
        std::printf("  [核对]\n");
        打印差异(L"名称集合大小", 合并.名称键.size(), 不合并.名称键.size());
        打印差异(L"名称哈希和", 合并.名称和, 不合并.名称和);
        打印差异(L"名称哈希异或", 合并.名称异或, 不合并.名称异或);
        打印差异(L"文件大小和", 合并.大小和(), 不合并.大小和());
        打印差异(L"文件大小异或", 合并.大小异或(), 不合并.大小异或());
        打印差异(L"目录标志和", 合并.目录和(), 不合并.目录和());
        打印差异(L"回调数", 合并.回调, 不合并.回调);
        打印差异(L"有效记录", 合并.有效, 不合并.有效);
        打印差异(L"扩展记录", 合并.扩展, 不合并.扩展);
        std::printf("  结论：%s\n", (名称一致 && 大小一致 && 目录一致 && 计数一致) ? "一致" : "不一致");
        std::fflush(stdout);
    }

    std::printf("\n[总核对] %s\n", 全部一致 ? "全部一致" : "存在不一致");
    return 全部一致 ? 0 : 2;
}
