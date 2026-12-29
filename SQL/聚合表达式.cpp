// SQL/聚合表达式.cpp
// 标量表达式：AST 编译、结构比较、展示列名、按行求值。
// 从 聚合.cpp 拆出：只依赖 聚合.h / AST工具 / JSON读取 / 摘要 / 文本编码。
#include "聚合.h"

#include "AST工具.h"
#include "常量数值.h"

#include "../公共/JSON读取.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

namespace 迅捷搜::SQL {

namespace {

using 公共::JSON类型;
using 公共::JSON值;
using AST::取对象;
using AST::取函数名末段;
using AST::取函数参数;
using AST::取函数多余参数;
using AST::取位置;

// A_Const 整数；统一走 AST::取常量整数，零值字段 / fval / int64 溢出同一口径。
bool 取常量整数(const JSON值 *常量节点, std::int64_t &值) {
    return AST::取常量整数(常量节点, 值);
}

// 记录最先命中的具体失败节点（最深优先），供 GROUP BY / SELECT 标量表达式错误高亮。
void 记录错误位置(int *错误位置, const JSON值 *节点) {
    if (错误位置 == nullptr || *错误位置 >= 0 || 节点 == nullptr) return;
    const int 位置 = 取位置(节点);
    if (位置 >= 0) *错误位置 = 位置;
}

// 旧源 SQL时间截断单位 的文本映射（SQL数据类型:1116-1120）
时间截断单位 单位名到枚举(std::string_view 名) {
    if (名 == "year") return 时间截断单位::年;
    if (名 == "month") return 时间截断单位::月;
    if (名 == "day") return 时间截断单位::日;
    if (名 == "week") return 时间截断单位::周;
    if (名 == "hour") return 时间截断单位::时;
    if (名 == "quarter") return 时间截断单位::季度;
    if (名 == "half" || 名 == "half_year") return 时间截断单位::半年;
    if (名 == "weekday" || 名 == "week_day" || 名 == "dow") return 时间截断单位::周几;
    return 时间截断单位::无;
}

std::string_view 单位名到中文(时间截断单位 单位) {
    switch (单位) {
        case 时间截断单位::年: return "年";
        case 时间截断单位::月: return "月";
        case 时间截断单位::日: return "日";
        case 时间截断单位::周: return "周";
        case 时间截断单位::时: return "时";
        case 时间截断单位::季度: return "季度";
        case 时间截断单位::半年: return "半年";
        case 时间截断单位::周几: return "周几";
        default: return "无";
    }
}

标量函数 函数名到标量(std::string_view 名) {
    if (名 == "lower") return 标量函数::小写;
    if (名 == "upper") return 标量函数::大写;
    if (名 == "md5") return 标量函数::MD5;
    if (名 == "length" || 名 == "char_length" || 名 == "character_length") return 标量函数::长度;
    if (名 == "octet_length") return 标量函数::字节长度;
    if (名 == "date_trunc") return 标量函数::日期截断;
    if (名 == "substring" || 名 == "substr") return 标量函数::子串;
    if (名 == "coalesce") return 标量函数::合并空;
    return 标量函数::无;
}

std::string 数字文本(double 值) {
    // 旧实现直接 static_cast<long long>(值) 在 |值| ≥ 2^63 时是 UB；
    // 仅在 int64 安全区间内按整数输出，其余走有限性检查后的浮点文本裁剪。
    if (std::isfinite(值) && 值 >= -9223372036854775808.0 &&
        值 < 9223372036854775808.0 && std::trunc(值) == 值) {
        return std::to_string(双精度饱和转整数(值));
    }
    std::string 文本 = std::to_string(值);
    const auto 尾零 = 文本.find_last_not_of('0');
    文本.erase(尾零 == std::string::npos ? 0 : 尾零 + 1, std::string::npos);
    if (!文本.empty() && 文本.back() == '.') 文本.pop_back();
    return 文本;
}

bool 编译常量值(const JSON值 *节点, 常量值 &输出, std::string &错误) {
    if (节点 == nullptr || 节点->类型 != JSON类型::对象) {
        错误 = "缺少常量";
        return false;
    }
    auto 内层 = [&](const char *键) -> const JSON值 * {
        const JSON值 *外 = 取对象(节点, 键);
        return (外 != nullptr && 外->类型 == JSON类型::对象) ? 取对象(外, 键) : nullptr;
    };
    if (const JSON值 *内 = 内层("sval"); 内 != nullptr && 内->类型 == JSON类型::字符串) {
        输出 = 常量值{};
        输出.是文本 = true;
        输出.文本 = 内->字符串;
        return true;
    }
    if (const JSON值 *内 = 内层("ival"); 内 != nullptr && 内->类型 == JSON类型::数字) {
        输出 = 常量值{};
        输出.整数 = static_cast<std::int64_t>(内->数字);
        输出.文本 = 数字文本(内->数字);
        return true;
    }
    if (取对象(节点, "ival") != nullptr) {
        // libpg_query protobuf JSON 省略零值字段：整数 0 输出 {"ival":{}}。
        输出 = 常量值{};
        if (!AST::取常量整数(节点, 输出.整数)) {
            错误 = "常量形态不支持";
            return false;
        }
        输出.文本 = std::to_string(输出.整数);
        return true;
    }
    if (const JSON值 *内 = 内层("boolval"); 内 != nullptr && 内->类型 == JSON类型::布尔) {
        输出 = 常量值{};
        输出.是文本 = true;
        输出.文本 = 内->布尔 ? "true" : "false";
        return true;
    }
    if (取对象(节点, "boolval") != nullptr) {
        // false 同样会被 protobuf JSON 省略成 {"boolval":{}}。
        输出 = 常量值{};
        输出.是文本 = true;
        输出.文本 = "false";
        return true;
    }
    if (const JSON值 *空 = 取对象(节点, "isnull");
        空 != nullptr && 空->类型 == JSON类型::布尔 && 空->布尔) {
        输出 = 常量值{};
        输出.是文本 = true;
        输出.是空值 = true;
        return true;
    }
    if (const JSON值 *内 = 内层("fval"); 内 != nullptr && 内->类型 == JSON类型::字符串) {
        输出 = 常量值{};
        输出.是浮点 = true;
        输出.浮点 = std::strtod(内->字符串.c_str(), nullptr);
        输出.文本 = 数字文本(输出.浮点);
        输出.是文本 = true;  // 分组键按文本口径
        return true;
    }
    // 裸字符串形态
    if (节点->类型 == JSON类型::字符串) {
        输出 = 常量值{};
        输出.是文本 = true;
        输出.文本 = 节点->字符串;
        return true;
    }
    错误 = "常量形态不支持";
    return false;
}

// UTF-8 按字符截取（SQL SUBSTRING 口径；起点 0 基）。用于 UPPER(SUBSTRING(FName,1,1))
// 这类分组键——按字节截会把中文切坏。
std::string UTF8截取(std::string_view 文本, std::int64_t 起点, std::int64_t 长度) {
    return std::string(子串视图(文本, 起点, 长度));
}

bool 编译标量表达式_内部(const JSON值 &节点, 标量表达式 &输出, std::string &错误,
                          int *错误位置);

// CAST(... AS INTEGER) 的参数若可能产出文本，运行期 strtoll 会把非法文本静默折 0/截断；
// 编译期直接把文本类表达式拒掉（数值列、合法数值常量、LENGTH/OCTET_LENGTH 及整数 CAST 仍允许）。
bool 表达式结果可能为文本(const 标量表达式 &表达式) {
    switch (表达式.类型) {
        case 表达式节点类型::常量:
            return 表达式.常量.是文本 && !表达式.常量.是浮点 && !表达式.常量.是空值;
        case 表达式节点类型::列:
            return 是否文本列(表达式.列);
        case 表达式节点类型::条件:
            for (const 标量表达式 &参数 : 表达式.参数) {
                if (表达式结果可能为文本(参数)) return true;
            }
            return false;
        case 表达式节点类型::函数:
            switch (表达式.函数) {
                case 标量函数::小写:
                case 标量函数::大写:
                case 标量函数::大写子串:
                case 标量函数::MD5:
                case 标量函数::日期截断:
                case 标量函数::子串:
                    return true;
                case 标量函数::长度:
                case 标量函数::字节长度:
                    return false;
                case 标量函数::类型转换:
                    return 表达式.参数2 != 1;
                case 标量函数::合并空:
                case 标量函数::空值如果相等:
                    for (const 标量表达式 &参数 : 表达式.参数) {
                        if (表达式结果可能为文本(参数)) return true;
                    }
                    return false;
                default:
                    return false;
            }
    }
    return false;
}

bool 编译函数表达式(const JSON值 &节点, 标量表达式 &输出, std::string &错误,
                    int *错误位置) {
    const JSON值 *fc = 取对象(&节点, "FuncCall");
    if (fc == nullptr) return false;
    if (取对象(fc, "over") != nullptr) {
        错误 = "窗口函数 OVER 暂不支持";
        记录错误位置(错误位置, fc);
        return false;
    }
    if (取对象(fc, "agg_filter") != nullptr) {
        错误 = "标量函数不支持 FILTER";
        记录错误位置(错误位置, fc);
        return false;
    }
    const std::string_view 名 = 取函数名末段(fc);
    输出 = 标量表达式{};
    输出.类型 = 表达式节点类型::函数;
    输出.函数 = 函数名到标量(名);
    if (输出.函数 == 标量函数::无) {
        错误 = "GROUP BY 不支持该标量函数: " + std::string{名};
        记录错误位置(错误位置, fc);
        return false;
    }
    if (输出.函数 == 标量函数::日期截断) {
        if (const JSON值 *多余 = 取函数多余参数(fc, 2)) {
            错误 = "DATE_TRUNC 只支持两个参数";
            记录错误位置(错误位置, 多余);
            记录错误位置(错误位置, fc);
            return false;
        }
        const JSON值 *单位参数 = 取函数参数(fc, 0);
        if (单位参数 == nullptr) {
            错误 = "DATE_TRUNC 缺少单位参数";
            记录错误位置(错误位置, fc);
            return false;
        }
        const JSON值 *单位节点 = 取对象(单位参数, "A_Const");
        if (单位节点 == nullptr) {
            错误 = "DATE_TRUNC 单位必须是字符串常量";
            记录错误位置(错误位置, 单位参数);
            记录错误位置(错误位置, fc);
            return false;
        }
        const JSON值 *单位内 = 取对象(单位节点, "sval");
        if (单位内 == nullptr) {
            错误 = "DATE_TRUNC 单位必须是字符串常量";
            记录错误位置(错误位置, 单位参数);
            记录错误位置(错误位置, fc);
            return false;
        }
        std::string_view 单位文本;
        单位文本 = (单位内->类型 == JSON类型::对象) ? 单位内->取文本("sval")
                                                   : 单位内->字符串;
        输出.参数1 = static_cast<std::int64_t>(单位名到枚举(单位文本));
        if (输出.参数1 == static_cast<std::int64_t>(时间截断单位::无)) {
            错误 = "DATE_TRUNC 单位只支持 year/month/day/week/hour/quarter/half/weekday: " + std::string{单位文本};
            记录错误位置(错误位置, 单位参数);
            记录错误位置(错误位置, fc);
            return false;
        }
        const JSON值 *参数节点 = 取函数参数(fc, 1);
        if (参数节点 == nullptr) {
            错误 = "DATE_TRUNC 缺少目标列";
            记录错误位置(错误位置, fc);
            return false;
        }
        标量表达式 参数;
        if (!编译标量表达式_内部(*参数节点, 参数, 错误, 错误位置)) {
            记录错误位置(错误位置, 参数节点);
            return false;
        }
        if (参数.类型 != 表达式节点类型::列 ||
            !是否时间列(参数.列) || 是自定义时间列(参数.列)) {
            错误 = "DATE_TRUNC 目标必须是内置时间列(ModTime/CreateTime/AccessTime)";
            记录错误位置(错误位置, 参数节点);
            return false;
        }
        输出.参数.push_back(std::move(参数));
        return true;
    }
    if (输出.函数 == 标量函数::子串) {
        if (const JSON值 *多余 = 取函数多余参数(fc, 3)) {
            错误 = "SUBSTRING 只支持最多三个参数";
            记录错误位置(错误位置, 多余);
            记录错误位置(错误位置, fc);
            return false;
        }
        const JSON值 *参数节点 = 取函数参数(fc, 0);
        if (参数节点 == nullptr) {
            错误 = "SUBSTRING 缺少目标表达式";
            记录错误位置(错误位置, fc);
            return false;
        }
        标量表达式 参数;
        if (!编译标量表达式_内部(*参数节点, 参数, 错误, 错误位置)) {
            记录错误位置(错误位置, 参数节点);
            return false;
        }
        if (参数.类型 == 表达式节点类型::列 && !是否文本列(参数.列)) {
            错误 = "SUBSTRING 目标必须是文本列";
            记录错误位置(错误位置, 参数节点);
            记录错误位置(错误位置, fc);
            return false;
        }
        输出.参数.push_back(std::move(参数));
        std::int64_t 起点 = 1;
        std::int64_t 长度 = 0;
        const JSON值 *起点参数 = 取函数参数(fc, 1);
        if (const JSON值 *起点常量 = 取对象(起点参数, "A_Const");
            !取常量整数(起点常量, 起点)) {
            错误 = "SUBSTRING 起点必须是整数常量";
            记录错误位置(错误位置, 起点参数);
            记录错误位置(错误位置, fc);
            return false;
        }
        const JSON值 *长度参数 = 取函数参数(fc, 2);
        const JSON值 *长度常量 = 取对象(长度参数, "A_Const");
        const bool 有长度 = 长度参数 != nullptr;
        if (有长度 && (长度常量 == nullptr || !取常量整数(长度常量, 长度) || 长度 < 0)) {
            错误 = "SUBSTRING 长度必须是非负整数常量";
            记录错误位置(错误位置, 长度参数);
            记录错误位置(错误位置, fc);
            return false;
        }
        子串范围参数(起点, 有长度, 长度, 输出.参数1, 输出.参数2);
        return true;
    }
    if (输出.函数 == 标量函数::合并空) {
        const JSON值 *args = 取对象(fc, "args");
        if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() < 2) {
            错误 = "COALESCE 至少需要两个参数";
            记录错误位置(错误位置, fc);
            return false;
        }
        if (args->数组.size() > 2) {
            错误 = "COALESCE 暂只支持两个参数";
            记录错误位置(错误位置, &args->数组[2]);
            记录错误位置(错误位置, fc);
            return false;
        }
        for (const JSON值 &参数节点 : args->数组) {
            标量表达式 参数;
            if (!编译标量表达式_内部(参数节点, 参数, 错误, 错误位置)) {
                记录错误位置(错误位置, &参数节点);
                return false;
            }
            输出.参数.push_back(std::move(参数));
        }
        return true;
    }
    // LOWER/UPPER/MD5/LENGTH/OCTET_LENGTH 等单参数函数
    if (const JSON值 *多余 = 取函数多余参数(fc, 1)) {
        错误 = "GROUP BY 标量函数 " + std::string{名} + " 只支持一个参数";
        记录错误位置(错误位置, 多余);
        记录错误位置(错误位置, fc);
        return false;
    }
    const JSON值 *参数节点 = 取函数参数(fc, 0);
    if (参数节点 == nullptr) {
        错误 = "函数缺少参数: " + std::string{名};
        记录错误位置(错误位置, fc);
        return false;
    }
    标量表达式 参数;
    if (!编译标量表达式_内部(*参数节点, 参数, 错误, 错误位置)) {
        记录错误位置(错误位置, 参数节点);
        return false;
    }
    if (参数.类型 == 表达式节点类型::列 && !是否文本列(参数.列) &&
        (输出.函数 == 标量函数::小写 || 输出.函数 == 标量函数::大写 ||
         输出.函数 == 标量函数::大写子串 || 输出.函数 == 标量函数::MD5 ||
         输出.函数 == 标量函数::长度 || 输出.函数 == 标量函数::字节长度)) {
        错误 = "GROUP BY 标量函数仅支持文本列: " + std::string{名};
        记录错误位置(错误位置, 参数节点);
        记录错误位置(错误位置, fc);
        return false;
    }
    输出.参数.push_back(std::move(参数));
    return true;
}

bool 编译标量表达式_内部(const JSON值 &节点, 标量表达式 &输出, std::string &错误,
                          int *错误位置) {
    if (const JSON值 *常量节点 = 取对象(&节点, "A_Const"); 常量节点 != nullptr) {
        输出 = 标量表达式{};
        输出.类型 = 表达式节点类型::常量;
        if (!编译常量值(常量节点, 输出.常量, 错误)) {
            记录错误位置(错误位置, 常量节点);
            记录错误位置(错误位置, &节点);
            return false;
        }
        return true;
    }
    if (const JSON值 *col = 取对象(&节点, "ColumnRef")) {
        const JSON值 *fields = 取对象(col, "fields");
        if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) {
            错误 = "列名为空";
            记录错误位置(错误位置, col);
            记录错误位置(错误位置, &节点);
            return false;
        }
        const JSON值 *名 = 取对象(&fields->数组.back(), "String");
        const std::string_view 文本 = (名 != nullptr) ? 名->取文本("sval") : std::string_view{};
        输出 = 标量表达式{};
        输出.类型 = 表达式节点类型::列;
        输出.列 = 列名到类型(文本);
        if (输出.列 == 列类型::未知) {
            错误 = "未知列名: " + std::string{文本};
            记录错误位置(错误位置, col);
            记录错误位置(错误位置, &节点);
            return false;
        }
        return true;
    }
    if (取对象(&节点, "FuncCall") != nullptr) return 编译函数表达式(节点, 输出, 错误, 错误位置);
    if (const JSON值 *条件表达式 = 取对象(&节点, "CaseExpr")) {
        输出 = 标量表达式{};
        输出.类型 = 表达式节点类型::条件;
        const JSON值 *分支们 = 取对象(条件表达式, "args");
        if (分支们 == nullptr || 分支们->类型 != JSON类型::数组 || 分支们->数组.empty()) {
            错误 = "CASE 缺少 WHEN 分支";
            记录错误位置(错误位置, 条件表达式);
            记录错误位置(错误位置, &节点);
            return false;
        }
        for (const JSON值 &分支节点 : 分支们->数组) {
            const JSON值 *条件当 = 取对象(&分支节点, "CaseWhen");
            const JSON值 *条件节点 = 取对象(条件当, "expr");
            const JSON值 *结果节点 = 取对象(条件当, "result");
            if (条件节点 == nullptr || 结果节点 == nullptr) {
                错误 = "CASE 分支缺少条件或结果";
                记录错误位置(错误位置, &分支节点);
                记录错误位置(错误位置, 条件表达式);
                return false;
            }
            std::string 条件错误;
            int 条件位置 = -1;
            auto 条件谓词 = 编译WHERE节点(*条件节点, 条件错误, 条件位置);
            if (!条件谓词) {
                错误 = "CASE 条件不支持: " + 条件错误;
                if (错误位置 != nullptr && *错误位置 < 0) {
                    *错误位置 = 条件位置 >= 0 ? 条件位置 : 取位置(条件节点);
                }
                return false;
            }
            标量表达式 结果;
            if (!编译标量表达式_内部(*结果节点, 结果, 错误, 错误位置)) {
                记录错误位置(错误位置, 结果节点);
                return false;
            }
            输出.条件.push_back(std::shared_ptr<谓词>(std::move(条件谓词)));
            输出.参数.push_back(std::move(结果));
        }
        标量表达式 兜底;
        const JSON值 *兜底节点 = 取对象(条件表达式, "defresult");
        if (兜底节点 != nullptr) {
            if (!编译标量表达式_内部(*兜底节点, 兜底, 错误, 错误位置)) {
                记录错误位置(错误位置, 兜底节点);
                return false;
            }
        } else {
            兜底.类型 = 表达式节点类型::常量;
            兜底.常量.是文本 = true;
        }
        输出.参数.push_back(std::move(兜底));
        return true;
    }
    if (const JSON值 *类型转换 = 取对象(&节点, "TypeCast")) {
        输出 = 标量表达式{};
        输出.类型 = 表达式节点类型::函数;
        输出.函数 = 标量函数::类型转换;
        const JSON值 *参数节点 = 取对象(类型转换, "arg");
        if (参数节点 == nullptr) {
            错误 = "CAST 缺少参数";
            记录错误位置(错误位置, 类型转换);
            记录错误位置(错误位置, &节点);
            return false;
        }
        标量表达式 参数;
        if (!编译标量表达式_内部(*参数节点, 参数, 错误, 错误位置)) {
            记录错误位置(错误位置, 参数节点);
            return false;
        }
        输出.参数.push_back(std::move(参数));
        const JSON值 *类型名 = 取对象(类型转换, "typeName");
        const JSON值 *名们 = 取对象(类型名, "names");
        std::string_view 目标类型;
        if (名们 != nullptr && 名们->类型 == JSON类型::数组 && !名们->数组.empty()) {
            目标类型 = 取对象(&名们->数组.back(), "String") != nullptr
                           ? 取对象(&名们->数组.back(), "String")->取文本("sval")
                           : std::string_view{};
        }
        if (目标类型 == "bigint" || 目标类型 == "int8" || 目标类型 == "integer" ||
            目标类型 == "int4" || 目标类型 == "smallint" || 目标类型 == "int2") {
            输出.参数2 = 1;
        } else if (目标类型 == "text" || 目标类型 == "varchar" ||
                   目标类型 == "character" || 目标类型 == "char") {
            输出.参数2 = 2;
        } else {
            错误 = "CAST 目标类型不支持: " + std::string{目标类型};
            记录错误位置(错误位置, 类型名);
            记录错误位置(错误位置, 类型转换);
            return false;
        }
        if (输出.参数2 == 1 && !输出.参数.empty() &&
            输出.参数[0].类型 == 表达式节点类型::列 && 是否文本列(输出.参数[0].列)) {
            错误 = "CAST 文本列为整数不支持，请先确认列内容为数值";
            记录错误位置(错误位置, 参数节点);
            记录错误位置(错误位置, 类型转换);
            return false;
        }
        // 文本常量转整数：不能留给运行期 strtoll 静默折 0（'abc' → 0、'5x' → 5）。
        // 只接受可选的 +/- 与十进制数字（允许首尾空白，与 PG 整数输入口径一致）。
        if (输出.参数2 == 1 && !输出.参数.empty() &&
            输出.参数[0].类型 == 表达式节点类型::常量 &&
            输出.参数[0].常量.是文本 && !输出.参数[0].常量.是浮点 &&
            !输出.参数[0].常量.是空值) {
            std::string_view 原文 = 输出.参数[0].常量.文本;
            auto 是空白 = [](char 字符) {
                return 字符 == ' ' || 字符 == '\t' || 字符 == '\n' || 字符 == '\r' ||
                       字符 == '\f' || 字符 == '\v';
            };
            while (!原文.empty() && 是空白(原文.front())) 原文.remove_prefix(1);
            while (!原文.empty() && 是空白(原文.back())) 原文.remove_suffix(1);
            std::int64_t 整数值 = 0;
            if (!解析整数文本(原文, 整数值)) {
                错误 = "CAST 文本常量不是合法整数: " + std::string{原文};
                记录错误位置(错误位置, 参数节点);
                记录错误位置(错误位置, 类型转换);
                return false;
            }
            输出.参数[0].常量.是文本 = false;
            输出.参数[0].常量.整数 = 整数值;
            输出.参数[0].常量.文本 = std::to_string(整数值);
        }
        if (输出.参数2 == 1 && !输出.参数.empty() && 表达式结果可能为文本(输出.参数[0])) {
            错误 = "CAST 文本表达式为整数不支持，请先确认表达式结果为数值";
            记录错误位置(错误位置, 参数节点);
            记录错误位置(错误位置, 类型转换);
            return false;
        }
        return true;
    }
    if (const JSON值 *合并 = 取对象(&节点, "CoalesceExpr")) {
        输出 = 标量表达式{};
        输出.类型 = 表达式节点类型::函数;
        输出.函数 = 标量函数::合并空;
        const JSON值 *args = 取对象(合并, "args");
        if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() < 2) {
            错误 = "COALESCE 至少需要两个参数";
            记录错误位置(错误位置, 合并);
            记录错误位置(错误位置, &节点);
            return false;
        }
        if (args->数组.size() > 2) {
            错误 = "COALESCE 暂只支持两个参数";
            记录错误位置(错误位置, &args->数组[2]);
            记录错误位置(错误位置, 合并);
            return false;
        }
        for (const JSON值 &参数节点 : args->数组) {
            标量表达式 参数;
            if (!编译标量表达式_内部(参数节点, 参数, 错误, 错误位置)) {
                记录错误位置(错误位置, &参数节点);
                return false;
            }
            输出.参数.push_back(std::move(参数));
        }
        return true;
    }
    if (const JSON值 *空值 = 取对象(&节点, "A_Expr");
        空值 != nullptr && 空值->取文本("kind") == "AEXPR_NULLIF") {
        输出 = 标量表达式{};
        输出.类型 = 表达式节点类型::函数;
        输出.函数 = 标量函数::空值如果相等;
        const JSON值 *左 = 取对象(空值, "lexpr");
        const JSON值 *右 = 取对象(空值, "rexpr");
        if (左 == nullptr || 右 == nullptr) {
            错误 = "NULLIF 缺少参数";
            记录错误位置(错误位置, 空值);
            记录错误位置(错误位置, &节点);
            return false;
        }
        标量表达式 左值;
        标量表达式 右值;
        if (!编译标量表达式_内部(*左, 左值, 错误, 错误位置)) {
            记录错误位置(错误位置, 左);
            return false;
        }
        if (!编译标量表达式_内部(*右, 右值, 错误, 错误位置)) {
            记录错误位置(错误位置, 右);
            return false;
        }
        输出.参数.push_back(std::move(左值));
        输出.参数.push_back(std::move(右值));
        return true;
    }
    错误 = "GROUP BY 表达式不支持（只支持列 / 标量函数 / CASE / CAST）";
    记录错误位置(错误位置, &节点);
    return false;
}

bool 常量相同(const 常量值 &甲, const 常量值 &乙) {
    return 甲.是文本 == 乙.是文本 && 甲.是空值 == 乙.是空值 &&
           甲.整数 == 乙.整数 && 甲.是浮点 == 乙.是浮点 &&
           甲.浮点 == 乙.浮点 && 甲.文本 == 乙.文本;
}

bool 谓词结构相同(const 谓词 &甲, const 谓词 &乙) {
    if (甲.类型 != 乙.类型 || 甲.列 != 乙.列 || 甲.运算 != 乙.运算 ||
        甲.函数 != 乙.函数 || 甲.参数1 != 乙.参数1 || 甲.参数2 != 乙.参数2 ||
        甲.参数文本 != 乙.参数文本 || !常量相同(甲.常量, 乙.常量)) {
        return false;
    }
    if (甲.子条件 != nullptr || 乙.子条件 != nullptr) {
        if (甲.子条件 == nullptr || 乙.子条件 == nullptr ||
            !谓词结构相同(*甲.子条件, *乙.子条件)) {
            return false;
        }
    }
    if (甲.子.size() != 乙.子.size()) return false;
    for (std::size_t i = 0; i < 甲.子.size(); ++i) {
        if (!谓词结构相同(甲.子[i], 乙.子[i])) return false;
    }
    return true;
}


}  // namespace

bool 编译标量表达式(const 公共::JSON值 &节点, 标量表达式 &输出, std::string &错误,
                    int &错误字节位置) {
    错误字节位置 = -1;
    错误.clear();
    if (!编译标量表达式_内部(节点, 输出, 错误, &错误字节位置)) {
        if (错误字节位置 < 0) 错误字节位置 = 取位置(&节点);
        return false;
    }
    错误字节位置 = 取位置(&节点);
    return true;
}

bool 表达式相同(const 标量表达式 &甲, const 标量表达式 &乙) {
    if (甲.类型 != 乙.类型 || 甲.列 != 乙.列 || 甲.函数 != 乙.函数 ||
        甲.参数1 != 乙.参数1 || 甲.参数2 != 乙.参数2 ||
        甲.参数文本 != 乙.参数文本) {
        return false;
    }
    if (甲.类型 == 表达式节点类型::常量 && !常量相同(甲.常量, 乙.常量)) return false;
    if (甲.条件.size() != 乙.条件.size() || 甲.参数.size() != 乙.参数.size()) return false;
    for (std::size_t i = 0; i < 甲.条件.size(); ++i) {
        if (甲.条件[i] == nullptr || 乙.条件[i] == nullptr ||
            !谓词结构相同(*甲.条件[i], *乙.条件[i])) {
            return false;
        }
    }
    for (std::size_t i = 0; i < 甲.参数.size(); ++i) {
        if (!表达式相同(甲.参数[i], 乙.参数[i])) return false;
    }
    return true;
}

std::string 表达式列名(const 标量表达式 &表达式) {
    switch (表达式.类型) {
        case 表达式节点类型::常量:
            return 表达式.常量.文本;
        case 表达式节点类型::列:
            return std::string{列类型到列名(表达式.列)};
        case 表达式节点类型::条件:
            return "CASE";
        case 表达式节点类型::函数:
            break;
    }
    switch (表达式.函数) {
        case 标量函数::日期截断: {
            const 时间截断单位 单位 = static_cast<时间截断单位>(表达式.参数1);
            const std::string 列 =
                表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0]);
            return "DATE_TRUNC(" + std::string{单位名到中文(单位)} + "," + 列 + ")";
        }
        case 标量函数::子串: {
            const std::string 列 =
                表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0]);
            return "SUBSTRING(" + 列 + ")";
        }
        case 标量函数::大写:
            return "UPPER(" + (表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0])) + ")";
        case 标量函数::大写子串:
            return "UPPER(SUBSTRING(" +
                   (表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0])) + "))";
        case 标量函数::小写:
            return "LOWER(" + (表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0])) + ")";
        case 标量函数::MD5:
            return "MD5(" + (表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0])) + ")";
        case 标量函数::长度:
            return "LENGTH(" + (表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0])) + ")";
        case 标量函数::字节长度:
            return "OCTET_LENGTH(" +
                   (表达式.参数.empty() ? std::string{} : 表达式列名(表达式.参数[0])) + ")";
        case 标量函数::合并空:
            return "COALESCE";
        case 标量函数::空值如果相等:
            return "NULLIF";
        case 标量函数::类型转换:
            return "CAST";
        case 标量函数::条件:
            return "CASE";
        case 标量函数::无:
            break;
    }
    return {};
}

表达式值 求值表达式(const 标量表达式 &表达式, const 行取值 &行) {
    表达式值 结果;
    switch (表达式.类型) {
        case 表达式节点类型::常量:
            结果.是文本 = true;
            结果.文本 = 表达式.常量.文本;
            结果.是空 = 表达式.常量.是空值 || (表达式.常量.是文本 && 表达式.常量.文本.empty());
            结果.是浮点 = 表达式.常量.是浮点;
            结果.浮点 = 表达式.常量.浮点;
            结果.整数 = 表达式.常量.整数;
            return 结果;
        case 表达式节点类型::列:
            if (是否文本列(表达式.列)) {
                结果.文本.assign(行.取文本(表达式.列));
                结果.是空 = 是自定义列(表达式.列) ? 行.是空值(表达式.列) : 结果.文本.empty();
            } else if (是自定义列(表达式.列) &&
                       (自定义列类型值(表达式.列) == 5 || 自定义列类型值(表达式.列) == 6)) {
                结果.是文本 = false;
                结果.是浮点 = true;
                结果.是空 = 行.是空值(表达式.列);
                if (结果.是空) {
                    结果.文本.clear();
                    return 结果;
                }
                结果.浮点 = 行.取浮点(表达式.列);
                结果.文本 = 浮点数值文本(结果.浮点);
                结果.整数 = 双精度饱和转整数(结果.浮点);
            } else {
                结果.是文本 = false;
                结果.是空 = 是自定义列(表达式.列) && 行.是空值(表达式.列);
                if (结果.是空) {
                    结果.文本.clear();
                    return 结果;
                }
                结果.整数 = 行.取整数(表达式.列);
                结果.文本 = std::to_string(结果.整数);
            }
            return 结果;
        case 表达式节点类型::条件: {
            for (std::size_t i = 0; i < 表达式.条件.size() && i < 表达式.参数.size(); ++i) {
                if (表达式.条件[i] != nullptr && 求值(*表达式.条件[i], 行)) {
                    return 求值表达式(表达式.参数[i], 行);
                }
            }
            if (!表达式.参数.empty()) return 求值表达式(表达式.参数.back(), 行);
            return 结果;
        }
        case 表达式节点类型::函数:
            break;
    }

    auto 取参数 = [&](std::size_t 序号) -> 表达式值 {
        if (序号 >= 表达式.参数.size()) return 表达式值{};
        return 求值表达式(表达式.参数[序号], 行);
    };
    switch (表达式.函数) {
        case 标量函数::小写:
        case 标量函数::大写: {
            表达式值 参数 = 取参数(0);
            结果.是空 = 参数.是空;
            结果.文本 = std::move(参数.文本);
            const bool 小写 = 表达式.函数 == 标量函数::小写;
            for (char &字符 : 结果.文本) {
                if (字符 >= 'A' && 字符 <= 'Z' && 小写) 字符 = static_cast<char>(字符 + 32);
                else if (字符 >= 'a' && 字符 <= 'z' && !小写) 字符 = static_cast<char>(字符 - 32);
            }
            return 结果;
        }
        case 标量函数::大写子串: {
            表达式值 参数 = 取参数(0);
            结果.是空 = 参数.是空;
            结果.文本 = UTF8截取(参数.文本, 表达式.参数1, 表达式.参数2);
            for (char &字符 : 结果.文本) {
                if (字符 >= 'a' && 字符 <= 'z') 字符 = static_cast<char>(字符 - 32);
            }
            return 结果;
        }
        case 标量函数::MD5: {
            if (!表达式.参数.empty() && 表达式.参数[0].类型 == 表达式节点类型::列 &&
                表达式.参数[0].列 == 列类型::文件内容) {
                结果.有效 = false;
                return 结果;
            }
            表达式值 参数 = 取参数(0);
            结果.是空 = 参数.是空;
            if (参数.是空) {
                结果.文本.clear();
                return 结果;
            }
            结果.文本 = 工具::计算MD5大写(参数.文本);
            return 结果;
        }
        case 标量函数::长度: {
            表达式值 参数 = 取参数(0);
            结果.是文本 = false;
            结果.是空 = 参数.是空;
            结果.整数 = 参数.是空 ? 0 : static_cast<std::int64_t>(工具::UTF8字符数(参数.文本));
            结果.文本 = 参数.是空 ? std::string{} : std::to_string(结果.整数);
            return 结果;
        }
        case 标量函数::字节长度: {
            表达式值 参数 = 取参数(0);
            结果.是文本 = false;
            结果.是空 = 参数.是空;
            结果.整数 = 参数.是空 ? 0 : static_cast<std::int64_t>(参数.文本.size());
            结果.文本 = 参数.是空 ? std::string{} : std::to_string(结果.整数);
            return 结果;
        }
        case 标量函数::日期截断: {
            const 时间截断单位 单位 = static_cast<时间截断单位>(表达式.参数1);
            std::int64_t 秒 = 0;
            if (!表达式.参数.empty() && 表达式.参数[0].类型 == 表达式节点类型::列 &&
                是否时间列(表达式.参数[0].列)) {
                秒 = 行.取时间原始秒(表达式.参数[0].列);
            } else {
                秒 = 取参数(0).整数;
            }
            结果.文本 = 截断时间文本(秒, 单位);
            return 结果;
        }
        case 标量函数::子串: {
            表达式值 参数 = 取参数(0);
            结果.是空 = 参数.是空;
            结果.文本 = UTF8截取(参数.文本, 表达式.参数1, 表达式.参数2);
            return 结果;
        }
        case 标量函数::合并空: {
            表达式值 第一 = 取参数(0);
            if (!第一.是空) return 第一;
            if (表达式.参数.size() > 1) return 取参数(1);
            return 第一;
        }
        case 标量函数::空值如果相等: {
            表达式值 左 = 取参数(0);
            表达式值 右 = 取参数(1);
            if (左.文本 == 右.文本) {
                结果.有效 = false;
                return 结果;
            }
            return 左;
        }
        case 标量函数::类型转换: {
            表达式值 参数 = 取参数(0);
            if (参数.是空) {
                结果.是空 = true;
                结果.文本.clear();
                return 结果;
            }
            if (表达式.参数2 == 1) {
                结果.是文本 = false;
                if (参数.是浮点) {
                    结果.整数 = 双精度饱和转整数(参数.浮点);
                } else if (参数.是文本) {
                    结果.整数 = std::strtoll(参数.文本.c_str(), nullptr, 10);
                } else {
                    结果.整数 = 参数.整数;
                }
                结果.文本 = std::to_string(结果.整数);
            } else {
                结果.文本 = 参数.是浮点 ? 参数.文本
                                         : (参数.是文本 ? std::move(参数.文本)
                                                        : std::to_string(参数.整数));
            }
            return 结果;
        }
        case 标量函数::条件: {
            for (std::size_t i = 0; i < 表达式.条件.size() && i < 表达式.参数.size(); ++i) {
                if (表达式.条件[i] != nullptr && 求值(*表达式.条件[i], 行)) {
                    return 求值表达式(表达式.参数[i], 行);
                }
            }
            if (!表达式.参数.empty()) return 求值表达式(表达式.参数.back(), 行);
            return 结果;
        }
        case 标量函数::无:
            break;
    }
    return 结果;
}

}  // namespace 迅捷搜::SQL
