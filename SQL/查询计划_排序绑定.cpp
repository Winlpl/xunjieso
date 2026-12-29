// SQL/查询计划_排序绑定.cpp
// 从 查询计划.cpp 拆出：ORDER BY 排序项与 GROUP BY 分组键的同构绑定。
#include "查询计划内部.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::SQL {

namespace {

// 把 ORDER BY 解析出的排序项还原成表达式树，与 GROUP BY 的通用表达式键做同构比较。
标量表达式 排序项表达式(const 排序项 &项) {
    标量表达式 表达式;
    if (项.函数 == 标量函数::无) {
        表达式.类型 = 表达式节点类型::列;
        表达式.列 = 项.列;
        return 表达式;
    }
    表达式.类型 = 表达式节点类型::函数;
    表达式.函数 = 项.函数;
    if (项.函数 == 标量函数::日期截断) {
        表达式.参数1 = 项.参数1;
    } else if (项.函数 == 标量函数::子串) {
        表达式.参数1 = 项.参数1;
        表达式.参数2 = 项.参数2;
    } else if (项.函数 == 标量函数::类型转换) {
        表达式.参数2 = 项.参数2;
    }
    表达式.参数文本 = 项.参数文本;
    标量表达式 列;
    列.类型 = 表达式节点类型::列;
    列.列 = 项.列;
    if (项.函数 == 标量函数::大写 && 项.参数2 == 1) {
        // ORDER BY UPPER(SUBSTRING(列,1,1))
        标量表达式 子串;
        子串.类型 = 表达式节点类型::函数;
        子串.函数 = 标量函数::子串;
        子串.参数1 = 0;
        子串.参数2 = 1;
        子串.参数.push_back(std::move(列));
        表达式.参数.push_back(std::move(子串));
    } else if (项.函数 == 标量函数::合并空 && !项.参数文本.empty()) {
        表达式.参数.push_back(std::move(列));
        标量表达式 常量;
        常量.类型 = 表达式节点类型::常量;
        常量.常量.是文本 = true;
        常量.常量.文本 = 项.参数文本;
        表达式.参数.push_back(std::move(常量));
    } else {
        表达式.参数.push_back(std::move(列));
    }
    return 表达式;
}

}  // namespace

bool 绑定聚合排序键(std::vector<排序项> &排序, const 聚合计划 &聚合,
                    std::string &错误, int &错误字节位置) {
    const bool 有分组 = !聚合.分组.empty();
    for (排序项 &项 : 排序) {
        if (项.按聚合值) {
            // 精确绑定到 聚合计划.聚合[]：按函数+目标列+星号+DISTINCT 查找；普通
            // 无名 ORDER BY 聚合必须是无 FILTER 的聚合（避免带 FILTER 的 SELECT 聚合
            // 被误配）；ORDER BY 序号/别名直接指向 SELECT 目标聚合时走精确下标，
            // 允许该目标带 FILTER。
            项.聚合索引 = -1;
            if (项.聚合目标序号 >= 0) {
                if (项.聚合目标序号 < static_cast<int>(聚合.聚合.size())) {
                    const 聚合项 &项2 = 聚合.聚合[项.聚合目标序号];
                    if (项2.函数 == 项.聚合 &&
                        项2.目标为星号 == 项.聚合目标为星号 &&
                        (项.聚合目标为星号 || 项2.目标列 == 项.聚合目标列) &&
                        项2.是否DISTINCT == 项.聚合是否DISTINCT) {
                        项.聚合索引 = 项.聚合目标序号;
                        continue;
                    }
                }
                错误 = "ORDER BY 序号/别名引用的 SELECT 聚合无法绑定";
                错误字节位置 = 项.位置;
                return false;
            }
            for (std::size_t i = 0; i < 聚合.聚合.size(); ++i) {
                const 聚合项 &项2 = 聚合.聚合[i];
                if (项2.函数 != 项.聚合) continue;
                if (项2.目标为星号 != 项.聚合目标为星号) continue;
                if (!项.聚合目标为星号 && 项2.目标列 != 项.聚合目标列) continue;
                if (项2.是否DISTINCT != 项.聚合是否DISTINCT) continue;
                if (项2.过滤条件 != nullptr) continue;
                项.聚合索引 = static_cast<int>(i);
                break;
            }
            if (项.聚合索引 < 0) {
                错误 = "ORDER BY 聚合函数未找到对应的 SELECT/聚合计划项";
                错误字节位置 = 项.位置;
                return false;
            }
            continue;
        }
        const bool 截断项 = (项.函数 == 标量函数::日期截断);
        if (!有分组) {
            // 非聚合查询：保持旧源口径（date_trunc('day',列) 原本不被接受；其余照原样）
            if (截断项 && 项.日期截断常量单位) {
                错误 = "ORDER BY 函数只支持聚合函数（count/sum/avg/min/max）: date_trunc";
                错误字节位置 = 项.位置;
                return false;
            }
            continue;
        }
        // 通用表达式键：ORDER BY 与 GROUP BY 同构 → 直接按该组键文本排序。
        // 裸列不绑定：与旧口径一致，直接走现有键排序（按分组键标志只给函数表达式用）。
        const 标量表达式 排序键 = 排序项表达式(项);
        bool 命中 = false;
        if (排序键.类型 != 表达式节点类型::列) {
            for (std::size_t i = 0; i < 聚合.分组.size(); ++i) {
                if (!表达式相同(聚合.分组[i].键, 排序键)) continue;
                项.按分组键 = true;
                项.分组键序号 = i;
                命中 = true;
                break;
            }
        }
        if (命中) continue;
        if (截断项 && 项.日期截断常量单位) {
            错误 = "ORDER BY DATE_TRUNC 只能按 GROUP BY 中同单位同列的分组键排序（检查单位/列是否与 GROUP BY 一致）";
            错误字节位置 = 项.位置;
            return false;
        }
        // 裸列 / DATE_TRUNC(列)（无单位）：见函数头注释的三条规则
        // 其它函数（UPPER/LOWER/MD5/LENGTH/CAST 等）必须与 GROUP BY 键同构，不能回落成裸列。
        bool 直连键 = false;
        if (项.函数 == 标量函数::无) {
            for (const 分组项 &分组 : 聚合.分组) {
                if (分组.是裸列() && 分组.列 == 项.列) {
                    直连键 = true;
                    break;
                }
            }
        }
        if (直连键) continue;
        std::size_t 截断键数 = 0;
        std::size_t 截断键序号 = 0;
        if (项.函数 == 标量函数::无 || 项.函数 == 标量函数::日期截断) {
            for (std::size_t i = 0; i < 聚合.分组.size(); ++i) {
                const 分组项 &分组 = 聚合.分组[i];
                if (分组.函数 != 分组函数::DATE_TRUNC || 分组.列 != 项.列) continue;
                ++截断键数;
                截断键序号 = i;
            }
        }
        if (截断键数 == 1) {
            项.按分组键 = true;
            项.分组键序号 = 截断键序号;
            continue;
        }
        if (截断键数 > 1) {
            错误 = "ORDER BY 列对应多个 DATE_TRUNC 分组键（单位不同），请改用 DATE_TRUNC(单位,列) 指定";
            错误字节位置 = 项.位置;
            return false;
        }
        错误 = "ORDER BY 列名必须出现在 GROUP BY 中，或改成按聚合值排序: ";
        错误 += 列类型到列名(项.列);
        错误字节位置 = 项.位置;
        return false;
    }
    return true;
}

}  // namespace 迅捷搜::SQL
