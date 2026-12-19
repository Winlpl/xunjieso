// 结果/结果对象.h
// 8-B result 组：`xjs_result` 是 ABI 里的不透明句柄（xunjieso.h: typedef struct xjs_result xjs_result;）。
// 句柄内部持有 结果::搜索结果集（结果数组/事件/统计列/用户函数注册表），引擎指针仅用于查询归属。
// 图标异步队列（任务队列/消费线程/就绪缓存）已按域拆到 结果/图标队列.h 的 结果::图标任务集。
#pragma once

#include "搜索结果集.h"
#include "图标队列.h"

#include <cstdint>

struct xjs_engine;

// 结果级回调登记槽（旧源 API:4483 置回调事件 / src/搜索结果:2641-2703）
// 按 xjs_result_event_type 下标存；旧实现是 xjs_result 上的裸数组（无锁写、无锁读）。
// B3 起这张表整体收进 结果::事件回调快照（不可变快照 + 原子发布），
// 定义与读写入口都在 结果/搜索结果集.h。

struct xjs_result {
    迅捷搜::结果::搜索结果集 对象;
    xjs_engine *引擎 = nullptr;
    迅捷搜::结果::图标任务集 图标任务;
};