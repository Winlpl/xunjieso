// SQL/聚合.cpp
#include "聚合.h"

#include "AST工具.h"
#include "常量数值.h"

#include "../公共/JSON读取.h"

#include <cmath>
#include <cstdlib>
#include <string>
#include <unordered_map>

namespace 迅捷搜::SQL {

namespace {

using 公共::JSON类型;
using 公共::JSON值;
using AST::取对象;
using AST::取函数名末段;
using AST::取函数参数;
using AST::取位置;

聚合函数 函数名到枚举(std::string_view 名) {
    if (名 == "count") return 聚合函数::计数;
    if (名 == "sum") return 聚合函数::求和;
    if (名 == "avg") return 聚合函数::平均;
    if (名 == "min") return 聚合函数::最小;
    if (名 == "max") return 聚合函数::最大;
    if (名 == "maxlen") return 聚合函数::最大长度;
    if (名 == "minlen") return 聚合函数::最小长度;
    if (名 == "maxlenfile") return 聚合函数::最大长度文件;
    if (名 == "minlenfile") return 聚合函数::最小长度文件;
    return 聚合函数::无;
}

// FuncCall 的 args[0] 必须是裸列引用；count(*) 无 args
bool 取函数目标列(const JSON值 *funcCall, 列类型 &列, std::string &错误, int *错误位置) {
    if (取对象(funcCall, "agg_star") != nullptr) {
        if (取函数名末段(funcCall) != "count") {
            错误 = "只有 COUNT 聚合函数支持 * 参数";
            if (错误位置 != nullptr) *错误位置 = 取位置(funcCall);
            return false;
        }
        return true;  // count(*)，目标列保持未知
    }
    const JSON值 *args = 取对象(funcCall, "args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.empty()) {
        错误 = "聚合函数缺少参数";
        if (错误位置 != nullptr) *错误位置 = 取位置(funcCall);
        return false;
    }
    if (args->数组.size() > 1) {
        错误 = "聚合函数只支持单参数";
        if (错误位置 != nullptr) *错误位置 = 取位置(&args->数组[1]);
        return false;
    }
    const JSON值 *col = 取对象(&args->数组[0], "ColumnRef");
    if (col == nullptr) {
        错误 = "聚合函数只支持直接列引用（表达式/函数参数不支持）";
        if (错误位置 != nullptr) *错误位置 = 取位置(&args->数组[0]);
        return false;
    }
    const JSON值 *fields = 取对象(col, "fields");
    if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) {
        错误 = "聚合函数列名为空";
        if (错误位置 != nullptr) *错误位置 = 取位置(col);
        return false;
    }
    const JSON值 *名 = 取对象(&fields->数组.back(), "String");
    const std::string_view 文本 = (名 != nullptr) ? 名->取文本("sval") : std::string_view{};
    列 = 列名到类型(文本);
    if (列 == 列类型::未知) {
        错误 = "聚合函数未知列名: ";
        错误 += 文本;
        if (错误位置 != nullptr) *错误位置 = 取位置(col);
        return false;
    }
    return true;
}

bool 同聚合项(const 聚合项 &a, const 聚合项 &b) {
    return a.函数 == b.函数 && a.目标列 == b.目标列 && a.目标为星号 == b.目标为星号 &&
           a.是否DISTINCT == b.是否DISTINCT &&
           (a.过滤条件 != nullptr) == (b.过滤条件 != nullptr);
}

// 旧源 SQL查询:209 `构建输出字段映射`：把 SELECT 项顺序映射成
// 分组键 / 聚合值 / 普通列。分组键按“表达式同构”绑定，不再按业务词匹配。
bool 构建输出列(const JSON值 *targets, 聚合计划 &输出, std::string &错误,
                int &错误字节位置) {
    if (targets == nullptr || targets->类型 != JSON类型::数组) {
        return true;
    }
    std::size_t 聚合输出序号 = 0;
    for (const JSON值 &项 : targets->数组) {
        const JSON值 *res = 取对象(&项, "ResTarget");
        if (res == nullptr) continue;
        const JSON值 *val = 取对象(res, "val");
        if (val == nullptr) continue;
        const JSON值 *别名 = 取对象(res, "name");
        const std::string 别名文本 =
            (别名 != nullptr && 别名->类型 == JSON类型::字符串) ? 别名->字符串 : std::string{};

        // 聚合函数优先：它不能走标量表达式编译。
        if (const JSON值 *fc = 取对象(val, "FuncCall");
            fc != nullptr && 函数名到枚举(取函数名末段(fc)) != 聚合函数::无) {
            if (聚合输出序号 >= 输出.聚合.size()) {
                if (输出.是否聚合查询) {
                    错误 = "聚合查询的聚合函数输出项数量不一致";
                    错误字节位置 = 取位置(val);
                    return false;
                }
                continue;
            }
            const 聚合项 &目标项 = 输出.聚合[聚合输出序号++];
            聚合输出列 新项;
            新项.种类 = 聚合输出列种类::聚合;
            新项.索引 = 聚合输出序号 - 1;
            新项.名称 = !别名文本.empty() ? 别名文本 : 目标项.别名;
            新项.列 = 目标项.目标列;
            输出.输出列.push_back(std::move(新项));
            continue;
        }

        标量表达式 表达式;
        std::string 表达式错误;
        int 表达式位置 = -1;
        if (!编译标量表达式(*val, 表达式, 表达式错误, 表达式位置)) {
            // 非聚合查询由普通投影路径处理，这里的输出列映射可跳过；聚合查询绝不能
            // 静默丢列（旧行为会让 SELECT Ext, CASE .../算术表达式 少返回整列）。
            if (输出.是否聚合查询) {
                错误 = "聚合查询的 SELECT 表达式不支持: ";
                错误 += 表达式错误.empty() ? "不支持的表达式" : 表达式错误;
                错误字节位置 = 表达式位置 >= 0 ? 表达式位置 : 取位置(val);
                return false;
            }
            continue;
        }

        bool 是分组键 = false;
        for (std::size_t i = 0; i < 输出.分组.size(); ++i) {
            if (!表达式相同(输出.分组[i].键, 表达式)) continue;
            聚合输出列 新项;
            新项.种类 = 聚合输出列种类::分组键;
            新项.索引 = i;
            新项.名称 = !别名文本.empty() ? 别名文本 : 输出.分组[i].列名;
            新项.列 = 输出.分组[i].列;
            输出.输出列.push_back(std::move(新项));
            是分组键 = true;
            break;
        }
        if (是分组键) continue;

        // 非分组裸列：聚合查询里仍是可输出的普通列（旧源行为）
        if (表达式.类型 == 表达式节点类型::列) {
            聚合输出列 新项;
            新项.种类 = 聚合输出列种类::普通列;
            新项.索引 = 0;
            新项.名称 = !别名文本.empty() ? 别名文本
                                          : std::string{列类型到列名(表达式.列)};
            新项.列 = 表达式.列;
            输出.输出列.push_back(std::move(新项));
            continue;
        }
        if (输出.是否聚合查询) {
            错误 = "聚合查询的 SELECT 表达式必须出现在 GROUP BY 中或为聚合函数";
            错误字节位置 = 取位置(val);
            return false;
        }
    }
    if (输出.输出列.empty()) {
        for (std::size_t i = 0; i < 输出.分组.size(); ++i) {
            聚合输出列 新项;
            新项.种类 = 聚合输出列种类::分组键;
            新项.索引 = i;
            新项.名称 = 输出.分组[i].列名;
            新项.列 = 输出.分组[i].列;
            输出.输出列.push_back(std::move(新项));
        }
        for (std::size_t i = 0; i < 输出.聚合.size(); ++i) {
            聚合输出列 新项;
            新项.种类 = 聚合输出列种类::聚合;
            新项.索引 = i;
            新项.名称 = 输出.聚合[i].别名.empty() ? 聚合默认列名(输出.聚合[i]) : 输出.聚合[i].别名;
            新项.列 = (输出.聚合[i].函数 == 聚合函数::最大长度 ||
                       输出.聚合[i].函数 == 聚合函数::最小长度)
                          ? 列类型::统计列
                          : 输出.聚合[i].目标列;
            输出.输出列.push_back(std::move(新项));
        }
    }
    return true;
}

}  // namespace

// 旧源 rg_QuChangLiangWenBen（vpkg_SQL编译.cpp:3553-3576）：sval→原文、ival→十进制、
// boolval→true/false、fval→数值文本。CASE WHEN 的 THEN/ELSE 输出数值/布尔常量时
// 旧源出 "1"/"true"，仅识别 sval 会输出空串。
// AST 形态（同 取常量整数）：A_Const → {键: {键: 值}}，也可能裸字符串。
// 归在聚合侧：CASE 分组键（@分组:大小区间）与 SELECT 投影共用这一份常量文本口径。
bool 取常量文本值(const JSON值 *常量节点, std::string &输出文本) {
    输出文本.clear();
    if (常量节点 == nullptr) return true;
    auto 浮点文本 = [](double 值) -> std::string {
        // 仅安全范围内才转 int64；旧实现直接 static_cast<long long>(1e300) 是 UB。
        if (std::isfinite(值) && 值 >= -9223372036854775808.0 &&
            值 < 9223372036854775808.0 && std::trunc(值) == 值) {
            return std::to_string(双精度饱和转整数(值));
        }
        std::string 文本 = std::to_string(值);
        const auto 尾零 = 文本.find_last_not_of('0');
        文本.erase(尾零 == std::string::npos ? 0 : 尾零 + 1, std::string::npos);
        if (!文本.empty() && 文本.back() == '.') 文本.pop_back();
        return 文本;
    };
    auto 内层 = [&](const char *键) -> const JSON值 * {
        const JSON值 *外 = 取对象(常量节点, 键);
        return (外 != nullptr && 外->类型 == JSON类型::对象) ? 取对象(外, 键) : nullptr;
    };
    if (取对象(常量节点, "ival") != nullptr) {
        // 整数 0 在 protobuf JSON 里省略成 {"ival":{}}，不能因内层缺失直接跳过。
        std::int64_t 值 = 0;
        if (!AST::取常量整数(常量节点, 值)) return false;
        输出文本 = std::to_string(值);
        return true;
    }
    if (常量节点->取("sval") != nullptr) {
        const JSON值 *内 = 内层("sval");
        if (内 != nullptr && 内->类型 == JSON类型::字符串) {
            输出文本 = 内->字符串;
            return true;
        }
        const JSON值 *裸 = 取对象(常量节点, "sval");
        if (裸 != nullptr && 裸->类型 == JSON类型::字符串) {
            输出文本 = 裸->字符串;
            return true;
        }
        return false;
    }
    if (取对象(常量节点, "boolval") != nullptr) {
        // false 同样被 protobuf JSON 省略成 {"boolval":{}}。
        const JSON值 *内 = 内层("boolval");
        输出文本 = (内 != nullptr && 内->类型 == JSON类型::布尔 && 内->布尔) ? "true" : "false";
        return true;
    }
    if (取对象(常量节点, "isnull") != nullptr) {
        // 保持旧口径：NULL 常量文本回退为空串（由上层按既有语义处理）。
        return true;
    }
    if (取对象(常量节点, "fval") != nullptr) {
        const JSON值 *内 = 内层("fval");
        if (内 == nullptr || 内->类型 != JSON类型::字符串) return false;
        std::int64_t 整值 = 0;
        if (解析整值文本(内->字符串, 整值)) {
            输出文本 = std::to_string(整值);
            return true;
        }
        输出文本 = 浮点文本(std::strtod(内->字符串.c_str(), nullptr));
        return true;
    }
    // 裸字符串形态（节点本身就是字符串）
    if (常量节点->类型 == JSON类型::字符串) {
        输出文本 = 常量节点->字符串;
        return true;
    }
    return false;
}

// 供查询计划层识别 ORDER BY 聚合函数
聚合函数 函数名到聚合函数(std::string_view 名) { return 函数名到枚举(名); }


bool 解析聚合函数项(const 公共::JSON值 *funcCall, 聚合项 &输出, std::string &错误,
                    int *错误位置) {
    if (错误位置 != nullptr) *错误位置 = -1;
    if (funcCall == nullptr) {
        错误 = "聚合函数节点为空";
        return false;
    }
    输出 = 聚合项{};
    输出.函数 = 函数名到枚举(取函数名末段(funcCall));
    if (输出.函数 == 聚合函数::无) {
        错误 = "不是聚合函数: " + std::string{取函数名末段(funcCall)};
        if (错误位置 != nullptr) *错误位置 = 取位置(funcCall);
        return false;
    }
    if (!取函数目标列(funcCall, 输出.目标列, 错误, 错误位置)) return false;
    if (错误位置 != nullptr) *错误位置 = 取位置(funcCall);
    if ((输出.函数 == 聚合函数::最大长度 || 输出.函数 == 聚合函数::最小长度 ||
         输出.函数 == 聚合函数::最大长度文件 || 输出.函数 == 聚合函数::最小长度文件) &&
        !是否文本列(输出.目标列)) {
        错误 = "MAXLEN/MINLEN 只接受文本列";
        if (错误位置 != nullptr) {
            const JSON值 *参数 = 取对象(funcCall, "args");
            const JSON值 *首参 =
                (参数 != nullptr && 参数->类型 == JSON类型::数组 && !参数->数组.empty())
                    ? &参数->数组[0]
                    : nullptr;
            const int 参数位置 = (首参 != nullptr) ? 取位置(首参) : -1;
            *错误位置 = 参数位置 >= 0 ? 参数位置 : 取位置(funcCall);
        }
        return false;
    }
    输出.目标为星号 = 取对象(funcCall, "agg_star") != nullptr;
    输出.是否DISTINCT = 取对象(funcCall, "agg_distinct") != nullptr;
    if (取对象(funcCall, "over") != nullptr) {
        错误 = "窗口函数 OVER 暂不支持";
        return false;
    }
    if (const JSON值 *过滤 = 取对象(funcCall, "agg_filter");
        过滤 != nullptr && 取对象(过滤, "Null") == nullptr) {
        std::string 过滤错误;
        int 过滤位置 = -1;
        auto 条件 = 编译WHERE节点(*过滤, 过滤错误, 过滤位置);
        if (!条件) {
            错误 = "FILTER 条件不支持: " + 过滤错误;
            if (错误位置 != nullptr) {
                const int 节点位置 = 取位置(过滤);
                *错误位置 = 过滤位置 >= 0 ? 过滤位置 : (节点位置 >= 0 ? 节点位置 : 取位置(funcCall));
            }
            return false;
        }
        输出.过滤条件 = std::shared_ptr<谓词>(std::move(条件));
    }
    输出.位置 = 取位置(funcCall);
    输出.别名 = std::string{取函数名末段(funcCall)};
    return true;
}

namespace {

int 绑定一个HAVING聚合(const 聚合项 &项, 聚合计划 &输出) {
    for (std::size_t i = 0; i < 输出.聚合.size(); ++i) {
        if (同聚合项(输出.聚合[i], 项)) return static_cast<int>(i);
    }
    输出.聚合.push_back(项);
    return static_cast<int>(输出.聚合.size()) - 1;
}

// HAVING 谓词树里的聚合叶子统一绑定到 聚合[] 下标；不在 SELECT 的聚合会被追加，
// 保证执行期每个 HAVING 聚合都有累加器。
void 绑定HAVING聚合(谓词 &条件, 聚合计划 &输出) {
    if (条件.是聚合) 条件.聚合索引 = 绑定一个HAVING聚合(条件.聚合, 输出);
    if (条件.右是聚合) 条件.右聚合索引 = 绑定一个HAVING聚合(条件.右聚合, 输出);
    if (条件.子条件 != nullptr) 绑定HAVING聚合(*条件.子条件, 输出);
    for (谓词 &子 : 条件.子) 绑定HAVING聚合(子, 输出);
}

// GROUP BY 的输出列别名：只对裸单段列名生效；多段名按真实列处理，避免把
// table.column 误当别名。值保留 AST 指针，解析期间不复制表达式树。
struct 输出别名项 {
    const JSON值 *值 = nullptr;
    bool 是聚合 = false;
};

bool 取单段列名(const JSON值 &项, std::string &名) {
    const JSON值 *列 = 取对象(&项, "ColumnRef");
    if (列 == nullptr) return false;
    const JSON值 *字段 = 取对象(列, "fields");
    if (字段 == nullptr || 字段->类型 != JSON类型::数组 || 字段->数组.size() != 1) {
        return false;
    }
    const JSON值 *串 = 取对象(&字段->数组[0], "String");
    if (串 == nullptr) return false;
    const std::string_view 文本 = 串->取文本("sval");
    if (文本.empty()) return false;
    名.assign(文本);
    return true;
}

std::unordered_map<std::string, 输出别名项> 收集输出别名(const JSON值 *select) {
    std::unordered_map<std::string, 输出别名项> 别名;
    const JSON值 *targets = 取对象(select, "targetList");
    if (targets == nullptr || targets->类型 != JSON类型::数组) return 别名;
    for (const JSON值 &项 : targets->数组) {
        const JSON值 *res = 取对象(&项, "ResTarget");
        if (res == nullptr) continue;
        const JSON值 *名 = 取对象(res, "name");
        const JSON值 *值 = 取对象(res, "val");
        if (名 == nullptr || 名->类型 != JSON类型::字符串 || 名->字符串.empty() ||
            值 == nullptr) {
            continue;
        }
        bool 是聚合 = false;
        if (const JSON值 *函数 = 取对象(值, "FuncCall"); 函数 != nullptr) {
            是聚合 = 函数名到枚举(取函数名末段(函数)) != 聚合函数::无;
        }
        别名.emplace(名->字符串, 输出别名项{值, 是聚合});
    }
    return 别名;
}

}  // namespace

bool 解析聚合_自AST(const 公共::JSON值 &AST根, 聚合计划 &输出, std::string &错误,
                    int &错误字节位置) {
    输出 = 聚合计划{};
    错误.clear();
    错误字节位置 = -1;

    const JSON值 *stmts = 取对象(&AST根, "stmts");
    if (stmts == nullptr || stmts->类型 != JSON类型::数组 || stmts->数组.empty()) {
        错误 = "SQL 无可执行语句";
        return false;
    }
    // 与 解析查询计划_自AST 同口径：不得只看第一条而静默忽略后面的语句。
    if (stmts->数组.size() > 1) {
        错误 = "不支持 PG SQL 特性：多语句串联";
        错误字节位置 = 取位置(&stmts->数组[1]);
        if (错误字节位置 < 0) {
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
        错误 = "只支持 SELECT 查询";
        错误字节位置 = AST::找首个位置(stmt);
        return false;
    }

    // SELECT DISTINCT：distinctClause 存在（形如 [{}]）
    if (const JSON值 *distinct = 取对象(select, "distinctClause")) {
        if (distinct->类型 == JSON类型::数组) {
            输出.是否DISTINCT = true;
        }
    }

    // GROUP BY：列、标量函数、CASE 全部编译成同一棵表达式树。
    // 引擎不再按“首字母/大小区间”这类业务词分支；宿主拼什么 SQL 就求值什么。
    // 裸单段列名先按真实列解析，未命中再查 SELECT 输出别名（PostgreSQL 输入列优先）。
    const std::unordered_map<std::string, 输出别名项> 输出别名 = 收集输出别名(select);
    if (const JSON值 *groups = 取对象(select, "groupClause")) {
        if (groups->类型 == JSON类型::数组) {
            for (const JSON值 &项 : groups->数组) {
                分组项 新项;
                标量表达式 键;
                std::string 表达式错误;
                int 表达式位置 = -1;
                const JSON值 *待编译 = &项;
                std::string 裸列名;
                // 标准 SQL 位置分组：GROUP BY 1 = SELECT 第 1 个目标表达式。
                // 旧实现把整数常量当分组键常量 → 所有行落进同一组（静默错值）。
                if (const JSON值 *常量节点 = 取对象(&项, "A_Const")) {
                    std::int64_t 序号 = 0;
                    // 位置分组只认真正的整数常量 ival；1.0 / 1e0 落 fval，不能被
                    // 取常量整数 的“整值浮点”口径误当成 GROUP BY 1 静默分组。
                    if (取对象(常量节点, "ival") != nullptr && AST::取常量整数(常量节点, 序号)) {
                        const JSON值 *targets = 取对象(select, "targetList");
                        if (序号 <= 0) {
                            错误 = "GROUP BY 序号必须大于0";
                            错误字节位置 = 取位置(&项);
                            return false;
                        }
                        if (targets == nullptr || targets->类型 != JSON类型::数组 ||
                            序号 > static_cast<std::int64_t>(targets->数组.size())) {
                            错误 = "GROUP BY 序号超出 SELECT 列数";
                            错误字节位置 = 取位置(&项);
                            return false;
                        }
                        const JSON值 *目标 = 取对象(&targets->数组[序号 - 1], "ResTarget");
                        const JSON值 *目标值 = 目标 != nullptr ? 取对象(目标, "val") : nullptr;
                        if (目标值 == nullptr) {
                            错误 = "GROUP BY 序号无法解析目标表达式";
                            错误字节位置 = 取位置(&项);
                            return false;
                        }
                        if (const JSON值 *目标函数 = 取对象(目标值, "FuncCall");
                            目标函数 != nullptr &&
                            函数名到枚举(取函数名末段(目标函数)) != 聚合函数::无) {
                            错误 = "GROUP BY 不能引用聚合函数序号: " + std::to_string(序号);
                            错误字节位置 = 取位置(&项);
                            return false;
                        }
                        待编译 = 目标值;
                    } else {
                        // 非整数常量（1.5 / 'x' / NULL）不能被当成常量分组键静默压成一组。
                        错误 = "GROUP BY 常量只支持正整数列序号";
                        错误字节位置 = 取位置(&项);
                        return false;
                    }
                }
                if (待编译 == &项 && 取单段列名(项, 裸列名) &&
                    列名到类型(裸列名) == 列类型::未知) {
                    const auto 别名 = 输出别名.find(裸列名);
                    if (别名 == 输出别名.end()) {
                        错误 = "GROUP BY 未知列或别名: " + 裸列名;
                        错误字节位置 = 取位置(&项);
                        return false;
                    }
                    if (别名->second.是聚合) {
                        错误 = "GROUP BY 不能引用聚合函数别名: " + 裸列名;
                        错误字节位置 = 取位置(&项);
                        return false;
                    }
                    待编译 = 别名->second.值;
                }
                if (!编译标量表达式(*待编译, 键, 表达式错误, 表达式位置)) {
                    错误 = "GROUP BY " + 表达式错误;
                    错误字节位置 = 表达式位置;
                    return false;
                }
                新项.键 = std::move(键);
                新项.列名 = 表达式列名(新项.键);
                // 派生执行期快路径标签：裸列 / MD5(列) / DATE_TRUNC(单位,列)。
                if (新项.键.类型 == 表达式节点类型::列) {
                    新项.列 = 新项.键.列;
                } else if (新项.键.类型 == 表达式节点类型::函数) {
                    if (新项.键.函数 == 标量函数::MD5 && !新项.键.参数.empty() &&
                        新项.键.参数[0].类型 == 表达式节点类型::列) {
                        新项.函数 = 分组函数::MD5;
                        新项.列 = 新项.键.参数[0].列;
                    } else if (新项.键.函数 == 标量函数::日期截断 && !新项.键.参数.empty() &&
                               新项.键.参数[0].类型 == 表达式节点类型::列) {
                        新项.函数 = 分组函数::DATE_TRUNC;
                        新项.列 = 新项.键.参数[0].列;
                        新项.单位 = static_cast<时间截断单位>(新项.键.参数1);
                    }
                }
                输出.分组.push_back(std::move(新项));
            }
        }
        输出.是否聚合查询 = !输出.分组.empty();
    }

    // 聚合函数：只从 targetList 里认，HAVING/ORDER BY 里的聚合引用另行处理
    if (const JSON值 *targets = 取对象(select, "targetList")) {
        if (targets->类型 == JSON类型::数组) {
            for (const JSON值 &项 : targets->数组) {
                const JSON值 *res = 取对象(&项, "ResTarget");
                if (res == nullptr) continue;
                const JSON值 *val = 取对象(res, "val");
                const JSON值 *funcCall = 取对象(val, "FuncCall");
                if (funcCall == nullptr) continue;

                const 聚合函数 函数 = 函数名到枚举(取函数名末段(funcCall));
                if (函数 == 聚合函数::无) {
                    continue;  // 非聚合函数（如其他标量函数）不在此处处理
                }

                聚合项 新项;
                int 聚合错误位置 = -1;
                if (!解析聚合函数项(funcCall, 新项, 错误, &聚合错误位置)) {
                    错误字节位置 = 聚合错误位置 >= 0 ? 聚合错误位置 : 取位置(funcCall);
                    return false;
                }
                const JSON值 *别名 = 取对象(res, "name");
                if (别名 != nullptr && 别名->类型 == JSON类型::字符串) {
                    新项.别名 = 别名->字符串;
                }
                输出.聚合.push_back(std::move(新项));
            }
        }
        输出.是否聚合查询 = 输出.是否聚合查询 || !输出.聚合.empty();
    }

    // ORDER BY 里的聚合若不在 SELECT（@分组:大小区间 默认的 MIN(Size) ASC），补进 聚合[]：
    // 排序执行按 聚合[] 找累加器/组字段，缺项时所有组取同一个回退值 → 组序退化成
    // 候选出现序（五档乱序）。PostgreSQL 允许只出现在 ORDER BY 的聚合，口径同 HAVING。
    if (输出.是否聚合查询) {
        const JSON值 *sorts = 取对象(select, "sortClause");
        if (sorts != nullptr && sorts->类型 == JSON类型::数组) {
            for (const JSON值 &项 : sorts->数组) {
                const JSON值 *sortBy = 取对象(&项, "SortBy");
                const JSON值 *node = 取对象(sortBy, "node");
                const JSON值 *fc = (node != nullptr) ? 取对象(node, "FuncCall") : nullptr;
                if (fc == nullptr) continue;
                if (取对象(fc, "over") != nullptr) {
                    错误 = "ORDER BY 不支持窗口函数 OVER";
                    错误字节位置 = 取位置(fc);
                    return false;
                }
                if (取对象(fc, "agg_filter") != nullptr) {
                    错误 = "ORDER BY 聚合不支持 FILTER";
                    错误字节位置 = 取位置(fc);
                    return false;
                }
                const 聚合函数 函数 = 函数名到枚举(取函数名末段(fc));
                if (函数 == 聚合函数::无) continue;
                聚合项 目标;
                std::string 临时错误;
                int 目标错误位置 = -1;
                if (!解析聚合函数项(fc, 目标, 临时错误, &目标错误位置)) {
                    错误 = "ORDER BY " + 临时错误;
                    错误字节位置 = 目标错误位置 >= 0 ? 目标错误位置 : 取位置(fc);
                    return false;
                }
                bool 已有 = false;
                for (const 聚合项 &项2 : 输出.聚合) {
                    if (同聚合项(项2, 目标)) { 已有 = true; break; }
                }
                if (已有) continue;
                目标.位置 = 取位置(fc);
                目标.别名 = std::string{取函数名末段(fc)};
                输出.聚合.push_back(std::move(目标));
            }
        }
    }

    // P2-36：ORDER BY 聚合值但 SELECT/GROUP BY 均没有聚合（纯标量查询）→ Postgres 报错。
    if (!输出.是否聚合查询) {
        const JSON值 *sorts = 取对象(select, "sortClause");
        if (sorts != nullptr && sorts->类型 == JSON类型::数组) {
            for (const JSON值 &项 : sorts->数组) {
                const JSON值 *sortBy = 取对象(&项, "SortBy");
                const JSON值 *node = 取对象(sortBy, "node");
                const JSON值 *fc = 取对象(node, "FuncCall");
                if (fc != nullptr && 函数名到枚举(取函数名末段(fc)) != 聚合函数::无) {
                    错误 = "ORDER BY 聚合函数必须配合 GROUP BY 或 SELECT 聚合";
                    错误字节位置 = 取位置(node);
                    return false;
                }
            }
        }
    }

    // SELECT 输出列顺序（分组键列/聚合列）
    if (!构建输出列(取对象(select, "targetList"), 输出, 错误, 错误字节位置)) {
        return false;
    }

    // 聚合但无 GROUP BY 且无聚合函数引用 → 不设为聚合查询（纯标量 SELECT）
    if (!输出.是否聚合查询 && 输出.是否DISTINCT) {
        // DISTINCT 不需要分组，走结果集去重
    }

    // HAVING：复用 WHERE 谓词树（与/或/非/比较/函数/CAST），比较操作数可为聚合。
    if (const JSON值 *having = 取对象(select, "havingClause")) {
        std::string 条件错误;
        int 条件位置 = -1;
        auto 条件 = 编译HAVING节点(*having, 条件错误, 条件位置);
        if (!条件) {
            错误 = "HAVING 不支持: " + 条件错误;
            错误字节位置 = 条件位置 >= 0 ? 条件位置 : 取位置(having);
            return false;
        }
        绑定HAVING聚合(*条件, 输出);
        输出.HAVING = std::shared_ptr<谓词>(std::move(条件));
        输出.是否聚合查询 = true;
    }
    return true;
}

bool 解析聚合(std::string_view ASTJSON, 聚合计划 &输出, std::string &错误, int &错误字节位置) {
    公共::JSON值 根;
    std::string JSON错误;
    if (!公共::解析JSON(ASTJSON, 根, JSON错误)) {
        输出 = 聚合计划{};
        错误 = "PG AST JSON 解析失败: ";
        错误 += JSON错误;
        错误字节位置 = -1;
        return false;
    }
    return 解析聚合_自AST(根, 输出, 错误, 错误字节位置);
}

std::string 聚合默认列名(const 聚合项 &项) {
    switch (项.函数) {
        case 聚合函数::计数: return "count";
        case 聚合函数::求和: return "sum";
        case 聚合函数::平均: return "avg";
        case 聚合函数::最小: return "min";
        case 聚合函数::最大: return "max";
        case 聚合函数::最大长度: return "maxlen";
        case 聚合函数::最小长度: return "minlen";
        case 聚合函数::最大长度文件: return "maxlenfile";
        case 聚合函数::最小长度文件: return "minlenfile";
        default: return "";
    }
}

}  // namespace 迅捷搜::SQL
