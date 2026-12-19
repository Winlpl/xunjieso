// 接口/实现_工具.cpp
// 旧文件: API（异常捕获导出）
// 阶段0 已实现：全局崩溃捕获开关（Windows 走 VEH + 未处理异常过滤器）。
#include "../xunjieso.h"

#include "../匹配/条件匹配器.h"
#include "../匹配/通配内核.h"
#include "../算法/文本特征.h"
#include "../平台/平台.h"
#include "../公共/JSON文本.h"
#include "../工具/线程缓冲.h"
#include "接口公共.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;

xjs_ExceptionCallback g_ABI回调 = nullptr;
std::unique_ptr<迅捷搜::平台::崩溃捕获器> g_捕获器;

// 平台层用 void* 传递异常信息，这里桥接回 ABI 的 _EXCEPTION_POINTERS*
long long 异常桥(void* 信息) {
    if (g_ABI回调 == nullptr) {
        return 0;
    }
    return static_cast<long long>(g_ABI回调(reinterpret_cast<struct _EXCEPTION_POINTERS*>(信息)));
}

// 旧源 文本条件匹配器.解析：双引号内不拆或/且；引号保留到最内层再去掉。
[[maybe_unused]] std::vector<std::string> 拆分带引号(std::string_view 文本, char 分隔符) {
    std::vector<std::string> 结果;
    std::string 当前;
    bool 在引号内 = false;
    for (const char 字符 : 文本) {
        if (字符 == '"') {
            在引号内 = !在引号内;
            当前.push_back(字符);
            continue;
        }
        if (字符 == 分隔符 && !在引号内) {
            结果.push_back(std::move(当前));
            当前.clear();
            continue;
        }
        当前.push_back(字符);
    }
    结果.push_back(std::move(当前));
    return 结果;
}

[[maybe_unused]] bool 需要自动加星(std::string_view 模式) {
    return 模式.find('*') == std::string_view::npos && 模式.find('?') == std::string_view::npos;
}

}  // namespace

XJS_API void XJS_CALL xjs_EnableException(BOOL enableTry, xjs_ExceptionCallback exceptionCallback) {
    g_ABI回调 = exceptionCallback;
    if (g_捕获器 == nullptr) {
        g_捕获器 = 迅捷搜::平台::创建崩溃捕获器();
    }
    // P1-6 旧源 API:203-206：自定义回调为 0（或调试版）时使用 DLL 内置默认处理，
    // 而不是传递一个恒返回 0 的桥接器把异常丢掉。
    g_捕获器->启用(enableTry != FALSE,
                    exceptionCallback != nullptr ? &异常桥 : nullptr);
}

XJS_API void XJS_CALL xjs_DisableException() {
    if (g_捕获器 != nullptr) {
        g_捕获器->停用();
    }
    g_ABI回调 = nullptr;
}

// P1-10：原版 vpkg_文件.cpp:978-998 四类口径：
//   单位表 {"Byte","KB","MB","GB","TB","PB"}；size==-1 → 空文本；0 → "0 Byte"；
//   while(体积>=1024) 逐级除 1024，级≥6 → "MaxSize"；其余 RoundDouble(体积,2) 两位舍入。
XJS_API const char* XJS_CALL xjs_util_FormatFileSize(long long size) {
    static const char* 单位[] = {"Byte", "KB", "MB", "GB", "TB", "PB"};
    if (size == -1) return 置文本("");
    double 数值 = static_cast<double>(size);
    int 级别 = 0;
    while (数值 >= 1024.0) {
        数值 /= 1024.0;
        ++级别;
    }
    if (级别 >= 6) return 置文本("MaxSize");
    char 缓冲[64] = {};
    if (级别 == 0) {
        std::snprintf(缓冲, sizeof(缓冲), "%lld Byte", size);
    } else {
        // 两位舍入后去掉多余的尾零（火山 CVolString(双精度)不补零）。
        std::snprintf(缓冲, sizeof(缓冲), "%.2f", 数值);
        char* 尾 = 缓冲 + std::strlen(缓冲);
        while (尾 > 缓冲 && 尾[-1] == '0') --尾;
        if (尾 > 缓冲 && 尾[-1] == '.') --尾;
        *尾 = '\0';
        std::snprintf(缓冲 + std::strlen(缓冲), sizeof(缓冲) - std::strlen(缓冲), " %s",
                      单位[级别]);
    }
    return 置文本(缓冲);
}

// 旧源 API:370-380：毫秒时间戳转本地时间文本；0 返回空串。
XJS_API const char* XJS_CALL xjs_util_FormatTimestamp(long long msTimestamp) {
    if (msTimestamp == 0) return "";
    std::time_t 秒 = static_cast<std::time_t>(msTimestamp / 1000);
    std::tm 本地{};
    if (!迅捷搜::平台::本地时间(&秒, 本地)) return "";
    char 缓冲[64] = {};
    std::snprintf(缓冲, sizeof(缓冲), "%04d-%02d-%02d %02d:%02d:%02d", 本地.tm_year + 1900,
                  本地.tm_mon + 1, 本地.tm_mday, 本地.tm_hour, 本地.tm_min, 本地.tm_sec);
    return 置文本(缓冲);
}

// 旧源 API:383-407：整串口径直接交给通配内核，不做搜索词预处理。
XJS_API BOOL XJS_CALL xjs_util_WildcardMatch(const char* text, const char* pattern,
                                             unsigned int flags, float* matchScore) {
    if (text == nullptr || pattern == nullptr) return FALSE;
    float 得分 = 0.0f;
    const bool 命中 = 迅捷搜::匹配::通配是否匹配EX(
        text, pattern, flags, matchScore != nullptr ? matchScore : &得分);
    // P2-35 / vpkg_文本操作.cpp:3985-3988：失败时 *score 归 0。
    if (!命中 && matchScore != nullptr) {
        *matchScore = 0.0f;
    }
    return 命中 ? TRUE : FALSE;
}

// P1-9：原版 vpkg_API.cpp:1244-1294 口径：
//   解析(| 或组、空格且项，引号内失效，自动加星) → 匹配单个(带匹配度) →
//   取命中组的表达式数组，逐个按 `*` 拆段，每段从文本头独立找首处，片段依次入 JSON。
//   匹配度直接取 匹配单个 的累加值（每且项贡献 100×项长/文本总长），不做平均。
namespace {

std::size_t 找首处(std::string_view 文本, std::string_view 段, bool 区分大小写) noexcept {
    if (段.empty() || 段.size() > 文本.size()) return std::string_view::npos;
    for (std::size_t i = 0; i + 段.size() <= 文本.size(); ++i) {
        bool 相同 = true;
        for (std::size_t j = 0; j < 段.size(); ++j) {
            unsigned char x = static_cast<unsigned char>(文本[i + j]);
            unsigned char y = static_cast<unsigned char>(段[j]);
            if (!区分大小写) {
                if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x + 32);
                if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y + 32);
            }
            if (x != y) {
                相同 = false;
                break;
            }
        }
        if (相同) return i;
    }
    return std::string_view::npos;
}

}  // namespace

XJS_API const char* XJS_CALL xjs_util_WildcardMatchEX(const char* text, const char* pattern,
                                                      unsigned int flags, float* matchScore) {
    if (text == nullptr || pattern == nullptr || *text == '\0' || *pattern == '\0') return "";
    const std::string_view 文本(text);
    迅捷搜::匹配::条件匹配器 匹配器;
    匹配器.解析(pattern, '|', ' ', true, true);
    float 总分 = 0.0f;
    const int 命中组 = 匹配器.匹配单个(文本, 迅捷搜::算法::从文本创建(文本), flags, &总分);
    if (命中组 < 0) return "";
    if (matchScore != nullptr) *matchScore = 总分;
    const bool 区分大小写 = (flags & XJS_WILD_CASE) != 0;
    std::string JSON = "[";
    bool 首项 = true;
    for (const std::string& 表达式 : 匹配器.取组表达式(static_cast<std::size_t>(命中组))) {
        std::size_t 起 = 0;
        while (起 <= 表达式.size()) {
            const std::size_t 星 = 表达式.find('*', 起);
            const std::size_t 止 = 星 == std::string::npos ? 表达式.size() : 星;
            const std::string_view 段(表达式.data() + 起, 止 - 起);
            if (!段.empty()) {
                const std::size_t 位置 = 找首处(文本, 段, 区分大小写);
                if (位置 != std::string_view::npos) {
                    if (!首项) JSON.push_back(',');
                    首项 = false;
                    JSON += "\"";
                    JSON += JSON转义(文本.substr(位置, 段.size()));
                    JSON += "\"";
                }
            }
            if (星 == std::string::npos) break;
            起 = 星 + 1;
        }
    }
    JSON += "]";
    return 置文本(JSON);
}
