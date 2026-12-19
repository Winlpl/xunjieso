// 测试/tools/匹配基准.cpp
// 目的：量化 匹配/通配内核 的吞吐，确认「数据库 UTF-8 直接匹配、热路径不转码」没有退化。
// 用法：从 xunjieso/build/windows-x64/测试/Release 运行（相对路径 ../../../../匹配/数据）。
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "../../匹配/码表.h"
#include "../../匹配/匹配掩码.h"
#include "../../匹配/通配内核.h"

using namespace 迅捷搜::匹配;

int main() {
#ifdef XJS_DATA_DIR
    const char* 码表目录 = XJS_DATA_DIR;
#else
    const char* 码表目录 = "../../../../匹配/数据";
#endif
    if (!加载码表(码表目录)) {
        std::printf("码表加载失败，基准需要 拼音索引表.txt / OpenCC.txt\n");
        return 2;
    }

    std::vector<std::string> 样本;
    样本.reserve(15000);
    for (int 序 = 0; 序 < 5000; ++序) {
        样本.push_back("文档" + std::to_string(序) + ".txt");
        样本.push_back("report" + std::to_string(序) + ".docx");
        样本.push_back("项目" + std::to_string(序) + "报告.pdf");
    }

    struct 用例 {
        const char* 模式;
        std::uint32_t 掩码;
        const char* 说明;
    };
    const 用例 用例表[] = {
        {"*.txt", 搜索端默认掩码, "星号后缀"},
        {"*文档*", 搜索端默认掩码, "中文星号"},
        {"报告.pdf", 搜索端默认掩码, "中文+ASCII 精确"},
        {"wd.txt", 搜索端默认掩码, "拼音首拼"},
        {"wendang.txt", 搜索端默认掩码, "拼音全拼"},
        {"*", 搜索端默认掩码, "纯星号"},
    };
    const int 轮数 = 20;
    const double 总次数 = static_cast<double>(轮数) * static_cast<double>(样本.size());

    std::printf("样本 %zu 条 × %d 轮 = %.0f 次/用例\n\n", 样本.size(), 轮数, 总次数);
    std::printf("%-22s %-10s %10s %9s %12s\n", "用例", "命中", "毫秒", "ns/次", "万次/秒");

    for (const 用例& 项 : 用例表) {
        std::size_t 命中 = 0;
        const auto 起 = std::chrono::steady_clock::now();
        for (int 轮 = 0; 轮 < 轮数; ++轮) {
            for (const std::string& 名 : 样本) {
                if (通配是否匹配(名, 项.模式, 项.掩码)) {
                    ++命中;
                }
            }
        }
        const auto 止 = std::chrono::steady_clock::now();
        const double 毫秒 = std::chrono::duration<double, std::milli>(止 - 起).count();
        const double 每次纳秒 = 毫秒 * 1e6 / 总次数;
        const double 万次每秒 = (毫秒 > 0.0) ? (总次数 / (毫秒 / 1000.0) / 1e4) : 0.0;
        std::printf("%-22s %-10zu %10.2f %9.1f %12.1f\n", 项.说明, 命中, 毫秒, 每次纳秒, 万次每秒);
    }
    return 0;
}
