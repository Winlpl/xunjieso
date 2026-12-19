// 接口/实现_数据库.cpp
// 数据库导出层的行字段、名称/路径、根盘符与路径反查；其余域见同目录 实现_数据库_*.cpp。
// D-125 起数据库组占位清零：字段配置/内存/删除/盘符/性能统计全部真实化。
// 2026-12-03 按域拆分：Load/Save → 实现_数据库_加载保存.cpp；ScanPath/根枚举 → 实现_数据库_扫描.cpp；
// 跨 TU 内核 → 实现_数据库_内部.{h,cpp}；别名收尾 → 引擎/别名维护.cpp。本文件只剩行/路径/字段/盘符等查询与删除。
#include "实现_数据库_公共.h"
#include "../xunjieso.h"
#include "../结果/结果对象.h"  // xjs_result 完整定义（内存明细逐结果对象需访问 对象.取内存明细）

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <exception>
#include <cstring>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cctype>
#include <chrono>
#include <limits>

#include "../存储/数据库镜像.h"
#include "../存储/行编码.h"
#include "../存储/别名表.h"
#include "../存储/文件属性压缩.h"
#include "../工具/时间戳.h"
#include "../工具/内存池.h"
#include "../公共/JSON读取.h"
#include "../平台/平台.h"


#include "../引擎/引擎对象.h"
#include "../索引/路径拼接.h"
#include "../索引/文件路径索引.h"
#include "../同步/重扫根路径.h"  // D-412：扫描根与监听根共用同一份“去尾斜杠”规范化
#include "../同步/排除目录匹配.h"  // 复用同一份“子树边界”判定，避免嵌套扫描根重复建监视
#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "数据库行读守卫.h"
#include "../引擎/别名维护.h"


// 跨 TU 内核（路径/闸门/排除目录/字段表/目录大小/子树删除）统一从内部层取用；
// 单一 using-directive 放在文件作用域，保证后面每个匿名块与导出都能看到同一份名字。
using namespace 迅捷搜::接口::数据库内部;


namespace 迅捷搜::接口::数据库实现 {

bool 行有效(xjs_engine* 引擎, int 文件ID) {
    return 引擎->数据库 != nullptr && 引擎->数据库->取有效行地址(文件ID) != nullptr;
}

std::int64_t 读行字段(xjs_engine* 引擎, int 文件ID, std::string_view 名称) {
    return 引擎->数据库->读字段(文件ID, 名称);
}

std::string_view 取行名(xjs_engine* 引擎, int 文件ID) {
    if (!行有效(引擎, 文件ID)) {
        return {};
    }
    const std::int32_t 槽 = static_cast<std::int32_t>(
        引擎->数据库->取文件名索引(文件ID));
    if (!引擎->文件名池.是否有效(static_cast<std::size_t>(槽))) {
        return {};
    }
    return 引擎->文件名池.取文本(static_cast<std::size_t>(槽));
}

bool 是目录行(xjs_engine* 引擎, int 文件ID) {
    return 行有效(引擎, 文件ID) && 引擎->数据库->取文件类型(文件ID) == 255;
}

int 按路径查ID(xjs_engine* 引擎, std::string_view 路径, bool 忽略大小写) {
    // D-232：先走根ID表+子链的路径定位（SQL 窄化/范围解析同款，O(层数×兄弟数)）；
    // 全库逐行拼路径的反查是 O(N) 次 父链回溯+字符串拼接（4.7M 行分钟级，且
    // RemovePath/别名 JSON 调用点在写锁内），只在索引缺失/未命中时兜底。
    if (引擎->索引 != nullptr) {
        const std::int32_t 命中 = 忽略大小写
                                      ? 迅捷搜::索引::取文件路径ID_忽略大小写(
                                            *引擎->数据库, 引擎->文件名池, 引擎->索引->根表(),
                                            引擎->索引->子链(), 路径)
                                      : 迅捷搜::索引::取文件路径ID(
                                            *引擎->数据库, 引擎->文件名池, 引擎->索引->根表(),
                                            引擎->索引->子链(), 路径);
        if (命中 >= 0) {
            return 命中;
        }
    }
    // A-4：原版 数据库:6026-6170 路径反查是**纯链式定位**，未命中即 -1；
    // 重构旧加的"全库逐行拼路径回退"只在根表缺项/自指根行等异常态产生原版 -1、
    // 重构命中的超集差异，按原版撤除（索引缺失时索引段加载/兜底重建已保证根表+子链可用）。
    return -1;
}

}  // namespace 迅捷搜::接口::数据库实现

using namespace 迅捷搜::接口::数据库实现;

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;

// 旧源 API:2044-2168：ID 有效性 / 文件总数 / 槽总数。
XJS_API BOOL XJS_CALL xjs_db_IsFileIdValid(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return FALSE;
    }
    return 行有效(engine, fileId) ? TRUE : FALSE;
}

// 文件总数/槽总数与行级 getter 同口径：统一走 行读守卫（不再自己判 正在遍历）。
XJS_API int XJS_CALL xjs_db_GetFileCount(xjs_engine* engine) {
    行读守卫 守卫(engine);
    if (!守卫 || engine->数据库 == nullptr) {
        return 0;
    }
    return static_cast<int>(engine->数据库->记录数量());
}

XJS_API int XJS_CALL xjs_db_GetFileCountEX(xjs_engine* engine) {
    行读守卫 守卫(engine);
    if (!守卫 || engine->数据库 == nullptr) {
        return 0;
    }
    return static_cast<int>(engine->数据库->槽数());
}

// 旧源 API:2152-2195：目录判定（ID 必须有效）。
XJS_API BOOL XJS_CALL xjs_db_IsDir(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return FALSE;
    }
    const bool 目录 = 行有效(engine, fileId) && engine->数据库->取文件类型(fileId) == 255;
    return 目录 ? TRUE : FALSE;
}

// 旧源 API:2504-2535：无效 ID 返回 -1，字段不存在返回 0。
XJS_API long long XJS_CALL xjs_db_GetFileSize(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return -1;
    }
    return 行有效(engine, fileId)
               ? static_cast<long long>(读行字段(engine, fileId, 迅捷搜::存储::字段_文件大小))
               : -1;
}

// 旧源 API 时间三连：无效 ID/字段未开启返回 0。
XJS_API long long XJS_CALL xjs_db_GetModifyTime(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<long long>(迅捷搜::工具::数据库时间戳到毫秒(
                     读行字段(engine, fileId, 迅捷搜::存储::字段_修改时间)))
               : 0;
}

XJS_API long long XJS_CALL xjs_db_GetCreateTime(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<long long>(迅捷搜::工具::数据库时间戳到毫秒(
                     读行字段(engine, fileId, 迅捷搜::存储::字段_创建时间)))
               : 0;
}

XJS_API long long XJS_CALL xjs_db_GetAccessTime(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<long long>(迅捷搜::工具::数据库时间戳到毫秒(
                     读行字段(engine, fileId, 迅捷搜::存储::字段_访问时间)))
               : 0;
}

XJS_API int XJS_CALL xjs_db_GetFileAttributes(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<int>(迅捷搜::存储::还原文件属性(static_cast<std::uint16_t>(
                     读行字段(engine, fileId, 迅捷搜::存储::字段_文件属性))))
               : 0;
}

XJS_API unsigned char XJS_CALL xjs_db_GetFileType(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<unsigned char>(读行字段(engine, fileId, 迅捷搜::存储::字段_文件类型))
               : 0;
}

XJS_API uint64_t XJS_CALL xjs_db_GetFileNumber(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<uint64_t>(读行字段(engine, fileId, 迅捷搜::存储::字段_文件编号))
               : 0;
}

XJS_API int XJS_CALL xjs_db_GetParentDirectoryId(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return -1;
    }
    return 行有效(engine, fileId)
               ? static_cast<int>(读行字段(engine, fileId, 迅捷搜::存储::字段_父索引))
               : -1;
}

XJS_API int XJS_CALL xjs_db_GetParentDirectoryIds(xjs_engine* engine, const int* fileIds,
                                                  int count, int* parentIds) {
    if (fileIds == nullptr || parentIds == nullptr || count <= 0) {
        return 0;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        for (int i = 0; i < count; ++i) parentIds[i] = -1;
        return count;
    }
    for (int i = 0; i < count; ++i) {
        const int fileId = fileIds[i];
        /* 父索引已是缓存偏移直读字段，批量解析 58 万组父目录时不要再走
           按字段名读值的通用路径（字符串哈希是这条链上的主要开销）。 */
        parentIds[i] = 行有效(engine, fileId) ? engine->数据库->取父索引(fileId) : -1;
    }
    return count;
}

XJS_API short XJS_CALL xjs_db_GetRating(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    return 行有效(engine, fileId)
               ? static_cast<short>(读行字段(engine, fileId, 迅捷搜::存储::字段_文件评分))
               : 0;
}

namespace {

std::string 取扩展名(std::string_view 名) {
    const std::size_t 点 = 名.rfind('.');
    if (点 == std::string_view::npos || 点 == 0 || 点 + 1 >= 名.size()) {
        return {};
    }
    return std::string(名.substr(点 + 1));
}

}  // namespace

// 旧源 API:2746-2792：取文件名（TLS 拷贝，名字池裸指针不外泄）。
XJS_API const char* XJS_CALL xjs_db_GetName(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    std::string 名;
    if (行有效(engine, fileId)) 名.assign(取行名(engine, fileId));
    return 置文本(名);  // 守卫析构放锁；置文本 走 TLS 槽，与读锁无关
}

// 旧源 API:2795-2838：取父目录；自身名称被跳过（目录也返回其父目录）。
XJS_API const char* XJS_CALL xjs_db_GetParentDirectory(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    // 零拷贝：直接写线程槽0（旧源 拷贝目录 从 base+2K 自顶向下写），跳过目标行自身名。
    // P2-29 / vpkg_API.cpp:1057-1060、数据库:350：路径槽容量固定 32767×3=98301 字节。
    constexpr std::size_t 路径缓冲尺寸 = 98301;
    void* 缓冲 = 迅捷搜::工具::线程缓冲::当前线程().取固定(
        迅捷搜::工具::槽位_路径, 路径缓冲尺寸, false);
    std::size_t 长度 = 0;
    bool 成功 = false;
    if (缓冲 != nullptr && 行有效(engine, fileId)) {
        成功 = 迅捷搜::索引::写父目录路径(*engine->数据库, engine->文件名池, fileId,
                                          static_cast<char*>(缓冲), 路径缓冲尺寸, 长度);
    }
    if (!成功 || 长度 == 0) return 空文本;
    static_cast<char*>(缓冲)[长度] = '\0';
    return static_cast<const char*>(缓冲);
}

// 旧源 API:2842-2895：取文件路径（目录也不带尾部反斜杠）。
XJS_API const char* XJS_CALL xjs_db_GetPath(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    // 零拷贝：直接写线程槽0（旧源 取文件名缓冲指针(...,0) + 拷贝完整路径），不再构造 std::string 再 memcpy。
    // P2-29 / vpkg_API.cpp:1057-1060、数据库:350：路径槽容量固定 32767×3=98301 字节。
    constexpr std::size_t 路径缓冲尺寸 = 98301;
    void* 缓冲 = 迅捷搜::工具::线程缓冲::当前线程().取固定(
        迅捷搜::工具::槽位_路径, 路径缓冲尺寸, false);
    std::size_t 长度 = 0;
    bool 成功 = false;
    if (缓冲 != nullptr && 行有效(engine, fileId)) {
        成功 = 迅捷搜::索引::写完整路径(*engine->数据库, engine->文件名池, fileId,
                                      static_cast<char*>(缓冲), 路径缓冲尺寸, 长度, true);
    }
    if (!成功) return 空文本;
    static_cast<char*>(缓冲)[长度] = '\0';
    return static_cast<const char*>(缓冲);
}

// 旧源 API:2314-2342 / 数据库:6895-6930：目录无扩展名；返回最后一个点之后（不含点）。
XJS_API const char* XJS_CALL xjs_db_GetFileExt(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    std::string 扩展名;
    if (行有效(engine, fileId) && !是目录行(engine, fileId)) {
        扩展名 = 取扩展名(取行名(engine, fileId));
    }
    return 置文本(扩展名);
}

// 旧源 API:2193-2230：目录/未知类型走筛选器类型名称表。
XJS_API const char* XJS_CALL xjs_db_GetFileTypeStr(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    std::string 名称;
    if (行有效(engine, fileId)) {
        const std::uint8_t 类型 = static_cast<std::uint8_t>(读行字段(engine, fileId, 迅捷搜::存储::字段_文件类型));
        // 头文件契约固定返回“目录”，不随筛选器类型名称表配置变化。
        名称 = (类型 == 255) ? std::string("目录") : engine->筛选配置.取类型名称(类型);
    }
    return 置文本(名称);
}

// 旧源 API:2662-2744：目标必须在 FolderId 子树内；直接子项为 0，逐级 +1。
XJS_API int XJS_CALL xjs_db_GetPathDepth(xjs_engine* engine, int folderId, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return -1;
    }
    int 结果 = -1;
    // P2-30 / 数据库:7201-7224：fileId==folderId 返回 -1；folderId 不校验是否目录。
    if (行有效(engine, fileId) && fileId != folderId) {
        int 当前 = fileId;
        int 层 = 0;
        for (; 层 < 500; ++层) {
            if (!行有效(engine, 当前)) {
                break;
            }
            const int 父 = static_cast<int>(读行字段(engine, 当前, 迅捷搜::存储::字段_父索引));
            if (父 < 0 || 父 == 当前) {
                break;
            }
            当前 = 父;
            if (当前 == folderId) {
                结果 = 层 + 1;
                break;
            }
        }
    }
    return 结果;
}

namespace {

int 取根ID(xjs_engine* 引擎, int 文件ID) {
    int 当前 = 文件ID;
    for (int 层 = 0; 层 < 500 && 行有效(引擎, 当前); ++层) {
        const int 父 = static_cast<int>(引擎->数据库->取父索引(当前));
        if (父 < 0 || 父 == 当前) {
            return 当前;
        }
        当前 = 父;
    }
    return -1;
}

}  // namespace

XJS_API int XJS_CALL xjs_db_GetRootDirectoryId(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return -1;
    }
    // P0-14：原版 根目录 变量初值 0，只在 数据库_ID是否有效 为真时取值
    //（API:2954/2977-2985；头文件契约"无效ID返回0,引擎无效返回-1"）。
    int 根 = 0;
    if (行有效(engine, fileId)) {
        根 = 取根ID(engine, fileId);
    }
    return 根;
}

XJS_API char XJS_CALL xjs_db_GetDriveLetter(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    char 盘符 = 0;
    const int 根 = 行有效(engine, fileId) ? 取根ID(engine, fileId) : -1;
    if (根 >= 0) {
        const auto 名 = 取行名(engine, 根);
        if (!名.empty()) {
            char 首 = 名.front();
            if (首 >= 'a' && 首 <= 'z') 首 = static_cast<char>(首 - 'a' + 'A');
            if (首 >= 'A' && 首 <= 'Z') 盘符 = 首;
        }
    }
    return 盘符;
}

XJS_API int XJS_CALL xjs_db_GetDriveRootId(xjs_engine* engine, int fileId) {
    return xjs_db_GetRootDirectoryId(engine, fileId);
}

// 旧源 API 路径反查：精确 / ASCII 忽略大小写，未命中 -1。
XJS_API int XJS_CALL xjs_db_GetFileIdByPath(xjs_engine* engine, const char* path) {
    if (engine == nullptr || path == nullptr || *path == '\0') {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return -1;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return -1;
    }
    return 按路径查ID(engine, path, false);
}

XJS_API int XJS_CALL xjs_db_GetFileIdByPathIgnoreCase(xjs_engine* engine, const char* path) {
    if (engine == nullptr || path == nullptr || *path == '\0') {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return -1;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return -1;
    }
    return 按路径查ID(engine, path, true);
}
