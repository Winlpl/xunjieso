// 接口/实现_图标.cpp
// 旧源：API:3615-3625（图标_取待处理任务数量）。
// 取图标/入队/异步完成在 接口/实现_结果_图标.cpp（结果对象图标组）；本文件只保留引擎级计数入口。
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"

XJS_API int XJS_CALL xjs_icon_GetPendingCount(xjs_engine* engine) {
    if (engine == nullptr) return 0;
    return engine->图标待处理数.load(std::memory_order_acquire);
}
