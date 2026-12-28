// 查询/SQL执行.h
// 旧源：src/文件搜索:2794-2894 `查询SQL语句`（编排）+ SQL/SQL查询:2830-3535
//       （是否可增量提交/执行扫描/扫描一段/执行聚合分组）+ SQL/SQL查询后处理:7-97
//       `SQL执行后处理.统一后处理`（ORDER BY→DISTINCT→LIMIT / HAVING→聚合输出）。
//
// 旧源向量化执行=按谓词树逐行求值接真实库行（SQLPG表达式求值器.求值WHERE）；
// 本工程谓词求值已单测（SQL::求值 + 数据库行取值），此处把它接到候选数组扫描。
#pragma once

#include "搜索参数.h"

#include "../SQL/SQL输出.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace 迅捷搜::结果 {
class 搜索结果集;
}
namespace 迅捷搜::平台 {
class 线程池;
class 任务组;
}
namespace 迅捷搜::索引 {
class 根ID表;
class 父目录子链索引;
}
namespace 迅捷搜::存储 {
class 文件读取限制;
class 别名表;
class 自定义字段集;
}
namespace 迅捷搜::筛选器 {
class 文件筛选器;
}

namespace 迅捷搜::查询 {

// 旧源 `向量上下文`（SQL查询:2822 初始化）的本层映射：执行期共享只读资源
struct SQL执行环境 {
    const 存储::数据库内存 *库 = nullptr;
    const 存储::名字池 *名字池 = nullptr;
    const 搜索任务控制 *任务 = nullptr;   // 放弃检查
    std::function<bool()> 停止查询;       // 指纹换代（同 并行搜索参数.m_停止查询）
    结果::搜索结果集 *结果对象 = nullptr; // 增量提交宿主（可空 = 不增量提交）
    const 结果::搜索结果集 *内容读取回调结果 = nullptr; // 即将读取文件内容回调宿主（含中间阶段）
    std::int32_t 搜索指纹 = 0;            // 上述回调的搜索指纹
    平台::线程池 *池 = nullptr;           // SQL 扫描/排序并行执行器（可空=当前线程直跑）
    平台::任务组 *组 = nullptr;           // 任务组（取消语义；可空=临时组）
    const 索引::根ID表 *根表 = nullptr;   // 路径/ParentPath 等值与 LIKE 子树窄化入口
    const 索引::父目录子链索引 *子链 = nullptr;  // 父/子树走链
    const 存储::文件读取限制 *读取限制 = nullptr;  // FileContent 虚拟字段/内容谓词读取口径
    const 存储::别名表 *别名表 = nullptr;          // Alias 虚拟字段（ID → 名字池槽）
    const 筛选器::文件筛选器 *筛选器 = nullptr;    // FileType 文本列（用户自定义类型名表）
    const 存储::自定义字段集 *自定义字段 = nullptr; // 自定义字段列读取（读锁内稳定）
};

// 旧源 :2830 是否可增量提交：调用方允许 && 非聚合 && 无后处理 && WHERE 含 文件内容 列
//（纯属性快查询分段不划算，单段扫完即止）
bool SQL可增量提交(const 并行搜索参数 &参数);

// 旧源 :2905 执行扫描：并行分段求值 WHERE（谓词接真实库行），命中写哨兵槽按查询序回填。
// 增量提交（环境.结果对象 非空且 SQL可增量提交）按段长 256 边扫边出。
// 返回命中数；false 语义（被取消）返回 SIZE_MAX 之外——此处以返回值=0 且 参数.m_SQL编译失败 未置
// 区分，取消直接由任务控制终止扫描并返回已命中数（旧源取消返回假 → 调用方按失败清空）。
// 返回值：真=执行完成；假=被取消/失败（调用方按"PG SQL向量执行失败"口径清空）。
bool SQL执行扫描(并行搜索参数 &参数, const SQL执行环境 &环境,
                 const std::vector<std::int32_t> &候选ID数组,
                 std::vector<std::int32_t> &返回ID数组);

// 旧源 :3029 执行聚合分组：WHERE 通过行 → 分组键 → 累加器 → 组统计并入 → 写 输出.分组数组。
// 组累加器（每分组每聚合一个）经出参带回——HAVING 谓词树的聚合叶子需要同一累加器（D-069
// AVG 走浮点比较），保留原对象而不是从分组字段反推。无增量提交（分组输出序与行序无关）。
bool SQL执行聚合分组(并行搜索参数 &参数, const SQL执行环境 &环境,
                     const std::vector<std::int32_t> &候选ID数组, SQL::SQL输出列表 &输出,
                     std::vector<std::vector<SQL::聚合累加器>> *组累加器 = nullptr);

// 旧源 SQL查询后处理:7-97 统一后处理。
// 聚合路径：HAVING（按谓词树求值过滤分组）→ 排序（按聚合值/分组键）→ 填聚合输出字段 → LIMIT/OFFSET。
// 非聚合路径：ORDER BY（按列值，默认序可免）→ DISTINCT（保首次出现序）→ LIMIT/OFFSET → 列名填充。
// 组累加器 = 聚合路径必传（SQL执行聚合分组 的出参原样传入）。
bool SQL统一后处理(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                   std::vector<std::int32_t> &返回ID数组,
                   std::vector<std::vector<SQL::聚合累加器>> *组累加器, std::string &后处理错误);

// 旧源 :2794 查询SQL语句：编排入口。编译失败早退 / 聚合或扫描分支 / 统一后处理 / 落位
//（SQL排序信息 + 是否聚合查询 + 是否乱序 由调用方在完成后经 结果对象 记录）。
bool 查询SQL语句(并行搜索参数 &参数, const SQL执行环境 &环境,
                 const std::vector<std::int32_t> &候选ID数组,
                 std::vector<std::int32_t> &返回ID数组, SQL::SQL输出列表 &输出表,
                 std::string &错误信息);

}  // namespace 迅捷搜::查询
