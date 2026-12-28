// 查询/SQL执行公共.h
// SQL 执行层跨 TU 共用的门禁与线程行缓存：
//   执行已放弃 / 环境已放弃（任务取消口径）
//   取SQL线程行（每线程 SQL::数据库行取值 缓存）
//   单一计数HAVING（紧 HAVING 形态探测，聚合执行与后处理共用）
#pragma once

#include "SQL执行.h"
#include "搜索参数.h"
#include "../SQL/聚合.h"
#include "../SQL/数据库行取值.h"

#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::查询 {

// 执行进度上报步长（每 N 行报一次，主流程与后处理共用同一口径）。
inline constexpr std::size_t SQL进度步长 = 4096;

bool 执行已放弃(const SQL执行环境 &环境, const 并行搜索参数 &参数);

// WHERE 谓词树是否引用 文件内容 列；扫描分段与聚合前置判定共用。
bool 条件含文件内容(const SQL::谓词 &节点);

// 在正文中定位 WHERE 谓词树可高亮的命中区间（FileContent 的等于/LIKE/正则）；
// 返回 false 表示谓词不含可定位内容命中。SQL 片段推送与回归测试共用这一份定位口径。
bool 定位SQL内容命中(const SQL::谓词 &条件, std::string_view 内容, std::size_t &命中起,
                 std::size_t &命中长);

// 集合操作（UNION / INTERSECT / EXCEPT）分支合并与左分支投影重建；实现见 SQL集合查询.cpp。
bool 执行集合查询(并行搜索参数 &参数, const SQL执行环境 &环境,
                  const std::vector<std::int32_t> &候选ID数组,
                  std::vector<std::int32_t> &返回ID数组, SQL::SQL输出列表 &输出表,
                  std::string &错误信息);

SQL::数据库行取值 &取SQL线程行(const SQL执行环境 &环境);

// 即将读取文件内容回调接线：结果为真时返回 0..3（0=默认;1=禁止;2=跳过黑白名单;3=无条件命中）。
int 触发即将读取文件内容回调(const 结果::搜索结果集 *结果对象, std::int32_t 搜索指纹,
                         std::int32_t ID, std::string_view 完整路径, std::int64_t 文件大小);
// 从 SQL 环境构造行取值回调（未注册回调时返回空函数，零开销）。
std::function<int(std::int32_t, std::string_view, std::int64_t)> 构造文件内容读取回调(
    const SQL执行环境 &环境);
// 读取文件内容完成回调接线：仅当环境带结果对象且注册了 AFTER_READ_CONTENT 时返回非空函数。
std::function<void(std::int32_t, std::string_view, int, std::int64_t, std::int64_t)>
构造文件内容读取结果回调(const SQL执行环境 &环境);
// 给独立构造的数据库行取值装配回调；环境未带结果对象/未注册时清除。
void 装配行内容读取回调(SQL::数据库行取值 &行, const SQL执行环境 &环境);

// SELECT DISTINCT / 集合操作的投影键：按目标函数、参数和 CASE 分支计算真实输出值。
// 目标为星号或没有目标列时返回按 ID 的兼容键；单表 alltable 的 * 含唯一 ID/Path，
// JOIN 已被解析期拒绝，故 DISTINCT * 按 ID 与全列键在可达 SQL 面上等价。
std::string SQL投影去重键(const SQL::SQL查询计划 &计划, const SQL执行环境 &环境,
                            const 并行搜索参数 &参数, SQL::数据库行取值 &行, std::int32_t ID);

// 投影里是否存在标量函数或 CASE；全为裸列时可继续走按列拼键的快路径。
bool SQL投影含变换(const SQL::SQL查询计划 &计划);

// 只认「单个 COUNT(*) 比较整数常量」这一种 HAVING 形态；其它谓词树一律走泛型后处理。
bool 单一计数HAVING(const SQL::聚合计划 &计划, SQL::比较运算 &运算, std::int64_t &值,
                    int &聚合索引);


// 排序键 / 聚合值的预提取结果（排序后处理与流式 top-K 共用）。
// ORDER BY 的预提取键缓存（旧源 SQL查询后处理:984-1021 / :1111-1240）。
// 数值列只存 8B 键；文本列若取文本返回的是名字池内稳定视图（文件名/主文件名/扩展名），
// 存 view 不复制字符串。Path/ParentPath/RootDir 等拼接列返回行对象内部缓冲，不能跨行存 view，
// 这类查询仍走原地比较，避免悬垂。
struct SQL排序键缓存 {
    SQL::列类型 列 = SQL::列类型::未知;
    SQL::标量函数 函数 = SQL::标量函数::无;
    std::int64_t 参数1 = 0;
    std::int64_t 参数2 = 0;
    std::string 参数文本;
    bool 升序 = true;
    bool 文本 = false;
    std::uint8_t 类别 = 0;          // D-236：排序项类别（0 整数/1 视图/2 拷贝/3 浮点）
    SQL::排序项 项定义{};            // D-236：源排序项（单键提取共用）
    std::vector<std::int64_t> 整数;
    std::vector<double> 浮点;
    std::vector<std::string_view> 文本视图;
    // Path/ParentPath/RootDir 拼接列和标量函数结果不是稳定视图：逐行只拷一次到本数组，
    // 避免原地 stable_sort 每次比较都重新取文本/转大小写/MD5（旧源 :984-1021 预提取键）。
    std::vector<std::string> 文本拷贝;
};


// 单个排序项的键值（三选一填充，其余槽无效）。
struct 排序键值 {
    std::int64_t 整数 = 0;
    double 浮点 = 0.0;
    std::string_view 视图;
    std::string 拷贝;
};


double 组聚合值(const SQL::SQL聚合分组项 &组, const std::vector<SQL::聚合累加器> &累加组,
                const SQL::聚合计划 &计划, const SQL::排序项 &键);
std::string 内容MD5(const SQL执行环境 &环境, const 并行搜索参数 &参数, std::int32_t ID,
                    bool *成功 = nullptr);
bool 文本列可稳定视图(SQL::列类型 列);
std::int64_t 文本列排序名次(SQL::数据库行取值 &行, const SQL执行环境 &环境,
                            std::int32_t ID, SQL::列类型 列);
std::uint8_t 排序项类别(const SQL::排序项 &键);
void 取排序项键(SQL::数据库行取值 &行, const SQL执行环境 &环境, const 并行搜索参数 &参数,
                std::int32_t ID, const SQL::排序项 &键项, std::uint8_t 类别, 排序键值 &出,
                std::string *拷贝出 = nullptr);
bool 排序读文件内容(const std::vector<SQL::排序项> &排序);
void 报告SQL执行进度(const SQL执行环境 &环境, const 并行搜索参数 &参数,
                     std::size_t 已扫描, std::size_t 候选总数, bool 读正文);
bool 构建排序键缓存(const SQL执行环境 &环境, const 并行搜索参数 &参数,
                    const std::vector<std::int32_t> &ID数组,
                    const std::vector<SQL::排序项> &排序, std::vector<SQL排序键缓存> &缓存);
bool 支持整数分组键(SQL::列类型 列);
bool 可省略聚合累加器(const SQL::聚合计划 &计划);
}  // namespace 迅捷搜::查询
