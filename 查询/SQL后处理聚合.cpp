// 查询/SQL后处理聚合.cpp
// 聚合路径后处理：HAVING → 分组排序 → 聚合输出字段 → LIMIT/OFFSET。
// 非聚合路径（ORDER BY / DISTINCT / 分页 / 填列）仍在 SQL后处理.cpp。
#include "SQL后处理.h"

#include "SQL执行公共.h"
#include "SQL聚合执行.h"
#include "../SQL/数据库行取值.h"
#include "../SQL/谓词.h"
#include "../索引/文件路径索引.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"
#include "../工具/时间戳.h"
#include "../结果/搜索结果集.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../筛选器/文件筛选器.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <type_traits>
#include <limits>
#include <queue>
#include <unordered_map>
#include <string>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::查询 {
namespace {
struct 组排序键缓存 {
    bool 按聚合值 = false;
    bool 按聚合文本 = false;
    bool 文本键 = false;
    bool 浮点键 = false;
    std::vector<double> 浮点值;
    std::vector<std::int64_t> 整数值;
    std::vector<std::string_view> 文本值;
    std::vector<std::string> 聚合文本值;
};

template <typename T>
bool 解析数值文本(std::string_view 文本, T &值) {
    if (文本.empty()) return false;
    if constexpr (std::is_floating_point_v<T>) {
        // Apple libc++ 的 from_chars 尚不支持浮点；strtod 校验整串消费完毕。
        const std::string 副本(文本);
        char* 末尾 = nullptr;
        const double 解析值 = std::strtod(副本.c_str(), &末尾);
        if (末尾 != 副本.c_str() + 副本.size()) return false;
        值 = static_cast<T>(解析值);
        return true;
    } else {
        const auto 结果 = std::from_chars(文本.data(), 文本.data() + 文本.size(), 值);
        return 结果.ec == std::errc() && 结果.ptr == 文本.data() + 文本.size();
    }
}

bool 聚合项为文本(const SQL::聚合项 &项) {
    return !项.目标为星号 && SQL::是否文本列(项.目标列) &&
           (项.函数 == SQL::聚合函数::最小 || 项.函数 == SQL::聚合函数::最大 ||
            项.函数 == SQL::聚合函数::最大长度文件 ||
            项.函数 == SQL::聚合函数::最小长度文件);
}
}  // namespace

bool SQL后处理聚合(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                   std::vector<std::int32_t> &返回ID数组,
                   std::vector<std::vector<SQL::聚合累加器>> *组累加器) {
    const SQL::SQL查询计划 &计划 = 参数.m_SQL计划;
    const bool 省略聚合累加器 = 可省略聚合累加器(参数.m_SQL聚合);
    // P2-37：单聚合 COUNT(DISTINCT) 每组只输出 1 行（旧源 vpkg_SQL查询.cpp:3406-3436
    // 的 DISTINCT 分支只累加去重计数，不 push 成员 ID）。
    const bool 单计数DISTINCT =
        参数.m_SQL聚合.聚合.size() == 1 &&
        参数.m_SQL聚合.聚合[0].函数 == SQL::聚合函数::计数 &&
        参数.m_SQL聚合.聚合[0].是否DISTINCT;
    // ── 聚合路径：HAVING → 排序 → 填聚合输出 → LIMIT/OFFSET ──
    // HAVING（复用 WHERE 谓词树；聚合叶子从组累加器取值）
    if (参数.m_SQL聚合.HAVING != nullptr && !输出表.已应用HAVING && 组累加器 != nullptr) {
        std::vector<SQL::SQL聚合分组项> 保留;
        std::vector<std::vector<SQL::聚合累加器>> 保留累加;
        SQL::数据库行取值 &行 = 取SQL线程行(环境);
        for (std::size_t i = 0; i < 输出表.分组数组.size() && i < 组累加器->size(); ++i) {
            const auto &累加组 = (*组累加器)[i];
            const SQL::SQL聚合分组项 &组 = 输出表.分组数组[i];
            行.置ID(组.组成员数() > 0 ? 组.组成员ID(0) : -1);
            if (SQL::求值(*参数.m_SQL聚合.HAVING, 行, &累加组)) {
                保留.push_back(std::move(输出表.分组数组[i]));
                保留累加.push_back(std::move((*组累加器)[i]));
            }
        }
        输出表.分组数组.swap(保留);
        组累加器->swap(保留累加);
    }
    // 省略 COUNT 累加器时组累加器为空；后续所有按组下标搬运/读取累加器的地方
    // 必须先确认它与分组数组等长，否则 LIMIT/ORDER BY 裁剪会越界。
    const bool 有组累加器 =
        组累加器 != nullptr && 组累加器->size() == 输出表.分组数组.size();
    /* 紧凑无投影 = 宿主路径树：它按树节点自己的名称/大小重排可见行，组接口
       不读 SQL 组顺序。ParentPath 单键分组可跳过 58 万组的 ORDER BY 排序与
       整组重排；带投影的路径过滤仍保留排序，普通 SQL/扁平分组也不走这里。 */
    const bool 路径紧凑跳过排序 =
        参数.m_SQL聚合.紧凑无投影 && 参数.m_SQL聚合.紧凑聚合输出 &&
        参数.m_SQL聚合.分组.size() == 1 &&
        参数.m_SQL聚合.分组[0].列 == SQL::列类型::父路径;
    if (!计划.排序.empty() && !路径紧凑跳过排序) {
        const std::vector<SQL::分组项> &分组 = 参数.m_SQL聚合.分组;
        std::vector<std::size_t> 序(输出表.分组数组.size());
        for (std::size_t i = 0; i < 序.size(); ++i) 序[i] = i;
        static const std::vector<SQL::聚合累加器> 空累加组;
        auto 取分组键文本 = [&](const SQL::SQL聚合分组项 &组, const SQL::排序项 &键) -> std::string_view {
            if (键.按分组键) {
                // D-342：ORDER BY DATE_TRUNC(单位,列) 绑到分组键 → 取该键的截断文本
                // （单列分组只有 分组键文本；多列分组才有 分组键文本数组）。
                if (键.分组键序号 < 组.分组键文本数组.size()) {
                    return 组.分组键文本数组[键.分组键序号];
                }
                return 组.键文本视图();
            }
            if (分组.size() > 1) {
                for (std::size_t 列号 = 0; 列号 < 分组.size(); ++列号) {
                    if (分组[列号].列 == 键.列) {
                        if (列号 < 组.分组键文本数组.size()) return 组.分组键文本数组[列号];
                        break;
                    }
                }
            }
            return 组.键文本视图();
        };
        // 排序键预提取：旧源 :984-1021 的同一思路。避免 comparator 每次比较都
        // 重新查组/算聚合值/拷贝文本（GROUP BY FName 百万组排序时这是主热点）。
        std::vector<组排序键缓存> 组键(计划.排序.size());
        for (std::size_t 键号 = 0; 键号 < 计划.排序.size(); ++键号) {
            const SQL::排序项 &键 = 计划.排序[键号];
            auto &缓存 = 组键[键号];
            缓存.按聚合值 = 键.按聚合值;
            std::size_t 匹配聚合 = 参数.m_SQL聚合.聚合.size();
            if (缓存.按聚合值) {
                for (std::size_t a = 0; a < 参数.m_SQL聚合.聚合.size(); ++a) {
                    const SQL::聚合项 &项 = 参数.m_SQL聚合.聚合[a];
                    if (项.函数 != 键.聚合) continue;
                    if (键.聚合目标为星号 ? 项.目标为星号
                                          : 项.目标列 == 键.聚合目标列) {
                        匹配聚合 = a;
                        break;
                    }
                }
                if (匹配聚合 < 参数.m_SQL聚合.聚合.size() &&
                    聚合项为文本(参数.m_SQL聚合.聚合[匹配聚合])) {
                    缓存.按聚合文本 = true;
                }
            }
            // D-342：ORDER BY DATE_TRUNC(...) 绑定分组键时按"分组键文本"比较（时间列本身
            // 不是文本列，不能落到 组.分组键整数 那条按 ID 比的分支）。
            SQL::列类型 键列 = 键.列;
            if (键.按分组键 && 键.分组键序号 < 分组.size()) {
                键列 = 分组[键.分组键序号].列;
            } else if (!键.按聚合值 && 键.函数 == SQL::标量函数::无 &&
                       分组.size() == 1 && 分组[0].函数 == SQL::分组函数::无 &&
                       分组[0].列 == 键.列) {
                键列 = 分组[0].列;
            }
            const bool 自定义数值键 =
                !键.按聚合值 && 键.函数 == SQL::标量函数::无 && SQL::是自定义列(键列) &&
                SQL::自定义列类型值(键列) != 1 /* 字段类型_字符串 */;
            缓存.文本键 = !键.按聚合值 &&
                          (键.按分组键 || SQL::是否文本列(键.列)) && !自定义数值键;
            缓存.浮点键 = 自定义数值键 && (SQL::自定义列类型值(键列) == 5 ||
                                           SQL::自定义列类型值(键列) == 6);
            const std::size_t 组数 = 输出表.分组数组.size();
            if (缓存.按聚合文本) {
                缓存.聚合文本值.resize(组数);
            } else if (缓存.按聚合值 || 缓存.浮点键) {
                缓存.浮点值.resize(组数);
            } else if (缓存.文本键) {
                缓存.文本值.resize(组数);
            } else {
                缓存.整数值.resize(组数);
            }
            for (std::size_t i = 0; i < 组数; ++i) {
                const SQL::SQL聚合分组项 &组 = 输出表.分组数组[i];
                if (缓存.按聚合文本) {
                    if (有组累加器 && i < 组累加器->size() &&
                        匹配聚合 < (*组累加器)[i].size()) {
                        缓存.聚合文本值[i] = (*组累加器)[i][匹配聚合].取文本值();
                    } else if (匹配聚合 < 组.聚合文本值数组.size() &&
                               组.聚合文本值数组[匹配聚合].有效) {
                        缓存.聚合文本值[i] = 组.聚合文本值数组[匹配聚合].值;
                    } else {
                        缓存.聚合文本值[i].clear();
                    }
                } else if (缓存.按聚合值) {
                    const auto &累加组 =
                        (有组累加器 && i < 组累加器->size()) ? (*组累加器)[i] : 空累加组;
                    缓存.浮点值[i] = 组聚合值(组, 累加组, 参数.m_SQL聚合, 键);
                } else if (缓存.文本键) {
                    缓存.文本值[i] = 取分组键文本(组, 键);
                } else if (缓存.浮点键) {
                    double 值 = 0.0;
                    解析数值文本(取分组键文本(组, 键), 值);
                    缓存.浮点值[i] = 值;
                } else if (自定义数值键) {
                    std::int64_t 值 = 0;
                    解析数值文本(取分组键文本(组, 键), 值);
                    缓存.整数值[i] = 值;
                } else {
                    缓存.整数值[i] = 组.分组键整数;
                }
            }
        }
        auto 比较组 = [&](std::size_t 甲, std::size_t 乙) {
            for (std::size_t 键号 = 0; 键号 < 计划.排序.size(); ++键号) {
                const SQL::排序项 &键 = 计划.排序[键号];
                const 组排序键缓存 &缓存 = 组键[键号];
                int 比较 = 0;
                if (缓存.按聚合文本) {
                    const int 文本比较 = 缓存.聚合文本值[甲].compare(缓存.聚合文本值[乙]);
                    if (文本比较 < 0) 比较 = -1;
                    else if (文本比较 > 0) 比较 = 1;
                } else if (缓存.按聚合值) {
                    if (缓存.浮点值[甲] < 缓存.浮点值[乙]) 比较 = -1;
                    else if (缓存.浮点值[甲] > 缓存.浮点值[乙]) 比较 = 1;
                } else if (缓存.浮点键) {
                    if (缓存.浮点值[甲] < 缓存.浮点值[乙]) 比较 = -1;
                    else if (缓存.浮点值[甲] > 缓存.浮点值[乙]) 比较 = 1;
                } else if (缓存.文本键) {
                    const int 文本比较 = 缓存.文本值[甲].compare(缓存.文本值[乙]);
                    if (文本比较 < 0) 比较 = -1;
                    else if (文本比较 > 0) 比较 = 1;
                } else {
                    if (缓存.整数值[甲] < 缓存.整数值[乙]) 比较 = -1;
                    else if (缓存.整数值[甲] > 缓存.整数值[乙]) 比较 = 1;
                }
                if (比较 != 0) return 键.升序 ? 比较 < 0 : 比较 > 0;
            }
            return 甲 < 乙;  // 稳定 tie-break，保持原候选顺序
        };
        // ORDER BY + LIMIT：只需前 offset+limit 组。用 partial_sort 把 O(N log N)
        // 的全量排序降为 O(N log K)，并只搬运这 K 组；无 LIMIT 时才全量稳定排序。
        const std::size_t 需要K =
            static_cast<std::size_t>(std::max<std::int64_t>(计划.偏移数量, 0)) +
            static_cast<std::size_t>(std::max<std::int64_t>(计划.限制数量, 0));
        const bool 只取前K组 = 计划.限制数量 >= 0 && 需要K < 序.size();
        if (只取前K组) {
            std::partial_sort(序.begin(), 序.begin() + 需要K, 序.end(), 比较组);
            序.resize(需要K);
        } else {
            /* 比较器最后按原下标 tie-break，已是全序；用 std::sort 不必付
               stable_sort 的额外临时缓冲/搬移成本，输出顺序与稳定排序一致。 */
            std::sort(序.begin(), 序.end(), 比较组);
        }
        std::vector<SQL::SQL聚合分组项> 重排;
        std::vector<std::vector<SQL::聚合累加器>> 重排累加;
        重排.reserve(序.size());   /* 58 万组逐次 push_back 会多次整块搬迁，先留足 */
        if (有组累加器) 重排累加.reserve(序.size());
        for (std::size_t i : 序) {
            重排.push_back(std::move(输出表.分组数组[i]));
            if (有组累加器) 重排累加.push_back(std::move((*组累加器)[i]));
        }
        输出表.分组数组.swap(重排);
        if (有组累加器) 组累加器->swap(重排累加);
    }
    // 返回ID数组 = 分组键整数（旧源 :1027-1033）
    返回ID数组.clear();
    返回ID数组.reserve(输出表.分组数组.size());
    for (const SQL::SQL聚合分组项 &组 : 输出表.分组数组) {
        返回ID数组.push_back(static_cast<std::int32_t>(组.分组键整数));
    }
    // 聚合版 LIMIT/OFFSET（旧源 :36-42）：先按组截断，再按剩余组逐成员填输出行，
    // 否则按组下标切字段数组会把组内多成员行切坏。
    if (计划.限制数量 >= 0 || 计划.偏移数量 > 0) {
        const std::size_t 偏移 = static_cast<std::size_t>(std::max<std::int64_t>(计划.偏移数量, 0));
        std::size_t 数量 = 输出表.分组数组.size();
        if (计划.限制数量 >= 0) 数量 = std::min<std::size_t>(数量, static_cast<std::size_t>(计划.限制数量));
        std::vector<std::size_t> 保留索引;
        for (std::size_t i = 偏移; i < 输出表.分组数组.size() && 保留索引.size() < 数量; ++i) {
            保留索引.push_back(i);
        }
        SQL::SQL输出列表 裁后;
        裁后.分组数组.reserve(保留索引.size());
        for (std::size_t i : 保留索引) 裁后.分组数组.push_back(std::move(输出表.分组数组[i]));
        输出表.分组数组.swap(裁后.分组数组);
        if (有组累加器) {
            std::vector<std::vector<SQL::聚合累加器>> 裁累加;
            for (std::size_t i : 保留索引) 裁累加.push_back(std::move((*组累加器)[i]));
            组累加器->swap(裁累加);
        }
        返回ID数组.clear();
        for (const SQL::SQL聚合分组项 &组 : 输出表.分组数组) {
            返回ID数组.push_back(static_cast<std::int32_t>(组.分组键整数));
        }
    }
    // 填聚合输出字段（旧源 :1034-1037）：按 SELECT 输出列顺序输出分组键/聚合值/普通列。
    // 宿主分组视图（紧凑聚合输出）只要每组一行：不把每个成员重复展开进列式字段数组。
    const bool 紧凑聚合输出 = 参数.m_SQL聚合.紧凑聚合输出;
    const std::vector<SQL::聚合输出列> &输出列 = 参数.m_SQL聚合.输出列;
    SQL::数据库行取值 后处理行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表, 环境.子链, 环境.筛选器, 环境.自定义字段);
    后处理行.置取消([&]() { return 执行已放弃(环境, 参数); });
    auto 添加一列 = [&](const SQL::聚合输出列 &定义) {
        std::string 显示名 = 定义.名称;
        if (显示名.empty() && SQL::是自定义列(定义.列) && 参数.m_自定义字段 != nullptr) {
            if (const auto *字段 = 参数.m_自定义字段->按代号找(SQL::自定义列代号(定义.列))) {
                显示名 = 字段->名称;
            }
        }
        const std::size_t 列 = 输出表.添加字段(显示名);
        if (SQL::是自定义列(定义.列) && 定义.种类 != SQL::聚合输出列种类::聚合) {
            输出表.字段类型[列] = SQL::自定义列类型值(定义.列);
        }
        const bool 浮点聚合 =
            定义.种类 == SQL::聚合输出列种类::聚合 &&
            定义.索引 < 参数.m_SQL聚合.聚合.size() &&
            !参数.m_SQL聚合.聚合[定义.索引].目标为星号 &&
            SQL::是否浮点列(参数.m_SQL聚合.聚合[定义.索引].目标列) &&
            参数.m_SQL聚合.聚合[定义.索引].函数 != SQL::聚合函数::计数;
        if (浮点聚合) 输出表.字段类型[列] = 6 /* DOUBLE */;
        std::size_t 预计行数 = 0;
        for (const SQL::SQL聚合分组项 &组 : 输出表.分组数组) {
            预计行数 += 紧凑聚合输出 || 单计数DISTINCT
                ? 1 : std::max<std::size_t>(组.组成员数(), 1);
        }
        输出表.字段值数组[列].reserve(预计行数);
        for (std::size_t g = 0; g < 输出表.分组数组.size(); ++g) {
            const SQL::SQL聚合分组项 &组 = 输出表.分组数组[g];
            const std::size_t 成员数 = 紧凑聚合输出 || 单计数DISTINCT
                ? 1 : std::max<std::size_t>(组.组成员数(), 1);
            if (定义.种类 == SQL::聚合输出列种类::分组键) {
                std::string 文本;
                if (参数.m_SQL聚合.分组.size() > 1 && 定义.索引 < 组.分组键文本数组.size()) {
                    文本 = 组.分组键文本数组[定义.索引];
                } else {
                    文本.assign(组.键文本视图());
                }
                // 旧源 后处理_填充聚合输出字段：组内每个成员各输出一行，
                // 分组键与聚合值在组内逐行重复（SQL 结果同时作为逐文件展示数据）。
                const bool 自定义空键 =
                    SQL::是自定义列(定义.列) &&
                    std::string_view(文本) == 自定义空分组键;
                std::int64_t 整数键值 = 组.分组键整数;
                double 浮点键值 = static_cast<double>(组.分组键整数);
                if (SQL::是自定义列(定义.列)) {
                    const std::int32_t 类型 = SQL::自定义列类型值(定义.列);
                    if (类型 == 5 || 类型 == 6) {
                        if (!解析数值文本(文本, 浮点键值)) 浮点键值 = 0.0;
                    } else if (类型 != 1) {
                        if (!解析数值文本(文本, 整数键值)) 整数键值 = 0;
                    }
                }
                for (std::size_t m = 0; m < 成员数; ++m) {
                    if (自定义空键) {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{SQL::SQL空值{}});
                    } else if (SQL::是自定义列(定义.列)) {
                        const std::int32_t 类型 = SQL::自定义列类型值(定义.列);
                        if (类型 == 1) {
                            输出表.字段值数组[列].push_back(SQL::SQL字段值{文本});
                        } else if (类型 == 5 || 类型 == 6) {
                            输出表.字段值数组[列].push_back(SQL::SQL字段值{浮点键值});
                        } else if (类型 == 3 || 类型 == 9) {
                            输出表.字段值数组[列].push_back(
                                SQL::SQL字段值{static_cast<std::int64_t>(整数键值)});
                        } else {
                            输出表.字段值数组[列].push_back(
                                SQL::SQL字段值{static_cast<std::int32_t>(整数键值)});
                        }
                    } else {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{文本});
                    }
                }
            } else if (定义.种类 == SQL::聚合输出列种类::聚合) {
                std::int64_t 值 = 0;
                double 浮点值 = 0.0;
                const SQL::聚合累加器 *文本累加 = nullptr;
                bool 聚合结果为空 = false;
                if (有组累加器 && g < 组累加器->size() && 定义.索引 < (*组累加器)[g].size()) {
                    const SQL::聚合累加器 &累加 = (*组累加器)[g][定义.索引];
                    const bool 非计数 = 定义.索引 < 参数.m_SQL聚合.聚合.size() &&
                                       !参数.m_SQL聚合.聚合[定义.索引].目标为星号 &&
                                       参数.m_SQL聚合.聚合[定义.索引].函数 != SQL::聚合函数::计数;
                    if (非计数 && 累加.取计数() == 0) {
                        聚合结果为空 = true;  // 自定义字段整组 NULL 时 SUM/AVG/MIN/MAX 输出 SQL NULL
                    } else if (累加.是文本聚合()) {
                        文本累加 = &累加;
                    } else if (浮点聚合) {
                        浮点值 = 累加.取浮点();
                    } else {
                        值 = 累加.取整数();
                    }
                } else if (省略聚合累加器 && 定义.索引 < 参数.m_SQL聚合.聚合.size() &&
                           参数.m_SQL聚合.聚合[定义.索引].函数 == SQL::聚合函数::计数) {
                    值 = 组.计数;
                } else if (定义.索引 < 组.聚合值数组.size()) {
                    // 紧凑分组在多聚合时只保留组级聚合值数组，没有逐组累加器。
                    值 = 组.聚合值数组[定义.索引];
                } else if (定义.索引 < 参数.m_SQL聚合.聚合.size()) {
                    // 紧凑分组只在最终组上保留聚合标量，没有逐组累加器。
                    switch (参数.m_SQL聚合.聚合[定义.索引].函数) {
                        case SQL::聚合函数::计数: 值 = 组.计数; break;
                        case SQL::聚合函数::求和: 值 = 组.求和值; break;
                        case SQL::聚合函数::最小: 值 = 组.最小值; break;
                        case SQL::聚合函数::最大: 值 = 组.最大值; break;
                        case SQL::聚合函数::平均:
                            值 = 组.计数 > 0 ? 组.求和值 / 组.计数 : 0;
                            break;
                        default: break;
                    }
                }
                if (聚合结果为空) {
                    for (std::size_t m = 0; m < 成员数; ++m) {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{SQL::SQL空值{}});
                    }
                } else if (文本累加 != nullptr) {
                    const std::string 文本 = 文本累加->取文本值();
                    for (std::size_t m = 0; m < 成员数; ++m) {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{文本});
                    }
                } else if (浮点聚合) {
                    for (std::size_t m = 0; m < 成员数; ++m) {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{浮点值});
                    }
                } else {
                    const SQL::聚合项 *聚合定义 =
                        (定义.种类 == SQL::聚合输出列种类::聚合 &&
                         定义.索引 < 参数.m_SQL聚合.聚合.size())
                            ? &参数.m_SQL聚合.聚合[定义.索引]
                            : nullptr;
                    if (聚合定义 != nullptr && !聚合定义->目标为星号 &&
                        !SQL::是自定义列(聚合定义->目标列) &&
                        SQL::是否时间列(聚合定义->目标列) &&
                        (聚合定义->函数 == SQL::聚合函数::最小 ||
                         聚合定义->函数 == SQL::聚合函数::最大)) {
                        // P0-17（D-250）：MIN/MAX(时间列) 结果域与列输出一致，统一为 13 位
                        // Unix 毫秒；累加器内部仍按原始 1601 秒比较，只在最终输出换算。
                        值 = 值 <= 0 ? 0 : 工具::数据库时间戳到毫秒(值);
                    }
                    for (std::size_t m = 0; m < 成员数; ++m) {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{值});
                    }
                }
            } else {
                for (std::size_t m = 0; m < 成员数; ++m) {
                    if (组.组成员数() == 0) {
                        输出表.字段值数组[列].push_back(SQL::SQL字段值{std::int64_t{0}});
                    } else {
                        后处理行.置ID(组.组成员ID(m));
                        if (SQL::是自定义列(定义.列)) {
                            if (后处理行.是空值(定义.列)) {
                                输出表.字段值数组[列].push_back(SQL::SQL字段值{SQL::SQL空值{}});
                            } else {
                                const std::int32_t 类型 = SQL::自定义列类型值(定义.列);
                                if (类型 == 1) {
                                    输出表.字段值数组[列].push_back(
                                        SQL::SQL字段值{std::string(后处理行.取文本(定义.列))});
                                } else if (类型 == 5 || 类型 == 6) {
                                    输出表.字段值数组[列].push_back(
                                        SQL::SQL字段值{后处理行.取浮点(定义.列)});
                                } else if (类型 == 3 || 类型 == 9) {
                                    输出表.字段值数组[列].push_back(
                                        SQL::SQL字段值{static_cast<std::int64_t>(
                                            后处理行.取整数(定义.列))});
                                } else {
                                    输出表.字段值数组[列].push_back(
                                        SQL::SQL字段值{static_cast<std::int32_t>(
                                            后处理行.取整数(定义.列))});
                                }
                            }
                        } else if (SQL::是否文本列(定义.列)) {
                            输出表.字段值数组[列].push_back(
                                SQL::SQL字段值{std::string(后处理行.取文本(定义.列))});
                        } else if (SQL::是否时间列(定义.列)) {
                            // P0-17：时间列输出 13 位 Unix 毫秒（旧源 SQL查询后处理:519
                            // 数据库时间戳到毫秒），与宿主展示口径一致。
                            输出表.字段值数组[列].push_back(
                                SQL::SQL字段值{后处理行.取时间毫秒(定义.列)});
                        } else {
                            输出表.字段值数组[列].push_back(SQL::SQL字段值{后处理行.取整数(定义.列)});
                        }
                    }
                }
            }
        }
    };
    // 宿主演径树已经声明不读投影列：紧凑模式连字段数组也不建，
    // 省掉 58 万组重复路径字符串与四列 variant 容器；组接口完整保留。
    const bool 紧凑无投影 = 紧凑聚合输出 && 参数.m_SQL聚合.紧凑无投影;
    if (!紧凑无投影) {
        if (!输出列.empty()) {
            for (const SQL::聚合输出列 &定义 : 输出列) 添加一列(定义);
        } else {
            for (std::size_t i = 0; i < 参数.m_SQL聚合.分组.size(); ++i) {
                SQL::聚合输出列 定义;
                定义.种类 = SQL::聚合输出列种类::分组键;
                定义.索引 = i;
                定义.名称 = 参数.m_SQL聚合.分组[i].列名;
                定义.列 = 参数.m_SQL聚合.分组[i].列;
                添加一列(定义);
            }
            for (std::size_t i = 0; i < 参数.m_SQL聚合.聚合.size(); ++i) {
                const SQL::聚合项 &项 = 参数.m_SQL聚合.聚合[i];
                SQL::聚合输出列 定义;
                定义.种类 = SQL::聚合输出列种类::聚合;
                定义.索引 = i;
                定义.名称 = !项.别名.empty() ? 项.别名 : SQL::聚合默认列名(项);
                定义.列 = 项.目标列;
                添加一列(定义);
            }
        }
    }
    // 延迟组统计：现在分组已经 HAVING/LIMIT/OFFSET 裁剪完，只为最终保留的组
    // 按成员补算 22 项统计；Lua/xjs_result_GetSQLGroupStats 的口径不变。
    if (输出表.延迟组统计 && !参数.m_SQL聚合.紧凑聚合输出) {
        for (SQL::SQL聚合分组项 &组 : 输出表.分组数组) {
            组.组统计 = SQL::组统计容器{};
            const std::size_t 成员数 = 组.组成员数();
            for (std::size_t m = 0; m < 成员数; ++m) {
                const std::int32_t ID = 组.组成员ID(m);
                后处理行.置ID(ID);
                组.组统计并入(后处理行.取布尔(SQL::列类型::是否为目录),
                             后处理行.取整数(SQL::列类型::文件大小), true,
                             后处理行.取时间秒(SQL::列类型::修改时间), true,
                             后处理行.取时间秒(SQL::列类型::创建时间), true,
                             后处理行.取时间秒(SQL::列类型::访问时间), true,
                             static_cast<std::int32_t>(后处理行.取整数(SQL::列类型::文件评分)), true,
                             static_cast<std::int32_t>(后处理行.取整数(SQL::列类型::文件属性)), true, ID);
            }
        }
    }
    return true;

}

}  // namespace 迅捷搜::查询
