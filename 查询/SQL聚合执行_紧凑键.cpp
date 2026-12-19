// 查询/SQL聚合执行_紧凑键.cpp
// 紧凑纯键路径与紧凑单键路径：单列键直索引/哈希，键域有界时走稠密表。
#include "SQL聚合执行.h"
#include "SQL聚合执行内部.h"

#include "SQL执行公共.h"
#include "文件名搜索.h"  // 任务检查间隔

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {
bool 聚合_紧凑纯键(聚合执行上下文& c) {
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
    auto 取候选ID = [&](std::size_t 序) -> std::int32_t { return c.取候选ID(序); };
    // 纯分组键排序：GROUP BY FName ORDER BY FName，不必为 4.7M 个唯一 FName
    // 建完整分组项；名字池的排序序列就是 FName 的文本序，按名次取前 K 组即可。
    const std::size_t 槽数 = 环境.名字池->成员数();
    // D-232：稀疏两级计数表替代按槽数整表定容（4.7M 槽 × 48B = 230MB 瞬时 →
    // 只为触碰键分配；视图存组下标而非指针，组数组增长不悬垂）。
    计数表<紧凑计数组> 计数表(槽数, true);  // D-236：纯键模式恒槽界（文件名）
    std::vector<std::int64_t> 已用键;
    已用键.reserve(std::min<std::size_t>(候选数量, 槽数));
    std::int32_t 下次序 = 0;
    for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
        if ((块号 & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) return false;
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        const auto &紧凑 = 紧凑块[块号];
        for (std::size_t i = 起; i < 止; ++i) {
            const std::int64_t 键 = 紧凑.整数键[i - 起];
            if (键 == 无效分组键 || (键槽界模式 && (键 < 0 || static_cast<std::size_t>(键) >= 槽数))) continue;
            const auto 组号 = 计数表.组下标(static_cast<std::size_t>(键));
            紧凑计数组 &组 = 计数表.组表()[组号.first];
            if (组号.second) {
                组.首成员ID = 取候选ID(i);
                组.首次序 = 下次序++;
                已用键.push_back(键);
            }
            组.计数 += 1;
        }
    }
    if (已用键.empty()) return true;
    std::vector<std::int32_t> 名次(槽数, -1);
    环境.名字池->构建名次表(名次);  // D-232：非变异名次表（读路径不触发共享序列归并）
    struct 纯键视图 {
        std::int64_t 键 = 0;
        std::uint32_t 组号 = 0;
    };
    std::vector<纯键视图> 视图;
    视图.reserve(已用键.size());
    for (std::int64_t 键 : 已用键) {
        视图.push_back({static_cast<std::int64_t>(键),
                        计数表.组下标(static_cast<std::size_t>(键)).first});
    }
    const bool 升序 = 参数.m_SQL计划.排序.front().升序;
    auto 比较 = [&](const 纯键视图 &甲, const 纯键视图 &乙) {
        const std::int32_t 甲名次 = 名次[static_cast<std::size_t>(甲.键)];
        const std::int32_t 乙名次 = 名次[static_cast<std::size_t>(乙.键)];
        if (甲名次 != 乙名次) return 升序 ? 甲名次 < 乙名次 : 甲名次 > 乙名次;
        return 计数表.组表()[甲.组号].首次序 < 计数表.组表()[乙.组号].首次序;
    };
    const std::size_t 偏移 = static_cast<std::size_t>(
        std::max<std::int64_t>(参数.m_SQL计划.偏移数量, 0));
    const std::size_t K = std::min(
        视图.size(),
        偏移 + static_cast<std::size_t>(参数.m_SQL计划.限制数量));
    if (K < 视图.size()) {
        std::partial_sort(视图.begin(), 视图.begin() + K, 视图.end(), 比较);
        视图.resize(K);
    } else if (视图.size() > 1) {
        // LIMIT >= 组数时 partial_sort 的 middle==end 不会排序；这里补全排序，
        // 否则 ORDER BY 被忽略、输出退化成首次出现顺序。
        std::sort(视图.begin(), 视图.end(), 比较);
    }
    输出.分组数组.reserve(K);
    for (const 纯键视图 &项 : 视图) {
        SQL::SQL聚合分组项 组;
        组.分组键整数 = 项.键;
        组.计数 = 计数表.组表()[项.组号].计数;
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
            if (it != 入选.end()) 输出.分组数组[it->second].组添加成员(取候选ID(i));
        }
    }
    const SQL::分组项 &项 = 计划.分组[0];
    SQL::数据库行取值 &行 = 取SQL线程行(环境);
    for (SQL::SQL聚合分组项 &组 : 输出.分组数组) {
        组.分组键文本 = 行.取整数分组键文本(组.分组键整数, 项.列, c.参数.m_SQL聚合.紧凑无投影);
    }
    return true;

}

bool 聚合_紧凑单键(聚合执行上下文& c) {
    auto& 参数 = c.参数;
    auto& 环境 = c.环境;
    auto& 输出 = c.输出;
    const std::size_t 候选数量 = c.候选数量;
    const std::size_t 块大小 = c.块大小;
    const std::size_t 块数 = c.块数;
    auto& 紧凑块 = c.紧凑块;
    auto& 整数键表 = c.整数键表;
    auto& 视图键表 = c.视图键表;
    auto 组累加器 = c.组累加器;
    auto& 行 = c.行;
    const bool 整数键模式 = c.整数键模式;
    const bool 键槽界模式 = c.键槽界模式;
    const std::int64_t 无效分组键 = c.无效分组键;
    const std::size_t 允许组数 = c.允许组数;
    auto 取候选ID = [&](std::size_t 序) -> std::int32_t { return c.取候选ID(序); };
    auto 新建组 = [&](const 分组键结果& 键, std::int32_t ID) -> std::size_t {
        return 聚合_新建组(c, 键, ID);
    };
    for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        const auto &紧凑 = 紧凑块[块号];
        for (std::size_t i = 起; i < 止; ++i) {
            if ((i & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) return false;
            const std::int32_t ID = 取候选ID(i);
            std::size_t 组下标;
            分组键结果 临时键;
            临时键.有效 = true;
            if (整数键模式) {
                const std::int64_t 键 = 紧凑.整数键[i - 起];
                // 槽界键（名槽/行 ID）必须非负；数值键的负值是合法分组键（D-237 实测：
                // 无条件丢负键会比旧实现少 266 行，GROUP BY size 的 -1 组整组消失）
                if (键 == 无效分组键 || (键槽界模式 && 键 < 0)) continue;
                临时键.整数键 = 键;
                auto it = 整数键表.find(键);
                if (it == 整数键表.end()) {
                    if (输出.分组数组.size() >= 允许组数) continue;
                    组下标 = 新建组(临时键, ID);
                    整数键表.emplace(键, 组下标);
                } else {
                    组下标 = it->second;
                }
            } else {
                const std::string_view 键 = 紧凑.文本键[i - 起];
                if (键.empty()) continue;
                临时键.文本视图 = 键;
                临时键.有文本视图 = true;
                auto it = 视图键表.find(键);
                if (it == 视图键表.end()) {
                    if (输出.分组数组.size() >= 允许组数) continue;
                    组下标 = 新建组(临时键, ID);
                    视图键表.emplace(键, 组下标);
                } else {
                    组下标 = it->second;
                }
            }
            SQL::SQL聚合分组项 &组 = 输出.分组数组[组下标];
            组.计数 += 1;
            组.组添加成员(ID);
            行.置ID(ID);
            // 旧源 SQL查询:3643-3647：DISTINCT 聚合仅"新值真插入"时才 组统计并入
            //（条目总数=去重数，不是成员数）。先跑累加器拿"是否计入"，再并入组统计。
            bool 计入组统计 = true;
            if (组累加器 != nullptr && 组下标 < 组累加器->size()) {
                for (SQL::聚合累加器 &累加 : (*组累加器)[组下标]) {
                    if (!累加.添加(行)) 计入组统计 = false;
                }
            }
            if (!输出.延迟组统计 && 计入组统计 && !c.参数.m_SQL聚合.紧凑聚合输出) {
                组.组统计并入(行.取布尔(SQL::列类型::是否为目录), 行.取整数(SQL::列类型::文件大小), true,
                             行.取时间秒(SQL::列类型::修改时间), true,
                             行.取时间秒(SQL::列类型::创建时间), true,
                             行.取时间秒(SQL::列类型::访问时间), true,
                             static_cast<std::int32_t>(行.取整数(SQL::列类型::文件评分)), true,
                             static_cast<std::int32_t>(行.取整数(SQL::列类型::文件属性)), true, ID);
            }
        }
    }

    return true;
}

}  // namespace 迅捷搜::查询
