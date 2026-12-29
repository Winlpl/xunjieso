// SQL/查询计划_形态.cpp
// 从 查询计划.cpp 拆出：主查询语法面拒绝链与集合操作节点解析。
#include "查询计划内部.h"

#include <string>

namespace 迅捷搜::SQL {

namespace 查询计划内部 {

bool 校验主查询形态(const JSON值 &select, std::string &错误, int &错误字节位置) {
    if (const JSON值 *v = 取对象(&select, "valuesLists")) {
        错误 = "不支持 PG SQL 特性：VALUES查询";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (const JSON值 *v = 取对象(&select, "intoClause")) {
        错误 = "不支持 PG SQL 特性：SELECT INTO";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (const JSON值 *v = 取对象(&select, "windowClause")) {
        错误 = "不支持 PG SQL 特性：WINDOW";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (const JSON值 *v = 取对象(&select, "lockingClause")) {
        错误 = "不支持 PG SQL 特性：FOR UPDATE/锁定子句";
        错误字节位置 = 取位置(v);
        return false;
    }

    const JSON值 *from = 取对象(&select, "fromClause");
    const JSON值 *withClause = 取对象(&select, "withClause");
    std::string_view CTE名;
    if (withClause != nullptr) {
        const JSON值 *ctes = 取对象(withClause, "ctes");
        if (ctes != nullptr && ctes->类型 == JSON类型::数组 && !ctes->数组.empty()) {
            const JSON值 *cte = 取对象(&ctes->数组[0], "CommonTableExpr");
            if (cte != nullptr) CTE名 = cte->取文本("ctename");
        }
    }
    if (from == nullptr || from->类型 != JSON类型::数组 || from->数组.size() != 1) {
        错误 = withClause != nullptr
                   ? "主查询FROM数量必须为1，节点路径: stmts[0].stmt.SelectStmt.fromClause"
                   : "不支持 PG SQL 特性：当前只支持单表FROM";
        错误字节位置 = 取位置(from != nullptr ? from : &select);
        return false;
    }
    const JSON值 &首表 = from->数组[0];
    if (const JSON值 *join = 取对象(&首表, "JoinExpr")) {
        错误 = "JOIN编译失败: 不支持 JOIN: 引擎为单表(alltable)模型, 无法在两张表间配对行; "
               "父子关联请用 ParentID / ParentPath / AnyParent 单表条件, "
               "自连接请改用 IN 子查询(如 Path IN (SELECT Path FROM alltable WHERE ...))";
        错误字节位置 = 取位置(join);
        return false;
    }
    const JSON值 *range = 取对象(&首表, "RangeVar");
    if (range == nullptr) {
        错误 = "不支持 PG SQL 特性：FROM格式不支持";
        错误字节位置 = 取位置(&首表);
        return false;
    }
    const std::string_view 表名 = range->取文本("relname");
    if (表名.empty()) {
        错误 = "不支持 PG SQL 特性：非普通表FROM";
        错误字节位置 = 取位置(range);
        return false;
    }
    if (range->取("alias") != nullptr) {
        错误 = "不支持 PG SQL 特性：表别名(如 FROM alltable t)——单表引擎无需别名, 列名直接写即可";
        错误字节位置 = 取位置(range);
        return false;
    }
    // CTE 展开时旧源把主 FROM 的表名强行改成 alltable（vpkg_SQL查询.cpp:626-634）；
    // 打开前必须先保证主 FROM 写的就是 CTE 名（vpkg_SQL编译.cpp:1425-1430）。
    if (withClause != nullptr) {
        if (!CTE名.empty() && 表名 != CTE名) {
            错误 = "主查询FROM必须是CTE名称: " + std::string(CTE名) + "(当前: " +
                   std::string(表名) + ")";
            错误字节位置 = 取位置(range);
            return false;
        }
    } else if (比不区分(表名, "alltable") != 0) {
        错误 = "不支持 PG SQL 特性：当前只支持FROM alltable";
        错误字节位置 = 取位置(range);
        return false;
    }
    if (const JSON值 *v = 取对象(&首表, "RangeFunction")) {
        错误 = "不支持 PG SQL 特性：FROM函数迁移中";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (const JSON值 *v = 取对象(&首表, "RangeTableFunc")) {
        错误 = "不支持 PG SQL 特性：FROM表函数迁移中";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (const JSON值 *v = 取对象(&首表, "RangeTableSample")) {
        错误 = "不支持 PG SQL 特性：TABLESAMPLE迁移中";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (const JSON值 *v = 取对象(&首表, "RangeValues")) {
        错误 = "不支持 PG SQL 特性：VALUES FROM迁移中";
        错误字节位置 = 取位置(v);
        return false;
    }
    if (range->取("schemaname") != nullptr) {
        错误 = "不支持 PG SQL 特性：schema限定表名";
        错误字节位置 = 取位置(range);
        return false;
    }

    const JSON值 *targets = 取对象(&select, "targetList");
    if (targets == nullptr || targets->类型 != JSON类型::数组 || targets->数组.empty()) {
        错误 = "不支持 PG SQL 特性：SELECT目标数量必须>=1";
        错误字节位置 = 取位置(targets != nullptr ? targets : &select);
        return false;
    }
    return true;
}


bool 解析集合节点(const JSON值 &select, SQL查询计划 &输出, std::string &错误, int &错误字节位置) {
    // 取集合链最左叶子查询的投影形状：嵌套集合节点自身 targetList 为空，目标列在叶子上。
    const auto 取投影形状 = [](const SQL查询计划 &计划, std::size_t &列数, bool &星号) {
        const SQL查询计划 *叶 = &计划;
        while (叶->集合操作 != 集合操作类型::无 && 叶->左计划 != nullptr) {
            叶 = 叶->左计划.get();
        }
        星号 = 叶->目标为星号;
        列数 = 叶->目标列.size();
    };
    const std::string_view op = select.取文本("op");
    if (op == "SETOP_UNION") {
        输出.集合操作 = 集合操作类型::并集;
    } else if (op == "SETOP_INTERSECT") {
        输出.集合操作 = 集合操作类型::交集;
    } else {
        输出.集合操作 = 集合操作类型::差集;
    }
    // UNION ALL 才有 all:true；UNION 去重时该键不存在
    输出.集合是否ALL = (select.取("all") != nullptr) && select.取布尔("all", false);

    const JSON值 *larg = 取对象(&select, "larg");
    const JSON值 *rarg = 取对象(&select, "rarg");
    if (larg == nullptr || rarg == nullptr) {
        错误 = "集合操作缺少左查询或右查询";
        错误字节位置 = 取位置(&select);
        return false;
    }

    输出.左计划 = std::make_shared<SQL查询计划>();
    输出.右计划 = std::make_shared<SQL查询计划>();
    const bool 左是集合 = larg->取("op") != nullptr && larg->取文本("op") != "SETOP_NONE";
    const bool 右是集合 = rarg->取("op") != nullptr && rarg->取文本("op") != "SETOP_NONE";
    // 集合左右子树同样是完整 SELECT，子形态校验必须逐棵做（根节点自身没有 FROM）。
    if (!左是集合 && !校验主查询形态(*larg, 错误, 错误字节位置)) {
        return false;
    }
    if (!右是集合 && !校验主查询形态(*rarg, 错误, 错误字节位置)) {
        return false;
    }
    if (!解析Select节点(*larg, *输出.左计划, 错误, 错误字节位置)) {
        return false;
    }
    if (!解析Select节点(*rarg, *输出.右计划, 错误, 错误字节位置)) {
        return false;
    }
    // 集合操作要求两侧投影列数一致（SQL 标准与 PG 均报错）；执行层按左计划建输出表、
    // 按左右各自计划算去重键，列数不一致时结果不可定义，必须在解析期拒绝。
    {
        std::size_t 左列数 = 0;
        std::size_t 右列数 = 0;
        bool 左星号 = false;
        bool 右星号 = false;
        取投影形状(*输出.左计划, 左列数, 左星号);
        取投影形状(*输出.右计划, 右列数, 右星号);
        if (左星号 != 右星号 || (!左星号 && 左列数 != 右列数)) {
            错误 = "集合操作两侧列数不一致";
            // rarg 是完整的 SelectStmt（嵌套集合节点自身也没有 location），
            // 取右子树最左叶子查询的首个 SELECT 目标作为定位点，避免恒为 -1。
            const JSON值 *右叶 = rarg;
            while (const JSON值 *内层larg = 取对象(右叶, "larg")) {
                const JSON值 *内层 = 取对象(内层larg, "SelectStmt");
                右叶 = 内层 != nullptr ? 内层 : 内层larg;
            }
            错误字节位置 = 取位置(取对象(右叶, "targetList"));
            if (错误字节位置 < 0) 错误字节位置 = 取位置(取对象(右叶, "fromClause"));
            if (错误字节位置 < 0) 错误字节位置 = 取位置(&select);
            return false;
        }
    }
    // 集合根上的 LIMIT/OFFSET（PG 把分页挂在外层 SetOperation SelectStmt）。
    if (select.取文本("limitOption") == "LIMIT_OPTION_WITH_TIES") {
        错误 = "FETCH ... WITH TIES 暂不支持（请改用 FETCH ... ONLY 或 LIMIT）";
        const JSON值 *定位节点 = 取对象(&select, "limitCount");
        if (定位节点 == nullptr) 定位节点 = 取对象(&select, "sortClause");
        错误字节位置 = 取位置(定位节点);
        return false;
    }
    if (const JSON值 *limit = 取对象(&select, "limitCount")) {
        if (取对象(limit, "Null") == nullptr) {
            const JSON值 *常量 = 取对象(limit, "A_Const");
            std::int64_t 值 = 0;
            if (常量 == nullptr || !取常量整数(常量, 值)) {
                错误 = "LIMIT 只支持整数常量";
                错误字节位置 = 取位置(limit);
                return false;
            }
            输出.限制数量 = 值;
        }
    }
    if (const JSON值 *offset = 取对象(&select, "limitOffset")) {
        if (取对象(offset, "Null") == nullptr) {
            const JSON值 *常量 = 取对象(offset, "A_Const");
            std::int64_t 值 = 0;
            if (常量 == nullptr || !取常量整数(常量, 值)) {
                错误 = "OFFSET 只支持整数常量";
                错误字节位置 = 取位置(offset);
                return false;
            }
            输出.偏移数量 = 值;
        }
    }
    return true;
}


}  // namespace 查询计划内部

}  // namespace 迅捷搜::SQL
