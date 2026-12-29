// SQL/聚合.h
// 旧源：SQL/SQL查询:81-88（聚合分组列 / 聚合函数类型 / 聚合目标列 / 聚合目标别名 / 聚合是否DISTINCT）
//       + :96（输出字段名数组）+ :113（是否DISTINCT）
// 范围：GROUP BY 分组键、5 种聚合函数、COUNT(DISTINCT)、SELECT DISTINCT。
// HAVING 与集合操作在后续小节，本文件不涉及。
#pragma once

#include "谓词.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::SQL {

// 旧源 SQL聚合函数类型（SQL数据类型:448-456）与聚合项定义已上移到 谓词.h：
// HAVING 的谓词树叶子要引用聚合值，GROUP BY 计划也复用同一份定义。

// 旧源 SQL时间截断单位（SQL数据类型:1113-1121：无/年/月/日/周/时，一共只有五种）
enum class 时间截断单位 : std::uint8_t { 无, 年, 月, 日, 周, 时, 季度, 半年, 周几 };

// 旧源 SQL函数类型中可用于分组/投影的标量函数（SQL查询:1101-1502）
enum class 标量函数 : std::uint8_t {
    无,
    小写,
    大写,
    大写子串,
    MD5,
    长度,
    字节长度,
    日期截断,
    子串,
    合并空,
    空值如果相等,
    条件,
    类型转换,
};

// GROUP BY 分组键的统一表达式树：列、标量函数、CASE 都收成同一种节点。
// 宿主只拼 SQL（SUBSTRING/CASE/日期函数等），引擎不再认识“首字母/大小区间”这类业务词；
// 以后加目录层级、前缀 N 字、评分段等维度只改宿主 SQL。
enum class 表达式节点类型 : std::uint8_t { 常量, 列, 函数, 条件 };

struct 标量表达式 {
    表达式节点类型 类型 = 表达式节点类型::列;
    列类型 列 = 列类型::未知;
    常量值 常量;
    标量函数 函数 = 标量函数::无;
    std::int64_t 参数1 = 0;  // SUBSTRING 起点（0 基）/ DATE_TRUNC 单位
    std::int64_t 参数2 = 0;  // SUBSTRING 长度（<0=到文尾；>=0=显式长度）/ CAST 目标（1=整数，2=文本）
    std::string 参数文本;     // COALESCE/NULLIF 的常量参数
    // 函数参数；CASE 时 = 各 WHEN 的结果 + 末尾 ELSE（条件数 + 1）
    std::vector<标量表达式> 参数;
    // CASE 的 WHEN 条件（与 参数 前 N 项一一对应）
    std::vector<std::shared_ptr<谓词>> 条件;
};

// 两个表达式是否同构（SELECT 投影 / ORDER BY 与 GROUP BY 键绑定用）
bool 表达式相同(const 标量表达式 &甲, const 标量表达式 &乙);
// 表达式的规范展示名（无 AS 别名时的输出列名）
std::string 表达式列名(const 标量表达式 &表达式);

struct 表达式值 {
    bool 有效 = true;
    bool 是文本 = true;
    bool 是空 = false;
    bool 是浮点 = false;
    double 浮点 = 0.0;
    std::string 文本;
    std::int64_t 整数 = 0;
};

// 按行求值；文本列走 文本，数值/时间列走 整数 且 文本 为十进制缓存。
// 自定义浮点列走 是浮点/浮点 并保留完整精度文本（COALESCE/CASE 分组键不再截断取整）。
// MD5(FileContent) 需要读正文，返回 有效=false，由执行层走原有内容 MD5 通道。
表达式值 求值表达式(const 标量表达式 &表达式, const 行取值 &行);

// AST → 表达式树；不认识的构造必须报错（不静默放行）。
bool 编译标量表达式(const 公共::JSON值 &节点, 标量表达式 &输出, std::string &错误,
                    int &错误字节位置);

// 旧源 SQL函数类型 中可用于分组的两个（SQL数据类型:1108 MD5=9、:1110 DATE_TRUNC=11）。
// 这只是执行期快路径标签：表达式树才是事实源，无/MD5/DATE_TRUNC 之外的表达式走通用求值。
enum class 分组函数 : std::uint8_t { 无, MD5, DATE_TRUNC };

聚合函数 函数名到聚合函数(std::string_view 名);

// 解析一个聚合函数调用（count/sum/avg/min/max），供 SELECT 与 HAVING 共用
bool 解析聚合函数项(const 公共::JSON值 *funcCall, 聚合项 &输出, std::string &错误,
                    int *错误位置 = nullptr);

struct 分组项 {
    // 事实源：通用表达式键
    标量表达式 键;
    // 以下是从 键 派生的执行期快路径标签（裸列 / MD5(列) / DATE_TRUNC(单位,列)）
    列类型 列 = 列类型::未知;
    分组函数 函数 = 分组函数::无;
    时间截断单位 单位 = 时间截断单位::无;
    // 输出用的规范列名；函数型为 DATE_TRUNC(月,ModTime) / MD5(FileContent) /
    // UPPER(SUBSTRING(FName,1,1)) / CASE
    std::string 列名;

    bool 是裸列() const { return 键.类型 == 表达式节点类型::列; }
};

// SELECT 输出列顺序：分组键列 / 聚合列 / 非分组普通列。
// 旧源 SQL查询:209 `构建输出字段映射` 把每个 SELECT 项对上分组键或聚合；
// 这里把它收成执行期可用的显式顺序，避免聚合输出只补聚合、丢掉分组键列。
enum class 聚合输出列种类 : std::uint8_t { 分组键, 聚合, 普通列 };
struct 聚合输出列 {
    聚合输出列种类 种类 = 聚合输出列种类::普通列;
    std::size_t 索引 = 0;       // 分组键在 分组[] / 聚合在 聚合[] 的下标
    std::string 名称;           // 用户 AS 别名优先；否则列名/默认聚合名
    列类型 列 = 列类型::未知;   // 普通列的类型
};

// HAVING：复用 WHERE 的谓词树（与/或/非/比较/函数/CAST），比较操作数可以是聚合值。
// 旧源“单条聚合比较常量”的字段已删除；聚合索引在解析期由 绑定HAVING聚合 回填。
struct 聚合计划 {
    std::vector<分组项> 分组;
    std::vector<聚合项> 聚合;
    std::vector<聚合输出列> 输出列;
    bool 是否DISTINCT = false;  // SELECT DISTINCT
    bool 是否聚合查询 = false;  // 有 GROUP BY 或任一聚合函数
    // 宿主分组视图只需要"每组一行"的字段值；真=按组输出一行，不把每个成员展开成字段行。
    // 默认假，保持 SQL/Lua/插件原有的逐成员展开语义。
    bool 紧凑聚合输出 = false;
    // 宿主已声明不读投影列：紧凑模式下连字段数组也不物化（字段数/行数均为 0），
    // 组键/计数/求和/极值仍走分组接口。仅由宿主在路径树等自用查询上显式开启。
    bool 紧凑无投影 = false;
    std::shared_ptr<谓词> HAVING;
};

// 解析 GROUP BY / 聚合函数 / DISTINCT。非聚合查询返回成功且计划为空（是否聚合查询=false）。
bool 解析聚合(std::string_view ASTJSON, 聚合计划 &输出, std::string &错误, int &错误字节位置);

// A_Const → 输出文本（sval 原文 / ival 十进制 / boolval / fval）；不支持的常量形态返回 false。
// CASE 分组键的 THEN/ELSE 与 SELECT 投影共用同一份常量文本口径。
bool 取常量文本值(const 公共::JSON值 *常量节点, std::string &输出文本);

// 已持有解析后的 AST JSON 根节点时的直通版（装配层一次 解析SQL 喂三处，免重复解析）。
bool 解析聚合_自AST(const 公共::JSON值 &AST根, 聚合计划 &输出, std::string &错误,
                    int &错误字节位置);

// 聚合输出列的缺省名（无 AS 别名时）：count / sum / avg / min / max
std::string 聚合默认列名(const 聚合项 &项);

// DATE_TRUNC 截断（旧源 rg_JieDuanShiJianChuo/rg_GeShiHuaJieDuanShiJian，vpkg_SQL编译.cpp:2540-2648）：
// 输入=库内 1601 起 UTC 秒；年/月/周/日按**本地民用时区**取界（Bias 换算），时按本地秒整除；
// 展示文本按单位出 "YYYY" / "YYYY-MM" / "YYYY-MM-DD" / "YYYY-MM-DD HH:00"，无单位=十进制原文。
std::int64_t 截断时间秒(std::int64_t 时间秒1601, 时间截断单位 单位);
std::string 截断时间文本(std::int64_t 时间秒1601, 时间截断单位 单位);

// 分组累加器：每个分组每项聚合一个。COUNT(DISTINCT) 用集合去重，重复值不计入计数。
class 聚合累加器 {
public:
    聚合累加器() = default;
    explicit 聚合累加器(const 聚合项 &项);

    // 返回本行是否计入（非 DISTINCT 恒真；DISTINCT 仅新值真）。旧源 :3643-3647 仅真插入
    // 时才 组统计并入 —— 调用方据此门控组统计，保证 DISTINCT 聚合的条目总数=去重数。
    bool 添加(const 行取值 &行);
    // COUNT / SUM / MIN / MAX 的整数值
    std::int64_t 取整数() const;
    // B4（2026-12-07）：SUM/AVG 累加是否发生过 int64 溢出。溢出时 取整数() 返回饱和值
    // （INT64_MAX / INT64_MIN），调用方必须据此报错，不得把饱和值当真实结果用。
    bool 整数和溢出() const noexcept { return m_整数和溢出; }
    // AVG
    double 取浮点() const;
    // MIN/MAX 是否见过值（空分组）
    bool 有值() const { return m_有值; }
    std::int64_t 取计数() const { return m_计数; }
    const std::unordered_set<std::string> &取去重文本集() const { return m_文本集; }
    const std::unordered_set<std::int64_t> &取去重整数集() const { return m_整数集; }
    // HAVING 文本比较：MIN/MAX(文本列) 返回文本值；COUNT/SUM/AVG/数值 MIN/MAX 返回十进制。
    std::string 取文本值() const;
    bool 是文本聚合() const;

private:
    聚合项 m_项;
    std::int64_t m_计数 = 0;
    std::int64_t m_整数和 = 0;
    // B4：溢出标记。与 m_有值/m_有文本值 同属 bool 组，落在既有填充位里，不增大对象。
    bool m_整数和溢出 = false;
    double m_浮点和 = 0.0;
    std::int64_t m_最小 = 0;
    std::int64_t m_最大 = 0;
    double m_浮点最小 = 0.0;
    double m_浮点最大 = 0.0;
    bool m_有值 = false;
    std::string m_文本值;
    bool m_有文本值 = false;
    std::unordered_set<std::int64_t> m_整数集;
    std::unordered_set<std::string> m_文本集;
};

}  // namespace 迅捷搜::SQL
