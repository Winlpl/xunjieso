// SQL/聚合时间.cpp
// DATE_TRUNC 时间截断：库内 1601 起 UTC 秒 ↔ 本地民用时间桶/展示文本。
// 从 聚合.cpp 拆出：只依赖平台时区偏移，不碰聚合解析、表达式与累加器。
#include "聚合.h"

#include "../平台/平台.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace 迅捷搜::SQL {

constexpr std::int64_t 秒数_1601到1970 = 11644473600LL;

namespace {

// Howard Hinnant civil_from_days：日序（1970-01-01=0）→ 民用 Y-M-D
void 民用从日序(std::int64_t 日序, std::int64_t &年, std::int64_t &月, std::int64_t &日) {
    const std::int64_t 纪元内 = 日序 + 719468;
    const std::int64_t 纪元 = (纪元内 >= 0 ? 纪元内 : 纪元内 - 146096) / 146097;
    const std::int64_t 偏 = 纪元内 - 纪元 * 146097;
    const std::int64_t 年序 = (偏 - 偏 / 1460 + 偏 / 36524 - 偏 / 146096) / 365;
    年 = 年序 + 纪元 * 400;
    const std::int64_t 日年 = 偏 - (365 * 年序 + 年序 / 4 - 年序 / 100);
    const std::int64_t 月序 = (5 * 日年 + 2) / 153;
    日 = 日年 - (153 * 月序 + 2) / 5 + 1;
    月 = 月序 < 10 ? 月序 + 3 : 月序 - 9;
    年 += (月 <= 2);
}

}  // namespace

std::int64_t 截断时间秒(std::int64_t 时间秒1601, 时间截断单位 单位) {
    if (单位 == 时间截断单位::无) return 时间秒1601;
    // 旧源 rg_AnMiaoJieDuan / 民用分支：先换算**本地民用秒**（Bias 约定 UTC=本地+Bias，
    // 东八区 Bias=-480 → 本地秒=S+28800），在民用域取界，再换回 UTC 1601 域输出。
    // 民用从日序/民用到日序 都是 1970 基日序，中途做 11644473600 域差换算。
    const std::int64_t 偏移秒 =
        static_cast<std::int64_t>(平台::取时区偏移分钟()) * 60;
    const std::int64_t 本地秒1970 =
        时间秒1601 - 偏移秒 - 秒数_1601到1970;  // 本地民用 naive 秒（1970 基）
    if (单位 == 时间截断单位::时) {
        const std::int64_t 桶 = (本地秒1970 >= 0) ? (本地秒1970 / 3600) * 3600
                                                  : ((本地秒1970 - 3599) / 3600) * 3600;
        return 桶 + 秒数_1601到1970 + 偏移秒;
    }
    std::int64_t 日序 = (本地秒1970 >= 0) ? 本地秒1970 / 86400
                                          : (本地秒1970 - 86399) / 86400;
    if (单位 == 时间截断单位::日) return 日序 * 86400 + 秒数_1601到1970 + 偏移秒;
    if (单位 == 时间截断单位::周几) return ((日序 + 3) % 7 + 7) % 7;  // 周一=0…周日=6

    // 日序 → 民用 Y-M-D（与 截断时间文本 同一 proleptic Gregorian 口径）
    std::int64_t 展示年 = 0, 月 = 0, 日 = 0;
    民用从日序(日序, 展示年, 月, 日);

    auto 民用到日序 = [](std::int64_t y, std::int64_t m, std::int64_t d) {
        y -= (m <= 2);
        const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
        const std::int64_t yoe = y - era * 400;
        const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        return era * 146097 + doe - 719468;
    };

    switch (单位) {
        case 时间截断单位::季度:
            return 民用到日序(展示年, ((月 - 1) / 3) * 3 + 1, 1) * 86400 +
                   秒数_1601到1970 + 偏移秒;
        case 时间截断单位::半年:
            return 民用到日序(展示年, 月 <= 6 ? 1 : 7, 1) * 86400 +
                   秒数_1601到1970 + 偏移秒;
        case 时间截断单位::年:
            return 民用到日序(展示年, 1, 1) * 86400 + 秒数_1601到1970 + 偏移秒;
        case 时间截断单位::月:
            return 民用到日序(展示年, 月, 1) * 86400 + 秒数_1601到1970 + 偏移秒;
        case 时间截断单位::周: {
            const std::int64_t 周内 = ((日序 + 3) % 7 + 7) % 7;  // 周一为一周始
            return (日序 - 周内) * 86400 + 秒数_1601到1970 + 偏移秒;
        }
        default:
            return 时间秒1601;
    }
}

std::string 截断时间文本(std::int64_t 时间秒1601, 时间截断单位 单位) {
    // 旧源 rg_GeShiHuaJieDuanShiJian：无单位 → 十进制原文；否则换算本地民用后按单位出
    // "YYYY" / "YYYY-MM" / "YYYY-MM-DD" / "YYYY-MM-DD HH:00"（周=周始日的日格式）。
    if (单位 == 时间截断单位::无) {
        return std::to_string(时间秒1601);
    }
    const std::int64_t 偏移秒 =
        static_cast<std::int64_t>(平台::取时区偏移分钟()) * 60;
    const std::int64_t 本地秒1970 = 时间秒1601 - 偏移秒 - 秒数_1601到1970;
    std::int64_t 日序 = 本地秒1970 / 86400;
    std::int64_t 日内秒 = 本地秒1970 % 86400;
    if (日内秒 < 0) {  // 1970 前的负时间：向更早的天取整
        日序 -= 1;
        日内秒 += 86400;
    }
    std::int64_t 展示年 = 0, 月 = 0, 日 = 0;
    民用从日序(日序, 展示年, 月, 日);
    char 缓冲[64];
    switch (单位) {
        case 时间截断单位::季度:
            std::snprintf(缓冲, sizeof(缓冲), "%lld-Q%lld",
                          static_cast<long long>(展示年),
                          static_cast<long long>((月 - 1) / 3 + 1));
            break;
        case 时间截断单位::半年:
            std::snprintf(缓冲, sizeof(缓冲), "%lld-H%lld",
                          static_cast<long long>(展示年),
                          static_cast<long long>(月 <= 6 ? 1 : 2));
            break;
        case 时间截断单位::年:
            std::snprintf(缓冲, sizeof(缓冲), "%lld",
                          static_cast<long long>(展示年));
            break;
        case 时间截断单位::月:
            std::snprintf(缓冲, sizeof(缓冲), "%lld-%02lld",
                          static_cast<long long>(展示年), static_cast<long long>(月));
            break;
        case 时间截断单位::时: {
            const std::int64_t 时 = 日内秒 / 3600;
            std::snprintf(缓冲, sizeof(缓冲), "%lld-%02lld-%02lld %02lld:00",
                          static_cast<long long>(展示年), static_cast<long long>(月),
                          static_cast<long long>(日), static_cast<long long>(时));
            break;
        }
        case 时间截断单位::周: {
            const std::int64_t 周内 = ((日序 + 3) % 7 + 7) % 7;  // 周一为一周始
            std::int64_t 周年 = 0, 周月 = 0, 周日 = 0;
            民用从日序(日序 - 周内, 周年, 周月, 周日);
            std::snprintf(缓冲, sizeof(缓冲), "%lld-%02lld-%02lld",
                          static_cast<long long>(周年), static_cast<long long>(周月),
                          static_cast<long long>(周日));
            break;
        }
        case 时间截断单位::周几: {
            /* 分组键文本走的是原始 1601 秒；整数键（0..6）也兼容，便于 SELECT 直接回放。 */
            const std::int64_t 周内 = (时间秒1601 >= 0 && 时间秒1601 <= 6)
                                          ? 时间秒1601
                                          : ((日序 + 3) % 7 + 7) % 7;
            static const char* const 名称[] = {"周一", "周二", "周三", "周四", "周五", "周六", "周日"};
            std::snprintf(缓冲, sizeof(缓冲), "%s", 名称[周内]);
            break;
        }
        case 时间截断单位::日:
        default:
            std::snprintf(缓冲, sizeof(缓冲), "%lld-%02lld-%02lld",
                          static_cast<long long>(展示年), static_cast<long long>(月),
                          static_cast<long long>(日));
            break;
    }
    return 缓冲;
}

}  // namespace 迅捷搜::SQL
