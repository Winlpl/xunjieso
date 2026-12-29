// SQL/查询计划.cpp
#include "查询计划.h"
#include "查询计划内部.h"

#include "AST工具.h"
#include "PG解析.h"

#include "../公共/JSON读取.h"

#include <cstdlib>
#include <string_view>


namespace 迅捷搜::SQL {

namespace 查询计划内部 {

// A_Const 里的整数常量；口径统一在 AST::取常量整数（零值字段、fval、int64 溢出）。
bool 取常量整数(const JSON值 *常量节点, std::int64_t &值) {
    return AST::取常量整数(常量节点, 值);
}

// SELECT 标量函数第 N 个参数列；仅支持 ColumnRef（常量/嵌套表达式由调用方跳过）。
bool 取函数第列(const JSON值 *funcCall, std::size_t 序号, 列类型 &列) {
    const JSON值 *args = 取对象(funcCall, "args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() <= 序号) return false;
    const JSON值 *arg = 取对象(&args->数组[序号], "ColumnRef");
    const JSON值 *fields = 取对象(arg, "fields");
    if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) return false;
    const JSON值 *名 = 取对象(&fields->数组.back(), "String");
    const std::string_view 列文本 = (名 != nullptr) ? 名->取文本("sval") : std::string_view{};
    列 = 列名到类型(列文本);
    return 列 != 列类型::未知;
}

bool 取函数首列(const JSON值 *funcCall, 列类型 &列) {
    return 取函数第列(funcCall, 0, 列);
}

列参数读取结果 读取列节点(const JSON值 *节点) {
    列参数读取结果 结果;
    if (节点 == nullptr) {
        结果.状态 = 列参数读取结果::状态::缺参数;
        return 结果;
    }
    const JSON值 *列引用 = 取对象(节点, "ColumnRef");
    if (列引用 == nullptr) {
        结果.状态 = 列参数读取结果::状态::不是列引用;
        结果.位置 = 取位置(节点);
        return 结果;
    }
    const JSON值 *fields = 取对象(列引用, "fields");
    if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) {
        结果.状态 = 列参数读取结果::状态::列名为空;
        结果.位置 = 取位置(列引用);
        if (结果.位置 < 0) 结果.位置 = 取位置(节点);
        return 结果;
    }
    const JSON值 *名 = 取对象(&fields->数组.back(), "String");
    const std::string_view 文本 = (名 != nullptr) ? 名->取文本("sval")
                                                  : fields->数组.back().取文本("sval");
    结果.列 = 列名到类型(文本);
    if (结果.列 == 列类型::未知) {
        结果.状态 = 列参数读取结果::状态::未知列;
        结果.列名 = std::string(文本);
        结果.位置 = 取位置(列引用);
        if (结果.位置 < 0) 结果.位置 = 取位置(节点);
        return 结果;
    }
    结果.状态 = 列参数读取结果::状态::成功;
    结果.位置 = 取位置(列引用);
    return 结果;
}

列参数读取结果 读取列参数(const JSON值 *调用节点, std::size_t 序号) {
    const JSON值 *args = 取对象(调用节点, "args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() <= 序号) {
        列参数读取结果 结果;
        结果.状态 = 列参数读取结果::状态::缺参数;
        结果.位置 = 取位置(调用节点);
        return 结果;
    }
    return 读取列节点(&args->数组[序号]);
}

// 直接列引用节点（ColumnRef）→ 列类型
bool 取列引用类型(const JSON值 *node, 列类型 &列) {
    const JSON值 *colRef = 取对象(node, "ColumnRef");
    const JSON值 *fields = 取对象(colRef, "fields");
    if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) {
        return false;
    }
    const std::string_view 名 =
        取对象(&fields->数组.back(), "String") != nullptr
            ? 取对象(&fields->数组.back(), "String")->取文本("sval")
            : fields->数组.back().取文本("sval");
    列 = 列名到类型(名);
    return 列 != 列类型::未知;
}

// A_Const 字符串（DATE_TRUNC 的单位参数）：{"sval":{"sval":"day"}} / 裸字符串
std::string_view 取常量文本(const JSON值 *常量节点) {
    const JSON值 *sv = 取对象(常量节点, "sval");
    if (sv == nullptr) return {};
    if (sv->类型 == JSON类型::对象) return sv->取文本("sval");
    if (sv->类型 == JSON类型::字符串) return sv->字符串;
    return {};
}

// 旧源 rg_QuChangLiangWenBen（vpkg_SQL编译.cpp:3553-3576）：sval→原文、ival→十进制、
// boolval→true/false、fval→数值文本。CASE WHEN 的 THEN/ELSE 输出数值/布尔常量时
// 旧源出 "1"/"true"，仅识别 sval 会输出空串。
// 实现已挪到 聚合.cpp（CASE 分组键与 SELECT 投影共用，声明见 聚合.h）。

// 旧源 SQL函数类型 中 SELECT 输出侧支持的一段；PG 函数名小写。
标量函数 函数名到标量(std::string_view 名) {
    if (名 == "lower") return 标量函数::小写;
    if (名 == "upper") return 标量函数::大写;
    if (名 == "md5") return 标量函数::MD5;
    if (名 == "length" || 名 == "char_length" || 名 == "character_length") return 标量函数::长度;
    if (名 == "octet_length") return 标量函数::字节长度;
    if (名 == "date_trunc") return 标量函数::日期截断;
    if (名 == "substring" || 名 == "substr") return 标量函数::子串;
    if (名 == "coalesce") return 标量函数::合并空;
    if (名 == "nullif") return 标量函数::空值如果相等;
    return 标量函数::无;
}

// SQL 文本单位 → 时间截断单位（旧源 SQL数据类型:1116-1120）
时间截断单位 解析时间单位(std::string_view 名) {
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

// DATE_TRUNC(单位, 时间列)：单位在 args[0]，列在 args[1]
bool 取日期截断参数(const JSON值 *funcCall, 列类型 &列, std::int64_t &单位) {
    const JSON值 *args = 取对象(funcCall, "args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() < 2) return false;
    const JSON值 *单位节点 = 取对象(&args->数组[0], "A_Const");
    单位 = static_cast<std::int64_t>(解析时间单位(取常量文本(单位节点)));
    return 单位 != static_cast<std::int64_t>(时间截断单位::无) &&
           取函数第列(funcCall, 1, 列) && 是否时间列(列) && !是自定义时间列(列);
}

std::string_view 时间单位中文(std::int64_t 单位) {
    switch (static_cast<时间截断单位>(单位)) {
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

}  // namespace 查询计划内部

using namespace 查询计划内部;

bool 解析查询计划_自AST(std::string_view SQL文本U8, const JSON值 &AST根, SQL查询计划 &输出,
                        std::string &错误, int &错误字节位置) {
    输出 = SQL查询计划{};
    错误.clear();
    错误字节位置 = -1;
    // 与 编译SQL查询 / 搜索装配入口同口径：深嵌套在进入 AST 递归前先拒绝。
    if (嵌套是否超限(SQL文本U8)) {
        错误 = "SQL嵌套过深, 已拒绝解析";
        return false;
    }

    const JSON值 *stmts = 取对象(&AST根, "stmts");
    if (stmts == nullptr) {
        错误 = "PG解析树为空";
        return false;
    }
    if (stmts->类型 != JSON类型::数组 || stmts->数组.empty()) {
        错误 = "PG解析树没有语句";
        return false;
    }
    if (stmts->数组.size() > 1) {
        错误 = "不支持 PG SQL 特性：多语句串联";
        错误字节位置 = 取位置(&stmts->数组[1]);
        if (错误字节位置 < 0) {
            // RawStmt({"stmt":{...}}) 不是带 location 的节点：退到第二条语句的
            // SELECT 目标/表节点（SELECT/UNION 都有），避免多语句错误恒为 -1。
            const JSON值 *第二stmt = 取对象(&stmts->数组[1], "stmt");
            const JSON值 *第二select = 取对象(第二stmt, "SelectStmt");
            if (第二select != nullptr) {
                const JSON值 *目标select = 第二select;
                while (const JSON值 *larg = 取对象(目标select, "larg")) {
                    const JSON值 *内层 = 取对象(larg, "SelectStmt");
                    目标select = 内层 != nullptr ? 内层 : larg;
                }
                错误字节位置 = 取位置(取对象(目标select, "targetList"));
                if (错误字节位置 < 0)
                    错误字节位置 = 取位置(取对象(目标select, "fromClause"));
            }
            if (错误字节位置 < 0) 错误字节位置 = AST::找首个位置(第二stmt);
        }
        return false;
    }
    const JSON值 *stmt = 取对象(&stmts->数组[0], "stmt");
    const JSON值 *select = 取对象(stmt, "SelectStmt");
    if (select == nullptr) {
        错误 = "不支持 PG SQL 特性：当前只支持SELECT";
        错误字节位置 = 取位置(stmt != nullptr ? stmt : &stmts->数组[0]);
        if (错误字节位置 < 0) 错误字节位置 = AST::找首个位置(stmt);
        return false;
    }
    // 集合操作根（SETOP_UNION/INTERSECT/EXCEPT）自身没有 FROM/targetList，
    // 原版也是先走 编译集合操作，再分派到左右子树；这里对应跳过根形态校验。
    const JSON值 *op节点 = select->取("op");
    const bool 是集合根 = op节点 != nullptr && select->取文本("op") != "SETOP_NONE";
    if (!是集合根) {
        if (!校验主查询形态(*select, 错误, 错误字节位置)) {
            return false;
        }
    }

    return 解析Select节点(*select, 输出, 错误, 错误字节位置);
}

bool 解析查询计划(std::string_view SQL文本U8, SQL查询计划 &输出, std::string &错误,
                  int &错误字节位置) {
    输出 = SQL查询计划{};
    错误.clear();
    错误字节位置 = -1;

    // 预留：独立调用 解析查询计划 时也必须先拦深嵌套（PG 解析与后续 AST 递归无深度防护）。
    if (嵌套是否超限(SQL文本U8)) {
        错误 = "SQL嵌套过深, 已拒绝解析";
        return false;
    }

    const PG解析结果 解析 = 解析SQL(SQL文本U8);
    if (!解析.成功) {
        错误 = 解析.错误.消息.empty() ? "PG SQL解析失败" : 解析.错误.消息;
        错误字节位置 = 解析.错误.光标位置 > 0
                         ? static_cast<int>(光标位置转字节偏移(SQL文本U8, 解析.错误.光标位置))
                         : -1;
        return false;
    }

    JSON值 根;
    std::string JSON错误;
    if (!公共::解析JSON(解析.解析树JSON, 根, JSON错误)) {
        错误 = "PG AST JSON 解析失败: ";
        错误 += JSON错误;
        return false;
    }

    return 解析查询计划_自AST(SQL文本U8, 根, 输出, 错误, 错误字节位置);
}

}  // namespace 迅捷搜::SQL
