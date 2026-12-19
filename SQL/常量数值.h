// SQL/常量数值.h
// 常量数值的文本/浮点 → int64 折算口径（谓词折叠与 LIMIT/OFFSET 共用）。
#pragma once

#include <charconv>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

namespace 迅捷搜::SQL {

// 十进制整数文本（可带 +/-）→ int64。无数字位或超出 int64 范围返回 false，
// 不做静默饱和——调用方需要决定是报错还是按浮点路径继续。
inline bool 解析整数文本(std::string_view 文本, std::int64_t &出) noexcept {
    if (文本.empty()) return false;
    std::size_t 位 = 0;
    bool 负 = false;
    if (文本[0] == '+' || 文本[0] == '-') {
        负 = 文本[0] == '-';
        ++位;
        if (位 == 文本.size()) return false;
    }
    constexpr std::uint64_t 绝对值上限 = 9223372036854775808ULL;  // 2^63
    std::uint64_t 值 = 0;
    for (; 位 < 文本.size(); ++位) {
        const char 字符 = 文本[位];
        if (字符 < '0' || 字符 > '9') return false;
        const std::uint64_t 数字 = static_cast<std::uint64_t>(字符 - '0');
        if (值 > (绝对值上限 - 数字) / 10) return false;
        值 = 值 * 10 + 数字;
    }
    if (负) {
        出 = 值 == 绝对值上限 ? std::numeric_limits<std::int64_t>::min()
                             : -static_cast<std::int64_t>(值);
    } else {
        if (值 > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return false;
        出 = static_cast<std::int64_t>(值);
    }
    return true;
}

// double → int64，按数值排序语义饱和（不触发 C++ 未定义行为）：
//   NaN → 0；≥ 2^63 → INT64_MAX；≤ -2^63 → INT64_MIN；其余直接截断。
// 用途：SQL 时间列/整列比较的浮点常量折叠（如 ModTime > 1e30 应等价于“无命中”，
// 而不是溢出成 INT64_MIN 后把全表都判为命中）。
inline std::int64_t 双精度饱和转整数(double 值) noexcept {
    if (std::isnan(值)) return 0;
    constexpr double 上界 = 9223372036854775808.0;   // 2^63
    constexpr double 下界 = -9223372036854775808.0;  // -2^63
    if (值 >= 上界) return std::numeric_limits<std::int64_t>::max();
    if (值 <= 下界) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(值);
}

// 浮点列转文本的统一口径（CAST AS TEXT / 表达式求值共用）：
// 按 max_digits10 输出，避免单/双精度值落成整数截断文本。
inline std::string 浮点数值文本(double 值) {
    char 缓冲[64];
    const auto 转换 = std::to_chars(缓冲, 缓冲 + sizeof(缓冲), 值,
                                    std::chars_format::general,
                                    std::numeric_limits<double>::max_digits10);
    if (转换.ec == std::errc()) return std::string(缓冲, 转换.ptr);
    return std::to_string(值);
}

// 整数语义的文本常量（LIMIT/OFFSET、SUBSTRING 参数等）：
//   - 纯十进制整数走 解析整数文本，INT64_MIN/MAX 精确；
//   - 浮点记法（1e19、1.0）只接受“整值”（trunc==值），非整值（1.9）返回 false，
//     由调用方报“只支持整数常量”，不再静默截断。
inline bool 解析整值文本(std::string_view 文本, std::int64_t &出) noexcept {
    if (解析整数文本(文本, 出)) return true;
    if (文本.empty()) return false;
    std::string 缓冲(文本);
    char *尾 = nullptr;
    const double 值 = std::strtod(缓冲.c_str(), &尾);
    if (尾 == 缓冲.c_str() || *尾 != '\0' || !std::isfinite(值) || std::trunc(值) != 值) {
        return false;
    }
    出 = 双精度饱和转整数(值);
    return true;
}

// SUBSTRING(文本 FROM 起点 FOR 长度) 的 0 基起点/长度参数。参数2 < 0 表示未给长度
//（到文尾），显式长度 0 保持 0，不能再拿 0 兼作“到文尾”。起点 <= 0 时越界位置计入长度：
// SUBSTRING('abc',0,2)='a'、SUBSTRING('abc',0,1)=''；全程避免 int64 加/减溢出。
inline void 子串范围参数(std::int64_t 起点, bool 有长度, std::int64_t 长度,
                       std::int64_t &参数1, std::int64_t &参数2) noexcept {
    if (!有长度) {
        参数1 = 起点 <= 1 ? 0 : 起点 - 1;
        参数2 = -1;
        return;
    }
    if (起点 <= 0) {
        参数1 = 0;
        const std::int64_t 阈值 = 1 - 长度;
        参数2 = 起点 <= 阈值 ? 0 : 长度 + 起点 - 1;
        return;
    }
    参数1 = 起点 <= 1 ? 0 : 起点 - 1;
    参数2 = 长度;
}

// 按 SUBSTRING 编译后的 0 基起点/长度按 UTF-8 字符取文本视图；参数2 < 0 表示到文尾。
// SQL SUBSTRING 按字符计，不能按字节切（否则中文文件名会被切坏）。
inline std::string_view 子串视图(std::string_view 文本, std::int64_t 参数1,
                              std::int64_t 参数2) noexcept {
    const std::size_t 起点字符 =
        参数1 <= 0 ? 0 : static_cast<std::size_t>(参数1);
    std::size_t 第几个 = 0;
    std::size_t 起始字节 = 文本.size();
    std::size_t 结束字节 = 文本.size();
    for (std::size_t i = 0; i < 文本.size();) {
        if (第几个 == 起点字符) 起始字节 = i;
        if (参数2 >= 0 && 第几个 >= 起点字符 &&
            第几个 - 起点字符 == static_cast<std::size_t>(参数2)) {
            结束字节 = i;
            break;
        }
        const unsigned char c = static_cast<unsigned char>(文本[i]);
        std::size_t 步 = 1;
        if ((c & 0xE0) == 0xC0) 步 = 2;
        else if ((c & 0xF0) == 0xE0) 步 = 3;
        else if ((c & 0xF8) == 0xF0) 步 = 4;
        i += std::min(步, 文本.size() - i);
        ++第几个;
    }
    if (起始字节 > 结束字节) return {};
    return 文本.substr(起始字节, 结束字节 - 起始字节);
}

}  // namespace 迅捷搜::SQL
