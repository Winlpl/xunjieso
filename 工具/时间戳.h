// 工具/时间戳.h
// 旧源：数据转换:7（取时间戳_数据库）、:21（时间戳到时间标准时间）、:34（数据库时间戳到毫秒）
// 口径：数据库时间戳 = 相对 1601-01-01 0:0:0 UTC 的**秒数**；落盘只存 5 字节。
//       OLE 自动日期以 1899-12-30 为基准（25569 = 1970-01-01 的 OLE 序列号）。
//       时区偏移由平台层提供（Bias 分钟，UTC+8 → -480），本模块只做纯算术，不碰 OS API。
#pragma once

#include <cstdint>

namespace 迅捷搜::工具 {

inline constexpr std::int64_t 天数_1899到1970 = 25569;
inline constexpr std::int64_t 秒数_1601到1970 = 11644473600LL;
inline constexpr std::int64_t 天数_1601到1899 = 109205;  // 1601-01-01 的 OLE 日期 = -109205

// 本地 OLE 日期 → 1601 起 UTC 秒（与旧 取时间戳_数据库 等价）
// 偏移分钟 = 系统 Bias（东八区 -480）
std::int64_t 取时间戳_数据库(double OLE日期, int 偏移分钟) noexcept;

// 1601 起 UTC 秒 → 本地 OLE 日期（与旧 时间戳到时间标准时间 互逆）
double 时间戳到OLE日期(std::int64_t 数据库时间戳, int 偏移分钟) noexcept;

// 1601 起 UTC 秒 → 1970 起的毫秒（0 保持 0，与旧实现一致）
std::int64_t 数据库时间戳到毫秒(std::int64_t 数据库时间戳) noexcept;

}  // namespace 迅捷搜::工具
