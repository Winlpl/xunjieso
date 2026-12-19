// 接口/实现_筛选器.cpp
// 旧源：API:4028-4105（xjs_filter_SetFilterJSON）、:4106-4135（xjs_filter_GetFilterJSON）。
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"
#include "../结果/结果对象.h"
#include "../公共/空文本.h"
#include "../工具/线程错误码.h"
#include "../工具/线程缓冲.h"
#include "接口公共.h"
#include "线程门禁.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

using 迅捷搜::接口::置文本;

}  // namespace

// 旧源 API:4028-4107：整体替换筛选器配置；解析失败回退内置默认（仍返回真）。
// sync_existing_db 为真时按新后缀表重算全库非目录行文件类型（目录保持 255）；
// refresh_results 为真时刷新已登记结果的候选查询序，下次 Query 重新取默认序（当前结果数组不动）。
XJS_API BOOL XJS_CALL xjs_filter_SetFilterJSON(xjs_engine* engine, const char* filter_json,
                                               BOOL sync_existing_db, BOOL refresh_results) {
    if (engine == nullptr || filter_json == nullptr || *filter_json == '\0') {
        if (engine != nullptr) 迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    // D-474：引擎内部线程内禁止改筛选配置（会走 加写锁(0) 自锁死 / 与搜索并发改配置）。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // D-475：宿主回调持引擎锁期间同样拒绝（读锁回调内 加写锁(0) 自锁；写锁回调内改配置破坏调用栈状态）。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (engine->正在遍历 || engine->正在搜索) {
        迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    if (!engine->锁.加写锁(0)) {
        迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    const bool 解析成功 = engine->筛选配置.从JSON(filter_json);
    if (解析成功 && sync_existing_db && engine->数据库 != nullptr) {
        if (迅捷搜::引擎::按筛选配置重算文件类型(engine)) {
            engine->默认查询序->重置();
            engine->索引已重建 = false;
            // 旧源 API:3986-3994：批量改库后锁 m_结果数组锁，逐个 刷新查询顺序；
            // 当前结果数组不动，只让下次 Query 重新取默认序。
            if (refresh_results != FALSE) {
                std::lock_guard<std::mutex> 结果锁(engine->结果登记锁);
                for (xjs_result* 结果 : engine->结果登记) {
                    if (结果 != nullptr) {
                        结果->对象.刷新查询顺序();
                    }
                }
            }
        }
    }
    engine->锁.解写锁();
    if (!解析成功) {
        // 文件筛选器::从JSON 已回退默认配置；契约要求解析失败仍返回真。
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
    }
    return TRUE;
}

XJS_API const char* XJS_CALL xjs_filter_GetFilterJSON(xjs_engine* engine) {
    // 旧源 API:4106-4129：空引擎/遍历加载中/读锁失败返回空文本；配置按类型字节升序。
    if (engine == nullptr) {
        return 迅捷搜::公共::空文本;
    }
    if (engine->正在遍历 || engine->正在搜索) {
        return 迅捷搜::公共::空文本;
    }
    if (!engine->锁.加读锁(0)) {
        迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        return 迅捷搜::公共::空文本;
    }
    const std::string JSON = engine->筛选配置.取JSON();
    engine->锁.解读锁();
    return 置文本(JSON);
}
