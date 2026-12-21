// 接口/实现_数据库_元数据.cpp
// 从 实现_数据库.cpp 拆出：性能开关、附加主键、排除目录与只读导出。
#include "../xunjieso.h"

#include <mutex>
#include <string>
#include <vector>

#include "../引擎/引擎对象.h"
#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../工具/线程错误码.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "数据库行读守卫.h"

using namespace 迅捷搜::接口::数据库内部;
using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;

XJS_API BOOL XJS_CALL xjs_db_SetPerformanceSwitch(xjs_engine* engine, BOOL enable) {
    if (!公开写闸(engine)) {
        return FALSE;
    }
    engine->加载保存统计开关.store(enable != FALSE, std::memory_order_relaxed);
    engine->锁.解写锁();
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_db_IsPerformanceSwitch(xjs_engine* engine) {
    return (engine != nullptr && engine->加载保存统计开关.load(std::memory_order_relaxed)) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_db_SetScanPerformanceSwitch(xjs_engine* engine, BOOL enable) {
    if (!公开写闸(engine)) {
        return FALSE;
    }
    engine->遍历统计开关.store(enable != FALSE, std::memory_order_relaxed);
    engine->锁.解写锁();
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_db_IsScanPerformanceSwitch(xjs_engine* engine) {
    return (engine != nullptr && engine->遍历统计开关.load(std::memory_order_relaxed)) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_db_SetDefaultQuerySave(xjs_engine* engine, BOOL enable) {
    if (!公开写闸(engine)) {
        return FALSE;
    }
    engine->默认查询是否落盘.store(enable != FALSE, std::memory_order_relaxed);
    engine->锁.解写锁();
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_db_IsDefaultQuerySave(xjs_engine* engine) {
    return (engine != nullptr && engine->默认查询是否落盘.load(std::memory_order_relaxed)) ? TRUE : FALSE;
}

// 旧源 API:1769-1900：附加主键 置/取/查/删。写入不持引擎锁，只持附加数据锁；
// 遍历/加载期间直接失败（旧源 数据库_遍历或加载中）。
XJS_API BOOL XJS_CALL xjs_db_SetMetaText(xjs_engine* engine, const char* key, const char* value) {
    if (engine == nullptr) {
        return FALSE;
    }
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // D-475：宿主回调持引擎锁期间禁止写元信息（回调内统一只读；同时保持附加数据锁与引擎锁的隔离）。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (拦截遍历中(engine)) {
        return FALSE;
    }
    if (key == nullptr || value == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    std::lock_guard 锁(engine->附加数据锁);
    engine->附加数据.置文本(key, value);
    return TRUE;
}

XJS_API const char* XJS_CALL xjs_db_GetMetaText(xjs_engine* engine, const char* key) {
    if (engine == nullptr || key == nullptr) {
        if (engine != nullptr) {
            置错误码(XJS_ERROR_INVALID_ARG);
        }
        return 空文本;
    }
    if (拦截遍历中(engine)) {
        return 空文本;
    }
    std::lock_guard 锁(engine->附加数据锁);
    return 置文本(engine->附加数据.取文本(key));
}

XJS_API BOOL XJS_CALL xjs_db_HasMeta(xjs_engine* engine, const char* key) {
    if (engine == nullptr || key == nullptr) {
        if (engine != nullptr) {
            置错误码(XJS_ERROR_INVALID_ARG);
        }
        return FALSE;
    }
    if (拦截遍历中(engine)) {
        return FALSE;
    }
    std::lock_guard 锁(engine->附加数据锁);
    return engine->附加数据.取(key) != nullptr ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_db_DelMeta(xjs_engine* engine, const char* key) {
    if (engine == nullptr || key == nullptr) {
        if (engine != nullptr) {
            置错误码(XJS_ERROR_INVALID_ARG);
        }
        return FALSE;
    }
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // D-475：宿主回调持引擎锁期间禁止删元信息。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (拦截遍历中(engine)) {
        return FALSE;
    }
    std::lock_guard 锁(engine->附加数据锁);
    const bool 原存在 = engine->附加数据.取(key) != nullptr;
    engine->附加数据.删除(key);
    return 原存在 ? TRUE : FALSE;
}

// 旧源 API:3753-3960：排除目录 增/删/取。
// Add 成功后立即删除库内该目录整棵子树（旧源“添加成功后立即生效”）；排除配置本身
// 继续供下一次遍历跳过。
XJS_API BOOL XJS_CALL xjs_db_AddExcludedDir(xjs_engine* engine, const char* path) {
    if (engine == nullptr) {
        return FALSE;
    }
    // D-474/D-475：线程/持锁门禁优先于参数校验——引擎内部线程或宿主回调持引擎锁期间，
    // 调用方拿到的一律是 73（禁止调用），不因参数在 POSIX 上先被判非法而变成 30。
    if (迅捷搜::接口::线程门禁::拒内部线程() || 迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (path == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (*path == '\0') {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    const std::string 规范化 = 规范化排除路径(path);
    if (规范化.empty()) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (!公开写闸(engine)) {
        return FALSE;
    }
    for (const auto& 已有 : engine->排除目录) {
        if (路径同一(已有, 规范化)) {
            engine->锁.解写锁();
            return TRUE;  // 旧源幂等
        }
    }
    engine->排除目录.push_back(规范化);
    镜像排除目录(engine);  // 旧源 数据库_排除目录_属性表_追加条目：增删即时镜像
    engine->锁.解写锁();
    // 子树删除走 RemovePath 的写锁/索引脏/目录大小重算路径；目录不在库内时忽略其
    // 参数无效错误，Add 本身仍成功（配置已记录）。
    (void)xjs_db_RemovePath(engine, 规范化.c_str());
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_db_RemoveExcludedDir(xjs_engine* engine, const char* path) {
    if (engine == nullptr) {
        return FALSE;
    }
    // 同 AddExcludedDir：门禁优先于参数校验，持锁回调/内部线程统一 73。
    if (迅捷搜::接口::线程门禁::拒内部线程() || 迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (path == nullptr || *path == '\0') {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    const std::string 规范化 = 规范化排除路径(path);
    if (规范化.empty()) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (!公开写闸(engine)) {
        return FALSE;
    }
    for (auto 迭代 = engine->排除目录.begin(); 迭代 != engine->排除目录.end(); ++迭代) {
        if (路径同一(*迭代, 规范化)) {
            engine->排除目录.erase(迭代);
            镜像排除目录(engine);  // 移除后整体重写镜像，旧条目不残留
            engine->锁.解写锁();
            return TRUE;
        }
    }
    engine->锁.解写锁();
    return FALSE;  // 不在列表：错误码保持成功
}

XJS_API const char* XJS_CALL xjs_db_GetExcludedDirs(xjs_engine* engine) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    std::string JSON = "[";
    bool 首项 = true;
    for (const auto& 目录 : engine->排除目录) {
        if (!首项) {
            JSON.push_back(',');
        }
        首项 = false;
        JSON.push_back('"');
        JSON += JSON转义(目录);
        JSON.push_back('"');
    }
    JSON.push_back(']');
    return 置文本(JSON);
}
