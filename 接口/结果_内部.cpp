// 接口/结果_内部.cpp
// 见 结果_内部.h。两个判定被四个结果 TU 共用，所以只能有一份实现。
#include "结果_内部.h"

#include "../xunjieso.h"
#include "../引擎/引擎对象.h"
#include "../工具/线程错误码.h"

#include "../结果/结果对象.h"

#include <atomic>

namespace 迅捷搜::接口 {

using 迅捷搜::工具::置错误码;

bool 结果可用(const xjs_result* 结果句柄) {
    return 结果句柄 != nullptr && 结果句柄->对象.是否有效.load(std::memory_order_relaxed);
}

bool 结果拦截遍历中(xjs_engine* 引擎) {
    if (引擎 == nullptr || !引擎->正在遍历.load(std::memory_order_relaxed)) {
        return false;
    }
    if (引擎->锁.当前线程持写锁()) {
        return false;
    }
    置错误码(引擎->数据库状态 == XJS_DB_STATE_LOADING ? XJS_ERROR_DB_BUSY
                                                      : XJS_ERROR_SCANNING);
    return true;
}

}  // namespace 迅捷搜::接口
