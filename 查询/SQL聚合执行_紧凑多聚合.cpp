// 查询/SQL聚合执行_紧凑多聚合.cpp
// 路径父键直出（含并行扫描）与紧凑多聚合路径：最多 COUNT/SUM/AVG/MIN/MAX 四项，
// 组状态内联在直方表里，避免为每组建完整 22 项组统计。
#include "SQL聚合执行.h"
#include "SQL聚合执行内部.h"

#include "SQL执行公共.h"
#include "文件名搜索.h"  // 任务检查间隔
#include "../平台/线程池.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {
// 无投影路径树专用：`GROUP BY ParentPath` 的组键就是父目录行号，组数约 58 万，
// 且无 LIMIT。直接物化完整分组项、边扫边搬成员，不再建 48B/组的紧凑表、不再
// 建 多视图/入选 哈希，也不再第二遍扫 5M 行找成员。仅接受宿主路径树的三项
// COUNT(*)/SUM(Size)/MAX(ModTime) 形态；其他分组继续走通用紧凑多聚合。
// 路径父键直出的并行扫描：按组键哈希把每个目录固定到一个工作线程，
// 每组只由一个线程写，输出组槽位在建组前一次性预分配，线程间不需要锁；
// 组号由原子计数分配，组顺序不再保证首次出现序（无 ORDER BY 聚合本来不承诺顺序）。
// 组数超过预估槽位、取消或线程池不可用时返回 false，由调用方回退串行实现。
static bool 聚合_路径父键直出并行(聚合执行上下文& c, int 求和号, int 最大号,
                                   std::size_t 预估组数, int 线程数,
                                   std::size_t* 实际组数) {
    auto& 输出 = c.输出;
    const std::size_t 候选数量 = c.候选数量;
    const std::size_t 块大小 = c.块大小;
    const std::size_t 块数 = c.块数;
    auto& 紧凑块 = c.紧凑块;
    const std::int64_t 无效分组键 = c.无效分组键;
    std::atomic<std::size_t> 下一组{0};
    std::atomic<bool> 溢出{false};
    std::atomic<bool> 取消{false};
    std::vector<路径组索引> 局部索引(static_cast<std::size_t>(线程数));
    for (auto& 索引 : 局部索引) {
        索引.初始化(预估组数 / static_cast<std::size_t>(线程数) + 4096);
    }
    /* 预分配组槽：线程只写自己的槽，不再 push_back，避免 vector 扩容/大小字段
       的跨线程竞争；未用槽在收口时 resize 掉。 */
    输出.分组数组.resize(预估组数);
    平台::并行循环(*c.环境.池, *c.环境.组, 0, static_cast<std::size_t>(线程数),
                  [&](std::size_t 线程号) {
                      auto& 行 = 取SQL线程行(c.环境);
                      auto& 组索引 = 局部索引[线程号];
                      for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
                          if (取消.load(std::memory_order_relaxed) ||
                              溢出.load(std::memory_order_relaxed))
                              return;
                          const std::size_t 起 = 块号 * 块大小;
                          const std::size_t 止 = std::min(起 + 块大小, 候选数量);
                          const auto& 紧凑 = 紧凑块[块号];
                          for (std::size_t i = 起; i < 止; ++i) {
                              if ((i & 任务检查间隔) == 0 &&
                                  执行已放弃(c.环境, c.参数)) {
                                  取消.store(true, std::memory_order_relaxed);
                                  return;
                              }
                              const std::int64_t 键 = 紧凑.整数键[i - 起];
                              if (键 == 无效分组键) continue;
                              if (路径组索引::哈希(static_cast<std::int32_t>(键)) %
                                      static_cast<std::size_t>(线程数) != 线程号)
                                  continue;
                              std::int32_t 已有组 = 组索引.查找(键);
                              std::size_t 组号;
                              if (已有组 < 0) {
                                  const std::size_t 新号 =
                                      下一组.fetch_add(1, std::memory_order_relaxed);
                                  if (新号 >= 预估组数) {
                                      溢出.store(true, std::memory_order_relaxed);
                                      return;
                                  }
                                  组索引.插入(键, static_cast<std::int32_t>(新号));
                                  组号 = 新号;
                                  SQL::SQL聚合分组项& 新组 = 输出.分组数组[组号];
                                  新组.分组键整数 = 键;
                                  新组.父组键整数 =
                                      (键 >= 0 && 键 <= 2147483647LL)
                                          ? 行.取父目录行号(static_cast<std::int32_t>(键))
                                          : -1;
                                  新组.最大值 = 0;
                                  新组.键文本指针 = 行.取整数分组键文本指针(
                                      键, c.计划.分组[0].列, c.参数.m_SQL聚合.紧凑无投影);
                              } else {
                                  组号 = static_cast<std::size_t>(已有组);
                              }
                              SQL::SQL聚合分组项& 组 = 输出.分组数组[组号];
                              const std::int32_t ID = c.取候选ID(i);
                              ++组.计数;
                              行.置ID(ID);
                              if (求和号 >= 0)
                                  组.求和值 += 行.取整数(c.参数.m_SQL聚合.聚合[求和号].目标列);
                              if (最大号 >= 0) {
                                  const std::int64_t 值 =
                                      行.取整数(c.参数.m_SQL聚合.聚合[最大号].目标列);
                                  组.最大值 = (组.计数 == 1) ? 值 : std::max(组.最大值, 值);
                              }
                              组.组添加成员(ID);
                          }
                      }
                  });
    if (取消.load(std::memory_order_relaxed)) return false;
    if (溢出.load(std::memory_order_relaxed)) return true;   /* 实际组数=0，调用方回退串行 */
    *实际组数 = 下一组.load(std::memory_order_relaxed);
    输出.分组数组.resize(*实际组数);
    return true;
}

static bool 聚合_路径父键直出(聚合执行上下文& c) {
    auto& 参数 = c.参数;
    auto& 输出 = c.输出;
    const SQL::聚合计划& 计划 = c.计划;
    if (!参数.m_SQL聚合.紧凑无投影 || 参数.m_SQL聚合.是否DISTINCT) return false;
    if (参数.m_SQL计划.限制数量 >= 0) return false;   /* 只处理无 LIMIT 全量输出 */
    if (计划.分组.size() != 1 || 计划.分组[0].列 != SQL::列类型::父路径) return false;
    int 计数号 = -1, 求和号 = -1, 最大号 = -1;
    for (std::size_t a = 0; a < 参数.m_SQL聚合.聚合.size(); ++a) {
        const SQL::聚合项 &项 = 参数.m_SQL聚合.聚合[a];
        switch (项.函数) {
            case SQL::聚合函数::计数:
                if (!项.目标为星号 || 计数号 >= 0) return false;
                计数号 = static_cast<int>(a);
                break;
            case SQL::聚合函数::求和:
                if (项.目标为星号 || 求和号 >= 0 || SQL::是否文本列(项.目标列) ||
                    SQL::是自定义列(项.目标列)) return false;
                求和号 = static_cast<int>(a);
                break;
            case SQL::聚合函数::最大:
                if (项.目标为星号 || 最大号 >= 0 || SQL::是否文本列(项.目标列) ||
                    SQL::是自定义列(项.目标列)) return false;
                最大号 = static_cast<int>(a);
                break;
            default:
                return false;
        }
    }
    if (计数号 < 0 || 求和号 < 0 || 最大号 < 0) return false;
    const std::size_t 候选数量 = c.候选数量;
    if (候选数量 == 0) return true;
    /* 路径组平均 8~9 个成员，按候选数 / 8 估组数，避免完整分组数组多次大搬迁；
       估高一点比低估后 582k 组整体 realloc 便宜。 */
    const std::size_t 预估组数 =
        std::min<std::size_t>(std::max<std::size_t>(候选数量 / 8, 4096), 900000);
    SQL::数据库行取值 &行 = 取SQL线程行(c.环境);
    /* 全盘路径组（约 58 万组）的分组阶段是串行热点：按组键哈希分给最多 8 个
       工作线程，组槽预分配、每组单线程写；小结果/无池仍走下面的串行实现。 */
    int 并行线程数 = 0;
    if (c.参数.m_SQL聚合.紧凑无投影 &&
        c.环境.池 != nullptr && c.环境.组 != nullptr &&
        候选数量 >= 1000000 && 预估组数 >= 200000) {
        并行线程数 = std::min(8, c.环境.池->取线程数());
    }
    if (并行线程数 > 1) {
        std::size_t 实际组数 = 0;
        if (!聚合_路径父键直出并行(c, 求和号, 最大号, 预估组数, 并行线程数,
                                     &实际组数))
            return false;
        if (实际组数 > 0) {
            const SQL::分组项 &项 = 计划.分组[0];
            /* 新组创建时已并行填好键文本直指针（名字池只读）；这里只兜底根目录/
               无槽组，不再为 58 万组跑第二遍全量指针赋值。 */
            for (SQL::SQL聚合分组项 &组 : 输出.分组数组) {
                if (组.键文本指针 == nullptr)
                    组.分组键文本 = 行.取整数分组键文本(
                        组.分组键整数, 项.列, c.参数.m_SQL聚合.紧凑无投影);
            }
            return true;
        }
        /* 槽位不够/没有可分组行：丢弃预分配的半成品，回到串行路径。 */
        输出.分组数组.clear();
    }
    输出.分组数组.reserve(预估组数);
    路径组索引 组索引;
    组索引.初始化(预估组数);
    const SQL::分组项 &项 = 计划.分组[0];
    const std::size_t 块大小 = c.块大小;
    const std::size_t 块数 = c.块数;
    auto& 紧凑块 = c.紧凑块;
    const std::int64_t 无效分组键 = c.无效分组键;
    /* 索引里的文件通常按路径有序，同一目录的成员成串出现；缓存上一行的组号，
       命中时省掉一次 32 位哈希探测（5M 行里多数是同一父目录的连续成员）。 */
    std::int64_t 上一键 = 无效分组键;
    std::int32_t 上一组 = -1;
    for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        const auto &紧凑 = 紧凑块[块号];
        for (std::size_t i = 起; i < 止; ++i) {
            if ((i & 任务检查间隔) == 0 && 执行已放弃(c.环境, 参数)) return false;
            const std::int64_t 键 = 紧凑.整数键[i - 起];
            if (键 == 无效分组键) continue;
            std::size_t 组号;
            std::int32_t 已有组;
            if (键 == 上一键) {
                已有组 = 上一组;
            } else {
                已有组 = 组索引.查找(键);
                if (已有组 >= 0) {
                    上一键 = 键;
                    上一组 = 已有组;
                }
            }
            if (已有组 < 0) {
                组号 = 输出.分组数组.size();
                组索引.插入(键, static_cast<std::int32_t>(组号));
                输出.分组数组.emplace_back();
                SQL::SQL聚合分组项 &新组 = 输出.分组数组.back();
                新组.分组键整数 = 键;
                新组.父组键整数 =
                    (键 >= 0 && 键 <= 2147483647LL)
                        ? 行.取父目录行号(static_cast<std::int32_t>(键))
                        : -1;
                新组.最大值 = 0;
                新组.键文本指针 = 行.取整数分组键文本指针(
                    键, 项.列, 参数.m_SQL聚合.紧凑无投影);
                上一键 = 键;
                上一组 = static_cast<std::int32_t>(组号);
            } else {
                组号 = static_cast<std::size_t>(已有组);
            }
            SQL::SQL聚合分组项 &组 = 输出.分组数组[组号];
            const std::int32_t ID = c.取候选ID(i);
            ++组.计数;
            行.置ID(ID);
            if (求和号 >= 0) 组.求和值 += 行.取整数(参数.m_SQL聚合.聚合[求和号].目标列);
            if (最大号 >= 0) {
                const std::int64_t 值 = 行.取整数(参数.m_SQL聚合.聚合[最大号].目标列);
                组.最大值 = (组.计数 == 1) ? 值 : std::max(组.最大值, 值);
            }
            组.组添加成员(ID);
        }
    }
    /* 新组创建时已填好键文本直指针；这里只兜底根目录/无槽组。 */
    for (SQL::SQL聚合分组项 &组 : 输出.分组数组) {
        if (组.键文本指针 == nullptr)
            组.分组键文本 = 行.取整数分组键文本(组.分组键整数, 项.列, c.参数.m_SQL聚合.紧凑无投影);
    }
    return true;
}

bool 聚合_紧凑多聚合(聚合执行上下文& c) {
    /* 路径树的 ParentPath 组键是稠密父目录行号，组数远小于候选数；上面的直出路径
       省掉紧凑表和第二遍成员扫描。其他多聚合仍走下面的通用紧凑实现。 */
    if (聚合_路径父键直出(c)) return true;
    auto& 参数 = c.参数;
    auto& 环境 = c.环境;
    auto& 输出 = c.输出;
    const SQL::聚合计划& 计划 = c.计划;
    const std::size_t 候选数量 = c.候选数量;
    const std::size_t 块大小 = c.块大小;
    const std::size_t 块数 = c.块数;
    auto& 紧凑块 = c.紧凑块;
    const bool 键槽界模式 = c.键槽界模式;
    const std::int64_t 无效分组键 = c.无效分组键;
    const bool 按分组键文本排序 = c.按分组键文本排序;
    auto 取候选ID = [&](std::size_t 序) -> std::int32_t { return c.取候选ID(序); };
    // 多聚合紧凑表：COUNT/SUM/AVG/MIN/MAX 最多 4 个，4.7M 唯一键不再各建
    // 一个含 vector/字符串的完整分组项，也不为每组分配 N 个累加器 vector。
    struct 多视图 {
        std::int64_t 键 = 0;
        std::uint32_t 组号 = 0;  // D-232：存稠密组下标（指针会随组数组增长悬垂）
    };
    const std::size_t 槽数 = 环境.名字池->成员数();
    计数表<紧凑多计数组> 计数表(槽数, 键槽界模式);  // D-236：槽界键直索引、数值键哈希稠密
    std::vector<std::int64_t> 已用键;
    const std::size_t 键预留上限 =
        计划.分组.size() == 1 && 计划.分组[0].列 == SQL::列类型::文件类型 ? 256 : 槽数;
    已用键.reserve(std::min<std::size_t>(候选数量, 键预留上限));
    const std::size_t 聚合数 = 参数.m_SQL聚合.聚合.size();
    std::int32_t 下次序 = 0;
    bool 有数值聚合 = false;
    for (const SQL::聚合项 &项 : 参数.m_SQL聚合.聚合) {
        if (项.函数 != SQL::聚合函数::计数) 有数值聚合 = true;
    }
    SQL::数据库行取值 &紧凑行 = 取SQL线程行(环境);
    /* 通用紧凑多聚合里的 ParentPath 组：父键仍在建组时顺手取，宿主才能走
       按父组 ID 的树快路径（过滤 @路径 就是这条带投影的通用分支）。 */
    auto 填父组键 = [&](SQL::SQL聚合分组项 &组) {
        if (计划.分组.size() == 1 && 计划.分组[0].列 == SQL::列类型::父路径 &&
            组.分组键整数 >= 0 && 组.分组键整数 <= 2147483647LL) {
            组.父组键整数 = 紧凑行.取父目录行号(
                static_cast<std::int32_t>(组.分组键整数));
        }
    };
    for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        const auto &紧凑 = 紧凑块[块号];
        for (std::size_t i = 起; i < 止; ++i) {
            if ((i & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) return false;
            const std::int64_t 键 = 紧凑.整数键[i - 起];
            if (键 == 无效分组键 || (键槽界模式 && (键 < 0 || static_cast<std::size_t>(键) >= 槽数))) continue;
            const auto 组号 = 计数表.组下标(static_cast<std::size_t>(键));
            紧凑多计数组 &组 = 计数表.组表()[组号.first];
            const bool 新组 = 组号.second;
            if (新组) {
                组.首成员ID = 取候选ID(i);
                组.计数 = 1;
                组.首次序 = 下次序++;
                组.聚合数 = static_cast<std::int32_t>(聚合数);
                for (std::size_t a = 0; a < 聚合数; ++a) 组.聚合[a].计数 = 1;
                已用键.push_back(键);
            } else {
                ++组.计数;
                for (std::size_t a = 0; a < 聚合数; ++a) ++组.聚合[a].计数;
            }
            if (有数值聚合) {
                const std::int32_t ID = 取候选ID(i);
                紧凑行.置ID(ID);
            }
            for (std::size_t a = 0; a < 聚合数; ++a) {
                const SQL::聚合项 &项 = 参数.m_SQL聚合.聚合[a];
                if (项.函数 == SQL::聚合函数::计数) continue;
                const std::int64_t 值 = 紧凑行.取整数(项.目标列);
                // 时间列 取整数 返原始 1601 秒，与通用累加器同域（同上）。
                紧凑聚合状态 &状态 = 组.聚合[a];
                if (新组) {
                    状态.值 = 值;
                    状态.有值 = true;
                } else {
                    switch (项.函数) {
                        case SQL::聚合函数::求和:
                        case SQL::聚合函数::平均:
                            状态.值 += 值;
                            break;
                        case SQL::聚合函数::最小:
                            if (!状态.有值 || 值 < 状态.值) 状态.值 = 值;
                            break;
                        case SQL::聚合函数::最大:
                            if (!状态.有值 || 值 > 状态.值) 状态.值 = 值;
                            break;
                        default:
                            break;
                    }
                }
            }
        }
    }
    auto 取多值 = [&](const 紧凑多计数组 &组, std::size_t 聚合号) -> std::int64_t {
        const 紧凑聚合状态 &状态 = 组.聚合[聚合号];
        switch (参数.m_SQL聚合.聚合[聚合号].函数) {
            case SQL::聚合函数::计数: return 状态.计数;
            case SQL::聚合函数::求和: return 状态.值;
            case SQL::聚合函数::最小: return 状态.有值 ? 状态.值 : 0;
            case SQL::聚合函数::最大: return 状态.有值 ? 状态.值 : 0;
            case SQL::聚合函数::平均:
                return 状态.计数 > 0 ? 状态.值 / 状态.计数 : 0;
            default: return 0;
        }
    };
    auto 取聚合号 = [&](const SQL::排序项 &键) -> std::size_t {
        if (键.聚合索引 >= 0 &&
            static_cast<std::size_t>(键.聚合索引) < 参数.m_SQL聚合.聚合.size()) {
            return static_cast<std::size_t>(键.聚合索引);
        }
        for (std::size_t a = 0; a < 聚合数; ++a) {
            const SQL::聚合项 &项 = 参数.m_SQL聚合.聚合[a];
            if (项.函数 != 键.聚合) continue;
            if (项.目标为星号 != 键.聚合目标为星号) continue;
            if (!键.聚合目标为星号 && 项.目标列 != 键.聚合目标列) continue;
            if (项.是否DISTINCT != 键.聚合是否DISTINCT) continue;
            if (项.过滤条件 != nullptr) continue;
            return a;
        }
        return 0;
    };
    const std::size_t 偏移 = static_cast<std::size_t>(std::max<std::int64_t>(参数.m_SQL计划.偏移数量, 0));
    // D-236：无 LIMIT（限制数量=-1）时 K=全部组（同紧凑计数路径守卫）。旧实现
    // 数量=max(限制数量,0)=0 → K=min(组数,偏移)=0 → 空输出，违背"无 LIMIT 全量物化"承诺。
    std::size_t K = 已用键.size();
    if (参数.m_SQL计划.限制数量 >= 0) {
        K = std::min<std::size_t>(K, 偏移 + static_cast<std::size_t>(参数.m_SQL计划.限制数量));
    }
    if (K == 0) return true;
    /* 无 LIMIT（K=全部组）时不要 多视图 与 入选 unordered_map：组表按下标顺序增长，
       已用键也按下标顺序追加，输出组数组与稠密组表一一对应。可直接把行成员按
       计数表组下标追加到输出组，省掉 58 万组两份视图/哈希表（路径树查询正是此路径）。 */
    if (K == 已用键.size() && 参数.m_SQL计划.排序.empty()) {
        输出.分组数组.reserve(K);
        const bool 路径无投影 = c.参数.m_SQL聚合.紧凑无投影 && 计划.分组[0].列 == SQL::列类型::父路径;
        for (std::int64_t 键 : 已用键) {
            const std::size_t 组号 = 计数表.组下标(static_cast<std::size_t>(键)).first;
            const 紧凑多计数组 &组数据 = 计数表.组表()[组号];
            SQL::SQL聚合分组项 组;
            组.分组键整数 = 键;
            填父组键(组);
            组.计数 = 组数据.计数;
            for (std::size_t a = 0; a < 聚合数; ++a) {
                const 紧凑聚合状态 &状态 = 组数据.聚合[a];
                const std::int64_t 值 = 取多值(组数据, a);
                /* 路径树无投影只读 count/sum/min/max（组结构尾部），不需要每组再挂
                   一条 3 值聚合数组；省 58 万次小 vector 分配与堆对象。 */
                if (!路径无投影) 组.聚合值数组.push_back(值);
                switch (参数.m_SQL聚合.聚合[a].函数) {
                    case SQL::聚合函数::计数: 组.计数 = 状态.计数; break;
                    case SQL::聚合函数::求和: 组.求和值 = 值; break;
                    case SQL::聚合函数::最小: if (状态.有值) 组.最小值 = 值; break;
                    case SQL::聚合函数::最大: if (状态.有值) 组.最大值 = 值; break;
                    default: break;
                }
            }
            输出.分组数组.push_back(std::move(组));
        }
        for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
            const std::size_t 起 = 块号 * 块大小;
            const std::size_t 止 = std::min(起 + 块大小, 候选数量);
            const auto &紧凑 = 紧凑块[块号];
            for (std::size_t i = 起; i < 止; ++i) {
                const std::int64_t 键 = 紧凑.整数键[i - 起];
                if (键 == 无效分组键 || (键槽界模式 && (键 < 0 || static_cast<std::size_t>(键) >= 槽数)))
                    continue;
                const std::size_t 组号 = 计数表.组下标(static_cast<std::size_t>(键)).first;
                输出.分组数组[组号].组添加成员(取候选ID(i));
            }
        }
        const SQL::分组项 &项 = 计划.分组[0];
        SQL::数据库行取值 &行 = 取SQL线程行(环境);
        for (SQL::SQL聚合分组项 &组 : 输出.分组数组)
            组.分组键文本 = 行.取整数分组键文本(组.分组键整数, 项.列, c.参数.m_SQL聚合.紧凑无投影);
        return true;
    }
    std::vector<多视图> 视图;
    视图.reserve(已用键.size());
    for (std::int64_t 键 : 已用键) {
        视图.push_back(多视图{static_cast<std::int64_t>(键),
                              计数表.组下标(static_cast<std::size_t>(键)).first});
    }
    std::vector<std::int32_t> 键名次;
    if (按分组键文本排序) {
        键名次.assign(槽数, -1);
        环境.名字池->构建名次表(键名次);  // D-232：非变异名次表
    }
    SQL::数据库行取值 &行 = 取SQL线程行(环境);
    auto 比较 = [&](const 多视图 &甲, const 多视图 &乙) {
        for (const SQL::排序项 &键 : 参数.m_SQL计划.排序) {
            int 比较值 = 0;
            if (!键.按聚合值 && 按分组键文本排序) {
                const std::int32_t 甲名次 = 键名次[static_cast<std::size_t>(甲.键)];
                const std::int32_t 乙名次 = 键名次[static_cast<std::size_t>(乙.键)];
                if (甲名次 < 乙名次) 比较值 = -1;
                else if (甲名次 > 乙名次) 比较值 = 1;
            } else if (!键.按聚合值 && 计划.分组.size() == 1 &&
                       计划.分组[0].列 == SQL::列类型::文件类型) {
                const std::string 甲文本 =
                    行.取整数分组键文本(甲.键, SQL::列类型::文件类型, false);
                const std::string 乙文本 =
                    行.取整数分组键文本(乙.键, SQL::列类型::文件类型, false);
                if (甲文本 < 乙文本) 比较值 = -1;
                else if (甲文本 > 乙文本) 比较值 = 1;
            } else if (键.按聚合值) {
                const std::size_t a = 取聚合号(键);
                const std::int64_t 甲值 = 取多值(计数表.组表()[甲.组号], a);
                const std::int64_t 乙值 = 取多值(计数表.组表()[乙.组号], a);
                if (甲值 < 乙值) 比较值 = -1;
                else if (甲值 > 乙值) 比较值 = 1;
            } else {
                if (甲.键 < 乙.键) 比较值 = -1;
                else if (甲.键 > 乙.键) 比较值 = 1;
            }
            if (比较值 != 0) return 键.升序 ? 比较值 < 0 : 比较值 > 0;
        }
        return 计数表.组表()[甲.组号].首次序 < 计数表.组表()[乙.组号].首次序;
    };
    if (K < 视图.size()) {
        std::partial_sort(视图.begin(), 视图.begin() + K, 视图.end(), 比较);
        视图.resize(K);
    } else if (!参数.m_SQL计划.排序.empty() && 视图.size() > 1) {
        // LIMIT >= 组数时 partial_sort 不排序，必须补全排序保证 ORDER BY 语义。
        std::sort(视图.begin(), 视图.end(), 比较);
    }
    输出.分组数组.reserve(K);
    for (const 多视图 &项 : 视图) {
        const 紧凑多计数组 &组数据 = 计数表.组表()[项.组号];
        SQL::SQL聚合分组项 组;
        组.分组键整数 = 项.键;
        填父组键(组);
        组.计数 = 组数据.计数;
        for (std::size_t a = 0; a < 聚合数; ++a) {
            const 紧凑聚合状态 &状态 = 组数据.聚合[a];
            const std::int64_t 值 = 取多值(组数据, a);
            组.聚合值数组.push_back(值);
            switch (参数.m_SQL聚合.聚合[a].函数) {
                case SQL::聚合函数::计数: 组.计数 = 状态.计数; break;
                case SQL::聚合函数::求和: 组.求和值 = 值; break;
                case SQL::聚合函数::最小: if (状态.有值) 组.最小值 = 值; break;
                case SQL::聚合函数::最大: if (状态.有值) 组.最大值 = 值; break;
                default: break;
            }
        }
        输出.分组数组.push_back(std::move(组));
    }
    std::unordered_map<std::int64_t, std::size_t> 入选;
    入选.reserve(K);
    for (std::size_t i = 0; i < 输出.分组数组.size(); ++i) {
        入选.emplace(输出.分组数组[i].分组键整数, i);
    }
    for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        const auto &紧凑 = 紧凑块[块号];
        for (std::size_t i = 起; i < 止; ++i) {
            const std::int64_t 键 = 紧凑.整数键[i - 起];
            if (键 == 无效分组键 || (键槽界模式 && (键 < 0 || static_cast<std::size_t>(键) >= 槽数))) continue;
            auto it = 入选.find(键);
            if (it != 入选.end()) {
                输出.分组数组[it->second].组添加成员(取候选ID(i));
            }
        }
    }
    const SQL::分组项 &项 = 计划.分组[0];
    for (SQL::SQL聚合分组项 &组 : 输出.分组数组) {
        组.分组键文本 = 行.取整数分组键文本(组.分组键整数, 项.列, c.参数.m_SQL聚合.紧凑无投影);
    }
    return true;

}

}  // namespace 迅捷搜::查询
