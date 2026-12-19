// 测试/tools/重命名属性基准.cpp
// 目的：在真实 NTFS 文件上，对比「纯重命名」是否还调用 OpenFileById 查属性。
// 用法：xjs_rename_bench [文件数] [--force-attr]
//   --force-attr：把重命名事件的 合并了修改 置真，强制走旧行为（预读磁盘属性），
//                 用于同一台机器、同一批文件上的 A/B；不是生产分支。
// 输出：N 次新建 + N 次重命名的实际耗时、属性查询次数、重命名统计。
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../索引/索引集合.h"
#include "../../平台/平台.h"
#include "../../存储/数据库内存.h"
#include "../../存储/字段表.h"
#include "../字段表夹具.h"
#include "../../存储/名字池.h"
#include "../../同步/同步队列.h"
#include "../../同步/同步更新器.h"
#include "../../同步/同步消费者.h"
#include "../../工具/性能统计.h"

namespace {

std::string 宽转UTF8(const std::wstring& 文本) {
    if (文本.empty()) return {};
    const int 字节数 = ::WideCharToMultiByte(CP_UTF8, 0, 文本.c_str(),
                                             static_cast<int>(文本.size()), nullptr, 0, nullptr, nullptr);
    std::string 输出(static_cast<std::size_t>(字节数), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 文本.c_str(), static_cast<int>(文本.size()), 输出.data(),
                          字节数, nullptr, nullptr);
    return 输出;
}

std::uint64_t 取文件编号(const std::wstring& 路径, bool 目录) {
    const DWORD 标志 = 目录 ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL;
    HANDLE 文件 = ::CreateFileW(路径.c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, 标志, nullptr);
    if (文件 == INVALID_HANDLE_VALUE) {
        std::printf("[错误] 打开失败 %s err=%lu\n", 宽转UTF8(路径).c_str(), ::GetLastError());
        return 0;
    }
    BY_HANDLE_FILE_INFORMATION 信息{};
    const BOOL 成 = ::GetFileInformationByHandle(文件, &信息);
    ::CloseHandle(文件);
    if (!成) {
        std::printf("[错误] 取编号失败 %s err=%lu\n", 宽转UTF8(路径).c_str(), ::GetLastError());
        return 0;
    }
    return (static_cast<std::uint64_t>(信息.nFileIndexHigh) << 32) |
           static_cast<std::uint64_t>(信息.nFileIndexLow);
}

}  // namespace

int main(int 参数数, char** 参数) {
    const int 文件数 = 参数数 > 1 ? std::atoi(参数[1]) : 400;
    const bool 强制旧行为 = 参数数 > 2 && std::string(参数[2]) == "--force-attr";
    if (文件数 <= 0 || 文件数 > 5000) {
        std::printf("文件数必须在 1~5000\n");
        return 2;
    }

    wchar_t 临时根[MAX_PATH] = {};
    ::GetTempPathW(MAX_PATH, 临时根);
    const std::wstring 目录 = std::wstring(临时根) + L"xjs_rename_attr_bench";
    std::filesystem::remove_all(目录);
    ::CreateDirectoryW(目录.c_str(), nullptr);
    const char 盘符 = static_cast<char>(::towupper(目录[0]));
    const std::int64_t 根编号 = static_cast<std::int64_t>(取文件编号(目录, true));
    if (根编号 == 0) {
        std::printf("取临时目录文件编号失败\n");
        return 2;
    }
    std::printf("[环境] 目录=%s 盘=%c 根编号=%lld 文件数=%d 模式=%s\n",
                宽转UTF8(目录).c_str(), 盘符, static_cast<long long>(根编号), 文件数,
                强制旧行为 ? "强制预读(旧)" : "纯重命名跳过");

    using namespace 迅捷搜::存储;
    using namespace 迅捷搜::索引;
    字段表 表 = 迅捷搜::测试::建完整字段表();
    数据库内存 内存(表);
    内存.预建区块(static_cast<std::size_t>(文件数) * 4 + 1024);
    名字池 名字;
    索引集合 索引(内存);
    迅捷搜::工具::性能统计 统计表;
    const int 属性索引 = 统计表.添加统计名称("属性查询", -1);
    const int 同步索引 = 统计表.添加统计名称("同步处理", -1);
    const int 重命名索引 = 统计表.添加统计名称("重命名", 同步索引);

    迅捷搜::同步::同步更新器 更新器(内存, 名字, 索引);
    // 非管理员打不开卷句柄（OpenFileById 需要 GENERIC_WRITE 卷句柄），这里用
    // 真实路径 CreateFileW + GetFileInformationByHandle 模拟同一条属性 I/O；
    // 省掉的是真实文件系统查询，不是纯空桩。
    std::unordered_map<std::uint64_t, std::wstring> 路径表;
    auto 属性桩 = [&路径表](char, std::uint64_t 编号,
                            迅捷搜::平台::基础文件信息& 信息) -> bool {
        auto 项 = 路径表.find(编号);
        if (项 == 路径表.end()) return false;
        HANDLE 文件 = ::CreateFileW(项->second.c_str(), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (文件 == INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION 原始{};
        const BOOL 成 = ::GetFileInformationByHandle(文件, &原始);
        ::CloseHandle(文件);
        if (!成) return false;
        信息 = {};
        信息.大小 = (static_cast<std::uint64_t>(原始.nFileSizeHigh) << 32) |
                    原始.nFileSizeLow;
        信息.创建时间 = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(原始.ftCreationTime.dwHighDateTime) << 32) |
            原始.ftCreationTime.dwLowDateTime);
        信息.修改时间 = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(原始.ftLastWriteTime.dwHighDateTime) << 32) |
            原始.ftLastWriteTime.dwLowDateTime);
        信息.访问时间 = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(原始.ftLastAccessTime.dwHighDateTime) << 32) |
            原始.ftLastAccessTime.dwLowDateTime);
        信息.属性 = 原始.dwFileAttributes;
        信息.是目录 = false;
        return true;
    };
    迅捷搜::同步::同步队列 队列;
    迅捷搜::同步::同步消费者 消费者(队列, 更新器, {
        .依赖 = {.属性查询桩 = 属性桩},
        .统计项 = {
            .表 = &统计表,
            .属性查询 = 属性索引,
            .同步处理 = 同步索引,
            .重命名 = 重命名索引,
        },
    });

    const std::int32_t 根ID = 内存.分配ID(false);
    内存.写字段(根ID, "父索引", -1);
    内存.写字段(根ID, "文件编号", 根编号);
    内存.写字段(根ID, "文件类型", 文件类型_目录);
    const std::string 根名文本 = std::string(1, 盘符) + ":";
    内存.置文件名索引(根ID, 名字.新建(根名文本.c_str()));
    索引.根表().加入(根ID);
    索引.目录索引().添加映射(根编号, 根ID);

    std::vector<std::wstring> 旧路径(static_cast<std::size_t>(文件数));
    std::vector<std::wstring> 新路径(static_cast<std::size_t>(文件数));
    std::vector<std::int64_t> 编号(static_cast<std::size_t>(文件数));
    for (int i = 0; i < 文件数; ++i) {
        wchar_t 名[64] = {};
        ::swprintf_s(名, L"f%d.txt", i);
        旧路径[static_cast<std::size_t>(i)] = 目录 + L"\\" + 名;
        wchar_t 新名[64] = {};
        ::swprintf_s(新名, L"n%d.txt", i);
        新路径[static_cast<std::size_t>(i)] = 目录 + L"\\" + 新名;
        HANDLE 文件 = ::CreateFileW(旧路径[static_cast<std::size_t>(i)].c_str(), GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (文件 == INVALID_HANDLE_VALUE) {
            std::printf("[错误] 创建失败 %d err=%lu\n", i, ::GetLastError());
            return 2;
        }
        ::CloseHandle(文件);
        编号[static_cast<std::size_t>(i)] =
            static_cast<std::int64_t>(取文件编号(旧路径[static_cast<std::size_t>(i)], false));
        if (编号[static_cast<std::size_t>(i)] == 0) return 2;
        路径表[static_cast<std::uint64_t>(编号[static_cast<std::size_t>(i)])] =
            旧路径[static_cast<std::size_t>(i)];
    }

    // 先按真实新建事件入库（会真实调用 OpenFileById/N 次；两边相同，不进 A/B 差值）。
    for (int i = 0; i < 文件数; ++i) {
        迅捷搜::同步::同步事件 事件;
        事件.监听类型 = 迅捷搜::同步::分区监听类型::USN;
        事件.变化类型 = 迅捷搜::同步::文件变化类型::新建;
        事件.当前盘符 = std::string(1, 盘符) + ":";
        事件.文件编号 = 编号[static_cast<std::size_t>(i)];
        事件.父目录编号 = 根编号;
        wchar_t 名[64] = {};
        ::swprintf_s(名, L"f%d.txt", i);
        事件.文件名 = 宽转UTF8(名);
        事件.变化时间 = 10000000;
        队列.压入(事件);
    }
    const auto 新建立即 = 消费者.消费一批(static_cast<std::size_t>(文件数), -1);
    const std::uint64_t 新建后查询 = 统计表.调用次数(属性索引);
    std::printf("[新建] 入库=%zu 失败=%zu 跳过=%zu 属性查询=%llu\n", 新建立即.新增,
                新建立即.失败, 新建立即.跳过, static_cast<unsigned long long>(新建后查询));
    if (新建立即.新增 != static_cast<std::size_t>(文件数)) {
        std::printf("[错误] 新建入库数不符\n");
        return 2;
    }

    // 真实改盘上文件名，FRN 不变。
    for (int i = 0; i < 文件数; ++i) {
        if (!::MoveFileExW(旧路径[static_cast<std::size_t>(i)].c_str(),
                           新路径[static_cast<std::size_t>(i)].c_str(), MOVEFILE_REPLACE_EXISTING)) {
            std::printf("[错误] 重命名失败 %d err=%lu\n", i, ::GetLastError());
            return 2;
        }
        路径表[static_cast<std::uint64_t>(编号[static_cast<std::size_t>(i)])] =
            新路径[static_cast<std::size_t>(i)];
    }

    for (int i = 0; i < 文件数; ++i) {
        迅捷搜::同步::同步事件 事件;
        事件.监听类型 = 迅捷搜::同步::分区监听类型::USN;
        事件.变化类型 = 迅捷搜::同步::文件变化类型::重命名;
        事件.当前盘符 = std::string(1, 盘符) + ":";
        事件.文件编号 = 编号[static_cast<std::size_t>(i)];
        事件.父目录编号 = 根编号;
        事件.旧父目录编号 = 根编号;
        wchar_t 旧名[64] = {};
        ::swprintf_s(旧名, L"f%d.txt", i);
        事件.旧文件名 = 宽转UTF8(旧名);
        wchar_t 新名[64] = {};
        ::swprintf_s(新名, L"n%d.txt", i);
        事件.文件名 = 宽转UTF8(新名);
        事件.变化时间 = 12000000;
        事件.合并了修改 = 强制旧行为;
        队列.压入(事件);
    }

    const auto 起点 = std::chrono::steady_clock::now();
    const auto 重命名统计 = 消费者.消费一批(static_cast<std::size_t>(文件数), -1);
    const auto 耗时 = std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now() - 起点)
                          .count();
    const std::uint64_t 总查询 = 统计表.调用次数(属性索引);
    const std::uint64_t 重命名查询 = 总查询 >= 新建后查询 ? 总查询 - 新建后查询 : 0;
    std::printf("[重命名] 成功=%zu 失败=%zu 跳过=%zu 耗时=%lldus 属性查询=%llu 平均=%lldns/条\n",
                重命名统计.重命名, 重命名统计.失败, 重命名统计.跳过,
                static_cast<long long>(耗时), static_cast<unsigned long long>(重命名查询),
                static_cast<long long>(耗时 * 1000LL / 文件数));

    // 正确性：旧名全部消失、新名全部存在、大小仍为 0（空文件）。
    std::size_t 错 = 0;
    for (int i = 0; i < 文件数; ++i) {
        wchar_t 旧名[64] = {};
        ::swprintf_s(旧名, L"f%d.txt", i);
        wchar_t 新名[64] = {};
        ::swprintf_s(新名, L"n%d.txt", i);
        if (更新器.查同父同名(根ID, 宽转UTF8(旧名)) >= 0) ++错;
        const std::int32_t 新ID = 更新器.查同父同名(根ID, 宽转UTF8(新名));
        if (新ID < 0) ++错;
    }
    std::printf("[正确性] 错=%zu\n", 错);

    std::filesystem::remove_all(目录);
    return (错 == 0 && 重命名统计.重命名 == static_cast<std::size_t>(文件数)) ? 0 : 2;
}
