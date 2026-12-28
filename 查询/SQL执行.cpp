// 查询/SQL执行.cpp
// SQL 查询编排入口：编译失败早退 / 子查询物化 / 聚合与扫描分支选择 / 统一后处理。
// 候选扫描与内容片段见 SQL扫描.cpp；集合操作见 SQL集合查询.cpp；
// 聚合分组见 SQL聚合分组.cpp。
#include "SQL执行.h"
#include "SQL执行公共.h"
#include "SQL执行窄化.h"
#include "SQL后处理.h"

#include "../SQL/数据库行取值.h"
#include "../SQL/谓词.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "文件名搜索.h"  // 任务检查间隔

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::查询 {

namespace {

// 收集谓词树里的子查询节点（先递归子条件，再收本节点 → 内层先物化）。
void 收集子查询节点(SQL::谓词 &条件, std::vector<SQL::谓词 *> &列表) {
    if (条件.类型 == SQL::谓词类型::存在子查询 ||
        条件.类型 == SQL::谓词类型::集合子查询 ||
        条件.类型 == SQL::谓词类型::任意子查询) {
        if (条件.子条件) 收集子查询节点(*条件.子条件, 列表);
        列表.push_back(&条件);
        return;
    }
    if (条件.子条件) 收集子查询节点(*条件.子条件, 列表);
    for (SQL::谓词 &子 : 条件.子) 收集子查询节点(子, 列表);
}

// 旧源 SQL查询:2934 子查询物化：只物化非相关子查询；每条 SQL 执行前一次，
// 之后 WHERE 求值只做集合查找，不再逐外层行重扫全库。
bool 物化子查询(SQL::谓词 &根条件, const SQL执行环境 &环境, const 并行搜索参数 &参数,
               std::string &错误信息) {
    std::vector<SQL::谓词 *> 列表;
    收集子查询节点(根条件, 列表);
    if (列表.empty()) return true;
    SQL::数据库行取值 行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表,
                         环境.子链, 环境.筛选器, 环境.自定义字段);
    装配行内容读取回调(行, 环境);
    行.置取消([&]() { return 执行已放弃(环境, 参数); });
    const std::size_t 槽数 = 环境.库->槽数();
    for (SQL::谓词 *节点 : 列表) {
        节点->子查询已物化 = false;
        节点->子查询存在为真 = false;
        节点->子查询含空值 = false;
        节点->子查询整数集.clear();
        节点->子查询浮点集.clear();
        节点->子查询文本集.clear();
        const bool 是存在 = 节点->类型 == SQL::谓词类型::存在子查询;
        const bool 是文本 = 节点->子查询目标为文本;
        const bool 是浮点 = 节点->子查询目标为浮点;
        // 子查询条件同样支持索引窄化：Path/ParentID/ID/文件名等约束不必逐行扫全库。
        // 命中按 ID 升序（窄化向量与全库序一致），语义与全库逐行相同（WHERE 仍逐行复验）。
        std::vector<std::int32_t> 窄化候选;
        const bool 有窄化 = 尝试窄化全库(*节点->子条件, *环境.库, *环境.名字池, 环境.根表,
                                          环境.子链, 窄化候选);
        auto 处理一行 = [&](std::int32_t ID) -> bool {
            if (!环境.库->取有效行地址(ID)) return true;
            行.置ID(ID);
            if (!SQL::求值(*节点->子条件, 行)) return true;
            if (是存在) {
                节点->子查询存在为真 = true;
                return false;  // 命中即停
            }
            if (行.是空值(节点->子查询目标列)) {
                节点->子查询含空值 = true;  // SQL 子查询结果集里的 NULL 不进入值集，但影响三值逻辑
                return true;
            }
            if (是文本) {
                const std::string_view 值 = 行.取文本(节点->子查询目标列);
                节点->子查询文本集.emplace_back(值);
            } else if (是浮点) {
                const double 值 = 行.取浮点(节点->子查询目标列);
                if (!std::isnan(值)) 节点->子查询浮点集.push_back(值);
            } else {
                // 旧源 rg_QiuZhi_QuShuZiLieZhi：内置时间列取原始 1601 秒，不做 1970 换算；
                // 自定义时间列与 WHERE 比较同域，取存储原单位（DATE=天数/TIME=毫秒/DATETIME=毫秒）。
                const bool 自定义时间 = SQL::是自定义时间列(节点->子查询目标列);
                const std::int64_t 值 = (SQL::是否时间列(节点->子查询目标列) && !自定义时间)
                                            ? 行.取时间原始秒(节点->子查询目标列)
                                            : 行.取整数(节点->子查询目标列);
                节点->子查询整数集.push_back(值);
            }
            return true;
        };
        bool 取消 = false;
        if (有窄化) {
            for (std::size_t 序 = 0; 序 < 窄化候选.size(); ++序) {
                if ((序 & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) {
                    取消 = true;
                    break;
                }
                if (!处理一行(窄化候选[序])) break;
            }
        } else {
            for (std::size_t 序 = 0; 序 < 槽数; ++序) {
                if ((序 & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) {
                    取消 = true;
                    break;
                }
                if (!处理一行(static_cast<std::int32_t>(序))) break;
            }
        }
        if (取消) {
            错误信息 = "搜索已取消";
            return false;
        }
        if (!是存在) {
            if (是文本) {
                std::sort(节点->子查询文本集.begin(), 节点->子查询文本集.end());
                节点->子查询文本集.erase(
                    std::unique(节点->子查询文本集.begin(), 节点->子查询文本集.end()),
                    节点->子查询文本集.end());
            } else if (是浮点) {
                std::sort(节点->子查询浮点集.begin(), 节点->子查询浮点集.end());
                节点->子查询浮点集.erase(
                    std::unique(节点->子查询浮点集.begin(), 节点->子查询浮点集.end()),
                    节点->子查询浮点集.end());
            } else {
                std::sort(节点->子查询整数集.begin(), 节点->子查询整数集.end());
                节点->子查询整数集.erase(
                    std::unique(节点->子查询整数集.begin(), 节点->子查询整数集.end()),
                    节点->子查询整数集.end());
            }
        }
        节点->子查询已物化 = true;
    }
    return true;
}

}  // namespace

bool 查询SQL语句(并行搜索参数 &参数, const SQL执行环境 &环境,
                 const std::vector<std::int32_t> &候选ID数组,
                 std::vector<std::int32_t> &返回ID数组, SQL::SQL输出列表 &输出表,
                 std::string &错误信息) {
    // 旧源 :2805-2819 编译失败早退
    if (参数.m_SQL编译失败) {
        错误信息 = !参数.m_SQL错误信息.empty() ? 参数.m_SQL错误信息 : "PG SQL不支持或编译失败";
        返回ID数组.clear();
        输出表.清空();
        return false;
    }
    输出表.清空();
    // 线程行缓存只在单次 SQL 查询内有效；数据库同步可能原地修改行名/父链/属性，
    // 新查询必须从干净缓存开始，避免命中上一查询的旧路径、旧内容或旧预筛结果。
    if (环境.库 != nullptr && 环境.名字池 != nullptr) {
        取SQL线程行(环境).重置查询缓存();
    }
    if (参数.m_SQL编译.条件 != nullptr && !物化子查询(*参数.m_SQL编译.条件, 环境, 参数, 错误信息)) {
        返回ID数组.clear();
        return false;
    }

    // 顶层 SQL 结果对象没有等待候选（空数组）时，FROM alltable 就是全库；
    // 多重搜索阶段由调用方把 m_SQL空候选表示全库 置 false，空仍表示上一阶段 0 条。
    // 这里不建 4.7M ID 数组：SQL 执行器按“全库候选”标记直接块扫/取前 N 条。
    const std::vector<std::int32_t> *有效候选 = &候选ID数组;
    const bool 全库候选 = 候选ID数组.empty() && 参数.m_SQL空候选表示全库;

    if (参数.m_SQL计划.是否集合操作()) {
        return 执行集合查询(参数, 环境, *有效候选, 返回ID数组, 输出表, 错误信息);
    }

    // 旧源 SQL查询 聚合路径：无 WHERE 的纯 COUNT(*) 本质就是记录数，
    // 4.7M 行逐个扫描再累加没有意义。这里只接管最常见的一行结果形态：
    // 无 GROUP BY / 无 HAVING / 单个 count(*)（非 DISTINCT），直接读库的记录数。
    // 注意：全库候选只是"候选覆盖全库"的另一种成立方式，必须并入聚合形态守卫之内
    // ——写成 `聚合形态 && ... || 全库候选` 的话，非聚合的全库候选查询
    // （集合查询空结果 / 空库任意 SELECT）会被劫持成一行假 count。
    const bool 候选覆盖全库 = 环境.库 != nullptr &&
        (全库候选 || (!有效候选->empty() && 有效候选->size() >= static_cast<std::size_t>(环境.库->记录数量())));
    // COUNT(*) 无 WHERE 的行数 = 候选里的有效行条目数（重复候选按多行计）。
    // 旧写法在候选长度 ≥ 记录数量时直接回 记录数量：上游 UNION ALL 产生的重复候选
    // 被当成覆盖全库，COUNT(*) 少报重复行。只有全库直扫才读记录数量；显式候选必须
    // 逐条确认有效并回候选长度，含悬空 ID 则回落通用聚合（会跳过无效行）。
    bool 计数快路径可用 = false;
    std::int64_t 计数快路径值 = 0;
    if (环境.库 != nullptr && 候选覆盖全库) {
        if (全库候选) {
            计数快路径可用 = true;
            计数快路径值 = 环境.库->记录数量();
        } else {
            bool 全为有效行 = true;
            for (std::int32_t ID : *有效候选) {
                if (环境.库->取有效行地址(ID) == nullptr) {
                    全为有效行 = false;
                    break;
                }
            }
            if (全为有效行) {
                计数快路径可用 = true;
                计数快路径值 = static_cast<std::int64_t>(有效候选->size());
            }
        }
    }
    if (环境.库 != nullptr && 参数.m_SQL聚合.是否聚合查询 && 参数.m_SQL聚合.分组.empty() &&
        !参数.m_SQL聚合.HAVING && 参数.m_SQL聚合.聚合.size() == 1 &&
        参数.m_SQL聚合.聚合[0].函数 == SQL::聚合函数::计数 &&
        参数.m_SQL聚合.聚合[0].目标为星号 &&
        !参数.m_SQL聚合.聚合[0].是否DISTINCT &&
        参数.m_SQL聚合.聚合[0].过滤条件 == nullptr &&
        参数.m_SQL计划.限制数量 != 0 && 参数.m_SQL计划.偏移数量 == 0 &&
        参数.m_SQL编译.条件 != nullptr &&
        参数.m_SQL编译.条件->类型 == SQL::谓词类型::恒真 &&
        计数快路径可用) {
        const std::string 列名 =
            参数.m_SQL聚合.输出列.empty() ? "count"
                                          : 参数.m_SQL聚合.输出列.front().名称;
        输出表.添加字段(列名);
        输出表.字段值数组[0].push_back(SQL::SQL字段值{计数快路径值});
        返回ID数组.clear();
        return true;
    }

    if (参数.m_SQL聚合.是否聚合查询) {
        // ── 聚合分支（旧源 :2832-2849）──
        std::vector<std::vector<SQL::聚合累加器>> 组累加;
        if (!SQL执行聚合分组(参数, 环境, *有效候选, 输出表, &组累加)) {
            错误信息 = "PG SQL向量执行失败";
            返回ID数组.clear();
            输出表.清空();
            return false;
        }
        // B4（2026-12-07）：SUM/AVG 的 int64 累加溢出必须报错，不能把饱和值/回绕值当结果。
        // 溢出只可能来自「单值接近 2^48 的异常数据」，正常库不会触发；这里扫一遍标志，
        // 代价是 O(组数 × 聚合数)，不在逐行热路径上。
        for (const auto &组 : 组累加) {
            for (const SQL::聚合累加器 &累加 : 组) {
                if (累加.整数和溢出()) {
                    错误信息 = "聚合结果超出 64 位整数范围（SUM/AVG 溢出）";
                    返回ID数组.clear();
                    输出表.清空();
                    return false;
                }
            }
        }
        std::string 后处理错误;
        if (!SQL统一后处理(参数, 环境, 输出表, 返回ID数组, &组累加, 后处理错误)) {
            错误信息 = !后处理错误.empty() ? 后处理错误 : "PG SQL向量执行失败";
            返回ID数组.clear();
            输出表.清空();
            return false;
        }
        return true;
    }

    // ── 非聚合分支（旧源 :2850-2868）──
    // 无 WHERE / 无 ORDER BY / 无 DISTINCT 的 LIMIT：候选顺序就是最终顺序，
    // 直接取 offset+limit 条，不再扫全库再裁剪（SELECT * FROM alltable LIMIT 10 的主路径）。
    bool 已预切片 = false;
    if (!参数.m_SQL计划.是否DISTINCT && 参数.m_SQL计划.排序.empty() &&
        参数.m_SQL编译.条件 != nullptr &&
        参数.m_SQL编译.条件->类型 == SQL::谓词类型::恒真 &&
        参数.m_SQL计划.限制数量 >= 0) {
        const std::size_t 起 = 全库候选
            ? static_cast<std::size_t>(std::max<std::int64_t>(参数.m_SQL计划.偏移数量, 0))
            : std::min<std::size_t>(
                  static_cast<std::size_t>(std::max<std::int64_t>(参数.m_SQL计划.偏移数量, 0)),
                  有效候选->size());
        const std::size_t 允许 = static_cast<std::size_t>(参数.m_SQL计划.限制数量);
        返回ID数组.clear();
        已预切片 = true;
        if (全库候选) {
            const std::size_t 槽数 = 环境.库->槽数();
            const std::size_t 需要 = 起 + 允许;
            返回ID数组.reserve(需要 < 槽数 ? 需要 : 槽数);
            std::size_t 有效序 = 0;
            for (std::size_t ID = 0; ID < 槽数 && 返回ID数组.size() < 允许; ++ID) {
                if (环境.库->取有效行地址(static_cast<std::int32_t>(ID)) == nullptr) continue;
                if (有效序++ < 起) continue;
                返回ID数组.push_back(static_cast<std::int32_t>(ID));
            }
        } else {
            // 非全库候选（多搜索子集/结果对象等待候选）按原候选顺序切片。
            // 显式候选可能含悬空 ID（搜索结果到执行之间文件行被释放），必须与 SQL扫描
            // 同口径跳过无效行：偏移量按有效候选计，不能把悬空 ID 输出成幽灵结果。
            const std::size_t 总数 = 有效候选->size();
            返回ID数组.reserve(总数 > 起 ? 总数 - 起 : 0);
            std::size_t 有效序 = 0;
            for (std::size_t i = 0; i < 总数 && 返回ID数组.size() < 允许; ++i) {
                const std::int32_t ID = (*有效候选)[i];
                if (环境.库->取有效行地址(ID) == nullptr) continue;
                if (有效序++ < 起) continue;
                返回ID数组.push_back(ID);
            }
        }
    } else if (!SQL执行扫描(参数, 环境, *有效候选, 返回ID数组)) {
        错误信息 = "PG SQL向量执行失败";
        返回ID数组.clear();
        输出表.清空();
        return false;
    }
    // SELECT DISTINCT 去重时机（D-SQL-4）：旧源主流程 = 排序 → DISTINCT → LIMIT
    //（vpkg_SQL查询后处理.cpp:44-75，SQL统一后处理 已按此实现）。排序前的投影键预去重
    // 是 2026-11-17 引入的私有行为——ORDER BY 列不在 DISTINCT 投影内时，保下的代表行与
    // LIMIT 截断集合都会与旧源不同。此处不再预去重，交给后处理按旧源次序做。
    std::string 后处理错误;
    const std::int64_t 保存限制数量 = 参数.m_SQL计划.限制数量;
    const std::int64_t 保存偏移数量 = 参数.m_SQL计划.偏移数量;
    if (已预切片) {
        // 已按 offset+limit 切好候选；后处理不能再二次跳过 offset / 截断。
        参数.m_SQL计划.限制数量 = -1;
        参数.m_SQL计划.偏移数量 = 0;
    }
    const bool 后处理成功 =
        SQL统一后处理(参数, 环境, 输出表, 返回ID数组, nullptr, 后处理错误);
    if (已预切片) {
        参数.m_SQL计划.限制数量 = 保存限制数量;
        参数.m_SQL计划.偏移数量 = 保存偏移数量;
    }
    if (!后处理成功) {
        错误信息 = !后处理错误.empty() ? 后处理错误 : "PG SQL向量执行失败";
        返回ID数组.clear();
        输出表.清空();
        return false;
    }
    return true;
}

}  // namespace 迅捷搜::查询
