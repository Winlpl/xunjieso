// SQL/查询计划_Select.cpp
// 从 查询计划.cpp 拆出：SELECT 的 CTE / DISTINCT / WHERE 汇总，投影与排序交给同域文件。
#include "查询计划内部.h"

#include <memory>
#include <string>
#include <utility>

namespace 迅捷搜::SQL {

namespace 查询计划内部 {

bool 解析Select节点(const JSON值 &select, SQL查询计划 &输出, std::string &错误, int &错误字节位置) {
    // 顶层 WITH + 集合操作：集合根节点应接住 withClause 并在投影前给出明确拒绝，
    // 否则子查询 FROM CTE 名会先被 校验主查询形态 报成“当前只支持FROM alltable”。
    const std::string_view 根op = select.取文本("op");
    if ((根op == "SETOP_UNION" || 根op == "SETOP_INTERSECT" || 根op == "SETOP_EXCEPT") &&
        取对象(&select, "withClause") != nullptr &&
        输出.集合操作 == 集合操作类型::无) {
        错误 = "WITH/CTE 不支持 UNION/INTERSECT/EXCEPT 集合操作";
        const JSON值 *左Select = &select;
        while (const JSON值 *larg = 取对象(左Select, "larg")) {
            const JSON值 *内层 = 取对象(larg, "SelectStmt");
            左Select = 内层 != nullptr ? 内层 : larg;
        }
        错误字节位置 = 取位置(取对象(左Select, "targetList"));
        if (错误字节位置 < 0) 错误字节位置 = 取位置(取对象(左Select, "fromClause"));
        if (错误字节位置 < 0) 错误字节位置 = 取位置(&select);
        return false;
    }
    // 集合操作（可嵌套：INTERSECT 优先于 UNION，由 PG 决定树形）
    if (输出.集合操作 == 集合操作类型::无) {
        const std::string_view op = select.取文本("op");
        if (op == "SETOP_UNION" || op == "SETOP_INTERSECT" || op == "SETOP_EXCEPT") {
            if (!解析集合节点(select, 输出, 错误, 错误字节位置)) {
                return false;
            }
        }
    }

    // CTE（WITH）：旧源口径是把 CTE 的 WHERE 抽出来当整个查询的条件（只支持单 CTE）
    // 实测 AST（PG 18）：withClause = {ctes:[{CommonTableExpr:{ctename, ctequery:{SelectStmt:{...}}}}]}
    // 没有 WithClause 包裹层，ctequery 里才是 {SelectStmt:{...}}
    std::unique_ptr<谓词> CTE条件;
    std::string_view CTE名称;
    if (const JSON值 *with节 = 取对象(&select, "withClause")) {
        if (with节->取布尔("recursive", false)) {
            错误 = "不支持 WITH RECURSIVE 递归CTE";
            错误字节位置 = 取位置(with节);
            return false;
        }
        const JSON值 *ctes = 取对象(with节, "ctes");
        if (ctes == nullptr || ctes->类型 != JSON类型::数组 || ctes->数组.empty()) {
            错误 = "WITH 缺少 CTE";
            错误字节位置 = 取位置(with节);
            return false;
        }
        if (ctes->数组.size() != 1) {
            错误 = "CTE数量必须为1(当前: " + std::to_string(ctes->数组.size()) +
                   ")，节点路径: withClause.ctes";
            错误字节位置 = 取位置(&ctes->数组[1]);
            if (错误字节位置 < 0) {
                // CommonTableExpr 本身无 location 时，退到第二个 CTE 的 SELECT 目标/表位置。
                const JSON值 *第二CTE = 取对象(&ctes->数组[1], "CommonTableExpr");
                const JSON值 *第二Select = 取对象(取对象(第二CTE, "ctequery"), "SelectStmt");
                if (第二Select != nullptr) {
                    错误字节位置 = 取位置(取对象(第二Select, "targetList"));
                    if (错误字节位置 < 0) 错误字节位置 = 取位置(取对象(第二Select, "fromClause"));
                }
                if (错误字节位置 < 0) 错误字节位置 = AST::找首个位置(第二CTE);
            }
            return false;
        }
        const JSON值 *cte = 取对象(&ctes->数组[0], "CommonTableExpr");
        CTE名称 = cte != nullptr ? cte->取文本("ctename") : std::string_view{};
        if (CTE名称.empty()) {
            错误 = "CTE名称为空，节点路径: withClause.ctes[0]";
            错误字节位置 = 取位置(cte);
            return false;
        }
        const JSON值 *cte查询 = 取对象(cte, "ctequery");
        const JSON值 *子Select = 取对象(cte查询, "SelectStmt");
        if (子Select == nullptr) {
            错误 = "CTE查询路径不存在: withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt";
            错误字节位置 = 取位置(cte);
            return false;
        }
        // 集合操作必须在 FROM/目标检查之前拒绝：UNION 根 SelectStmt 自身无 fromClause，
        // 先查 FROM 会误报“CTE查询无FROM子句”并丢掉 UNION 的真实原因与位置。
        if (子Select->取("op") != nullptr && 子Select->取文本("op") != "SETOP_NONE") {
            错误 = "CTE 内不支持 UNION/INTERSECT/EXCEPT 集合操作(内联展开时会被丢弃)";
            const JSON值 *左Select = 子Select;
            while (const JSON值 *larg = 取对象(左Select, "larg")) {
                const JSON值 *内层 = 取对象(larg, "SelectStmt");
                左Select = 内层 != nullptr ? 内层 : larg;
            }
            错误字节位置 = 取位置(取对象(左Select, "targetList"));
            if (错误字节位置 < 0) 错误字节位置 = 取位置(取对象(左Select, "fromClause"));
            return false;
        }
        // P2-36：旧源 rg_ZhanKaiCTE（vpkg_SQL编译.cpp:1295-1447）逐项独立拒绝，文案照抄。
        const JSON值 *cteFrom = 取对象(子Select, "fromClause");
        if (cteFrom == nullptr) {
            错误 = "CTE查询无FROM子句，节点路径: withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt";
            错误字节位置 = 取位置(子Select);
            return false;
        }
        if (cteFrom->类型 != JSON类型::数组 || cteFrom->数组.size() != 1) {
            错误 = "CTE只支持单表FROM(当前: " +
                   std::to_string(cteFrom->类型 == JSON类型::数组 ? cteFrom->数组.size() : 0) +
                   ")，节点路径: withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt.fromClause";
            错误字节位置 = 取位置(cteFrom);
            return false;
        }
        const JSON值 *子Range = 取对象(&cteFrom->数组[0], "RangeVar");
        const std::string_view 子表名 = 子Range != nullptr ? 子Range->取文本("relname") : std::string_view{};
        if (子表名 != "alltable") {
            错误 = "CTE的FROM必须是alltable(当前: " + std::string(子表名) +
                   ")，节点路径: withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt.fromClause[0]";
            错误字节位置 = 取位置(子Range);
            return false;
        }
        if (子Range != nullptr && 子Range->取("alias") != nullptr) {
            错误 = "CTE 的 FROM 不支持表别名——单表引擎无需别名，列名直接写即可，节点路径: "
                   "withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt.fromClause[0]";
            错误字节位置 = 取位置(子Range);
            return false;
        }
        if (取对象(子Select, "groupClause") != nullptr) {
            错误 = "CTE 内不支持 GROUP BY(内联展开时会被丢弃,不会聚合); 聚合请写在主查询";
            错误字节位置 = 取位置(取对象(子Select, "groupClause"));
            return false;
        }
        if (取对象(子Select, "havingClause") != nullptr) {
            错误 = "CTE 内不支持 HAVING(内联展开时会被丢弃); 聚合过滤请写在主查询";
            错误字节位置 = 取位置(取对象(子Select, "havingClause"));
            return false;
        }
        if (取对象(子Select, "distinctClause") != nullptr) {
            错误 = "CTE 内不支持 DISTINCT(内联展开时会被丢弃,去重会失效); DISTINCT 请写在主查询";
            错误字节位置 = 取位置(取对象(子Select, "distinctClause"));
            // 纯 DISTINCT 的 distinctClause 是 [{}]，无位置；退到 SELECT 目标节点。
            if (错误字节位置 < 0) 错误字节位置 = 取位置(取对象(子Select, "targetList"));
            if (错误字节位置 < 0) 错误字节位置 = 取位置(取对象(子Select, "fromClause"));
            return false;
        }
        if (取对象(子Select, "limitCount") != nullptr || 取对象(子Select, "limitOffset") != nullptr) {
            错误 = "CTE 内不支持 LIMIT/OFFSET(内联展开时会被丢弃,限量会失效); 限量请写在主查询";
            错误字节位置 = 取位置(取对象(子Select, "limitCount") != nullptr
                                      ? 取对象(子Select, "limitCount")
                                      : 取对象(子Select, "limitOffset"));
            return false;
        }
        if (取对象(子Select, "withClause") != nullptr) {
            错误 = "CTE 内不支持嵌套 WITH";
            错误字节位置 = 取位置(取对象(子Select, "withClause"));
            return false;
        }
        const JSON值 *cte目标 = 取对象(子Select, "targetList");
        if (cte目标 == nullptr || cte目标->类型 != JSON类型::数组 || cte目标->数组.empty()) {
            错误 = "CTE的SELECT目标数量必须>=1，节点路径: "
                   "withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt.targetList";
            错误字节位置 = 取位置(cte目标 != nullptr ? cte目标 : 子Select);
            return false;
        }
        for (std::size_t i = 0; i < cte目标->数组.size(); ++i) {
            const std::string 路径 =
                "withClause.ctes[0].CommonTableExpr.ctequery.SelectStmt.targetList[" +
                std::to_string(i) + "].ResTarget.val";
            const JSON值 *目标 = 取对象(&cte目标->数组[i], "ResTarget");
            const JSON值 *值 = 目标 != nullptr ? 取对象(目标, "val") : nullptr;
            if (值 == nullptr) {
                错误 = "CTE目标类型不支持，节点路径: " + 路径;
                错误字节位置 = 取位置(目标);
                return false;
            }
            if (取对象(值, "A_Star") != nullptr) continue;
            if (取对象(值, "ColumnRef") != nullptr) continue;
            if (const JSON值 *函数 = 取对象(值, "FuncCall")) {
                if (取对象(函数, "over") != nullptr) {
                    错误 = "CTE不支持窗口函数OVER，节点路径: " + 路径 + ".FuncCall.over";
                    错误字节位置 = 取位置(取对象(函数, "over"));
                    return false;
                }
                if (取对象(函数, "agg_filter") != nullptr) {
                    错误 = "CTE不支持聚合FILTER，节点路径: " + 路径 + ".FuncCall.agg_filter";
                    错误字节位置 = 取位置(取对象(函数, "agg_filter"));
                    return false;
                }
                if (函数名到聚合函数(取函数名末段(函数)) != 聚合函数::无) {
                    错误 = "CTE不支持聚合函数（CTE仅展开为行过滤），节点路径: " + 路径;
                    错误字节位置 = 取位置(函数);
                    return false;
                }
                continue;
            }
            if (取对象(值, "CaseExpr") != nullptr || 取对象(值, "TypeCast") != nullptr ||
                取对象(值, "CoalesceExpr") != nullptr || 取对象(值, "A_Expr") != nullptr) {
                continue;
            }
            错误 = "CTE目标类型不支持，节点路径: " + 路径;
            错误字节位置 = 取位置(值);
            return false;
        }
        SQL查询计划 子计划;
        if (!解析Select节点(*子Select, 子计划, 错误, 错误字节位置)) {
            return false;
        }
        if (子计划.条件) {
            CTE条件 = std::move(子计划.条件);
        }
        输出.是否CTE展开 = true;
    }

    // SELECT DISTINCT：distinctClause 非空数组即去重；SELECT ALL 无该键。
    // DISTINCT ON (列...) 的数组元素是带成员的非空对象（形如 {"ColumnRef":...}），与
    // 整行 DISTINCT 的空对象 [{}] 不同。当前执行层没有按指定列保留首行的语义，
    // 不能把它当成整行 DISTINCT 静默放行（结果行集合会变）。
    if (const JSON值 *distinct = 取对象(&select, "distinctClause");
        distinct != nullptr && distinct->类型 == JSON类型::数组 && !distinct->数组.empty()) {
        for (const JSON值 &项 : distinct->数组) {
            if (项.类型 == JSON类型::对象 && !项.对象键.empty()) {
                错误 = "不支持 DISTINCT ON（仅支持整行 SELECT DISTINCT）";
                错误字节位置 = 取位置(&项);
                return false;
            }
        }
        输出.是否DISTINCT = true;
    }

    // WHERE（子树与顶层共用同一节点级入口；缺失则恒真）
    if (const JSON值 *where = 取对象(&select, "whereClause")) {
        输出.是否存在WHERE = true;
        输出.条件 = 编译WHERE节点(*where, 错误, 错误字节位置);
        if (!输出.条件) {
            return false;
        }
    } else {
        输出.条件 = std::make_unique<谓词>();
        输出.条件->类型 = 谓词类型::恒真;
    }

    // CTE 条件与主查询条件 AND 合并（旧源把 CTE 的 WHERE 当整个查询的入口条件）
    if (CTE条件) {
        输出.是否存在WHERE = true;  // CTE 的 WHERE 也是单文件可判定的 WHERE
        auto 合 = std::make_unique<谓词>();
        合->类型 = 谓词类型::与;
        合->子.resize(2);
        合->子[0] = std::move(*CTE条件);
        合->子[1] = std::move(*输出.条件);
        输出.条件 = std::move(合);
    }
    if (!解析投影目标(select, 输出, 错误, 错误字节位置)) {
        return false;
    }
    if (!解析排序与限量(select, 输出, 错误, 错误字节位置)) {
        return false;
    }
    // 集合查询不产生聚合值（根计划无聚合项），ORDER BY COUNT(*)/SUM(...) 会拿不到键。
    // 解析期明确拒绝，禁止带着空聚合值静默排序。
    if (输出.集合操作 != 集合操作类型::无) {
        for (const 排序项 &项 : 输出.排序) {
            if (项.按聚合值) {
                错误 = "集合操作后的 ORDER BY 不支持聚合函数";
                错误字节位置 = 项.位置;
                return false;
            }
        }
    }
    return true;
}

}  // namespace 查询计划内部

}  // namespace 迅捷搜::SQL
