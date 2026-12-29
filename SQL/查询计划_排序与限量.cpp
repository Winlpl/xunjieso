// SQL/查询计划_排序与限量.cpp
// 从 查询计划.cpp 拆出：ORDER BY、LIMIT、OFFSET 与结果上限校验。
#include "查询计划内部.h"

#include <string>

namespace 迅捷搜::SQL {

namespace 查询计划内部 {

bool 解析排序与限量(const JSON值 &select, SQL查询计划 &输出, std::string &错误,
                   int &错误字节位置) {
    if (select.取文本("limitOption") == "LIMIT_OPTION_WITH_TIES") {
        错误 = "FETCH ... WITH TIES 暂不支持（请改用 FETCH ... ONLY 或 LIMIT）";
        错误字节位置 = 取位置(取对象(&select, "limitCount"));
        return false;
    }
    // ORDER BY
    if (const JSON值 *sorts = 取对象(&select, "sortClause")) {
        if (sorts->类型 == JSON类型::数组) {
            // 目标列表第 目标下标 项若为聚合函数，返回它是 SELECT 目标中的第几个聚合
            // （0 基，与 聚合计划.聚合[] 前 N 项顺序一致）；否则 -1。
            auto 计算目标聚合序号 = [](const JSON值 *targets, std::size_t 目标下标) -> int {
                if (targets == nullptr || targets->类型 != JSON类型::数组 ||
                    目标下标 >= targets->数组.size()) {
                    return -1;
                }
                int 计数 = 0;
                for (std::size_t i = 0; i <= 目标下标; ++i) {
                    const JSON值 *res = 取对象(&targets->数组[i], "ResTarget");
                    const JSON值 *val = res != nullptr ? 取对象(res, "val") : nullptr;
                    const JSON值 *f = val != nullptr ? 取对象(val, "FuncCall") : nullptr;
                    if (f == nullptr) continue;
                    const 聚合函数 fn = 函数名到聚合函数(取函数名末段(f));
                    if (fn == 聚合函数::无) continue;
                    if (i == 目标下标) return 计数;
                    ++计数;
                }
                return -1;
            };
            for (const JSON值 &项 : sorts->数组) {
                int 排序目标聚合序号 = -1;
                const JSON值 *sortBy = 取对象(&项, "SortBy");
                const std::string_view 空值排序 = sortBy != nullptr
                                                      ? sortBy->取文本("sortby_nulls")
                                                      : std::string_view{};
                if (空值排序 == "SORTBY_NULLS_FIRST" || 空值排序 == "SORTBY_NULLS_LAST") {
                    错误 = "ORDER BY NULLS FIRST/LAST 暂不支持";
                    错误字节位置 = 取位置(取对象(sortBy, "node"));
                    return false;
                }
                if (const JSON值 *使用运算符 = 取对象(sortBy, "useOp");
                    使用运算符 != nullptr && 使用运算符->类型 == JSON类型::数组 &&
                    !使用运算符->数组.empty()) {
                    错误 = "ORDER BY ... USING 排序运算符暂不支持";
                    错误字节位置 = 取位置(取对象(sortBy, "node"));
                    return false;
                }
                const JSON值 *node = 取对象(sortBy, "node");
                if (node == nullptr) {
                    错误 = "ORDER BY 节点缺失";
                    return false;
                }
                const int 排序位置 = 取位置(node);
                // 标准 SQL 位置排序：ORDER BY 1/2 = SELECT 第 N 个目标表达式。
                // 解析期映射回目标表达式，复用现有排序列/聚合/别名路径，运行期零额外开销。
                if (const JSON值 *序号常量 = 取对象(node, "A_Const")) {
                    std::int64_t 序号 = 0;
                    // 只有真正的整数常量（ival）才是位置引用；1.0 / 1e0 在 PG AST 里落
                    // fval，不能因为“整值浮点”被误当成 ORDER BY 1 静默按第 1 列排序。
                    if (取对象(序号常量, "ival") != nullptr && 取常量整数(序号常量, 序号)) {
                        // 集合查询（UNION/INTERSECT/EXCEPT）根 SelectStmt 没有 targetList，
                        // 标准 SQL 的 ORDER BY 1 指向结果集第 1 列 → 取最左叶子分支目标列表。
                        const JSON值 *目标选择 = &select;
                        while (const JSON值 *左支 = 取对象(目标选择, "larg")) {
                            目标选择 = 左支;
                        }
                        const JSON值 *targets = 取对象(目标选择, "targetList");
                        if (序号 <= 0) {
                            错误 = "ORDER BY 序号必须大于0";
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        if (targets == nullptr || targets->类型 != JSON类型::数组 ||
                            序号 > static_cast<std::int64_t>(targets->数组.size())) {
                            错误 = "ORDER BY 序号超出 SELECT 列数";
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        const JSON值 *目标 = 取对象(&targets->数组[序号 - 1], "ResTarget");
                        const JSON值 *目标值 = 目标 != nullptr ? 取对象(目标, "val") : nullptr;
                        if (目标值 == nullptr) {
                            错误 = "ORDER BY 序号无法解析目标表达式";
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        if (取对象(目标值, "FuncCall") != nullptr) {
                            排序目标聚合序号 = 计算目标聚合序号(targets, static_cast<std::size_t>(序号 - 1));
                        }
                        node = 目标值;
                    }
                }
                const JSON值 *col = 取对象(node, "ColumnRef");
                if (col == nullptr) {
                    // ORDER BY 聚合值（旧源 聚合ORDER按聚合值）：ORDER BY count(*) DESC
                    const JSON值 *fc = 取对象(node, "FuncCall");
                    if (fc != nullptr) {
                        if (取对象(fc, "over") != nullptr) {
                            错误 = "ORDER BY 不支持窗口函数 OVER";
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        const std::string_view 函名 = 取函数名末段(fc);
                        const 聚合函数 函数 = 函数名到聚合函数(函名);
                        if (取对象(fc, "agg_filter") != nullptr &&
                            (函数 == 聚合函数::无 || 排序目标聚合序号 < 0)) {
                            错误 = 函数 == 聚合函数::无 ? "ORDER BY 标量函数不支持 FILTER"
                                                     : "ORDER BY 聚合不支持 FILTER";
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        if (函数 == 聚合函数::无) {
                            // ORDER BY 标量函数（旧源 vpkg_SQL编译.cpp:4246-4319）：只要求
                            // args[0].ColumnRef 存在且列名可识别——不解析任何参数。
                            // ORDER BY date_trunc(modtime)/substr(fname) 都接受（函数值在排序中
                            // 被丢弃，键=列原始值/名字池名次，仅 length/octet_length 用函数值）；
                            // date_trunc('day',列) 原版因 args[0] 是 A_Const 被拒；D-342 起改为
                            // 先收下（日期截断常量单位=true），聚合计划解析完再与 GROUP BY 分组键
                            // 绑定（见 绑定聚合排序键），非聚合查询仍是旧源报错。
                            const 标量函数 标量 = 函数名到标量(函名);
                            {
                                std::size_t 最大参数数 = 1;
                                if (标量 == 标量函数::日期截断) 最大参数数 = 2;
                                else if (标量 == 标量函数::子串) 最大参数数 = 3;
                                if (const JSON值 *多余 = 取函数多余参数(fc, 最大参数数)) {
                                    if (标量 == 标量函数::日期截断) {
                                        错误 = "ORDER BY DATE_TRUNC 只支持两个参数";
                                    } else if (标量 == 标量函数::子串) {
                                        错误 = "ORDER BY SUBSTRING 只支持最多三个参数";
                                    } else {
                                        错误 = "ORDER BY 标量函数 ";
                                        错误 += 函名;
                                        错误 += " 只支持一个参数";
                                    }
                                    错误字节位置 = 取位置(多余);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                    return false;
                                }
                            }
                            列类型 标量列 = 列类型::未知;
                            std::int64_t 截断单位 = 0;
                            bool 有列 = 取函数首列(fc, 标量列);
                            bool 截断单位常量 = false;
                            std::int64_t 子串长度 = 0;
                            if (!有列 && 标量 == 标量函数::日期截断) {
                                // D-342：date_trunc('day', 时间列) 的单位在 args[0]、列在 args[1]。
                                // 旧源只认 args[0]=ColumnRef，这里先收下（列/单位齐了），
                                // 是否合法留给 绑定聚合排序键 与 GROUP BY 分组键核对。
                                有列 = 取日期截断参数(fc, 标量列, 截断单位);
                                截断单位常量 = 有列;
                            }
                            if (!有列 && 标量 == 标量函数::大写) {
                                // ORDER BY UPPER(SUBSTRING(列,1,1))（@分组:首字母 的默认排序）：
                                // 与 SELECT 同形态；绑定期再核对 GROUP BY 是否有同列首字母键。
                                const JSON值 *内层 = 取对象(取函数参数(fc, 0), "FuncCall");
                                const std::string_view 内名 =
                                    内层 != nullptr ? 取函数名末段(内层) : std::string_view{};
                                if (内层 != nullptr &&
                                    (内名 == "substring" || 内名 == "substr") &&
                                    取函数首列(内层, 标量列)) {
                                    if (const JSON值 *多余 = 取函数多余参数(内层, 3)) {
                                        错误 = "ORDER BY SUBSTRING 只支持最多三个参数";
                                        错误字节位置 = 取位置(多余);
                                        if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                        return false;
                                    }
                                    std::int64_t 起点 = 0;
                                    子串长度 = 0;
                                    const JSON值 *起点常量 =
                                        取对象(取函数参数(内层, 1), "A_Const");
                                    const JSON值 *长度常量 =
                                        取对象(取函数参数(内层, 2), "A_Const");
                                    if (起点常量 != nullptr && 取常量整数(起点常量, 起点) &&
                                        (长度常量 == nullptr ||
                                         取常量整数(长度常量, 子串长度))) {
                                        有列 = 起点 == 1 && 子串长度 == 1;
                                    }
                                }
                            }
                            if (标量 != 标量函数::无 && 有列) {
                                排序项 新项;
                                新项.列 = 标量列;
                                新项.函数 = 标量;
                                新项.位置 = 排序位置;
                                新项.参数1 = 截断单位;
                                新项.参数2 = 子串长度;
                                新项.日期截断常量单位 = 截断单位常量;
                                新项.升序 = (sortBy != nullptr) &&
                                            (sortBy->取文本("sortby_dir") != "SORTBY_DESC");
                                输出.排序.push_back(新项);
                                continue;
                            }
                            // 已识别的标量函数失败时给出具体参数原因，不要把“不支持该函数”
                            // 和“参数列不存在/形态不支持”混成同一条聚合函数文案。
                            if (标量 == 标量函数::日期截断) {
                                const JSON值 *单位节点 = 取函数参数(fc, 0);
                                const JSON值 *单位常量 = 取对象(单位节点, "A_Const");
                                if (单位常量 == nullptr) {
                                    错误 = "ORDER BY DATE_TRUNC 单位必须是字符串常量";
                                    错误字节位置 = 取位置(单位节点);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                    return false;
                                }
                                const std::string_view 单位文本 = 取常量文本(单位常量);
                                if (取对象(单位常量, "sval") == nullptr) {
                                    错误 = "ORDER BY DATE_TRUNC 单位必须是字符串常量";
                                    错误字节位置 = 取位置(单位常量);
                                    return false;
                                }
                                if (解析时间单位(单位文本) == 时间截断单位::无) {
                                    错误 = "ORDER BY DATE_TRUNC 单位不支持: ";
                                    错误 += 单位文本;
                                    错误字节位置 = 取位置(单位节点);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(单位常量);
                                    return false;
                                }
                                const 列参数读取结果 目标列 = 读取列参数(fc, 1);
                                if (目标列.状态 != 列参数读取结果::状态::成功) {
                                    if (目标列.状态 == 列参数读取结果::状态::未知列) {
                                        错误 = "未知列名: ";
                                        错误 += 目标列.列名;
                                    } else if (目标列.状态 == 列参数读取结果::状态::缺参数) {
                                        错误 = "ORDER BY DATE_TRUNC 缺少目标列参数";
                                    } else if (目标列.状态 == 列参数读取结果::状态::列名为空) {
                                        错误 = "ORDER BY DATE_TRUNC 目标列名为空";
                                    } else {
                                        错误 = "ORDER BY DATE_TRUNC 第二参数必须是时间列";
                                    }
                                    错误字节位置 = 目标列.位置;
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                    return false;
                                }
                                if (!是否时间列(目标列.列) || 是自定义时间列(目标列.列)) {
                                    错误 = "ORDER BY DATE_TRUNC 目标必须是内置时间列(ModTime/CreateTime/AccessTime)";
                                    错误字节位置 = 目标列.位置 >= 0 ? 目标列.位置 : 取位置(node);
                                    return false;
                                }
                                // 理论上前面的 取日期截断参数 已收下；到这里说明还有未覆盖形态。
                                错误 = "ORDER BY DATE_TRUNC 参数不支持";
                                错误字节位置 = 取位置(node);
                                return false;
                            }
                            if (标量 != 标量函数::无) {
                                if (标量 == 标量函数::大写) {
                                    const JSON值 *内层 = 取对象(取函数参数(fc, 0), "FuncCall");
                                    const std::string_view 内名 =
                                        内层 != nullptr ? 取函数名末段(内层) : std::string_view{};
                                    if (内层 != nullptr && (内名 == "substring" || 内名 == "substr")) {
                                        const 列参数读取结果 内列 = 读取列参数(内层, 0);
                                        if (内列.状态 == 列参数读取结果::状态::未知列) {
                                            错误 = "未知列名: ";
                                            错误 += 内列.列名;
                                            错误字节位置 = 内列.位置 >= 0 ? 内列.位置 : 取位置(node);
                                            return false;
                                        }
                                        if (内列.状态 != 列参数读取结果::状态::成功) {
                                            错误 = "ORDER BY UPPER(SUBSTRING(...)) 第一参数必须是列引用";
                                            错误字节位置 = 内列.位置 >= 0 ? 内列.位置 : 取位置(node);
                                            return false;
                                        }
                                        错误 = "ORDER BY UPPER(SUBSTRING(...)) 仅支持 SUBSTRING(列,1,1)";
                                        错误字节位置 = 取位置(node);
                                        return false;
                                    }
                                }
                                const 列参数读取结果 首参数 = 读取列参数(fc, 0);
                                if (首参数.状态 == 列参数读取结果::状态::未知列) {
                                    错误 = "未知列名: ";
                                    错误 += 首参数.列名;
                                    错误字节位置 = 首参数.位置 >= 0 ? 首参数.位置 : 取位置(node);
                                    return false;
                                }
                                if (首参数.状态 == 列参数读取结果::状态::缺参数) {
                                    错误 = "ORDER BY 标量函数 ";
                                    错误 += 函名;
                                    错误 += " 缺少列参数";
                                } else if (首参数.状态 == 列参数读取结果::状态::列名为空) {
                                    错误 = "ORDER BY 标量函数 ";
                                    错误 += 函名;
                                    错误 += " 第一参数列名为空";
                                } else if (首参数.状态 == 列参数读取结果::状态::不是列引用) {
                                    错误 = "ORDER BY 标量函数 ";
                                    错误 += 函名;
                                    错误 += " 第一参数必须是列引用";
                                } else {
                                    错误 = "ORDER BY 不支持该标量函数形态: ";
                                    错误 += 函名;
                                }
                                错误字节位置 = 首参数.位置 >= 0 ? 首参数.位置 : 取位置(node);
                                return false;
                            }
                            错误 = "ORDER BY 函数只支持聚合函数（count/sum/avg/min/max）: ";
                            错误 += 函名;
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        排序项 新项;
                        新项.按聚合值 = true;
                        新项.位置 = 排序位置;
                        新项.聚合 = 函数;
                        新项.聚合目标为星号 = 取对象(fc, "agg_star") != nullptr;
                        新项.聚合是否DISTINCT = 取对象(fc, "agg_distinct") != nullptr;
                        if (新项.聚合目标为星号 && 函数 != 聚合函数::计数) {
                            错误 = "ORDER BY 只有 COUNT 聚合函数支持 * 参数";
                            错误字节位置 = 取位置(node);
                            return false;
                        }
                        新项.聚合目标序号 = 排序目标聚合序号;
                        if (!新项.聚合目标为星号) {
                            const JSON值 *args = 取对象(fc, "args");
                            if (args == nullptr || args->类型 != JSON类型::数组 ||
                                args->数组.empty()) {
                                错误 = "ORDER BY 聚合函数缺少参数";
                                错误字节位置 = 取位置(node);
                                return false;
                            }
                            if (args->数组.size() > 1) {
                                错误 = "ORDER BY 聚合函数只支持单参数";
                                错误字节位置 = 取位置(&args->数组[1]);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                return false;
                            }
                            const JSON值 *第一节点 = &args->数组[0];
                            const JSON值 *第一 = 取对象(第一节点, "ColumnRef");
                            if (第一 == nullptr) {
                                错误 = "ORDER BY 聚合函数只支持直接列引用（表达式/函数参数不支持）";
                                错误字节位置 = 取位置(第一节点);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                return false;
                            }
                            const JSON值 *fields = 取对象(第一, "fields");
                            if (fields == nullptr || fields->类型 != JSON类型::数组 ||
                                fields->数组.empty()) {
                                错误 = "ORDER BY 聚合函数列名为空";
                                错误字节位置 = 取位置(第一);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                return false;
                            }
                            const JSON值 *名 = 取对象(&fields->数组.back(), "String");
                            const std::string_view 列文本 =
                                (名 != nullptr) ? 名->取文本("sval") : std::string_view{};
                            新项.聚合目标列 = 列名到类型(列文本);
                            if (新项.聚合目标列 == 列类型::未知) {
                                错误 = "ORDER BY 聚合函数未知列名: ";
                                错误 += 列文本;
                                错误字节位置 = 取位置(第一);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                return false;
                            }
                            if ((函数 == 聚合函数::最大长度 || 函数 == 聚合函数::最小长度 ||
                                 函数 == 聚合函数::最大长度文件 || 函数 == 聚合函数::最小长度文件) &&
                                !是否文本列(新项.聚合目标列)) {
                                错误 = "ORDER BY MAXLEN/MINLEN 只接受文本列";
                                错误字节位置 = 取位置(第一);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(node);
                                return false;
                            }
                        }
                        新项.升序 =
                            (sortBy != nullptr) && (sortBy->取文本("sortby_dir") != "SORTBY_DESC");
                        输出.排序.push_back(新项);
                        continue;
                    }
                    // ORDER BY COALESCE/NULLIF（旧源 vpkg_SQL编译.cpp:4246-4319）：排序节点只认
                    // ColumnRef 或 FuncCall——CoalesceExpr/A_Expr 节点原版直接拒绝（D-SQL-12）。
                    错误 = "ORDER BY 只支持列名或聚合函数，不支持其它表达式/序号";
                    错误字节位置 = 取位置(node);
                    return false;
                }
                const JSON值 *fields = 取对象(col, "fields");
                if (fields == nullptr || fields->类型 != JSON类型::数组 || fields->数组.empty()) {
                    错误 = "ORDER BY 列名为空";
                    错误字节位置 = 取位置(col);
                    return false;
                }
                const JSON值 *名节点 = 取对象(&fields->数组.back(), "String");
                const std::string_view 名 = (名节点 != nullptr) ? 名节点->取文本("sval") : std::string_view{};
                const 列类型 列 = 列名到类型(名);
                if (列 == 列类型::未知) {
                    // ORDER BY SELECT 别名：旧源 SQL查询 聚合ORDER允许按 AS 别名排序。
                    // 先在 targetList 找同别名，再按目标表达式还原为分组列/聚合值。
                    const JSON值 *targets = 取对象(&select, "targetList");
                    bool 已解析别名 = false;
                    if (targets != nullptr && targets->类型 == JSON类型::数组) {
                        for (std::size_t 目标序 = 0; 目标序 < targets->数组.size(); ++目标序) {
                            const JSON值 &目标 = targets->数组[目标序];
                            const JSON值 *res = 取对象(&目标, "ResTarget");
                            if (res == nullptr) continue;
                            const JSON值 *别名 = 取对象(res, "name");
                            if (别名 == nullptr || 别名->类型 != JSON类型::字符串 || 别名->字符串 != 名) {
                                continue;
                            }
                            const JSON值 *val = 取对象(res, "val");
                            if (val == nullptr) continue;
                            const JSON值 *目标列引用 = 取对象(val, "ColumnRef");
                            if (目标列引用 != nullptr) {
                                const JSON值 *目标fields = 取对象(目标列引用, "fields");
                                const JSON值 *目标名 =
                                    (目标fields != nullptr && 目标fields->类型 == JSON类型::数组 &&
                                     !目标fields->数组.empty())
                                        ? 取对象(&目标fields->数组.back(), "String")
                                        : nullptr;
                                const std::string_view 目标列文本 =
                                    (目标名 != nullptr) ? 目标名->取文本("sval") : std::string_view{};
                                const 列类型 目标列类型 = 列名到类型(目标列文本);
                                if (目标列类型 == 列类型::未知) continue;
                                排序项 别名项;
                                别名项.列 = 目标列类型;
                                别名项.位置 = 排序位置;
                                别名项.升序 =
                                    (sortBy != nullptr) && (sortBy->取文本("sortby_dir") != "SORTBY_DESC");
                                输出.排序.push_back(别名项);
                                已解析别名 = true;
                                break;
                            }
                            const JSON值 *目标函数 = 取对象(val, "FuncCall");
                            if (目标函数 == nullptr) continue;
                            if (取对象(目标函数, "over") != nullptr) {
                                错误 = "ORDER BY 不支持窗口函数 OVER";
                                错误字节位置 = 取位置(col);
                                return false;
                            }
                            const 聚合函数 聚合 = 函数名到聚合函数(取函数名末段(目标函数));
                            const int 别名目标聚合序号 =
                                聚合 == 聚合函数::无 ? -1 : 计算目标聚合序号(targets, 目标序);
                            if (取对象(目标函数, "agg_filter") != nullptr &&
                                (聚合 == 聚合函数::无 || 别名目标聚合序号 < 0)) {
                                错误 = 聚合 == 聚合函数::无 ? "ORDER BY 标量函数不支持 FILTER"
                                                         : "ORDER BY 聚合不支持 FILTER";
                                错误字节位置 = 取位置(col);
                                return false;
                            }
                            if (聚合 == 聚合函数::无) {
                                // D-343：ORDER BY DATE_TRUNC 的 SELECT 别名（AS 天）。
                                // 与直接写 DATE_TRUNC('day',列) 同路：解析期先收下，绑定期再对分组键。
                                const 标量函数 标量 = 函数名到标量(取函数名末段(目标函数));
                                列类型 别名列 = 列类型::未知;
                                std::int64_t 别名单位 = 0;
                                if (标量 == 标量函数::日期截断 &&
                                    取日期截断参数(目标函数, 别名列, 别名单位)) {
                                    排序项 别名项;
                                    别名项.列 = 别名列;
                                    别名项.函数 = 标量;
                                    别名项.位置 = 排序位置;
                                    别名项.参数1 = 别名单位;
                                    别名项.日期截断常量单位 = true;
                                    别名项.升序 = (sortBy != nullptr) &&
                                                  (sortBy->取文本("sortby_dir") != "SORTBY_DESC");
                                    输出.排序.push_back(别名项);
                                    已解析别名 = true;
                                    break;
                                }
                                continue;
                            }
                            排序项 别名项;
                            别名项.按聚合值 = true;
                            别名项.位置 = 排序位置;
                            别名项.聚合 = 聚合;
                            别名项.聚合目标为星号 = 取对象(目标函数, "agg_star") != nullptr;
                            别名项.聚合是否DISTINCT = 取对象(目标函数, "agg_distinct") != nullptr;
                            if (别名项.聚合目标为星号 && 聚合 != 聚合函数::计数) {
                                错误 = "ORDER BY 只有 COUNT 聚合函数支持 * 参数";
                                错误字节位置 = 取位置(col);
                                return false;
                            }
                            别名项.聚合目标序号 = 别名目标聚合序号;
                            if (!别名项.聚合目标为星号) {
                                const JSON值 *args = 取对象(目标函数, "args");
                                if (args == nullptr || args->类型 != JSON类型::数组 ||
                                    args->数组.empty()) {
                                    错误 = "ORDER BY 聚合别名缺少参数";
                                    错误字节位置 = 取位置(col);
                                    return false;
                                }
                                if (args->数组.size() > 1) {
                                    错误 = "ORDER BY 聚合别名只支持单参数";
                                    错误字节位置 = 取位置(&args->数组[1]);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(col);
                                    return false;
                                }
                                const JSON值 *第一节点 = &args->数组[0];
                                const JSON值 *第一 = 取对象(第一节点, "ColumnRef");
                                if (第一 == nullptr) {
                                    错误 = "ORDER BY 聚合别名只支持直接列引用（表达式/函数参数不支持）";
                                    错误字节位置 = 取位置(第一节点);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(col);
                                    return false;
                                }
                                const JSON值 *fields2 = 取对象(第一, "fields");
                                if (fields2 == nullptr || fields2->类型 != JSON类型::数组 ||
                                    fields2->数组.empty()) {
                                    错误 = "ORDER BY 聚合别名列名为空";
                                    错误字节位置 = 取位置(第一);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(col);
                                    return false;
                                }
                                const JSON值 *名2 = 取对象(&fields2->数组.back(), "String");
                                const std::string_view 列文本 =
                                    (名2 != nullptr) ? 名2->取文本("sval") : std::string_view{};
                                别名项.聚合目标列 = 列名到类型(列文本);
                                if (别名项.聚合目标列 == 列类型::未知) {
                                    错误 = "ORDER BY 聚合别名未知列名: ";
                                    错误 += 列文本;
                                    错误字节位置 = 取位置(第一);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(col);
                                    return false;
                                }
                                if ((聚合 == 聚合函数::最大长度 || 聚合 == 聚合函数::最小长度 ||
                                     聚合 == 聚合函数::最大长度文件 || 聚合 == 聚合函数::最小长度文件) &&
                                    !是否文本列(别名项.聚合目标列)) {
                                    错误 = "ORDER BY MAXLEN/MINLEN 只接受文本列";
                                    错误字节位置 = 取位置(第一);
                                    if (错误字节位置 < 0) 错误字节位置 = 取位置(col);
                                    return false;
                                }
                            }
                            别名项.升序 =
                                (sortBy != nullptr) && (sortBy->取文本("sortby_dir") != "SORTBY_DESC");
                            输出.排序.push_back(别名项);
                            已解析别名 = true;
                            break;
                        }
                    }
                    if (!已解析别名) {
                        错误 = "ORDER BY 未知列名/别名: ";
                        错误 += 名;
                        错误字节位置 = 取位置(col);
                        return false;
                    }
                    continue;
                }
                排序项 新项;
                新项.列 = 列;
                新项.位置 = 排序位置;
                // 默认/ASC 升，DESC 降；NULLS 选项不影响本库（无空值排序语义）
                新项.升序 = (sortBy != nullptr) && (sortBy->取文本("sortby_dir") != "SORTBY_DESC");
                输出.排序.push_back(新项);
            }
        }
    }

    // LIMIT（limitCount：A_Const 或 Null）
    int 限制位置 = -1;
    if (const JSON值 *limit = 取对象(&select, "limitCount")) {
        限制位置 = 取位置(limit);
        if (取对象(limit, "Null") != nullptr) {
            输出.限制数量 = -1;
        } else {
            const JSON值 *常量 = 取对象(limit, "A_Const");
            std::int64_t 值 = 0;
            if (常量 != nullptr && 取常量整数(常量, 值)) {
                if (值 < 0) {
                    // -1 是内部“无 LIMIT”哨兵；用户显式写 LIMIT -1 必须报错，
                    // 不能被当成“不限”静默执行。
                    错误 = "LIMIT 不能为负数";
                    错误字节位置 = 限制位置;
                    return false;
                }
                输出.限制数量 = 值;
            } else {
                错误 = "LIMIT 只支持整数常量";
                错误字节位置 = 限制位置;
                return false;
            }
        }
    }

    // OFFSET（limitOffset）
    int 偏移位置 = -1;
    if (const JSON值 *offset = 取对象(&select, "limitOffset")) {
        偏移位置 = 取位置(offset);
        if (取对象(offset, "Null") == nullptr) {
            const JSON值 *常量 = 取对象(offset, "A_Const");
            std::int64_t 值 = 0;
            if (常量 != nullptr && 取常量整数(常量, 值)) {
                输出.偏移数量 = 值;
            } else {
                错误 = "OFFSET 只支持整数常量";
                错误字节位置 = 偏移位置;
                return false;
            }
        }
    }

    if (输出.限制数量 < -1) {
        错误 = "LIMIT 不能为负数";
        错误字节位置 = 限制位置;
        return false;
    }
    if (输出.偏移数量 < 0) {
        错误 = "OFFSET 不能为负数";
        错误字节位置 = 偏移位置;
        return false;
    }
    return true;
}

}  // namespace 查询计划内部

}  // namespace 迅捷搜::SQL
