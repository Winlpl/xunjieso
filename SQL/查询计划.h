// SQL/查询计划.h
// 旧源：SQL/SQL查询:65-121（类 SQLPG查询计划 的字段：是否目标星号 / 是否存在WHERE /
//        限制数量 / 偏移数量 / ORDER BY 数组 / 集合操作类型 / 集合是否ALL / 左查询计划 / 右查询计划）
// 只做「从一条 SELECT 抽出执行参数」，不执行；执行由搜索循环按 条件→排序→LIMIT 顺序走。
#pragma once

#include "聚合.h"
#include "谓词.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::SQL {

// 旧源 SQL集合操作类型
enum class 集合操作类型 : std::uint8_t { 无, 并集, 交集, 差集 };

// 标量函数枚举已上移到 聚合.h（GROUP BY 表达式树与投影/排序共用同一份定义）。

// CASE WHEN 目标：条件谓词 + THEN/ELSE 常量文本（旧源 SQL查询:1490-1500 只支持单 WHEN）
struct 目标条件分支 {
    std::unique_ptr<谓词> 条件;
    std::string 当值;
    std::string 否则值;
};

struct 排序项 {
    列类型 列 = 列类型::未知;
    bool 升序 = true;
    // ORDER BY 聚合值（旧源 聚合ORDER按聚合值）：如 ORDER BY count(*) DESC
    bool 按聚合值 = false;
    聚合函数 聚合 = 聚合函数::无;
    列类型 聚合目标列 = 列类型::未知;
    bool 聚合目标为星号 = false;
    bool 聚合是否DISTINCT = false;
    // 聚合计划解析后由 绑定聚合排序键 填：精确命中的 聚合计划.聚合[] 下标。
    // 必须逐项匹配 DISTINCT/过滤条件，不能只按函数+列找第一个（否则带 FILTER 的
    // SELECT 聚合会抢走无名 ORDER BY COUNT(*) 的绑定）。
    int 聚合索引 = -1;
    // ORDER BY 1 / ORDER BY 别名指向 SELECT 目标聚合时，记录它在 SELECT 聚合目标中的
    // 顺序下标（0 基，对应 聚合计划.聚合[] 的前 N 项）；-1 = 非序号/别名引用。
    // 只有这种直接引用才允许指向带 FILTER 的 SELECT 聚合排序。
    int 聚合目标序号 = -1;
    // ORDER BY 标量函数（length(FName)/lower(FName)）；无=直接列值
    标量函数 函数 = 标量函数::无;
    // DATE_TRUNC 的单位（时间截断单位 的底层整数）
    std::int64_t 参数1 = 0;
    // SUBSTRING 的长度（0=到文尾）；其它函数为 0
    std::int64_t 参数2 = 0;
    // COALESCE/NULLIF 的常量参数
    std::string 参数文本;
    // ORDER BY DATE_TRUNC(常量单位, 时间列)：单位已解析，待与 GROUP BY 同款分组键绑定
    // （D-342：旧源只认 args[0]=ColumnRef，date_trunc('day',列) 被拒；这里先收下，
    //   聚合计划解析完成后再由 绑定聚合排序键 判定是否与某个分组键一致）
    bool 日期截断常量单位 = false;
    // 绑定成功：按该分组键的截断文本排序（组键文本 "YYYY-MM-DD" 的字典序即时间序）
    bool 按分组键 = false;
    // 命中的分组键在 聚合计划.分组[] 的下标（多列分组时取 分组键文本数组 对应项）
    std::size_t 分组键序号 = 0;
    // 该 ORDER BY 项在原始 SQL 中的字节偏移（定位绑定失败等错误）
    int 位置 = -1;
};

struct SQL查询计划 {
    // 无 WHERE 时的恒真谓词，不会是 nullptr
    std::unique_ptr<谓词> 条件;
    // 旧源 是否CTE展开 / 是否存在WHERE：单文件增量评估必须区分“恒真谓词”和
    // “用户真的写了 WHERE”。无 WHERE 的恒真谓词在 Q-022 里不可按单文件判定入选。
    bool 是否存在WHERE = false;
    std::vector<排序项> 排序;
    // -1 = 不限（旧源 限制数量 默认 -1）
    std::int64_t 限制数量 = -1;
    std::int64_t 偏移数量 = 0;
    // SELECT * → 真；显式列清单 → 假（旧源 是否目标星号）
    bool 目标为星号 = false;
    // 显式目标列（旧源 输出字段名数组）：AST 原文名（用户书写大小写）+ 列类型，一一对应
    std::vector<std::string> 目标列名;
    std::vector<列类型> 目标列;
    // 与 目标列 等长：标量函数包裹（无=直接列值）；LOWER/UPPER/MD5 出文本，LENGTH/OCTET_LENGTH 出整数
    std::vector<标量函数> 目标函数;
    // 与 目标列 等长：DATE_TRUNC 的单位（时间截断单位 的底层整数），其它函数为 0
    std::vector<std::int64_t> 目标参数1;
    // 与 目标列 等长：SUBSTRING 长度（0=到文尾），其它函数为 0
    std::vector<std::int64_t> 目标参数2;
    // 与 目标列 等长：COALESCE/NULLIF 的常量参数
    std::vector<std::string> 目标参数文本;
    // 与 目标列 等长：COALESCE/NULLIF 第二参为列引用时的列类型（未知=用常量参数）
    std::vector<列类型> 目标参数列;
    // 与 目标列 等长：CASE WHEN 分支；非 CASE 目标为 nullptr
    std::vector<std::unique_ptr<目标条件分支>> 目标条件;
    // SELECT DISTINCT：旧源 SQL查询 是否DISTINCT
    bool 是否DISTINCT = false;
    // CTE（WITH）：旧源 是否CTE展开 —— 已把 CTE 的 WHERE 与主查询条件合并
    bool 是否CTE展开 = false;

    // 集合操作（UNION / INTERSECT / EXCEPT）。用 shared_ptr 承载自身类型，避免不完整类型
    // 与 unique_ptr 析构受限；解析期一次性分配，不在热路径。
    集合操作类型 集合操作 = 集合操作类型::无;
    bool 集合是否ALL = false;
    std::shared_ptr<SQL查询计划> 左计划;
    std::shared_ptr<SQL查询计划> 右计划;

    bool 是否集合操作() const { return 集合操作 != 集合操作类型::无; }
};

// 解析 SELECT 的 WHERE / ORDER BY / LIMIT / OFFSET / 集合操作（含嵌套）。
// 失败时 错误字节位置 是原始 SQL 的 UTF-8 字节偏移（-1 表示无位置）。
bool 解析查询计划(std::string_view SQL文本U8, SQL查询计划 &输出, std::string &错误,
                  int &错误字节位置);

// 已持有 PG AST JSON 根节点时的直通版（装配层一次 解析SQL 喂三处：谓词/计划/聚合，
// 免同一条 SQL 三次 pg_query 解析）。失败时 错误字节位置 语义同上。
bool 解析查询计划_自AST(std::string_view SQL文本U8, const 公共::JSON值 &AST根,
                        SQL查询计划 &输出, std::string &错误, int &错误字节位置);

// D-342/D-343：ORDER BY 排序键与 GROUP BY 分组键绑定（聚合计划解析完成后再调用，
// ORDER BY 解析时还没有分组键可对照）。
//   · DATE_TRUNC(常量单位, 时间列)（含 SELECT 别名 AS 天 还原出来的）命中分组里同单位同列的分组键
//     → 排序项改为"按该分组键文本排序"，分组的截断文本（"YYYY-MM-DD"）字典序即时间序，ASC/DESC 都生效；
//   · 分组查询里的裸列 ORDER BY：列是直连分组键 → 保持现有键排序；列是唯一的 DATE_TRUNC 分组键
//     底层列 → 绑到该键（例：GROUP BY DATE_TRUNC('day',ModTime) ORDER BY ModTime = 按天）；
//     列不在任何分组键里 → 报错（不再按"首成员ID"排出无意义顺序）；
//   · 不属于聚合查询（无 GROUP BY）→ 保持旧源报错口径，不让 date_trunc('day',列) 放行。
bool 绑定聚合排序键(std::vector<排序项> &排序, const 聚合计划 &聚合,
                    std::string &错误, int &错误字节位置);

}  // namespace 迅捷搜::SQL
