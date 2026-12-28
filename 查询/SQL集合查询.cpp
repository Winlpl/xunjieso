// 查询/SQL集合查询.cpp
// 集合操作（UNION / INTERSECT / EXCEPT）与投影去重键：
//   分支各自先走完整搜索（条件/排序/LIMIT），再按 SQL 集合语义合并 ID，
//   最后用左分支投影重建输出。投影键按输出真实值构造，不按文件 ID。
#include "SQL执行.h"
#include "SQL执行公共.h"

#include "../SQL/聚合.h"
#include "../SQL/数据库行取值.h"
#include "../平台/平台.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {

namespace {

// 深拷谓词树（正则引擎/表达式内部只读共享；子条件与子节点必须独立，
// 分支执行时的子查询物化会写状态，不能让左右分支互相污染）。
void 深拷谓词(const SQL::谓词 &源, SQL::谓词 &目标) {
    目标 = 源;
    if (源.子条件) {
        目标.子条件 = std::make_shared<SQL::谓词>();
        深拷谓词(*源.子条件, *目标.子条件);
    } else {
        目标.子条件.reset();
    }
    目标.子.resize(源.子.size());
    for (std::size_t i = 0; i < 源.子.size(); ++i) {
        深拷谓词(源.子[i], 目标.子[i]);
    }
}

// 集合分支执行会搬走 条件 / 排序 / 左右子树，必须在进入分支前保留原计划快照；
// 计划含 unique_ptr（条件/CASE 分支）不能直接复制，这里做完整深拷。
std::shared_ptr<SQL::SQL查询计划> 克隆查询计划(const SQL::SQL查询计划 &源) {
    auto 副本 = std::make_shared<SQL::SQL查询计划>();
    副本->是否存在WHERE = 源.是否存在WHERE;
    副本->排序 = 源.排序;
    副本->限制数量 = 源.限制数量;
    副本->偏移数量 = 源.偏移数量;
    副本->目标为星号 = 源.目标为星号;
    副本->目标列名 = 源.目标列名;
    副本->目标列 = 源.目标列;
    副本->目标函数 = 源.目标函数;
    副本->目标参数1 = 源.目标参数1;
    副本->目标参数2 = 源.目标参数2;
    副本->目标参数文本 = 源.目标参数文本;
    副本->目标参数列 = 源.目标参数列;
    副本->是否DISTINCT = 源.是否DISTINCT;
    副本->是否CTE展开 = 源.是否CTE展开;
    副本->集合操作 = 源.集合操作;
    副本->集合是否ALL = 源.集合是否ALL;
    if (源.条件) {
        副本->条件 = std::make_unique<SQL::谓词>();
        深拷谓词(*源.条件, *副本->条件);
    }
    副本->目标条件.reserve(源.目标条件.size());
    for (const auto &分支 : 源.目标条件) {
        if (!分支) {
            副本->目标条件.push_back(nullptr);
            continue;
        }
        auto 新分支 = std::make_unique<SQL::目标条件分支>();
        新分支->当值 = 分支->当值;
        新分支->否则值 = 分支->否则值;
        if (分支->条件) {
            新分支->条件 = std::make_unique<SQL::谓词>();
            深拷谓词(*分支->条件, *新分支->条件);
        }
        副本->目标条件.push_back(std::move(新分支));
    }
    if (源.左计划) 副本->左计划 = 克隆查询计划(*源.左计划);
    if (源.右计划) 副本->右计划 = 克隆查询计划(*源.右计划);
    return 副本;
}

// 集合结果列的投影定义始终来自最左叶子 SELECT；嵌套集合根自身 目标列 为空，
// 直接拿根计划算投影键会退回 #ID 键，导致跨层去重/交集/差集全部错位。
const SQL::SQL查询计划 &取最左叶计划(const SQL::SQL查询计划 &计划) {
    const SQL::SQL查询计划 *当前 = &计划;
    while (当前->集合操作 != SQL::集合操作类型::无 && 当前->左计划) {
        当前 = 当前->左计划.get();
    }
    return *当前;
}

}  // namespace

// 集合操作（UNION / INTERSECT / EXCEPT）。分支各自先走完整搜索（条件/排序/LIMIT），
// 再按 SQL 集合语义合并 ID，最后用左分支投影重建输出。分支含聚合暂不支持：
// 解析期尚未为集合子树生成聚合计划，强行执行会得到未定义结果。
bool 执行集合查询(并行搜索参数 &参数, const SQL执行环境 &环境,
                  const std::vector<std::int32_t> &候选ID数组,
                  std::vector<std::int32_t> &返回ID数组, SQL::SQL输出列表 &输出表,
                  std::string &错误信息) {
    SQL::SQL查询计划 根计划 = std::move(参数.m_SQL计划);
    if (!根计划.左计划 || !根计划.右计划) {
        错误信息 = "集合操作缺少左查询或右查询";
        return false;
    }
    if (参数.m_SQL聚合.是否聚合查询) {
        错误信息 = "集合操作的子查询暂不支持聚合函数";
        return false;
    }
    // 根计划保留到函数末尾，供调用方恢复完整计划（分支执行的是深拷副本）。
    SQL::SQL查询计划 左计划 = std::move(*克隆查询计划(*根计划.左计划));
    SQL::SQL查询计划 右计划 = std::move(*克隆查询计划(*根计划.右计划));

    SQL::聚合计划 保存聚合 = std::move(参数.m_SQL聚合);
    参数.m_SQL聚合 = SQL::聚合计划{};
    std::vector<std::int32_t> 左ID;
    std::vector<std::int32_t> 右ID;
    SQL::SQL输出列表 临时输出;
    std::string 分支错误;
    auto 跑分支 = [&](SQL::SQL查询计划 &分支, std::vector<std::int32_t> &出) -> bool {
        SQL::SQL查询计划 保存计划 = std::move(参数.m_SQL计划);
        std::unique_ptr<SQL::谓词> 保存条件 = std::move(参数.m_SQL编译.条件);
        参数.m_SQL计划 = std::move(分支);
        参数.m_SQL编译.条件 = std::move(参数.m_SQL计划.条件);
        参数.m_SQL编译.成功 = true;
        const bool 成功 = 查询SQL语句(参数, 环境, 候选ID数组, 出, 临时输出, 分支错误);
        分支 = std::move(参数.m_SQL计划);
        参数.m_SQL计划 = std::move(保存计划);
        参数.m_SQL编译.条件 = std::move(保存条件);
        return 成功;
    };
    const bool 左成功 = 跑分支(左计划, 左ID);
    const bool 右成功 = 左成功 && 跑分支(右计划, 右ID);
    参数.m_SQL聚合 = std::move(保存聚合);
    if (!左成功 || !右成功) {
        错误信息 = 分支错误.empty() ? "集合操作子查询执行失败" : 分支错误;
        return false;
    }

    // 集合操作按“投影行值”比较，不按文件 ID：两个不同文件可能投影出同一行。
    // 先给左右分支各行算投影键，再按键做集合/多重集合并。
    // UNION ALL 不需要键，直接拼接，避免给几百万行算投影键。
    std::vector<std::int32_t> 合并ID;
    const bool 直接并集ALL =
        (根计划.集合操作 == SQL::集合操作类型::并集) && 根计划.集合是否ALL;
    if (直接并集ALL) {
        合并ID = 左ID;
        合并ID.insert(合并ID.end(), 右ID.begin(), 右ID.end());
    } else {
    SQL::数据库行取值 集合行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表,
                             环境.子链, 环境.筛选器, 环境.自定义字段);
    集合行.置取消([&]() { return 执行已放弃(环境, 参数); });
    std::vector<std::string> 左键;
    std::vector<std::string> 右键;
    左键.reserve(左ID.size());
    右键.reserve(右ID.size());
    const SQL::SQL查询计划 &左投影计划 = 取最左叶计划(左计划);
    const SQL::SQL查询计划 &右投影计划 = 取最左叶计划(右计划);
    for (std::int32_t ID : 左ID) {
        集合行.置ID(ID);
        左键.push_back(SQL投影去重键(左投影计划, 环境, 参数, 集合行, ID));
    }
    for (std::int32_t ID : 右ID) {
        集合行.置ID(ID);
        // D-232：右分支按右计划算键——旧代码两个分支都用 左计划，若两侧投影列不同
        // （列数同而列异），右侧行按左列取值比较，INTERSECT/EXCEPT 语义就错了。
        右键.push_back(SQL投影去重键(右投影计划, 环境, 参数, 集合行, ID));
    }
    std::unordered_map<std::string, std::int64_t> 右计数;
    if (根计划.集合是否ALL) {
        for (const std::string &键 : 右键) ++右计数[键];
    }
    switch (根计划.集合操作) {
        case SQL::集合操作类型::并集: {
            std::unordered_set<std::string> 已见;
            for (std::size_t i = 0; i < 左ID.size(); ++i) {
                if (根计划.集合是否ALL || 已见.insert(左键[i]).second) 合并ID.push_back(左ID[i]);
            }
            for (std::size_t i = 0; i < 右ID.size(); ++i) {
                if (根计划.集合是否ALL || 已见.insert(右键[i]).second) 合并ID.push_back(右ID[i]);
            }
            break;
        }
        case SQL::集合操作类型::交集: {
            std::unordered_set<std::string> 右集合(右键.begin(), 右键.end());
            std::unordered_set<std::string> 已见;
            for (std::size_t i = 0; i < 左ID.size(); ++i) {
                if (!右集合.count(左键[i])) continue;
                if (根计划.集合是否ALL) {
                    auto 余 = 右计数.find(左键[i]);
                    if (余 != 右计数.end() && 余->second > 0) {
                        --余->second;
                        合并ID.push_back(左ID[i]);
                    }
                } else if (已见.insert(左键[i]).second) {
                    合并ID.push_back(左ID[i]);
                }
            }
            break;
        }
        case SQL::集合操作类型::差集: {
            std::unordered_set<std::string> 右集合(右键.begin(), 右键.end());
            std::unordered_set<std::string> 已见;
            for (std::size_t i = 0; i < 左ID.size(); ++i) {
                const std::string &键 = 左键[i];
                if (根计划.集合是否ALL) {
                    auto 余 = 右计数.find(键);
                    if (余 != 右计数.end() && 余->second > 0) {
                        --余->second;
                        continue;
                    }
                    合并ID.push_back(左ID[i]);
                } else if (!右集合.count(键) && 已见.insert(键).second) {
                    合并ID.push_back(左ID[i]);
                }
            }
            break;
        }
        default:
            错误信息 = "未知集合操作";
            return false;
    }
    }  // 非“直接并集 ALL”分支
    // 根 ORDER BY / LIMIT / OFFSET：排序必须在集合合并之后、分页之前做，
    // 不能在合并前先切片（那会先截断再排序/丢失应保留行）。交给最终重建输出那一趟
    // 查询SQL语句按左叶投影排序并分页；无排序时其内部仍走预切片快路径。
    // 嵌套集合链的输出列在最左叶子计划上，需沿左计划下钻，否则根投影列为空。
    SQL::SQL查询计划 输出计划 = std::move(左计划);
    while (输出计划.集合操作 != SQL::集合操作类型::无 && 输出计划.左计划) {
        // 先把左子 shared_ptr 移到局部变量：直接写 输出计划 = std::move(*输出计划.左计划)
        // 会在移动赋值期间覆盖 输出计划.左计划 并销毁 RHS 自身（自持有对象的移动赋值 UAF）。
        std::shared_ptr<SQL::SQL查询计划> 左子 = std::move(输出计划.左计划);
        输出计划 = std::move(*左子);
    }

    // 用左叶分支投影重建输出字段；候选已是集合结果，条件恒真，只做排序/分页/输出填充。
    std::unique_ptr<SQL::谓词> 保存条件 = std::move(参数.m_SQL编译.条件);
    SQL::聚合计划 保存聚合2 = std::move(参数.m_SQL聚合);
    参数.m_SQL计划 = std::move(输出计划);
    // 根排序保持原计划副本完整：调用方（多重搜索阶段/嵌套集合）返回后还要读
    // 根计划的排序与子计划，不能把 根计划.排序 搬空。
    参数.m_SQL计划.排序 = 根计划.排序;
    参数.m_SQL计划.限制数量 = 根计划.限制数量;
    参数.m_SQL计划.偏移数量 = 根计划.偏移数量;
    参数.m_SQL计划.是否DISTINCT = false;
    参数.m_SQL计划.集合操作 = SQL::集合操作类型::无;
    参数.m_SQL计划.左计划.reset();
    参数.m_SQL计划.右计划.reset();
    参数.m_SQL编译.条件 = std::make_unique<SQL::谓词>();
    参数.m_SQL编译.条件->类型 = SQL::谓词类型::恒真;
    参数.m_SQL编译.成功 = true;
    参数.m_SQL聚合 = SQL::聚合计划{};
    输出表.清空();
    // 集合合并结果就是完整候选集：空必须表示"0 行"。此处若继承 空候选表示全库=真，
    // 空结果会被放大成整库重扫（输出表填满全库行、返回 ID 却被 2657 裁成 0——输出与
    // 返回自相矛盾；修复前空结果则先被 COUNT fast-path 劫持成一行假 count，D-232）。
    // 分支调用（跑分支）保留全库标记：顶层无范围的集合查询，两个分支本就该各自扫全库。
    const bool 保存空候选全库 = 参数.m_SQL空候选表示全库;
    参数.m_SQL空候选表示全库 = false;
    const bool 输出成功 = 查询SQL语句(参数, 环境, 合并ID, 返回ID数组, 输出表, 错误信息);
    参数.m_SQL空候选表示全库 = 保存空候选全库;
    参数.m_SQL计划 = std::move(根计划);
    参数.m_SQL编译.条件 = std::move(保存条件);
    参数.m_SQL聚合 = std::move(保存聚合2);
    if (!输出成功) return false;
    if (返回ID数组.size() > 合并ID.size()) 返回ID数组.resize(合并ID.size());
    return true;
}

}  // namespace 迅捷搜::查询
