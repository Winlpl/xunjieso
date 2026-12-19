// 接口/实现_数据库_扫描.cpp
// ScanPath 入口：空参数枚举本机固定/可移动盘，非空参数解析 JSON 根列表。
// 执行生命周期见 实现_数据库_扫描_执行.cpp；路径入库 / 根枚举见同前缀文件。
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
#include "../工具/线程类型.h"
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
#include "../引擎/别名维护.h"

using 迅捷搜::工具::置错误码;
using 迅捷搜::接口::数据库内部::路径从UTF8;
using 迅捷搜::接口::数据库内部::触发枚举失败;
using 迅捷搜::接口::数据库内部::扫描路径_入口;
using 迅捷搜::接口::数据库内部::扫描路径_执行;

XJS_API BOOL XJS_CALL xjs_db_ScanPath(xjs_engine* engine, const char* pathjson, BOOL async) {
    if (engine == nullptr) return FALSE;
    // D-474：引擎内部线程（搜索/加载/扫描/同步回调线程等）内禁止发起遍历。
    if (迅捷搜::接口::线程门禁::拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止发起遍历（同步路径读锁内自锁；异步路径也会
    // 在持锁回调内改遍历状态并 join 旧扫描线程，与外层锁互等）。显式拒绝并置 73。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) return FALSE;
    return 扫描路径_入口(engine, pathjson, async) ? TRUE : FALSE;
}

namespace 迅捷搜::接口::数据库内部 {

bool 扫描路径_入口(xjs_engine* engine, const char* pathjson, BOOL async) {
    if (engine == nullptr) return false;
    std::vector<std::filesystem::path> 根列表;
    // P0-1：旧源 API:1387-1407 —— 空参数 = 默认全部遍历（清空原有数据=真）；
    // 非空参数 = 只重扫列出的盘（清空原有数据=假，只删这些盘的旧索引，其它盘保留）。
    bool 清空原有数据 = true;
    if (pathjson == nullptr || *pathjson == '\0') {
        // 默认根列表由平台提供：Windows=在位固定/可移动盘根；POSIX={"/"}，
        // 与 xjs_db_GetDrivesJson 上报口径保持一致。
        for (const std::string& 根文本 : 迅捷搜::平台::枚举默认扫描根()) {
            根列表.push_back(路径从UTF8(根文本.c_str()));
        }
    } else {
        迅捷搜::公共::JSON值 根值;
        std::string 错误;
        if (!迅捷搜::公共::解析JSON(pathjson, 根值, 错误) || 根值.类型 != 迅捷搜::公共::JSON类型::数组) {
            置错误码(XJS_ERROR_INVALID_ARG);
            return false;
        }
        for (const auto& 项 : 根值.数组) {
            if (项.类型 != 迅捷搜::公共::JSON类型::字符串 || 项.字符串.empty()) continue;
            根列表.emplace_back(路径从UTF8(项.字符串));
        }
        清空原有数据 = false;
    }
    if (根列表.empty()) {
        // P2-32 / vpkg_API.cpp:2152-2170、文件搜索:305-310：err34 + ENUM_FAILED(7)
        置错误码(XJS_ERROR_ENUM_FAILED);
        触发枚举失败(engine);
        return false;
    }
    // 非提权进程不能读 $MFT: "空参数 = 全盘扫描"必须直接拒绝, 绝不能静默回落到
    // std::filesystem 整盘递归 (那会把"没有管理员权限"变成几小时的假死)。
    // 显式传入的卷根不受此限 —— 文件夹索引允许用户选择整个分区: 引擎先试 MFT,
    // 失败后 扫描根路径 自然回落目录递归; 速度慢但语义正确, 由宿主负责提示用户。
    // POSIX 无盘符/MFT，不做管理员闸门。
    if (迅捷搜::平台::平台有盘符() && !迅捷搜::平台::进程已提权() &&
        (pathjson == nullptr || *pathjson == '\0')) {
        置错误码(XJS_ERROR_ADMIN_REQUIRED);
        触发枚举失败(engine);
        return false;
    }
    if (async != FALSE) {
        // 旧源 API: scanPath(async=true) 起遍历线程后立即返回；进度由 GetScanProgress 轮询。
        std::lock_guard<std::mutex> 扫描锁(engine->扫描线程锁);
        if (engine->正在遍历.load(std::memory_order_acquire)) {
            置错误码(XJS_ERROR_SCANNING);
            return false;
        }
        if (engine->扫描线程.joinable()) engine->扫描线程.join();
        engine->遍历进度.store(0.0, std::memory_order_relaxed);
        engine->停止遍历请求.store(false, std::memory_order_relaxed);
        engine->正在遍历.store(true, std::memory_order_release);
        engine->数据库状态 = XJS_DB_STATE_SCANNING;
        try {
            engine->扫描线程 = std::thread([engine, 根列表, 清空原有数据]() {
                迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_SCAN);
                扫描路径_执行(engine, 根列表, true, 清空原有数据);
            });
        } catch (...) {
            engine->正在遍历.store(false, std::memory_order_release);
            engine->数据库状态 = XJS_DB_STATE_IDLE;
            置错误码(XJS_ERROR_DB_BUSY);
            return false;
        }
        return true;
    }
    return 扫描路径_执行(engine, 根列表, false, 清空原有数据);
}

}  // namespace 迅捷搜::接口::数据库内部

