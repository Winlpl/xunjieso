// 接口/Unix/扫描根枚举_平台.cpp
// D-152：POSIX 根目录 "/" 先走目录枚举器（复用归一化/父回填/评分链），失败回退 std::filesystem。
#include "../扫描根平台.h"

#include "../../xunjieso.h"

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>

#include "../../平台/平台.h"
#include "../../平台/Unix/盘符枚举_POSIX.h"
#include "../../工具/时间戳.h"
#include "../../引擎/引擎对象.h"

namespace 迅捷搜::接口::数据库内部 {
namespace {

using 枚举分区回调 = void(XJS_CALL*)(void*, xjs_engine*, const char*);

// POSIX 扫描根没有盘符：回调参数传扫描根 UTF-8 文本（如 "/" 或 "/media/..."）。
void 触发枚举分区(xjs_engine* 引擎, const std::string& 根文本) {
    const auto 回调 = reinterpret_cast<枚举分区回调>(
        const_cast<void*>(引擎->回调函数[XJS_EVENT_ENUM_PARTITION]));
    if (回调 == nullptr) return;
    回调(引擎->回调用户数据[XJS_EVENT_ENUM_PARTITION], 引擎, 根文本.c_str());
}

}  // namespace

bool 尝试平台扫描根(xjs_engine* 引擎, const std::filesystem::path& 根) {
    const std::string 根文本 = 根.string();
    触发枚举分区(引擎, 根文本);
    // 只接管整卷根 '/'：子目录仍走 扫描一条根路径，保留祖先目录行与既有路径语义。
    if (根文本 != "/") return false;
    const std::int64_t 当前时间 =
        static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970;
    const auto 是否停止 = [引擎]() { return 引擎->停止遍历请求.load(std::memory_order_relaxed); };
    迅捷搜::索引::盘符枚举结果 结果;
    std::string 错误;
    if (迅捷搜::平台::Unix::枚举目录_POSIX(*引擎->数据库, 引擎->文件名池, *引擎->索引,
                                              根文本, 是否停止, 当前时间, 结果, 错误)) {
        return true;
    }
    if (结果.已停止) return true;
    return false;
}

}  // namespace 迅捷搜::接口::数据库内部