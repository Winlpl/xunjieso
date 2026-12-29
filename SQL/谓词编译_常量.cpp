// SQL/谓词编译_常量.cpp
// 从 谓词编译.cpp 拆出：列/函数解析、常量折叠、时间常量与 LIKE ESCAPE。
#include "谓词编译内部.h"

#include "AST工具.h"
#include "常量数值.h"
#include "高亮.h"
#include "谓词.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../公共/JSON读取.h"
#include "../平台/平台.h"
#include "../算法/文本特征.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"

namespace 迅捷搜::SQL {

using 迅捷搜::公共::JSON值;
using 迅捷搜::公共::JSON类型;

namespace 谓词编译内部 {

using AST::比不区分;
using AST::取数组元素;
using AST::取函数名末段;
using AST::取函数参数;
using AST::取sval;

// LIKE/ILIKE 常量字面量的字符存在位图；`%`/`_` 是通配跳过，`\x` 取字面 x。
// 与数据库行取值的「路径特征」共用 文本特征位，保证只做必要条件预筛，不产生漏行。
std::uint64_t LIKE常量特征(std::string_view 常量, bool 不区分大小写) {
    (void)不区分大小写;  // 文本特征64 的 0~25 字母位本身大小写合一，LIKE/ILIKE 共用
    std::string 字面量;
    字面量.reserve(常量.size());
    for (std::size_t i = 0; i < 常量.size(); ++i) {
        unsigned char 字符 = static_cast<unsigned char>(常量[i]);
        if (字符 == '\\' && i + 1 < 常量.size()) {
            字符 = static_cast<unsigned char>(常量[++i]);
        } else if (字符 == '%' || 字符 == '_') {
            continue;
        }
        字面量.push_back(static_cast<char>(字符));
    }
    return 算法::从文本创建(字面量);
}
// ---------- 列名表（旧源 SQL/SQL字段:16-123，顺序照搬）----------

// 旧源 SQL字段:145 取 fields[字段数-1]
bool 编译列引用(const JSON值 &columnRef, 列类型 &列, std::string &错误) {
    const JSON值 *fields = columnRef.取("fields");
    if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) {
        错误 = "列引用缺少字段";
        return false;
    }
    const std::string_view 名 = 取sval(fields->数组.back());
    if (名.empty()) {
        错误 = "列引用字段为空";
        return false;
    }
    列 = 列名到类型(名);
    if (列 == 列类型::未知) {
        错误 = "未知列名: " + std::string(名);
        return false;
    }
    return true;
}

谓词标量函数 函数名到谓词标量(std::string_view 名) {
    if (名 == "lower") return 谓词标量函数::小写;
    if (名 == "upper") return 谓词标量函数::大写;
    if (名 == "md5") return 谓词标量函数::MD5;
    if (名 == "length" || 名 == "char_length" || 名 == "character_length") return 谓词标量函数::长度;
    if (名 == "octet_length") return 谓词标量函数::字节长度;
    if (名 == "substring" || 名 == "substr") return 谓词标量函数::子串;
    if (名 == "coalesce") return 谓词标量函数::合并空;
    if (名 == "nullif") return 谓词标量函数::空值如果相等;
    return 谓词标量函数::无;
}

bool 取函数首列(const JSON值 *funcCall, 列类型 &列, std::string &错误) {
    const JSON值 *args = funcCall == nullptr ? nullptr : funcCall->取("args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.empty()) {
        错误 = "标量函数缺少参数";
        return false;
    }
    const JSON值 *arg = args->数组[0].取("ColumnRef");
    if (arg == nullptr) {
        错误 = "标量函数只支持列参数";
        return false;
    }
    return 编译列引用(*arg, 列, 错误);
}

bool 取函数第列(const JSON值 *node, std::size_t 序号, 列类型 &列, std::string &错误) {
    const JSON值 *args = node == nullptr ? nullptr : node->取("args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() <= 序号) {
        错误 = "标量函数缺少参数";
        return false;
    }
    const JSON值 *arg = args->数组[序号].取("ColumnRef");
    if (arg == nullptr) {
        错误 = "标量函数只支持列参数";
        return false;
    }
    return 编译列引用(*arg, 列, 错误);
}

// 编译 A_Const → 常量值（旧源 SQL编译 的常量取值）
bool 编译常量(const JSON值 &aConst, 常量值 &出, std::string &错误) {
    if (const JSON值 *ival = aConst.取("ival")) {
        出.是文本 = false;
        const JSON值 *数 = ival->取("ival");
        出.整数 = (数 != nullptr && 数->类型 == JSON类型::数字)
                      ? static_cast<std::int64_t>(数->数字)
                      : 0;
        出.文本 = std::to_string(出.整数);
        return true;
    }
    if (const JSON值 *fval = aConst.取("fval")) {
        出.是文本 = false;
        const std::string 数{fval->取文本("fval")};
        出.文本 = 数;
        // D-344：PostgreSQL 把超出 int32 范围的整数字面量落成 Float 节点（fval 是十进制文本，
        // 如 ModTime = 13439836818）。纯整数文本必须折回 int64，否则 整数 保持 0，
        // 时间列比较只读 常量.整数 → 大数字常量退化为 0（实测 =0 / >0 等同全表）。
        bool 纯整数 = !数.empty();
        for (const char 字符 : 数) {
            if ((字符 < '0' || 字符 > '9') && 字符 != '-' && 字符 != '+') {
                纯整数 = false;
                break;
            }
        }
        if (纯整数) {
            std::int64_t 整数值 = 0;
            if (解析整数文本(数, 整数值)) {
                出.是浮点 = false;
                出.整数 = 整数值;
                return true;
            }
            // 超出 int64 的十进制整数文本：退回浮点常量按数值比较，绝不能走
            // strtoll 静默饱和成 INT64_MAX（会把超界常量误当成恰好等于 int64 上界）。
            出.是浮点 = true;
            出.浮点 = std::strtod(数.c_str(), nullptr);
            return true;
        }
        出.是浮点 = true;
        出.浮点 = std::strtod(数.c_str(), nullptr);
        return true;
    }
    if (const JSON值 *sval = aConst.取("sval")) {
        出.是文本 = true;
        出.文本 = std::string(sval->取文本("sval"));
        return true;
    }
    if (const JSON值 *bval = aConst.取("boolval")) {
        // true → {"boolval":true}；false → {}（libpg_query 省略假值字段）
        出.是文本 = false;
        出.整数 = 0;
        const JSON值 *真 = bval->取("boolval");
        出.整数 = (真 != nullptr && 真->布尔) ? 1 : 0;
        出.文本 = 出.整数 != 0 ? "true" : "false";
        return true;
    }
    if (aConst.取("isnull") != nullptr) {
        出.是空值 = true;
        return true;
    }
    错误 = "不支持的常量";
    return false;
}

// P1-18 旧源 vpkg_SQL编译.cpp:3578-3634：按列类型把文本常量折叠成整数。
// 尺寸支持 KB/MB/GB/TB 与 千/兆/吉/太；日期是朴素 UTC。
// D-414：非法文本不再静默折 0（旧实现 `Size='abc'` 等价于 `Size=0`，会命中大量行）。
// 语法：可选正负号 + 十进制数字（可带一个小数点）→ 可选空格 → 尺寸单位。
// 纯数字（无单位）必须能精确落成 int64；带单位允许小数并按字节截断。
bool 解析数值文本(std::string_view 文本, std::int64_t &值) {
    while (!文本.empty() && (文本.front() == ' ' || 文本.front() == '\t')) {
        文本.remove_prefix(1);
    }
    while (!文本.empty() && (文本.back() == ' ' || 文本.back() == '\t')) {
        文本.remove_suffix(1);
    }
    if (文本.empty()) return false;

    std::size_t 位 = 0;
    if (文本[位] == '+' || 文本[位] == '-') {
        ++位;
        if (位 == 文本.size()) return false;
    }
    std::size_t 数字位 = 0;
    bool 有小数点 = false;
    while (位 < 文本.size()) {
        const char 字符 = 文本[位];
        if (字符 >= '0' && 字符 <= '9') {
            ++数字位;
            ++位;
            continue;
        }
        if (字符 == '.' && !有小数点) {
            有小数点 = true;
            ++位;
            continue;
        }
        break;
    }
    if (数字位 == 0) return false;

    const std::string_view 数串 = 文本.substr(0, 位);
    std::string_view 后缀 = 文本.substr(位);
    while (!后缀.empty() && (后缀.front() == ' ' || 后缀.front() == '\t')) {
        后缀.remove_prefix(1);
    }
    while (!后缀.empty() && (后缀.back() == ' ' || 后缀.back() == '\t')) {
        后缀.remove_suffix(1);
    }

    if (后缀.empty()) {
        // 无单位：小数/指数写法也必须是整值（1.0 收，1.5 拒），整数走 int64 精确解析。
        return 解析整值文本(数串, 值);
    }

    std::string 单位(后缀);
    for (auto &字符 : 单位) {
        if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<char>(字符 + 32);
    }
    std::int64_t 倍数 = 0;
    if (单位 == "kb" || 单位 == "k" || 单位 == "千") 倍数 = 1024LL;
    else if (单位 == "mb" || 单位 == "m" || 单位 == "兆") 倍数 = 1024LL * 1024;
    else if (单位 == "gb" || 单位 == "g" || 单位 == "吉") 倍数 = 1024LL * 1024 * 1024;
    else if (单位 == "tb" || 单位 == "t" || 单位 == "太") 倍数 = 1024LL * 1024 * 1024 * 1024;
    else if (单位 == "byte" || 单位 == "b") 倍数 = 1;
    else return false;

    std::string 数文本(数串);
    char *尾 = nullptr;
    const double 数量 = std::strtod(数文本.c_str(), &尾);
    if (尾 != 数文本.c_str() + 数文本.size() || !std::isfinite(数量)) return false;
    // 尺寸实际只到 TB 级；超大/NaN 按 int64 饱和，仍保持“恒真/恒假”而不是回绕。
    值 = 双精度饱和转整数(数量 * static_cast<double>(倍数));
    return true;
}

// 时间常量的域归一。时间列在比较端读 取时间秒()（UTC 1970 秒，10 位），
// 而 SELECT ModTime 输出的是 13 位 Unix 毫秒（取时间毫秒）——把查出来的值直接回写 WHERE
// 会因两侧差 1000 倍恒成空集。这里按量级自动归一：
//   1e11 ~ 1e14 视为毫秒（1973 年 ~ 公元 5138 年，真实文件时间只会落在这段），折算成秒；
//   超出 1e14 的是 1e30 这类“无穷大”饱和值，保持原值（仍恒真/恒假，语义不变）。
// 10 位秒（<= 1e10）原样不动，历史写法与既有查询零影响。
std::int64_t 时间常量归一到秒(std::int64_t 值) {
    constexpr std::int64_t 毫秒下限 = 100000000000LL;       // 1e11
    constexpr std::int64_t 毫秒上限 = 100000000000000LL;    // 1e14
    if (值 >= 毫秒下限 && 值 <= 毫秒上限) return 值 / 1000;
    if (值 <= -毫秒下限 && 值 >= -毫秒上限) return 值 / 1000;
    return 值;
}

bool 按列折叠常量(列类型 列, 常量值 &常量, std::string &错误) {
    if (常量.是空值) {
        错误 = "比较右侧不能是 NULL（请用 IS NULL / IS NOT NULL）";
        return false;
    }
    if (是否文本列(列)) {
        // 旧源 设置常量值 对文本列统一走 取常量文本：数字字面量转十进制文本、布尔转 true/false。
        // 编译常量 已把原始字面量文本写入 常量.文本；这里只负责切回文本态，避免求值端
        // 读未使用的空串把 `Ext = 0` 误当成 `Ext = ''`。
        if (!常量.是文本) {
            常量.是文本 = true;
            常量.是浮点 = false;
            常量.浮点 = 0.0;
        }
        return true;
    }
    if (是自定义列(列)) {
        const std::int32_t 类型 = 自定义列类型值(列);
        if (类型 == 7 || 类型 == 8 || 类型 == 9) {
            if (常量.是文本) {
                std::int64_t 值 = 0;
                if (!解析自定义时间文本(列, 常量.文本, 值)) {
                    错误 = "时间常量不是合法日期/时间: " + 常量.文本;
                    return false;
                }
                常量.整数 = 值;
                常量.是文本 = false;
                常量.是浮点 = false;
                常量.浮点 = 0.0;
                return true;
            }
            if (常量.是浮点) {
                常量.整数 = 双精度饱和转整数(常量.浮点);
                常量.是浮点 = false;
                常量.浮点 = 0.0;
            }
            return true;
        }
        if (类型 == 5 || 类型 == 6) {
            if (常量.是文本) {
                const char *起 = 常量.文本.c_str();
                char *尾 = nullptr;
                const double 值 = std::strtod(起, &尾);
                if (尾 == 起 || 尾 == nullptr || *尾 != '\0' || !std::isfinite(值)) {
                    错误 = "浮点常量不是合法数值: " + 常量.文本;
                    return false;
                }
                常量.浮点 = 值;
                常量.是浮点 = true;
                常量.整数 = 双精度饱和转整数(值);
                常量.是文本 = false;
            }
            return true;
        }
        if (类型 == 4) {
            if (常量.是文本) {
                std::string 文本(常量.文本);
                for (char &字符 : 文本) {
                    if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<char>(字符 + 32);
                }
                常量.整数 = (文本 != "0" && 文本 != "" && 文本 != "false") ? 1 : 0;
                常量.是文本 = false;
            }
            return true;
        }
        if (类型 == 2 || 类型 == 3) {
            if (常量.是文本) {
                std::int64_t 值 = 0;
                const auto 结果 = std::from_chars(常量.文本.data(),
                                                  常量.文本.data() + 常量.文本.size(), 值);
                if (结果.ec != std::errc() || 结果.ptr != 常量.文本.data() + 常量.文本.size()) {
                    错误 = "整数常量不是合法数值: " + 常量.文本;
                    return false;
                }
                常量.整数 = 值;
                常量.是文本 = false;
            } else if (常量.是浮点) {
                常量.整数 = 双精度饱和转整数(常量.浮点);
                常量.是浮点 = false;
                常量.浮点 = 0.0;
            }
            return true;
        }
        return true;
    }
    if (是否时间列(列)) {
        if (!常量.是文本) {
            // D-344：时间列的数字常量按**UTC 1970 秒**解释——与比较端 取时间秒() 同域，
            // 也与文本日期（解析时间秒 折算成 1970 秒）同域。大整数常量可能是 PG 的 fval
            // （见 编译常量），这里统一折成 int64，绝不把 整数 留成 0。
            // D-345：浮点常量必须按数值语义饱和（1e30 → INT64_MAX），直接 static_cast
            // 越界在 MSVC 上产出 INT64_MIN，会把 `ModTime > 1e30` 变成“全表命中”。
            // 13 位毫秒常量（SELECT ModTime 的输出域）经 时间常量归一到秒 折回秒。
            常量.整数 = 常量.是浮点 ? 双精度饱和转整数(常量.浮点) : 常量.整数;
            常量.整数 = 时间常量归一到秒(常量.整数);
            常量.是浮点 = false;
            常量.浮点 = 0.0;
            return true;
        }
        std::int64_t 秒 = 0;
        if (!解析时间秒(常量.文本, 秒)) {
            错误 = "时间常量不是合法日期: " + 常量.文本;
            return false;
        }
        常量.整数 = 秒;
        常量.是文本 = false;
        return true;
    }
    if (!常量.是文本) return true;
    if (列 == 列类型::是否为目录) {
        std::string 文本(常量.文本);
        for (auto &字符 : 文本) {
            if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<char>(字符 + 32);
        }
        常量.整数 = (文本 != "0" && 文本 != "" && 文本 != "false") ? 1 : 0;
        常量.是文本 = false;
        return true;
    }
    if (列 == 列类型::文件大小 || 列 == 列类型::文件评分) {
        std::int64_t 数值 = 0;
        if (!解析数值文本(常量.文本, 数值)) {
            错误 = "数字常量不是合法数值: " + 常量.文本;
            return false;
        }
        常量.整数 = 数值;
        常量.是文本 = false;
        return true;
    }
    // 其余内置非文本列（ID、ParentID、文件编号、Depth、Tree*/Child* 等整数/计数列）：
    // 文本常量必须按整数严格解析并折叠，不能保留 是文本 让求值端拿未赋值的 常量.整数（恒 0）比较。
    if (列 != 列类型::未知 && !是否文本列(列)) {
        std::int64_t 值 = 0;
        const auto 结果 = std::from_chars(常量.文本.data(),
                                          常量.文本.data() + 常量.文本.size(), 值);
        if (结果.ec != std::errc() || 结果.ptr != 常量.文本.data() + 常量.文本.size()) {
            错误 = "整数常量不是合法数值: " + 常量.文本;
            return false;
        }
        常量.整数 = 值;
        常量.是文本 = false;
    }
    return true;
}

// 公历日数 → 年/月/日（Howard Hinnant civil_from_days）
void 日数到年月日(std::int64_t 日数, int &年, int &月, int &日) {
    日数 += 719468;
    const std::int64_t 纪元 = (日数 >= 0 ? 日数 : 日数 - 146096) / 146097;
    const std::int64_t 纪元内 = 日数 - 纪元 * 146097;
    const std::int64_t 年纪元内 = (纪元内 - 纪元内 / 1460 + 纪元内 / 36524 - 纪元内 / 146096) / 365;
    const std::int64_t 年调 = 年纪元内 + 纪元 * 400;
    const std::int64_t 年日 = 纪元内 - (365 * 年纪元内 + 年纪元内 / 4 - 年纪元内 / 100);
    const std::int64_t 月调 = (5 * 年日 + 2) / 153;
    日 = static_cast<int>(年日 - (153 * 月调 + 2) / 5 + 1);
    月 = static_cast<int>(月调 < 10 ? 月调 + 3 : 月调 - 9);
    年 = static_cast<int>(年调 + (月 <= 2 ? 1 : 0));
}

bool 日数到时间戳(int 年, int 月, int 日, std::int64_t &秒) {
    char 文本[32];
    std::snprintf(文本, sizeof(文本), "%04d-%02d-%02d 00:00:00", 年, 月, 日);
    return 解析时间秒(文本, 秒);
}

// DATE_TRUNC('单位', 列/时间常量)：校验实参并给出单位、列侧或常量侧时间值。
// 失败时写入具体错误与最先命中的节点位置，不再静默回落到“不支持该标量函数”。
bool 取日期截断调用(const JSON值 &函数, std::string_view &单位, 列类型 &列, bool &列在左,
                    std::int64_t &时间常量, int &常量位置, std::string &错误,
                    int &错误位置) {
    if (取函数名末段(&函数) != "date_trunc") return false;
    const JSON值 *args = 函数.取("args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.empty()) {
        错误 = "DATE_TRUNC 缺少单位参数";
        错误位置 = AST::取位置(&函数);
        return false;
    }
    if (const JSON值 *多余 = AST::取函数多余参数(&函数, 2)) {
        错误 = "DATE_TRUNC 只支持两个参数";
        错误位置 = AST::取位置(多余);
        return false;
    }
    if (args->数组.size() < 2) {
        错误 = "DATE_TRUNC 缺少时间参数";
        错误位置 = AST::取位置(&函数);
        return false;
    }
    const JSON值 *单位参数 = &args->数组[0];
    const JSON值 *单位常量 = 单位参数->取("A_Const");
    if (单位常量 == nullptr || 单位常量->取("sval") == nullptr) {
        错误 = "DATE_TRUNC 单位必须是字符串常量";
        错误位置 = AST::取位置(单位参数);
        return false;
    }
    单位 = 单位常量->取("sval") != nullptr ? 单位常量->取("sval")->取文本("sval")
                                            : 单位常量->取文本("sval");
    std::string 单位小写(单位);
    for (auto &字符 : 单位小写) {
        字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
    }
    // WHERE 的 DATE_TRUNC 等式走 [起点, 下一格) 范围编译，只支持日/周/月/年四档。
    if (单位小写 != "day" && 单位小写 != "days" && 单位小写 != "week" &&
        单位小写 != "weeks" && 单位小写 != "month" && 单位小写 != "months" &&
        单位小写 != "year" && 单位小写 != "years") {
        错误 = "WHERE DATE_TRUNC 等式单位不支持: ";
        错误 += 单位;
        错误位置 = AST::取位置(单位参数);
        return false;
    }
    const JSON值 *值节点 = &args->数组[1];
    if (const JSON值 *引用 = 值节点->取("ColumnRef")) {
        if (!编译列引用(*引用, 列, 错误)) {
            错误位置 = AST::取位置(引用);
            return false;
        }
        // 自定义时间列是独立存储域（天数/当天毫秒/UTC 毫秒），不能套内置 1601 秒区间截断。
        if (!是否时间列(列) || 是自定义时间列(列)) {
            错误 = "DATE_TRUNC 目标必须是内置时间列(ModTime/CreateTime/AccessTime)";
            错误位置 = AST::取位置(值节点);
            return false;
        }
        列在左 = true;
        return true;
    }
    // 常量侧（如 DATE_TRUNC('day', NOW())）：编译期取值。
    int 局部位置 = -1;
    if (!取时间常量值(*值节点, 时间常量, 错误, &局部位置)) {
        if (错误.empty()) 错误 = "DATE_TRUNC 第二参数必须是时间常量或内置时间列";
        错误位置 = 局部位置 >= 0 ? 局部位置 : AST::取位置(值节点);
        return false;
    }
    常量位置 = AST::取位置(值节点);
    return true;
}

bool 计算截断区间(std::string_view 单位文本, std::int64_t 时间, std::int64_t &起点,
                  std::int64_t &下一格) {
    std::string 单位(单位文本);
    for (auto &字符 : 单位) {
        if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<char>(字符 + 32);
    }
    // 旧源 rg_JieDuanShiJianChuo：年/月/周/日按**本地民用**取界——先把 UTC 秒换成本地
    // 民用 naive 秒（-Bias*60），在民用域取界后加回 Bias*60 输出 UTC 域界值。
    // 本地民用时间换算/日历分解只在公元 0..9999 内有意义，同时避免极端 int64
    // 常量在 时间-偏移秒 发生有符号溢出 UB。
    const std::int64_t 偏移秒 = static_cast<std::int64_t>(平台::取时区偏移分钟()) * 60;
    constexpr std::int64_t 最小本地秒 = -62167219200LL;   // 0000-01-01 00:00:00
    constexpr std::int64_t 最大本地秒 = 253402300799LL;   // 9999-12-31 23:59:59
    if (时间 < 最小本地秒 + 偏移秒 || 时间 > 最大本地秒 + 偏移秒) return false;
    const std::int64_t 本地时间 = 时间 - 偏移秒;
    std::int64_t 日数 = 本地时间 / 86400;
    // floor 修正必须判 本地时间（除法所在域），不是 UTC 时间：UTC+8 下 时间=3600 →
    // 本地时间=-25200，截断得 0 应修正 -1；判 UTC 时间会漏修正致日界错一天。
    if (本地时间 < 0 && 本地时间 % 86400 != 0) --日数;
    int 年 = 0, 月 = 0, 日 = 0;
    日数到年月日(日数, 年, 月, 日);
    if (单位 == "day" || 单位 == "days") {
        if (!日数到时间戳(年, 月, 日, 起点)) return false;
        // 下一格直接 +86400（固定偏移模型下日界恒隔 86400 秒）：走 日+1 日历文本会在
        // 月末 31 号产出 "…-32" 被 解析时间秒 拒绝（日>31），致整个谓词编译失败。
        下一格 = 起点 + 86400;
        return true;
    }
    if (单位 == "week" || 单位 == "weeks") {
        // 1970-01-01 是周四；周一为一周起点。
        const std::int64_t 星期偏移 = ((日数 + 3) % 7 + 7) % 7;
        const std::int64_t 周一 = 日数 - 星期偏移;
        int 周年 = 0, 周月 = 0, 周日 = 0;
        日数到年月日(周一, 周年, 周月, 周日);
        if (!日数到时间戳(周年, 周月, 周日, 起点)) return false;
        下一格 = 起点 + 7 * 86400;  // 同 day：避免 周日+7 日历溢出
        return true;
    }
    if (单位 == "month" || 单位 == "months") {
        if (!日数到时间戳(年, 月, 1, 起点)) return false;
        const int 下年 = (月 == 12) ? 年 + 1 : 年;
        const int 下月 = (月 == 12) ? 1 : 月 + 1;
        return 日数到时间戳(下年, 下月, 1, 下一格);
    }
    if (单位 == "year" || 单位 == "years") {
        // 日数到时间戳 → 解析时间秒 已含 +Bias*60，界值直接是 UTC 域的本地零点
        if (!日数到时间戳(年, 1, 1, 起点)) return false;
        return 日数到时间戳(年 + 1, 1, 1, 下一格);
    }
    return false;
}

// P1-17 旧源 vpkg_SQL编译.cpp:2697-2823：DATE_TRUNC(单位,列) = DATE_TRUNC(单位,时间值)
// 编译成 [起点, 下一格) 两条比较，避免逐行做日期截断。
std::unique_ptr<谓词> 尝试编译日期截断等式(const JSON值 &表达式, std::string &错误,
                                       int &错误位置, bool &已识别) {
    已识别 = false;
    错误位置 = -1;
    if (表达式.取文本("kind") != "AEXPR_OP") return nullptr;
    const JSON值 *左 = 表达式.取("lexpr");
    const JSON值 *右 = 表达式.取("rexpr");
    if (左 == nullptr || 右 == nullptr) return nullptr;
    const JSON值 *左函数 = 左->取("FuncCall");
    // 只接管左侧为 DATE_TRUNC 的比较；其余 A_Expr 原样交回通用编译，不动既有口径。
    if (左函数 == nullptr || 取函数名末段(左函数) != "date_trunc") return nullptr;
    已识别 = true;

    std::string_view 操作符;
    if (const JSON值 *名 = 表达式.取("name");
        名 != nullptr && 名->类型 == JSON类型::数组 && !名->数组.empty()) {
        操作符 = 名->数组[0].取("String") != nullptr
                     ? 名->数组[0].取("String")->取文本("sval")
                     : 名->数组[0].取文本("sval");
    }
    if (操作符 != "=") {
        错误 = "WHERE DATE_TRUNC 只支持等值比较";
        错误位置 = AST::取位置(左函数);
        return nullptr;
    }

    std::string_view 左单位, 右单位;
    列类型 左列 = 列类型::未知, 右列 = 列类型::未知;
    bool 左有列 = false, 右有列 = false;
    std::int64_t 左常量 = 0, 右常量 = 0;
    int 左常量位置 = -1, 右常量位置 = -1;
    if (!取日期截断调用(*左函数, 左单位, 左列, 左有列, 左常量, 左常量位置,
                        错误, 错误位置)) {
        return nullptr;
    }
    const JSON值 *右函数 = 右->取("FuncCall");
    if (右函数 == nullptr || 取函数名末段(右函数) != "date_trunc") {
        错误 = "WHERE DATE_TRUNC 等式两侧必须都使用 DATE_TRUNC";
        错误位置 = AST::取位置(右);
        if (错误位置 < 0) 错误位置 = AST::取位置(左函数);
        return nullptr;
    }
    if (!取日期截断调用(*右函数, 右单位, 右列, 右有列, 右常量, 右常量位置,
                        错误, 错误位置)) {
        return nullptr;
    }
    std::string 左单位小写(左单位), 右单位小写(右单位);
    for (auto &字符 : 左单位小写) {
        字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
    }
    for (auto &字符 : 右单位小写) {
        字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
    }
    if (左单位小写 != 右单位小写) {
        错误 = "WHERE DATE_TRUNC 等式两侧单位必须一致";
        const JSON值 *右单位节点 = 取函数参数(右函数, 0);
        错误位置 = AST::取位置(右单位节点);
        if (错误位置 < 0) 错误位置 = AST::取位置(右函数);
        return nullptr;
    }
    if (左有列 == 右有列) {
        错误 = "WHERE DATE_TRUNC 等式必须一侧为时间列、一侧为时间常量";
        错误位置 = AST::取位置(右函数);
        return nullptr;
    }

    const 列类型 列 = 左有列 ? 左列 : 右列;
    const std::int64_t 时间 = 左有列 ? 右常量 : 左常量;
    std::int64_t 起点 = 0, 下一格 = 0;
    if (!计算截断区间(右单位小写, 时间, 起点, 下一格)) {
        错误 = "DATE_TRUNC 时间常量超出可截断范围";
        错误位置 = 左有列 ? 右常量位置 : 左常量位置;
        return nullptr;
    }

    auto 与 = std::make_unique<谓词>();
    与->类型 = 谓词类型::与;
    与->子.resize(2);
    与->子[0].类型 = 谓词类型::比较;
    与->子[0].列 = 列;
    与->子[0].列是文本 = 是否文本列(列);
    与->子[0].列是时间 = 是否时间列(列);
    与->子[0].运算 = 比较运算::大于等于;
    与->子[0].常量.整数 = 起点;
    与->子[1].类型 = 谓词类型::比较;
    与->子[1].列 = 列;
    与->子[1].列是文本 = 是否文本列(列);
    与->子[1].列是时间 = 是否时间列(列);
    与->子[1].运算 = 比较运算::小于;
    与->子[1].常量.整数 = 下一格;
    return 与;
}

// P1-16 旧源 vpkg_SQL编译.cpp:2178-2505：NOW/CURRENT_DATE/INTERVAL 与日期算术
// 在编译期折叠成时间戳常量，运行期零函数调用。
std::int64_t 当前时间秒(bool 仅日期) {
    std::time_t 现在 = std::time(nullptr);
    if (!仅日期) {
        return static_cast<std::int64_t>(现在);
    }
    // 旧源 CURRENT_DATE = QuShiJianChuo(ToDate(GetCurrentDateTime() 的本地 Y-M-D, 0,0,0))
    //（vpkg_SQL编译.cpp:2263-2271）：本地今天零点。解法：用本地时间取 Y-M-D，
    // 解析时间秒 内含 +Bias*60 → 结果=本地零点的 UTC 1970 秒。
    std::tm 世界{};
    (void)迅捷搜::平台::本地时间(&现在, 世界);
    char 文本[64];
    std::snprintf(文本, sizeof(文本), "%04d-%02d-%02d 00:00:00",
                  世界.tm_year + 1900, 世界.tm_mon + 1, 世界.tm_mday);
    std::int64_t 秒 = 0;
    if (!解析时间秒(文本, 秒)) return static_cast<std::int64_t>(现在);
    return 秒;
}

bool 是当前时间函数(std::string_view 名) {
    return 名 == "now" || 名 == "current_timestamp" || 名 == "localtimestamp" ||
           名 == "transaction_timestamp" || 名 == "statement_timestamp" ||
           名 == "clock_timestamp" || 名 == "current_time" || 名 == "localtime" ||
           名 == "current_date";
}

bool 是日期函数(std::string_view 名) {
    return 名 == "current_date";
}

bool 解析间隔文本(std::string_view 文本, std::int64_t &秒) {
    while (!文本.empty() && (文本.front() == ' ' || 文本.front() == '\t')) {
        文本.remove_prefix(1);
    }
    while (!文本.empty() && (文本.back() == ' ' || 文本.back() == '\t')) {
        文本.remove_suffix(1);
    }
    if (文本.empty()) {
        秒 = 0;
        return true;
    }
    std::size_t 位 = 0;
    if (文本[位] == '+' || 文本[位] == '-') ++位;
    const std::size_t 数字起 = 位;
    while (位 < 文本.size() && 文本[位] >= '0' && 文本[位] <= '9') ++位;
    if (位 == 数字起) return false;
    std::int64_t 数值 = 0;
    // 用 解析整数文本 而不是 from_chars：后者对带符号整数不接受前导 '+'，
    // 会把合法的 INTERVAL '+5 days' 误判成非法间隔；同时统一处理 int64 溢出。
    if (!解析整数文本(文本.substr(0, 位), 数值)) return false;
    while (位 < 文本.size() && (文本[位] == ' ' || 文本[位] == '\t')) ++位;
    if (位 == 文本.size()) {
        秒 = 数值;
        return true;
    }
    std::string 单位(文本.substr(位));
    for (auto &字符 : 单位) {
        if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<char>(字符 + 32);
    }
    std::int64_t 倍数 = 0;
    if (单位 == "day" || 单位 == "days") 倍数 = 86400;
    else if (单位 == "hour" || 单位 == "hours") 倍数 = 3600;
    else if (单位 == "week" || 单位 == "weeks") 倍数 = 604800;
    else if (单位 == "minute" || 单位 == "minutes") 倍数 = 60;
    else if (单位 == "second" || 单位 == "seconds") 倍数 = 1;
    else if (单位 == "month" || 单位 == "months") 倍数 = 2592000;
    else if (单位 == "year" || 单位 == "years") 倍数 = 31536000;
    else return false;
    if (数值 > 0 && 数值 > std::numeric_limits<std::int64_t>::max() / 倍数) return false;
    if (数值 < 0 && 数值 < std::numeric_limits<std::int64_t>::min() / 倍数) return false;
    秒 = 数值 * 倍数;
    return true;
}

namespace {

std::string_view 取类型转换末段名(const JSON值 &类型转换) {
    const JSON值 *类型名 = 类型转换.取("typeName");
    const JSON值 *名们 = 类型名 == nullptr ? nullptr : 类型名->取("names");
    if (名们 == nullptr || 名们->类型 != JSON类型::数组 || 名们->数组.empty()) return {};
    const JSON值 *末名 = 名们->数组.back().取("String");
    return 末名 != nullptr ? 末名->取文本("sval") : std::string_view{};
}

bool 是日期时间类型名(std::string_view 名) {
    return 名 == "date" || 名 == "timestamp" || 名 == "timestamptz";
}

bool 取字符串常量文本(const JSON值 *常量, std::string_view &文本) {
    if (常量 == nullptr) return false;
    const JSON值 *sv = 常量->取("sval");
    if (sv == nullptr) return false;
    if (sv->类型 == JSON类型::对象) {
        文本 = sv->取文本("sval");
        return true;
    }
    if (sv->类型 == JSON类型::字符串) {
        文本 = sv->字符串;
        return true;
    }
    return false;
}

}  // namespace

bool 是日期时间字面量(const JSON值 *节点) {
    if (节点 == nullptr) return false;
    const JSON值 *类型转换 = 节点->取("TypeCast");
    if (类型转换 == nullptr || !是日期时间类型名(取类型转换末段名(*类型转换))) return false;
    const JSON值 *参数 = 类型转换->取("arg");
    return 参数 != nullptr && 参数->取("A_Const") != nullptr;
}

bool 取时间偏移秒(const JSON值 &节点, std::int64_t &秒, std::string &错误,
                int *错误位置) {
    if (const JSON值 *类型转换 = 节点.取("TypeCast")) {
        const JSON值 *参数 = 类型转换->取("arg");
        if (参数 != nullptr) {
            // 只把 INTERVAL 类型转换当作时间偏移；任意 CAST('7 days' AS TEXT) 不能被
            // 当成 INTERVAL 折叠（否则 NOW() + CAST('604800' AS BIGINT) 会静默算偏移）。
            const std::string_view 类型名文本 = 取类型转换末段名(*类型转换);
            if (类型名文本 != "interval") return false;
            if (const JSON值 *常量 = 参数->取("A_Const")) {
                if (常量->取("isnull") != nullptr) {
                    错误 = "INTERVAL 常量不能是 NULL";
                    if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
                    return false;
                }
                std::string_view 文本;
                if (!取字符串常量文本(常量, 文本)) {
                    错误 = "INTERVAL 常量必须是字符串";
                    if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
                    return false;
                }
                if (!解析间隔文本(文本, 秒)) {
                    错误 = "INTERVAL 文本不是合法间隔: " + std::string(文本);
                    if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
                    return false;
                }
                return true;
            }
        }
    }
    if (const JSON值 *常量 = 节点.取("A_Const")) {
        // 整数 0 在 protobuf JSON 里是 {"ival":{}}（内层数字被省略），不能靠内层数字
        // 是否非空来判断，否则 NOW() + 0 会被拒成“右侧不是常量”。
        if (常量->取("ival") != nullptr) {
            std::int64_t 天数整数 = 0;
            if (!AST::取常量整数(常量, 天数整数)) {
                错误 = "时间偏移溢出";
                if (错误位置 != nullptr) *错误位置 = AST::取位置(&节点);
                return false;
            }
            if (天数整数 > std::numeric_limits<std::int64_t>::max() / 86400 ||
                天数整数 < std::numeric_limits<std::int64_t>::min() / 86400) {
                错误 = "时间偏移溢出";
                if (错误位置 != nullptr) *错误位置 = AST::取位置(&节点);
                return false;
            }
            秒 = 天数整数 * 86400;  // 原版裸整数按天
            return true;
        }
        const JSON值 *fval = 常量->取("fval");
        if (fval != nullptr) {
            constexpr double 双精度上限 = 9223372036854775808.0;
            const double 秒值 = std::strtod(std::string(fval->取文本("fval")).c_str(), nullptr) * 86400.0;
            if (!std::isfinite(秒值) || 秒值 >= 双精度上限 || 秒值 < -双精度上限) {
                错误 = "时间偏移溢出";
                if (错误位置 != nullptr) *错误位置 = AST::取位置(&节点);
                return false;
            }
            秒 = static_cast<std::int64_t>(秒值);
            return true;
        }
    }
    return false;
}

// 时间算术出错时定位到真正的常量字面量：TypeCast(INTERVAL '...') 外层可能带关键字位置。
int 时间操作数位置(const JSON值 &节点) {
    if (const JSON值 *类型转换 = 节点.取("TypeCast")) {
        const JSON值 *参数 = 类型转换->取("arg");
        if (参数 != nullptr) {
            const int 参数位置 = AST::取位置(参数);
            if (参数位置 >= 0) return 参数位置;
        }
    }
    return AST::取位置(&节点);
}

bool 取时间常量值(const JSON值 &节点, std::int64_t &秒, std::string &错误,
                int *错误位置) {
    if (const JSON值 *常量 = 节点.取("A_Const")) {
        常量值 值;
        if (!编译常量(*常量, 值, 错误)) return false;
        if (值.是空值) {
            错误 = "时间常量不能是 NULL";
            if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
            return false;
        }
        if (值.是文本) {
            if (解析时间秒(值.文本, 秒)) return true;
            错误 = "时间常量不是合法日期";
            if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
            return false;
        }
        // fval 浮点常量（如 1e9）不能退回未赋值的 整数=0；与比较列常量同口径先饱和转
        // int64 再归一到秒，避免 DATE_TRUNC/日期算术把 1e9 当成 1970-01-01。
        if (值.是浮点) {
            秒 = 时间常量归一到秒(双精度饱和转整数(值.浮点));
            return true;
        }
        秒 = 时间常量归一到秒(值.整数);
        return true;
    }
    if (const JSON值 *类型转换 = 节点.取("TypeCast")) {
        // 标准 DATE/TIMESTAMP 字面量在 PG AST 里是 TypeCast(A_Const, date/timestamp)；
        // 不支持时会把 `ModTime = DATE '2026-01-01'` 误报成“右侧不是常量”。
        const std::string_view 类型名 = 取类型转换末段名(*类型转换);
        if (是日期时间类型名(类型名)) {
            const JSON值 *参数 = 类型转换->取("arg");
            const JSON值 *常量 = 参数 == nullptr ? nullptr : 参数->取("A_Const");
            if (常量 == nullptr) {
                错误 = "时间常量只支持日期字符串字面量";
                if (错误位置 != nullptr) *错误位置 = 时间操作数位置(节点);
                return false;
            }
            if (常量->取("isnull") != nullptr) {
                错误 = "时间常量不能是 NULL";
                if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
                return false;
            }
            std::string_view 文本;
            if (!取字符串常量文本(常量, 文本)) {
                错误 = "时间常量必须是字符串";
                if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
                return false;
            }
            if (解析时间秒(文本, 秒)) return true;
            错误 = "时间常量不是合法日期";
            if (错误位置 != nullptr) *错误位置 = AST::取位置(常量);
            return false;
        }
        if (类型名 == "interval") {
            错误 = "时间常量不能是 INTERVAL";
            if (错误位置 != nullptr) *错误位置 = 时间操作数位置(节点);
            return false;
        }
        return false;
    }
    if (const JSON值 *函数 = 节点.取("FuncCall")) {
        const JSON值 *args = 函数->取("args");
        const bool 无参 = args == nullptr || args->类型 != JSON类型::数组 || args->数组.empty();
        const std::string_view 名 = 取函数名末段(函数);
        if (无参 && 是当前时间函数(名)) {
            秒 = 当前时间秒(是日期函数(名));
            return true;
        }
        return false;
    }
    if (const JSON值 *值函数 = 节点.取("SQLValueFunction")) {
        const std::string_view 操作 = 值函数->取文本("op");
        if (操作 == "SVFOP_CURRENT_DATE") {
            秒 = 当前时间秒(true);
            return true;
        }
        if (操作 == "SVFOP_CURRENT_TIME" || 操作 == "SVFOP_CURRENT_TIME_N" ||
            操作 == "SVFOP_CURRENT_TIMESTAMP" || 操作 == "SVFOP_CURRENT_TIMESTAMP_N" ||
            操作 == "SVFOP_LOCALTIME" || 操作 == "SVFOP_LOCALTIME_N" ||
            操作 == "SVFOP_LOCALTIMESTAMP" || 操作 == "SVFOP_LOCALTIMESTAMP_N") {
            秒 = 当前时间秒(false);
            return true;
        }
        return false;
    }
    if (const JSON值 *表达式 = 节点.取("A_Expr")) {
        const JSON值 *左 = 表达式->取("lexpr");
        const JSON值 *右 = 表达式->取("rexpr");
        if (左 == nullptr || 右 == nullptr) return false;
        std::string_view 操作符;
        if (const JSON值 *名 = 表达式->取("name"); 名 != nullptr && 名->类型 == JSON类型::数组 &&
                                                   !名->数组.empty()) {
            操作符 = 名->数组[0].取("String") != nullptr
                         ? 名->数组[0].取("String")->取文本("sval")
                         : 名->数组[0].取文本("sval");
        }
        auto 安全加 = [](std::int64_t 甲, std::int64_t 乙, std::int64_t &结果) -> bool {
            if ((乙 > 0 && 甲 > std::numeric_limits<std::int64_t>::max() - 乙) ||
                (乙 < 0 && 甲 < std::numeric_limits<std::int64_t>::min() - 乙)) {
                return false;
            }
            结果 = 甲 + 乙;
            return true;
        };
        auto 安全减 = [](std::int64_t 甲, std::int64_t 乙, std::int64_t &结果) -> bool {
            if ((乙 < 0 && 甲 > std::numeric_limits<std::int64_t>::max() + 乙) ||
                (乙 > 0 && 甲 < std::numeric_limits<std::int64_t>::min() + 乙)) {
                return false;
            }
            结果 = 甲 - 乙;
            return true;
        };
        if (操作符 == "+" || 操作符 == "-") {
            auto 弱错误 = [](const std::string &错) {
                // 单独用 INTERVAL 当时间常量类型不匹配；在加减探测另一侧偏移时属于噪声，
                // 不能盖掉真正具体的“日期非法/间隔文本非法”诊断。
                return 错 == "时间常量不能是 INTERVAL";
            };
            auto 写错误 = [&](const std::string &错, int 位) {
                if (错.empty()) return;
                错误 = 错;
                if (错误位置 != nullptr) *错误位置 = 位;
            };
            auto 优先报错 = [&](const std::string &甲错, int 甲位,
                                  const std::string &乙错, int 乙位) {
                if (!甲错.empty() && !弱错误(甲错)) {
                    写错误(甲错, 甲位);
                    return;
                }
                if (!乙错.empty() && !弱错误(乙错)) {
                    写错误(乙错, 乙位);
                    return;
                }
                if (!甲错.empty()) {
                    写错误(甲错, 甲位);
                    return;
                }
                写错误(乙错, 乙位);
            };
            auto 探另一侧日期错误 = [&](const JSON值 &节点) {
                // 时间常量 ± 非偏移时，若另一侧是畸形日期字面量，应报日期错误而不是泛化
                // “不是常量”；本地错误串避免探测过程污染成功路径。
                std::string 探测错误;
                int 探测位置 = -1;
                std::int64_t 忽略 = 0;
                (void)取时间常量值(节点, 忽略, 探测错误, &探测位置);
                if (!探测错误.empty() && !弱错误(探测错误)) {
                    写错误(探测错误, 探测位置);
                }
            };
            std::int64_t 时间 = 0;
            std::int64_t 偏移 = 0;
            std::string 左错误;
            std::string 右错误;
            int 左位置 = -1;
            int 右位置 = -1;
            if (取时间常量值(*左, 时间, 左错误, &左位置)) {
                std::string 偏移错误;
                int 偏移位置 = -1;
                if (取时间偏移秒(*右, 偏移, 偏移错误, &偏移位置)) {
                    if (!(操作符 == "+" ? 安全加(时间, 偏移, 秒)
                                         : 安全减(时间, 偏移, 秒))) {
                        错误 = "时间常量运算溢出";
                        if (错误位置 != nullptr) *错误位置 = 时间操作数位置(*右);
                        return false;
                    }
                    return true;
                }
                if (!偏移错误.empty()) {
                    写错误(偏移错误, 偏移位置);
                    return false;
                }
                探另一侧日期错误(*右);
                return false;
            }
            if (操作符 == "+") {
                if (取时间常量值(*右, 时间, 右错误, &右位置)) {
                    std::string 偏移错误;
                    int 偏移位置 = -1;
                    if (取时间偏移秒(*左, 偏移, 偏移错误, &偏移位置)) {
                        if (!安全加(时间, 偏移, 秒)) {
                            错误 = "时间常量运算溢出";
                            if (错误位置 != nullptr) *错误位置 = 时间操作数位置(*左);
                            return false;
                        }
                        return true;
                    }
                    if (!偏移错误.empty()) {
                        写错误(偏移错误, 偏移位置);
                        return false;
                    }
                    if (!左错误.empty() && !弱错误(左错误)) 写错误(左错误, 左位置);
                    return false;
                }
                优先报错(左错误, 左位置, 右错误, 右位置);
                return false;
            }
            if (!左错误.empty()) 写错误(左错误, 左位置);
            return false;
        }
    }
    return false;
}

// LOWER/UPPER/MD5 的常量同口径变换；LENGTH/OCTET_LENGTH 常量转整数。
bool 折叠标量常量(谓词标量函数 函数, 常量值 &常量, std::string &错误) {
    if (函数 == 谓词标量函数::无) return true;
    if (函数 == 谓词标量函数::子串 || 函数 == 谓词标量函数::合并空 ||
        函数 == 谓词标量函数::空值如果相等 || 函数 == 谓词标量函数::类型转换 ||
        函数 == 谓词标量函数::条件) {
        // 右侧是直接比较的文本常量，不做变换
        return true;
    }
    if (函数 == 谓词标量函数::长度 || 函数 == 谓词标量函数::字节长度) {
        if (常量.是文本) {
            // 严于 strtoll：拒绝空白/加号前缀与 int64 溢出，不能把非法文本折成 5 或
            // 静默饱和成 INT64_MAX。
            std::int64_t 值 = 0;
            const auto 结果 = std::from_chars(常量.文本.data(),
                                             常量.文本.data() + 常量.文本.size(), 值);
            if (结果.ec != std::errc() ||
                结果.ptr != 常量.文本.data() + 常量.文本.size()) {
                错误 = "LENGTH/OCTET_LENGTH 右侧必须是整数";
                return false;
            }
            常量.整数 = 值;
            常量.是文本 = false;
        }
        return true;
    }
    if (!常量.是文本) return true;
    if (函数 == 谓词标量函数::小写 || 函数 == 谓词标量函数::大写) {
        const bool 小写 = 函数 == 谓词标量函数::小写;
        for (char &字符 : 常量.文本) {
            if (字符 >= 'A' && 字符 <= 'Z' && 小写) 字符 = static_cast<char>(字符 + 32);
            else if (字符 >= 'a' && 字符 <= 'z' && !小写) 字符 = static_cast<char>(字符 - 32);
        }
    }
    // P2-36：MD5 常量不做大小写折叠（原版按原样比较）。
    return true;
}

// 旧源 vpkg_SQL编译.cpp:2009-2115 / :1842-1961：LIKE ESCAPE。
// PG AST 里 ESCAPE 不是 A_Expr 字段，而是 rexpr 包成 like_escape(pattern, escape)。
// 校验：参数恰好 2 个、两侧都是非 NULL 常量、转义串是单个 UTF-8 字符（或空串）、
// 转义符不能悬在模式末尾。归一化与 SQL 高亮共用 归一LIKE显式转义。
bool 取LIKE转义模式(const JSON值 &rexpr, std::string &模式, std::string &错误,
                int &错误位置) {
    错误位置 = -1;
    // 调用方以「错误是否为空」区分“非 like_escape 形态（回退通用错误）”与
    // “like_escape 参数/常量非法”，不能把进入前的旧错误串当成本次诊断。
    错误.clear();
    const JSON值 *func = rexpr.取("FuncCall");
    if (func == nullptr || 取函数名末段(func) != "like_escape") {
        return false;
    }
    const JSON值 *args = func->取("args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() != 2) {
        错误 = "LIKE ESCAPE函数无效";
        if (args != nullptr && args->类型 == JSON类型::数组 && args->数组.size() > 2) {
            错误位置 = AST::取位置(&args->数组[2]);
        }
        if (错误位置 < 0) 错误位置 = AST::取位置(func);
        return false;
    }
    const JSON值 *模式原文 = &args->数组[0];
    const JSON值 *转义原文 = &args->数组[1];
    const JSON值 *模式节点 = 模式原文->取("A_Const");
    const JSON值 *转义节点 = 转义原文->取("A_Const");
    if (模式节点 == nullptr) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(模式原文);
        return false;
    }
    if (转义节点 == nullptr) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(转义原文);
        return false;
    }
    if (模式节点->取("isnull") != nullptr) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(模式节点);
        return false;
    }
    if (转义节点->取("isnull") != nullptr) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(转义节点);
        return false;
    }
    常量值 模式常量;
    常量值 转义常量;
    if (!编译常量(*模式节点, 模式常量, 错误)) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(模式节点);
        return false;
    }
    if (!编译常量(*转义节点, 转义常量, 错误)) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(转义节点);
        return false;
    }
    if (!模式常量.是文本) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(模式节点);
        return false;
    }
    if (!转义常量.是文本) {
        错误 = "LIKE ESCAPE函数无效";
        错误位置 = AST::取位置(转义节点);
        return false;
    }
    if (!归一LIKE显式转义(模式常量.文本, 转义常量.文本, 模式)) {
        错误 = "LIKE ESCAPE函数无效";
        模式.clear();
        // 区分非法转义串（定位转义字面量）与模式以悬空转义符结尾（定位模式字面量）。
        const std::string_view 转义 = 转义常量.文本;
        bool 转义串合法 = 转义.empty();
        if (!转义串合法) {
            const unsigned char 首 = static_cast<unsigned char>(转义[0]);
            std::size_t 字符长 = 0;
            if (首 < 0x80u) 字符长 = 1;
            else if ((首 & 0xE0u) == 0xC0u) 字符长 = 2;
            else if ((首 & 0xF0u) == 0xE0u) 字符长 = 3;
            else if ((首 & 0xF8u) == 0xF0u) 字符长 = 4;
            if (字符长 != 0 && 字符长 == 转义.size()) {
                转义串合法 = true;
                for (std::size_t k = 1; k < 字符长; ++k) {
                    if ((static_cast<unsigned char>(转义[k]) & 0xC0u) != 0x80u) {
                        转义串合法 = false;
                        break;
                    }
                }
            }
        }
        错误位置 = AST::取位置(转义串合法 ? 模式节点 : 转义节点);
        if (错误位置 < 0) 错误位置 = AST::取位置(转义串合法 ? 模式原文 : 转义原文);
        return false;
    }
    return true;
}

}  // namespace 谓词编译内部

}  // namespace 迅捷搜::SQL
