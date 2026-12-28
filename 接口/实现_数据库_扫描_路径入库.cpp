// 接口/实现_数据库_扫描_路径入库.cpp
// 路径递归入库：目录行/文件行/基础元数据/即时评分，以及平台枚举失败后的递归回退。
#include "../xunjieso.h"

#include <cctype>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

#include "../存储/行编码.h"
#include "../存储/文件属性压缩.h"
#include "../工具/时间戳.h"
#include "../平台/平台.h"
#include "../引擎/引擎对象.h"
#include "实现_数据库_内部.h"

namespace 迅捷搜::接口::数据库内部 {

std::string 路径键(const std::filesystem::path& 路径) {
    std::string 文本;
    const auto UTF8 = 路径.lexically_normal().u8string();
    文本.assign(UTF8.begin(), UTF8.end());
    for (auto& 字符 : 文本) {
        字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
    }
    return 文本;
}

std::string 路径UTF8(const std::filesystem::path& 路径) {
    const auto UTF8 = 路径.u8string();
    return std::string(UTF8.begin(), UTF8.end());
}

// 扫描入库的基础元数据：大小/时间/属性。时间列按数据库口径（1601 起秒）写，
// 平台层给出 FILETIME 100ns；缺列时写字段为空操作，不影响 4 必建字段库。
bool 写基础元数据(xjs_engine* 引擎, std::int32_t ID, const std::filesystem::path& 路径, bool 是目录,
                 bool 视为包 = false) {
    迅捷搜::平台::基础文件信息 信息;
    if (!迅捷搜::平台::读取基础文件信息(路径UTF8(路径), 信息)) {
        return false;
    }
    constexpr std::int64_t 百纳秒到秒 = 10000000;
    if (!是目录) {
        引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件大小,
                              static_cast<std::int64_t>(视为包 ? 0 : 信息.大小));
    }
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_创建时间,
                          信息.创建时间 / 百纳秒到秒);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_修改时间,
                          信息.修改时间 / 百纳秒到秒);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_访问时间,
                          信息.访问时间 / 百纳秒到秒);
    const std::uint32_t 属性 = 视为包 ? (信息.属性 & ~std::uint32_t{0x10}) : 信息.属性;
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件属性,
                          static_cast<std::int64_t>(
                              迅捷搜::存储::压缩文件属性(属性)));
    return true;
}

// 路径递归入库没有 MFT 的评分阶段: 新行按与盘符枚举同一套 文件评分器 即时算分。
// 只给本条新行打分 (不做事后全库回填), 避免覆盖用户用 xjs_db_AllRating 加过的分。
void 写入新行评分(xjs_engine* 引擎, std::int32_t ID, std::string_view 名称,
                  std::string_view 完整路径, bool 是目录, std::int64_t 当前时间) {
    if (引擎 == nullptr || 引擎->文件评分器 == nullptr ||
        !引擎->数据库->有文件评分字段()) {
        return;
    }
    const std::int16_t 分 = 引擎->文件评分器->取文件评分(
        名称, 完整路径, 是目录, 引擎->数据库->取修改时间(ID), 当前时间);
    引擎->数据库->置文件评分(ID, static_cast<std::int64_t>(分));
}

// MFT 盘根行固定 32767（见 索引/盘符入库器.cpp 的 盘符根评分）；路径递归的卷根/根目录行
// 必须同值，否则同一行在两种遍历下评分对不上。
constexpr std::int16_t 路径根评分 = 32767;

std::int32_t 确保目录行(xjs_engine* 引擎, std::unordered_map<std::string, std::int32_t>& 目录表,
                        const std::filesystem::path& 目录, std::int64_t 当前时间) {
    const std::string 键 = 路径键(目录);
    const auto 已存在 = 目录表.find(键);
    if (已存在 != 目录表.end()) return 已存在->second;
    std::int32_t 父 = -1;
    std::string 名称;
    const bool 是根行 = 目录.parent_path() == 目录;
    if (是根行) {
        父 = -1;  // 根目录自身为父
        名称 = 路径UTF8(目录.root_name());
        if (名称.empty()) 名称 = 路径UTF8(目录);
    } else {
        父 = 确保目录行(引擎, 目录表, 目录.parent_path(), 当前时间);
        名称 = 路径UTF8(目录.filename());
    }
    const std::int32_t ID = 引擎->数据库->分配ID();
    if (ID < 0) return -1;
    引擎->自定义字段.删除文件ID(ID);
    // 必须按文本去重共享名字槽（与 MFT/同步入库一致）：新建_唯一 会让不同目录的同名目录/文件
    // 各占独立槽位，而按路径反查走 查找文本 命中的槽位，导致这类路径的 GetFileIdByPath 失败。
    const std::int32_t 名槽 = 引擎->文件名池.新建(名称);
    引擎->数据库->置文件名索引(ID, 名槽);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件类型, 255);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_父索引, 父);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件编号,
                          引擎->数据库->分配路径托管号());
    写基础元数据(引擎, ID, 目录, true);
    if (是根行) {
        // 与 MFT 盘根同一固定值；根行不参与普通目录评分。
        if (引擎->数据库->有文件评分字段()) {
            引擎->数据库->置文件评分(ID, static_cast<std::int64_t>(路径根评分));
        }
    } else {
        写入新行评分(引擎, ID, 名称, 路径UTF8(目录), true, 当前时间);
    }
    目录表.emplace(键, ID);
    return ID;
}

std::int32_t 添加文件行(xjs_engine* 引擎, std::unordered_map<std::string, std::int32_t>& 目录表,
                        const std::filesystem::path& 文件, std::int64_t 当前时间,
                        bool 视为包 = false) {
    const std::int32_t 父 = 确保目录行(引擎, 目录表, 文件.parent_path(), 当前时间);
    if (父 < 0) return -1;
    const std::int32_t ID = 引擎->数据库->分配ID();
    if (ID < 0) return -1;
    引擎->自定义字段.删除文件ID(ID);
    const std::string 名称 = 路径UTF8(文件.filename());
    const std::int32_t 名槽 = 引擎->文件名池.新建(名称);  // 同名文件共享槽位（理由同 确保目录行）
    引擎->数据库->置文件名索引(ID, 名槽);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件类型, 1);  // 非 NTFS 遍历的未知类型兜底
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_父索引, 父);
    引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件编号,
                          引擎->数据库->分配路径托管号());
    if (!写基础元数据(引擎, ID, 文件, false, 视为包)) {
    std::error_code 大小错误;
    const auto 大小 = 视为包 ? 0 : std::filesystem::file_size(文件, 大小错误);
    if (!大小错误) {
        引擎->数据库->写字段(ID, 迅捷搜::存储::字段_文件大小, static_cast<std::int64_t>(大小));
    }
    }
    写入新行评分(引擎, ID, 名称, 路径UTF8(文件), false, 当前时间);
    return ID;
}

bool 扫描一条根路径(xjs_engine* 引擎, std::unordered_map<std::string, std::int32_t>& 目录表,
                    const std::filesystem::path& 根) {
    const std::int64_t 当前时间 =
        static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970;
    /* 标准权限（或非 NTFS）走目录递归时，MFT/U盘枚举器的进度函数不会被调用；
       宿主如果注册了 ENUM_PROGRESS，就在这条回退路径上补给“已遍历多少项”。
       总数未知（不预扫，避免整盘跑两遍），报 0 表示只有分子；未注册回调时零原子写。 */
    const bool 报进度 = 引擎->回调函数[XJS_EVENT_ENUM_PROGRESS] != nullptr;
    if (报进度) {
        const std::string 根文本 = 路径转UTF8(根);
        const char 盘符 = 根文本.empty()
                              ? '?'
                              : static_cast<char>(std::toupper(static_cast<unsigned char>(根文本[0])));
        引擎->当前枚举盘符.store(盘符, std::memory_order_relaxed);
        引擎->当前枚举总数.store(0, std::memory_order_relaxed);
        引擎->当前枚举已处理.store(0, std::memory_order_relaxed);
    }
    auto 记一条 = [引擎, 报进度]() {
        if (报进度) 引擎->当前枚举已处理.fetch_add(1, std::memory_order_relaxed);
    };
    std::error_code 错误;
    if (!std::filesystem::exists(根, 错误)) return false;
    if (std::filesystem::is_regular_file(根, 错误)) {
        添加文件行(引擎, 目录表, 根, 当前时间);
        记一条();
        return true;
    }
    if constexpr (迅捷搜::平台::平台有应用包目录()) {
        // 用户直接 ScanPath 一个包（.app/.framework/…）时按叶子项入库，不展开 Contents。
        if (std::filesystem::is_directory(根, 错误) &&
            迅捷搜::平台::是应用包目录名(路径UTF8(根.lexically_normal().filename()))) {
            添加文件行(引擎, 目录表, 根, 当前时间, true);
            记一条();
            return true;
        }
    }
    确保目录行(引擎, 目录表, 根, 当前时间);
    for (auto 迭代 = std::filesystem::recursive_directory_iterator(
             根, std::filesystem::directory_options::skip_permission_denied, 错误);
         迭代 != std::filesystem::recursive_directory_iterator(); 迭代.increment(错误)) {
        if (引擎->停止遍历请求.load(std::memory_order_relaxed)) break;
        if (错误) {
            错误.clear();
            continue;
        }
        const auto& 项 = *迭代;
        const bool 是目录 = 项.is_directory(错误);
        if (错误) {
            错误.clear();
            continue;
        }
        if (是目录) {
            if constexpr (迅捷搜::平台::平台有应用包目录()) {
                if (迅捷搜::平台::是应用包目录名(路径UTF8(项.path().filename()))) {
                    添加文件行(引擎, 目录表, 项.path(), 当前时间, true);
                    迭代.disable_recursion_pending();  // 包是叶子，不展开 .app/Contents 等内部
                } else {
                    确保目录行(引擎, 目录表, 项.path(), 当前时间);
                }
            } else {
                确保目录行(引擎, 目录表, 项.path(), 当前时间);
            }
        } else {
            添加文件行(引擎, 目录表, 项.path(), 当前时间);
        }
        记一条();
    }
    return true;
}

}  // namespace 迅捷搜::接口::数据库内部
