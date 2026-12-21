// 查询/SQL聚合执行.h
// SQL 聚合执行六条路径的共用类型与入口。实现按路径分文件：
//   通用路径（新建组/全局无分组/泛型/收尾）见 SQL聚合执行_通用路径.cpp；
//   紧凑纯键/单键见 SQL聚合执行_紧凑键.cpp；
//   紧凑计数见 SQL聚合执行_紧凑计数.cpp；
//   紧凑多聚合与路径父键直出见 SQL聚合执行_紧凑多聚合.cpp。
#pragma once

#include "SQL执行.h"
#include "搜索参数.h"
#include "../SQL/SQL输出.h"
#include "../SQL/聚合.h"
#include "../SQL/数据库行取值.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::查询 {

// 自定义字段无值（SQL NULL）作分组键时的内部文本键哨兵：含 NUL 字节，与任何合法用户文本
// （文件名/自定义字符串均不允许 NUL）都不相交。
inline constexpr std::string_view 自定义空分组键("\x00XJS_NULL", 9);

struct 分组键结果 {
    bool 有效 = false;
    std::int64_t 整数键 = 0;
    std::string 文本键;
    std::string_view 文本视图;  // 名字池稳定的分组文本（Ext/主文件名）
    bool 有文本视图 = false;
    std::vector<std::string> 列值;  // 多列分组时各列独立文本值
};

// 单列、无分组函数、键可稳定引用（整数键或名字池 string_view）时的紧凑块：
// 每个候选只存 8B 整数或 16B 视图，不再为 4.7M 行各放一个带 std::string/vector 的
// 分组键结果（后者在 GROUP BY Ext 时峰值多出数百 MB）。
struct 紧凑单键块 {
    std::vector<std::int64_t> 整数键;
    std::vector<std::string_view> 文本键;
};

// 全局无分组聚合（无 GROUP BY）且仅 COUNT(*)、无 HAVING 时的分块统计：
// 阶段1 并行过滤 WHERE 时顺手按块累加，结束后按块序合并，逐位保持
// SQL聚合分组项::组统计并入 的 22 槽口径（首成员极值/并列保留先出现者/饱和加法）。
// 只有“需明细”时填写大小/时间/评分/属性等槽；否则仅条目数与首个有效 ID。
struct 全局块统计 {
    bool 有行 = false;
    std::int64_t 条目数 = 0;
    std::int64_t 目录数 = 0;
    std::int64_t 文件数 = 0;
    std::int64_t 总字节 = 0;
    bool 有文件 = false;
    std::int64_t 最大字节 = 0;
    std::int64_t 最小文件字节 = 0;
    std::int32_t 最大文件ID = -1;
    std::int64_t 空文件数 = 0;
    std::int32_t 首ID = -1;
    // 三组时间：首行时间（含 0，用于首成员无条件写最早） + 最小非零/最晚非零。
    std::int64_t 首修改 = 0;
    bool 修改有非零 = false;
    std::int64_t 最小非零修改 = 0;
    std::int64_t 最晚修改 = 0;
    std::int32_t 最新修改文件ID = -1;
    std::int64_t 首创建 = 0;
    bool 创建有非零 = false;
    std::int64_t 最小非零创建 = 0;
    std::int64_t 最晚创建 = 0;
    std::int64_t 首访问 = 0;
    bool 访问有非零 = false;
    std::int64_t 最小非零访问 = 0;
    std::int64_t 最晚访问 = 0;
    std::int32_t 最高评分 = 0;
    std::int32_t 最低评分 = 0;
    std::int64_t 评分总和 = 0;
    std::int64_t 已评分数 = 0;
    std::int64_t 隐藏或系统数 = 0;
    std::int64_t 重解析点数 = 0;
    std::int64_t 压缩或加密数 = 0;
};

// SQL执行聚合分组 六条执行路径共享的只读视图：只引用调用方已有的候选、块、键表和输出，
// 不拥有任何资源。新增分支时先在这里放数据，再写命名函数，避免又回到一个 900 行函数。
struct 聚合执行上下文 {
    并行搜索参数& 参数;
    const SQL执行环境& 环境;
    SQL::SQL输出列表& 输出;
    std::vector<std::vector<SQL::聚合累加器>>* 组累加器;
    const SQL::聚合计划& 计划;
    const std::vector<std::int32_t>* 收窄;
    bool 全库候选;
    std::size_t 候选数量;
    std::size_t 块大小;
    std::size_t 块数;
    std::vector<std::vector<分组键结果>>& 块键;
    std::vector<紧凑单键块>& 紧凑块;
    std::vector<std::vector<std::uint8_t>>& 全局有效块;
    std::unordered_map<std::string, std::size_t>& 文本键表;
    std::unordered_map<std::string_view, std::size_t>& 视图键表;
    std::unordered_map<std::int64_t, std::size_t>& 整数键表;
    bool 整数键模式;
    bool 键槽界模式;
    bool 省略聚合累加器;
    std::int64_t 无效分组键;
    std::size_t 允许组数;
    bool 按分组键文本排序;
    SQL::数据库行取值& 行;
    // 全局无分组且仅 COUNT(*)（省略聚合累加器）时，阶段1 并行按块累加统计；
    // 非空且长度等于块数时，聚合_全局无分组 直接合并写回，跳过串行第二遍。
    std::vector<全局块统计>* 全局块统计表 = nullptr;
    bool 全局统计需明细 = false;

    std::int32_t 取候选ID(std::size_t 序) const {
        return 全库候选 ? static_cast<std::int32_t>(序) : (*收窄)[序];
    }
};

// 把一行有效候选并入块统计（阶段1 并行调用；行对象由调用方用线程本地实例置好 ID）。
void 全局统计_并入行(全局块统计 &统计, const SQL::数据库行取值 &行, std::int32_t ID,
                    bool 需明细);
// 按块顺序合并全部块统计并写回分组项；返回总条目数，全局首ID 取首个非空块的首行 ID。
std::int64_t 全局统计_合并写入(SQL::SQL聚合分组项 &组,
                              const std::vector<全局块统计> &块统计, bool 需明细,
                              std::int32_t &全局首ID);

// 六条执行路径：新建组 → 全局无分组 / 紧凑纯键 / 紧凑计数 / 紧凑多聚合 / 紧凑单键 / 泛型 → 收尾。
std::size_t 聚合_新建组(聚合执行上下文 &c, const 分组键结果 &键, std::int32_t ID);
bool 聚合_全局无分组(聚合执行上下文 &c);
bool 聚合_紧凑纯键(聚合执行上下文 &c);
bool 聚合_紧凑计数(聚合执行上下文 &c);
bool 聚合_紧凑多聚合(聚合执行上下文 &c);
bool 聚合_紧凑单键(聚合执行上下文 &c);
bool 聚合_泛型(聚合执行上下文 &c);
bool 聚合_收尾(聚合执行上下文 &c);

}  // namespace 迅捷搜::查询
