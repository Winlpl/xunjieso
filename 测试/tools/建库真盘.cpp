// 测试/tools/建库真盘.cpp
// 阶段 3-8：真盘建库（仅 Windows）：$MFT 直读 → 盘符枚举入库 → 落盘 .db
//
// 用法：xjs_build_db <盘符> <输出.db>   （需管理员；\\.\C: 卷句柄，见 Q-013）
// 库文件是开发中间态：镜像含 [1][2][3][4][5][6][9]，缺 [7][8]（阶段 3 后续补齐后重建）。
#include "../../索引/盘符枚举器.h"
#include "../../平台/Windows/卷MFT_Windows.h"
#include "../../存储/数据库镜像.h"
#include "../../存储/数据库内存.h"
#include "../../存储/字段表.h"
#include "../字段表夹具.h"
#include "../../存储/名字池.h"
#include "../../索引/索引集合.h"
#include "../../评分/文件评分器.h"
#include "../../工具/时间戳.h"
#include "../../工具/系统关联后缀.h"
#include "../../平台/平台.h"

#include <windows.h>

#include <chrono>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string 环境路径(const wchar_t* 名) {
    wchar_t 缓冲[1024] = {};
    const DWORD 长 = ::GetEnvironmentVariableW(名, 缓冲, static_cast<DWORD>(std::size(缓冲)));
    if (长 == 0 || 长 >= std::size(缓冲)) {
        return {};
    }
    std::string 输出(长 * 4, '\0');
    const int 实际 = ::WideCharToMultiByte(CP_UTF8, 0, 缓冲, static_cast<int>(长), 输出.data(),
                                          static_cast<int>(输出.size()), nullptr, nullptr);
    if (实际 <= 0) {
        return {};
    }
    输出.resize(static_cast<std::size_t>(实际));
    return 输出;
}

std::string 路径转UTF8(const wchar_t* 路径) {
    const int 长 = static_cast<int>(std::wcslen(路径));
    std::string 输出(static_cast<std::size_t>(长) * 4, '\0');
    const int 实际 = ::WideCharToMultiByte(CP_UTF8, 0, 路径, 长, 输出.data(),
                                          static_cast<int>(输出.size()), nullptr, nullptr);
    if (实际 <= 0) {
        return {};
    }
    输出.resize(static_cast<std::size_t>(实际));
    return 输出;
}

std::int64_t 当前数据库时间() {
    return static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::wprintf(L"用法：xjs_build_db <盘符> <输出.db> [--merge-file-ext-names] [--out 日志.txt]\n需要管理员权限（$MFT 直读）\n");
        return 2;
    }
    bool 合并文件扩展名 = false;
    std::wstring 日志文件;
    for (int i = 3; i < argc; ++i) {
        if (std::wcscmp(argv[i], L"--merge-file-ext-names") == 0) {
            合并文件扩展名 = true;
        } else if (std::wcscmp(argv[i], L"--no-file-ext-names") == 0) {
            合并文件扩展名 = false;
        } else if (std::wcscmp(argv[i], L"--out") == 0 && i + 1 < argc) {
            日志文件 = argv[++i];
        } else {
            std::wprintf(L"未知参数：%s\n", argv[i]);
            return 2;
        }
    }
    if (!日志文件.empty()) {
        FILE* 文件 = nullptr;
        if (_wfreopen_s(&文件, 日志文件.c_str(), L"w", stdout) != 0) {
            std::wprintf(L"无法写日志：%s\n", 日志文件.c_str());
            return 2;
        }
    }
    const wchar_t 盘符宽 = argv[1][0];
    const std::string 输出路径 = 路径转UTF8(argv[2]);
    const char 盘符 = static_cast<char>(盘符宽);

    using namespace 迅捷搜;
    存储::字段表 表 = 迅捷搜::测试::建完整字段表();
    存储::数据库内存 内存(表);
    存储::名字池 名字;
    索引::索引集合 索引(内存);
    评分::文件评分器 评分器;
    评分器.置环境(环境路径(L"SystemRoot"), 环境路径(L"ProgramFiles"), 环境路径(L"ProgramFiles(x86)"),
                  环境路径(L"ProgramData"), 环境路径(L"LOCALAPPDATA"), 环境路径(L"USERPROFILE"));
    评分器.置已关联后缀(工具::枚举系统已关联后缀());

    平台::Windows::MFT卷 卷;
    卷.设置合并文件扩展名(合并文件扩展名);
    卷.设置合并目录扩展名(合并文件扩展名);
    卷.设置合并扩展数据大小(合并文件扩展名);
    if (!卷.打开(std::wstring(1, static_cast<wchar_t>(盘符宽)))) {
        std::printf("打开卷失败：%s\n", 卷.错误().c_str());
        return 3;
    }
    std::printf("合并文件扩展名=%s\n", 合并文件扩展名 ? "是" : "否");

    const auto 起点 = std::chrono::steady_clock::now();
    auto 毫秒 = [&起点]() {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - 起点).count();
    };

    索引::盘符枚举器 枚举器(内存, 名字, 索引, 评分器);
    const 索引::MFT记录驱动 驱动 =
        [&卷](const std::function<bool(const 索引::MFT记录&, std::size_t, std::size_t)>& 回调) {
            return 卷.枚举(回调);
        };
    const 索引::盘符枚举结果 结果 = 枚举器.枚举分区(
        std::string(1, static_cast<char>(盘符 >= 'a' && 盘符 <= 'z' ? 盘符 - 'a' + 'A' : 盘符)), 驱动,
        [] { return false; }, 当前数据库时间());
    卷.关闭();

    std::printf("记录=%zu 入库=%zu 跳过=%zu 成功=%d 枚举耗时=%.0fms\n", 结果.记录数, 结果.入库数, 结果.跳过数,
                static_cast<int>(结果.成功), 毫秒());
    if (!结果.成功) {
        return 4;
    }
    std::printf("内存=%zuB 名字池=%zuB 目录映射=%zu\n", 内存.内存占用字节(), 名字.内存占用字节(),
                结果.入库数);

    // 行级逻辑校验：不受槽号/插入顺序影响，专门确认两种扩展记录归并路径
    // 产出的 (文件编号, 文件名, 文件大小, 是否目录) 集合完全一致。
    {
        std::uint64_t 和 = 0;
        std::uint64_t 异或 = 0;
        std::uint64_t 大小和 = 0;
        std::uint64_t 目录大小和 = 0;
        std::uint64_t 文件数 = 0;
        std::uint64_t 目录数 = 0;
        std::vector<std::pair<std::uint64_t, std::string>> 最大项;
        const std::int32_t 槽数校验 = static_cast<std::int32_t>(内存.槽数());
        for (std::int32_t ID = 0; ID < 槽数校验; ++ID) {
            if (内存.取有效行地址(ID) == nullptr) continue;
            const std::int32_t 名槽 = 内存.取文件名索引(ID);
            const std::string_view 名 = 名槽 >= 0 ? 名字.取文本(static_cast<std::size_t>(名槽))
                                                  : std::string_view{};
            const bool 目录 = 内存.是否目录(ID);
            const std::uint64_t 文件编号 = static_cast<std::uint64_t>(内存.取文件编号(ID));
            const std::uint64_t 文件大小 = static_cast<std::uint64_t>(内存.取文件大小(ID));
            if (!目录 && 文件大小 > 0) {
                if (最大项.size() < 50 || 文件大小 > 最大项.back().first) {
                    最大项.emplace_back(文件大小, std::string(名));
                    std::sort(最大项.begin(), 最大项.end(),
                              [](const auto& 甲, const auto& 乙) { return 甲.first > 乙.first; });
                    if (最大项.size() > 50) 最大项.resize(50);
                }
            }
            std::uint64_t h = 1469598103934665603ull;
            auto 混 = [&h](std::uint64_t v) {
                h ^= v;
                h *= 1099511628211ull;
            };
            混(文件编号);
            混(目录 ? 1u : 0u);
            混(文件大小);
            for (const char 字符 : 名) 混(static_cast<std::uint8_t>(字符));
            和 += h;
            异或 ^= h;
            大小和 += 文件大小;
            目录大小和 += 目录 ? 文件大小 : 0;
            if (目录) ++目录数; else ++文件数;
        }
        std::printf("[行校验] 文件=%llu 目录=%llu 大小和=%llu 目录大小和=%llu 行和=%llu 行异或=%llu\n",
                    static_cast<unsigned long long>(文件数),
                    static_cast<unsigned long long>(目录数),
                    static_cast<unsigned long long>(大小和),
                    static_cast<unsigned long long>(目录大小和),
                    static_cast<unsigned long long>(和),
                    static_cast<unsigned long long>(异或));
        std::printf("[最大行]\n");
        for (const auto& 项 : 最大项) {
            std::printf("  %llu  %s\n", static_cast<unsigned long long>(项.first), 项.second.c_str());
        }
    }

    // 导出镜像：全槽（含空行），掩码 0 = 可选字段全写
    存储::数据库镜像 镜像;
    镜像.字段 = 表;
    镜像.名字 = 名字;
    const std::int32_t 槽数 = static_cast<std::int32_t>(内存.槽数());
    // 枚举入库时可选字段全部写过值 → 全在位掩码（bit k = 字段表索引 4+k）
    const std::uint32_t 字段数 = static_cast<std::uint32_t>(表.字段数());
    const std::uint32_t 可选位数 = 字段数 > 4 ? 字段数 - 4 : 0;
    const std::uint32_t 掩码位 = 可选位数 > 7 ? 7 : 可选位数;
    const std::uint8_t 全在位 = static_cast<std::uint8_t>((1u << 掩码位) - 1u);
    镜像.行空.resize(static_cast<std::size_t>(槽数), std::uint8_t{0});
    镜像.行掩码.resize(static_cast<std::size_t>(槽数), 全在位);
    const std::uint32_t 行宽 = 表.行宽();
    // D-232：平铺行区一次分配 + 逐行 memcpy
    镜像.行.assign(static_cast<std::size_t>(槽数) * 行宽, std::uint8_t{0});
    for (std::int32_t ID = 0; ID < 槽数; ++ID) {
        const std::uint8_t* 行址 = 内存.取有效行地址(ID);
        if (行址 == nullptr) {
            镜像.行空[static_cast<std::size_t>(ID)] = 1;
            continue;
        }
        std::memcpy(镜像.行.data() + static_cast<std::size_t>(ID) * 行宽, 行址, 行宽);
    }
    std::printf("镜像行复制耗时=%.0fms\n", 毫秒());

    // [8] 文件编号索引三段：枚举路径已增量维护，直接导出原始字节
    std::vector<std::uint8_t> 索引字节;
    if (!索引.导出(索引字节)) {
        std::printf("索引段导出失败\n");
        return 5;
    }
    std::printf("索引导出耗时=%.0fms 字节=%zu\n", 毫秒(), 索引字节.size());
    镜像.索引段 = std::move(索引字节);

    std::vector<std::uint8_t> 字节;
    std::string 原因;
    const double 保存时间 = 工具::时间戳到OLE日期(当前数据库时间(), 0);
    if (!存储::保存镜像(镜像, 迅捷搜::平台::取机器标识(), 保存时间, 字节, &原因)) {
        std::printf("保存失败：%s\n", 原因.c_str());
        return 5;
    }
    std::printf("镜像序列化耗时=%.0fms 字节=%zu\n", 毫秒(), 字节.size());

    std::ofstream 文件(输出路径, std::ios::binary | std::ios::trunc);
    if (!文件) {
        std::printf("无法写入：%s\n", 输出路径.c_str());
        return 6;
    }
    文件.write(reinterpret_cast<const char*>(字节.data()), static_cast<std::streamsize>(字节.size()));
    文件.close();
    std::printf("已写入 %s（%zu 字节，%d 槽）\n", 输出路径.c_str(), 字节.size(), 槽数);
    return 0;
}
