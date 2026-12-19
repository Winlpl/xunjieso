// 工具/时间戳.cpp
// 旧源：数据转换:7-42
// 换算推导：
//   秒 = (OLE - 25569) * 86400 + 11644473600 + Bias*60
//   其中 (OLE + 109205) * 86400 = (OLE - 25569) * 86400 + (109205+25569)*86400，
//   而 (109205+25569) * 86400 = 11644473600 —— 两条公式等价。
#include "时间戳.h"

#include <cmath>

namespace 迅捷搜::工具 {

std::int64_t 取时间戳_数据库(double OLE日期, int 偏移分钟) noexcept {
    const double 秒 = (OLE日期 - static_cast<double>(天数_1899到1970)) * 86400.0;
    // P2-41：旧源 (长整数) 截断，不是 llround 四舍五入。
    return static_cast<std::int64_t>(秒) + 秒数_1601到1970 +
           static_cast<std::int64_t>(偏移分钟) * 60;
}

double 时间戳到OLE日期(std::int64_t 数据库时间戳, int 偏移分钟) noexcept {
    const std::int64_t 相对1970秒 = 数据库时间戳 - 秒数_1601到1970 -
                                    static_cast<std::int64_t>(偏移分钟) * 60;
    return static_cast<double>(相对1970秒) / 86400.0 + static_cast<double>(天数_1899到1970);
}

std::int64_t 数据库时间戳到毫秒(std::int64_t 数据库时间戳) noexcept {
    // 旧源 数据转换:29-34：仅 ==0 是无时间哨兵（未填 0）才返回 0；
    // 负值照算（旧源口径 (-1-11644473600)*1000，宿主侧再按各自口径收敛），不能越权折叠。
    if (数据库时间戳 == 0) {
        return 0;
    }
    return (数据库时间戳 - 秒数_1601到1970) * 1000;
}

}  // namespace 迅捷搜::工具
