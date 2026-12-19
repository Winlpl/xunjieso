// 结果/排序顺序.cpp
#include "排序顺序.h"

#include <numeric>
#include <utility>

#include "../平台/线程池.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace 迅捷搜::结果 {

bool 排序顺序::初始化(排序字段 字段, bool 从小到大) {
    return 置查询顺序字段(字段, 从小到大);
}

bool 排序顺序::置查询顺序字段(排序字段 字段, bool 从小到大) {
    if (字段 == 排序字段::文件名 || 字段 == 排序字段::别名) {
        从小到大 = !从小到大;  // 旧源 :283
    }
    // 注意：本文件翻转后的 m_从小到大 是“内部方向”，与 接口/实现_结果.cpp
    // `构建排序候选` 使用的“公开方向”含义相反。生产排序走 `构建排序候选`，
    // 本文件仅供测试假来源/旧接口兼容；新增排序逻辑不要跨这两处直接比方向。
    return 置内部方向(字段, 从小到大);
}

bool 排序顺序::置内部方向(排序字段 字段, bool 内部方向, std::vector<std::int32_t> 预置数组) {
    m_当前排序字段 = 字段;
    m_从小到大 = 内部方向;
    m_数组 = std::move(预置数组);
    return true;
}

bool 排序顺序::排序方式() const noexcept {
    if (m_当前排序字段 == 排序字段::文件名 || m_当前排序字段 == 排序字段::别名) {
        return !m_从小到大;  // 旧源 :220-224
    }
    return m_从小到大;
}

std::int32_t 排序顺序::取成员(std::size_t 索引) const noexcept {
    if (索引 >= m_数组.size()) {
        return -1;
    }
    return m_数组[索引];
}

bool 排序顺序::是删除标记(const 排序键来源& 来源, std::int32_t ID) const {
    return ID == -1 || !来源.ID是否有效(ID);
}

bool 排序顺序::前于(const 排序键来源& 来源, std::int32_t 甲, std::int32_t 乙) const {
    const std::int64_t 甲键 = 来源.取字段键(甲, m_当前排序字段);
    const std::int64_t 乙键 = 来源.取字段键(乙, m_当前排序字段);
    if (甲键 != 乙键) {
        return m_从小到大 ? (甲键 < 乙键) : (甲键 > 乙键);
    }
    const std::uint64_t 甲平 = 来源.取平局决胜键(甲);
    const std::uint64_t 乙平 = 来源.取平局决胜键(乙);
    if (甲平 == 乙平) {
        return false;
    }
    return m_从小到大 ? (甲平 < 乙平) : (甲平 > 乙平);
}

std::size_t 排序顺序::二分查找_取插入索引(const 排序键来源& 来源, std::int32_t ID) const {
    if (m_数组.empty()) {
        return static_cast<std::size_t>(-1);  // 旧源 :1442-1445 返回 -1
    }
    std::size_t 左 = 0;
    std::size_t 右 = m_数组.size();
    while (左 < 右) {
        std::size_t 中 = 左 + (右 - 左) / 2;
        if (是删除标记(来源, m_数组[中])) {
            // 旧源 二分查找_查找（src/main:109-156）：遇到删除标记先向右找最近有效项，
            // 右端没有才向左找；两端都没有时按 左 返回插入位。不能把 右 直接压到删除标记，
            // 否则删除标记右侧的有效项会被整段丢掉（例如 [0,99,2] 插入 5 会错回 1）。
            std::size_t 有效 = 中 + 1;
            while (有效 < 右 && 是删除标记(来源, m_数组[有效])) {
                ++有效;
            }
            if (有效 < 右) {
                中 = 有效;
            } else {
                if (中 == 0) {
                    return 左;
                }
                有效 = 中;
                while (有效 > 左 && 是删除标记(来源, m_数组[有效 - 1])) {
                    --有效;
                }
                if (有效 <= 左) {
                    return 左;
                }
                中 = 有效 - 1;
            }
        }
        if (前于(来源, m_数组[中], ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    return 左;
}

bool 排序顺序::二分查找_取存在索引(const 排序键来源& 来源, std::int32_t ID,
                                    std::size_t& 索引) const {
    索引 = static_cast<std::size_t>(-1);
    if (!来源.ID是否有效(ID)) {
        return false;  // 旧源 :2260
    }
    const std::size_t 下界 = 二分查找_取插入索引(来源, ID);
    if (下界 == static_cast<std::size_t>(-1)) {
        return false;
    }
    // 旧源 :2102 从下界向后线性找确切 ID
    for (std::size_t 位 = 下界; 位 < m_数组.size(); ++位) {
        if (是删除标记(来源, m_数组[位])) {
            continue;
        }
        if (m_数组[位] == ID) {
            索引 = 位;
            return true;
        }
        if (前于(来源, ID, m_数组[位])) {
            break;  // 数组有序：目标应排在它之前，往后只会更远
        }
    }
    return false;
}

bool 排序顺序::添加ID(const 排序键来源& 来源, std::int32_t ID) {
    if (ID == -1) {
        return false;  // 旧源 :441-445
    }
    std::size_t 插入 = 二分查找_取插入索引(来源, ID);
    if (插入 == static_cast<std::size_t>(-1)) {
        插入 = 0;  // 旧源 :460-463
    }
    if (插入 > m_数组.size()) {
        插入 = m_数组.size();
    }
    m_数组.insert(m_数组.begin() + static_cast<std::ptrdiff_t>(插入), ID);
    return true;
}

bool 排序顺序::删除ID(const 排序键来源& 来源, std::int32_t ID) {
    std::size_t 索引 = 0;
    if (二分查找_取存在索引(来源, ID, 索引)) {
        m_数组.erase(m_数组.begin() + static_cast<std::ptrdiff_t>(索引));
        return true;
    }
    // 旧源 :423-430：二分没找到则线性兜底
    for (std::size_t 位 = 0; 位 < m_数组.size(); ++位) {
        if (m_数组[位] == ID) {
            m_数组.erase(m_数组.begin() + static_cast<std::ptrdiff_t>(位));
            return true;
        }
    }
    return false;
}

std::size_t 排序顺序::删除ID数组(const 排序键来源& 来源,
                                const std::vector<std::int32_t>& ID列表) {
    std::vector<std::size_t> 命中;
    命中.reserve(ID列表.size());
    for (const std::int32_t ID : ID列表) {
        std::size_t 索引 = 0;
        if (二分查找_取存在索引(来源, ID, 索引)) {
            命中.push_back(索引);
        }
    }
    std::sort(命中.begin(), 命中.end(), std::greater<std::size_t>());  // 从后往前删，避免下标漂移
    for (const std::size_t 索引 : 命中) {
        if (索引 < m_数组.size()) {
            m_数组.erase(m_数组.begin() + static_cast<std::ptrdiff_t>(索引));
        }
    }
    return 命中.size();
}

void 排序顺序::清空(bool 释放内存) {
    if (释放内存) {
        std::vector<std::int32_t>().swap(m_数组);
    } else {
        m_数组.clear();
    }
}

void 排序顺序::批量排序(const 排序键来源& 来源, std::vector<std::int32_t>& ID数组,
                        平台::线程池& 池, 平台::任务组& 组) const {
    const std::size_t 行数 = ID数组.size();
    if (行数 == 0) {
        return;
    }

    // ① 并行取键（旧源 :5511-5519：值数组.重置数组 + 开始并行循环 取统计值）
    std::vector<std::int64_t> 键(行数);
    std::vector<std::uint64_t> 平局(行数);
    平台::并行循环(池, 组, 0, 行数, [&](std::size_t 行) {
        键[行] = 来源.取字段键(ID数组[行], m_当前排序字段);
        平局[行] = 来源.取平局决胜键(ID数组[行]);
    });

    // ② 并行排下标（旧源 :5521 并行排序；比较器 :5528-5539 同口径：键相等才看平局键）
    std::vector<int> 下标(行数);
    std::iota(下标.begin(), 下标.end(), 0);
    const bool 升 = m_从小到大;
    平台::并行排序索引(池, 组, 下标, [&键, &平局, 升](int 甲, int 乙) {
        const std::size_t 甲位 = static_cast<std::size_t>(甲);
        const std::size_t 乙位 = static_cast<std::size_t>(乙);
        if (键[甲位] != 键[乙位]) {
            return 升 ? (键[甲位] < 键[乙位]) : (键[甲位] > 键[乙位]);
        }
        if (平局[甲位] != 平局[乙位]) {
            return 升 ? (平局[甲位] < 平局[乙位]) : (平局[甲位] > 平局[乙位]);
        }
        return false;
    });

    // ③ 并行重排（旧源 :5546-5553：临时ID数组 + 交换所有成员）
    std::vector<std::int32_t> 临时(行数);
    平台::并行循环(池, 组, 0, 行数, [&](std::size_t 行) {
        临时[行] = ID数组[static_cast<std::size_t>(下标[行])];
    });
    ID数组.swap(临时);
}

}  // namespace 迅捷搜::结果
