// 测试/tools/删除路径基准.cpp
// 直接调用公开删除 API，在真实库副本上测「单文件删除 / 小目录整树删除」的路径成本。
// 用法：xjs_delete_path_bench <db副本路径> <父目录路径> <数量> <模式 0=单文件 1=小目录>
// 只删内存中的库副本，不动磁盘文件；用于 baseline / 快路径 / 墓碑方案的 A/B。

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../../xunjieso.h"

namespace {

double 取毫秒(LARGE_INTEGER 起, LARGE_INTEGER 止) {
    LARGE_INTEGER 频率;
    QueryPerformanceFrequency(&频率);
    return static_cast<double>(止.QuadPart - 起.QuadPart) * 1000.0 /
           static_cast<double>(频率.QuadPart);
}

std::string 取路径(xjs_engine* 引擎, int ID) {
    const char* 路径 = xjs_db_GetPath(引擎, ID);
    return (路径 != nullptr) ? std::string(路径) : std::string();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::printf("用法: %s <db副本> <父目录路径> <数量> <模式 0=单文件 1=小目录>\n", argv[0]);
        return 2;
    }
    const std::string 库路径 = argv[1];
    const std::string 父路径 = argv[2];
    const int 目标数 = std::atoi(argv[3]);
    const int 模式 = std::atoi(argv[4]);

    xjs_engine* 引擎 = xjs_Create();
    if (引擎 == nullptr) {
        std::printf("Create 失败\n");
        return 3;
    }
    const int 载码 = xjs_db_Load(引擎, 库路径.c_str(), FALSE);
    std::printf("Load=%d 文件数=%d 上级目录大小=%d\n", 载码, xjs_db_GetFileCount(引擎),
                xjs_db_IsParentSizeSync(引擎));
    if (载码 != XJS_LOAD_OK) {
        xjs_Destroy(引擎);
        return 4;
    }

    const int 父ID = xjs_db_GetFileIdByPath(引擎, 父路径.c_str());
    std::printf("父目录 ID=%d 路径=%s\n", 父ID, 父路径.c_str());
    if (父ID < 0 || !xjs_db_IsDir(引擎, 父ID)) {
        xjs_Destroy(引擎);
        return 5;
    }

    std::vector<std::string> 目标路径;
    目标路径.reserve(static_cast<std::size_t>(目标数));
    int 预计行数 = 0;

    if (模式 == 0) {
        const int 直接文件数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_FILES);
        std::printf("直接文件数=%d\n", 直接文件数);
        if (直接文件数 <= 0) {
            xjs_Destroy(引擎);
            return 6;
        }
        std::vector<int> 子项(static_cast<std::size_t>(直接文件数));
        const int 取到 = xjs_db_GetChildrenIds(引擎, 父ID, FALSE, 子项.data(), 直接文件数);
        子项.resize(static_cast<std::size_t>(取到 > 0 ? 取到 : 0));
        for (int ID : 子项) {
            if (static_cast<int>(目标路径.size()) >= 目标数) break;
            const std::string 路径 = 取路径(引擎, ID);
            if (!路径.empty()) {
                目标路径.push_back(路径);
                预计行数 += 1;
            }
        }
    } else {
        const int 直接目录数 = xjs_db_GetChildrenCount(引擎, 父ID, XJS_CHILDREN_DIRECT_DIRS);
        std::printf("直接目录数=%d\n", 直接目录数);
        if (直接目录数 <= 0) {
            xjs_Destroy(引擎);
            return 7;
        }
        std::vector<int> 子目录(static_cast<std::size_t>(直接目录数));
        const int 取到 = xjs_db_GetChildrenIds(引擎, 父ID, FALSE, 子目录.data(), 直接目录数);
        子目录.resize(static_cast<std::size_t>(取到 > 0 ? 取到 : 0));
        for (int ID : 子目录) {
            if (static_cast<int>(目标路径.size()) >= 目标数) break;
            if (!xjs_db_IsDir(引擎, ID)) continue;
            const int 文件数 = xjs_db_GetChildrenCount(引擎, ID, XJS_CHILDREN_DIRECT_FILES);
            const int 子目录数 = xjs_db_GetChildrenCount(引擎, ID, XJS_CHILDREN_DIRECT_DIRS);
            if (文件数 < 2 || 文件数 > 80 || 子目录数 != 0) continue;  // 只取浅层小目录，避免嵌套目标互相影响
            const std::string 路径 = 取路径(引擎, ID);
            if (!路径.empty()) {
                目标路径.push_back(路径);
                预计行数 += 1 + 文件数;
            }
        }
    }

    std::printf("目标=%zu 预计删除行=%d\n", 目标路径.size(), 预计行数);
    if (目标路径.empty()) {
        xjs_Destroy(引擎);
        return 8;
    }

    xjs_sync_ClearPerformanceText(引擎);
    int 实际行数 = 0;
    int 失败次数 = 0;
    double 总毫秒 = 0.0;
    double 最长毫秒 = 0.0;
    for (const std::string& 路径 : 目标路径) {
        LARGE_INTEGER 起, 止;
        QueryPerformanceCounter(&起);
        // 不同步默认查询序：这里只量删除路径本身；生产同步删除也走延迟记账，不逐条重建查询序。
        const int 删除数 = xjs_db_RemovePathEx(引擎, 路径.c_str(), FALSE, FALSE);
        QueryPerformanceCounter(&止);
        const double 毫秒 = 取毫秒(起, 止);
        总毫秒 += 毫秒;
        if (毫秒 > 最长毫秒) 最长毫秒 = 毫秒;
        实际行数 += 删除数;
        if (删除数 <= 0) ++失败次数;
    }

    const double 平均微秒 = 总毫秒 * 1000.0 / static_cast<double>(目标路径.size());
    std::printf("完成: 调用=%zu 删除行=%d 失败=%d 总=%.3fms 平均=%.3fus 最长=%.3fms\n",
                目标路径.size(), 实际行数, 失败次数, 总毫秒, 平均微秒, 最长毫秒);
    const char* 统计 = xjs_sync_GetPerformanceText(引擎, XJS_PERF_FORMAT_TEXT);
    if (统计 != nullptr) {
        std::printf("--- 同步统计 ---\n%s\n", 统计);
    }
    xjs_Destroy(引擎);
    return 0;
}
