// 接口/实现_数据库_诊断与盘符.cpp
// 从 实现_数据库.cpp 拆出：盘符 JSON、加载/遍历性能文本、停止遍历与进度。
// 接口/实现_数据库.cpp
// 旧源：API:1577-1631（加载/保存性能开关）、:1724-1784（遍历性能开关）、:3706-3761（默认查询落盘开关）。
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
#include "../引擎/根指纹记录.h"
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

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::接口::置文本;

XJS_API const char* XJS_CALL xjs_db_GetDrivesJson(xjs_engine* engine, int driveType) {
    if (engine == nullptr) return 空文本;
    // P2-33：遍历中拒绝（原版 err35/60），避免宿主在写锁持有期读盘。
    if (engine->正在遍历.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return 空文本;
    }
    if (driveType != XJS_DRIVE_ALL && driveType != XJS_DRIVE_REMOVABLE &&
        driveType != XJS_DRIVE_FIXED && driveType != XJS_DRIVE_REMOTE &&
        driveType != XJS_DRIVE_CDROM && driveType != XJS_DRIVE_RAM) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 空文本;
    }
    if (!迅捷搜::平台::平台有盘符()) {
        (void)engine;
        // POSIX 没有盘符；把文件系统根 "/" 作为唯一的固定盘上报，
        // 保证 GetDrivesJson 在 Linux/macOS 也返回可解析的盘列表（不含 Windows 的 A:..Z: 语义）。
        if (driveType != XJS_DRIVE_ALL && driveType != XJS_DRIVE_FIXED) {
            return 置文本("[]");
        }
        return 置文本("[{\"盘符\":\"/\",\"盘类型\":3}]");
    }
    const std::uint32_t 掩码 = 迅捷搜::平台::取卷存在位图();
    std::string JSON = "[";
    bool 首项 = true;
    for (int 序号 = 0; 序号 < 26; ++序号) {
        if ((掩码 & (1u << 序号)) == 0) continue;
        const int 类型 = 迅捷搜::平台::取盘符卷类型(static_cast<char>('A' + 序号));
        // P2-33：类型 0(未知)/1(无根目录)也列出，只排除 7 以上非法值。
        if (类型 > XJS_DRIVE_RAM) continue;
        if (driveType != XJS_DRIVE_ALL && 类型 != driveType) continue;
        if (!首项) JSON.push_back(',');
        首项 = false;
        JSON += "{\"盘符\":\"";
        JSON.push_back(static_cast<char>('A' + 序号));
        JSON += ":\",\"盘类型\":";
        JSON += std::to_string(类型);
        // 盘符表登记的盘（USN 监视中的固定盘）额外带 USN会话/USN编号。
        std::int64_t 会话编号 = 0;
        std::int64_t 起点编号 = 0;
        bool 已登记 = false;
        {
            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
            const std::string 盘符 = std::string(1, static_cast<char>('A' + 序号)) + ":";
            已登记 = engine->同步监控盘.find(盘符) != engine->同步监控盘.end();
        }
        if (已登记 && 迅捷搜::引擎::盘符状态_取(engine, static_cast<char>('A' + 序号), 会话编号, 起点编号)) {
            JSON += ",\"USN会话\":";
            JSON += std::to_string(会话编号);
            JSON += ",\"USN编号\":";
            JSON += std::to_string(起点编号);
        }
        JSON.push_back('}');
    }
    JSON.push_back(']');
    return 置文本(JSON);
}

XJS_API const char* XJS_CALL xjs_db_GetRootFingerprint(xjs_engine* engine, const char* rootPath) {
    if (engine == nullptr || rootPath == nullptr || *rootPath == '\0') {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 空文本;
    }
    const std::string 规范键 = 迅捷搜::引擎::根指纹规范键(rootPath);
    if (规范键.empty()) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 空文本;
    }
    return 置文本(迅捷搜::引擎::根指纹_取(engine, 规范键));
}

XJS_API const char* XJS_CALL xjs_db_GetPerformanceText(xjs_engine* engine, int format) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    if (format == XJS_PERF_FORMAT_JSON) {
        return 置文本(engine->加载保存统计表.取耗时树JSON());
    }
    return 置文本(engine->加载保存统计表.取耗时树文本());
}

XJS_API void XJS_CALL xjs_db_ClearPerformanceText(xjs_engine* engine) {
    if (engine == nullptr) return;
    if (迅捷搜::接口::线程门禁::拒内部线程()) return;
    // D-475：宿主回调持引擎锁期间禁止清零（读锁回调内 加写锁(0) 自锁死）。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) return;
    if (engine->正在遍历) return;
    if (!engine->锁.加写锁(0)) return;
    engine->加载保存统计表.清零();
    engine->锁.解写锁();
}

XJS_API const char* XJS_CALL xjs_db_GetScanPerformanceText(xjs_engine* engine, int format) {
    if (engine == nullptr) return 空文本;
    const bool 要JSON = format == XJS_PERF_FORMAT_JSON;
    // 遍历中允许无锁直读快照（诊断用途，与旧源头文件契约一致）。
    if (engine->正在遍历) {
        return 置文本(要JSON ? engine->遍历统计表.取耗时树JSON()
                             : engine->遍历统计表.取耗时树文本());
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    return 置文本(要JSON ? engine->遍历统计表.取耗时树JSON()
                         : engine->遍历统计表.取耗时树文本());
}

XJS_API void XJS_CALL xjs_db_ClearScanPerformanceText(xjs_engine* engine) {
    if (engine == nullptr) return;
    if (迅捷搜::接口::线程门禁::拒内部线程()) return;
    // D-475：同 xjs_db_ClearPerformanceText，宿主回调持引擎锁期间拒绝。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) return;
    if (engine->正在遍历) return;
    if (!engine->锁.加写锁(0)) return;
    engine->遍历统计表.清零();
    engine->锁.解写锁();
}

// 旧源 API:6740-6780 + P2-32：只置停止标志，不等待扫描线程退出；
// 持写锁线程（含扫描线程自身）也允许自停，不能因持锁被拒。
XJS_API BOOL XJS_CALL xjs_db_StopScan(xjs_engine* engine) {
    if (engine == nullptr) return FALSE;
    if (!engine->正在遍历) {
        置错误码(XJS_ERROR_NOT_SCANNING);
        return FALSE;
    }
    engine->停止遍历请求 = true;
    return TRUE;
}

// 旧源 API:1430-1443：未遍历一律 -1（不保留完成后的 100）。
XJS_API double XJS_CALL xjs_db_GetScanProgress(xjs_engine* engine) {
    if (engine == nullptr) return -1.0;
    const double 进度 = engine->遍历进度.load(std::memory_order_relaxed);
    // P2-33 / API:1430-1443：未遍历一律 -1，结束后的 100 不再外露。
    if (!engine->正在遍历.load(std::memory_order_relaxed)) {
        return -1.0;
    }
    return 进度;
}

