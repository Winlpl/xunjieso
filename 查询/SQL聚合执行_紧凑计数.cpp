// 查询/SQL聚合执行_紧凑计数.cpp
// 紧凑计数路径：单列键 + 纯 COUNT(*) + ORDER BY + LIMIT，先用轻量计数表收组，
// 排完前 K 组后再补成员与组统计。
#include "SQL聚合执行.h"
#include "SQL聚合执行内部.h"

#include "SQL执行公共.h"
#include "文件名搜索.h"  // 任务检查间隔

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {
bool 聚合_紧凑计数(聚合执行上下文& c) {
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
    SQL::比较运算 计数HAVING运算 = SQL::比较运算::等于;
    std::int64_t 计数HAVING值 = 0;
    bool 有计数HAVING = false;
    if (计划.HAVING != nullptr) {
        int 计数索引 = -1;
        有计数HAVING = 单一计数HAVING(计划, 计数HAVING运算, 计数HAVING值, 计数索引);
    }
    auto 满足计数HAVING = [&](std::int64_t 值) {
        switch (计数HAVING运算) {
            case SQL::比较运算::等于: return 值 == 计数HAVING值;
            case SQL::比较运算::不等于: return 值 != 计数HAVING值;
            case SQL::比较运算::小于: return 值 < 计数HAVING值;
            case SQL::比较运算::小于等于: return 值 <= 计数HAVING值;
            case SQL::比较运算::大于: return 值 > 计数HAVING值;
            case SQL::比较运算::大于等于: return 值 >= 计数HAVING值;
            default: return false;
        }
    };
    // 紧凑计数：4.7M 个唯一 FName 不再各建一个 450B 的分组对象。
    // 先用 map 只记 首成员/计数/首次序，排完前 offset+limit 组后再物化。
    struct 计数视图 {
        std::int64_t 键 = 0;
        std::uint32_t 组号 = 0;  // D-232：存稠密组下标（组数组增长会搬移，指针会悬垂）
    };
    // D-232：稀疏两级计数表替代按槽数整表定容（230MB 瞬时 → 只为触碰键分配）。
    const std::size_t 槽数 = 环境.名字池->成员数();
    计数表<紧凑计数组> 计数表(槽数, 键槽界模式);  // D-236：槽界键直索引、数值键哈希稠密
    std::vector<std::int64_t> 已用键;
    const std::size_t 键预留上限 =
        计划.分组.size() == 1 && 计划.分组[0].列 == SQL::列类型::文件类型 ? 256 : 槽数;
    已用键.reserve(std::min<std::size_t>(候选数量, 键预留上限));
    std::int32_t 下次序 = 0;
    const SQL::聚合项 &紧凑聚合 = 参数.m_SQL聚合.聚合[0];
    const bool 需数值 = 紧凑聚合.函数 != SQL::聚合函数::计数;
    SQL::数据库行取值 &紧凑行 = 取SQL线程行(环境);
    for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        const auto &紧凑 = 紧凑块[块号];
        for (std::size_t i = 起; i < 止; ++i) {
            if ((i & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) return false;
            const std::int64_t 键 = 紧凑.整数键[i - 起];
            if (键 == 无效分组键 || (键槽界模式 && (键 < 0 || static_cast<std::size_t>(键) >= 槽数))) continue;
            const auto 组号 = 计数表.组下标(static_cast<std::size_t>(键));
            紧凑计数组 &组 = 计数表.组表()[组号.first];
            const bool 新组 = 组号.second;
            if (新组) {
                组.首成员ID = 取候选ID(i);
                组.计数 = 1;
                组.首次序 = 下次序++;
                已用键.push_back(键);
            } else {
                ++组.计数;
            }
            if (需数值) {
                const std::int32_t ID = 取候选ID(i);
                紧凑行.置ID(ID);
                const std::int64_t 值 = 紧凑行.取整数(紧凑聚合.目标列);
                // 时间列 取整数 返原始 1601 秒，与通用累加器(聚合.cpp 取整数)同域；
                // 旧实现 取时间秒(1970) 致紧凑/通用两路 SUM/MIN/MAX/AVG 恒差 11644473600。
                if (新组) {
                    组.整数和 = 值;
                    组.最小值 = 值;
                    组.最大值 = 值;
                    组.有值 = true;
                } else {
                    switch (紧凑聚合.函数) {
                        case SQL::聚合函数::求和:
                        case SQL::聚合函数::平均:
                            组.整数和 += 值;
                            break;
                        case SQL::聚合函数::最小:
                            if (!组.有值 || 值 < 组.最小值) 组.最小值 = 值;
                            break;
                        case SQL::聚合函数::最大:
                            if (!组.有值 || 值 > 组.最大值) 组.最大值 = 值;
                            break;
                        default:
                            break;
                    }
                }
            }
        }
    }
    auto 取紧凑值 = [&](const 紧凑计数组 &组) -> std::int64_t {
        switch (紧凑聚合.函数) {
            case SQL::聚合函数::计数: return 组.计数;
            case SQL::聚合函数::求和: return 组.整数和;
            case SQL::聚合函数::最小: return 组.有值 ? 组.最小值 : 0;
            case SQL::聚合函数::最大: return 组.有值 ? 组.最大值 : 0;
            case SQL::聚合函数::平均:
                return 组.计数 > 0 ? 组.整数和 / 组.计数 : 0;
            default: return 0;
        }
    };
    const std::size_t 偏移 = static_cast<std::size_t>(std::max<std::int64_t>(参数.m_SQL计划.偏移数量, 0));
    std::vector<计数视图> 视图;
    视图.reserve(已用键.size());
    for (std::int64_t 键 : 已用键) {
        const std::uint32_t 组号 = 计数表.组下标(static_cast<std::size_t>(键)).first;
        if (有计数HAVING && !满足计数HAVING(计数表.组表()[组号].计数)) {
            continue;
        }
        视图.push_back(计数视图{static_cast<std::int64_t>(键), 组号});
    }
    输出.已应用HAVING = 参数.m_SQL聚合.HAVING != nullptr;
    std::size_t K = 视图.size();
    if (参数.m_SQL计划.限制数量 >= 0) {
        K = std::min<std::size_t>(K, 偏移 + static_cast<std::size_t>(参数.m_SQL计划.限制数量));
    }
    if (K == 0) return true;
    std::vector<std::int32_t> 键名次;
    if (按分组键文本排序) {
        键名次.assign(槽数, -1);
        环境.名字池->构建名次表(键名次);  // D-232：非变异名次表
    }
    SQL::数据库行取值 &行 = 取SQL线程行(环境);
    auto 比较 = [&](const 计数视图 &甲, const 计数视图 &乙) {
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
                const std::int64_t 甲值 = 取紧凑值(计数表.组表()[甲.组号]);
                const std::int64_t 乙值 = 取紧凑值(计数表.组表()[乙.组号]);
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
        // HAVING 且无 LIMIT 时会保留全部命中组；K==size 时 partial_sort 不会排序，
        // 这里补一次全排序，保证 ORDER BY 语义。
        std::sort(视图.begin(), 视图.end(), 比较);
    }
    输出.分组数组.reserve(K);
    for (const 计数视图 &项 : 视图) {
        const 紧凑计数组 &组数据 = 计数表.组表()[项.组号];
        SQL::SQL聚合分组项 组;
        组.分组键整数 = 项.键;
        组.计数 = 组数据.计数;
        组.求和值 = 组数据.整数和;
        组.最小值 = 组数据.有值 ? 组数据.最小值 : 0;
        组.最大值 = 组数据.有值 ? 组数据.最大值 : 0;
        组.聚合值数组.push_back(取紧凑值(组数据));
        输出.分组数组.push_back(std::move(组));
    }
    // 只为入选组补成员 ID；普通列输出需要按组成员逐行取值，因此保留完整成员表。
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
    // 整数键的展示文本：只为最终 K 组取名字池文本。
    const SQL::分组项 &项 = 计划.分组[0];
    for (SQL::SQL聚合分组项 &组 : 输出.分组数组) {
        组.分组键文本 = 行.取整数分组键文本(组.分组键整数, 项.列, c.参数.m_SQL聚合.紧凑无投影);
    }
    return true;

}

}  // namespace 迅捷搜::查询
