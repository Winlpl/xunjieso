#include "别名表.h"

#include "../工具/字节序.h"

namespace 迅捷搜::存储 {
namespace {

using 工具::字节序::追加小端;
using 工具::字节序::读小端;

}  // namespace

// D-238：内存明细口径。std::map 每个节点 = 左右子/父三指针 + 颜色 + 值，
// 各实现差异在 ±8B 内，这里按 4 指针 + 值 估算（诊断用，不追求逐字节精确）。
std::size_t 别名表::内存占用字节() const noexcept {
    return sizeof(*this) + m_位图.内存占用字节() +
           m_表.size() * (sizeof(std::pair<const std::int32_t, std::int32_t>) + 4 * sizeof(void*));
}

// 位图容量按批增长：2 倍或者 +64，取较大者。
// 不逐条 resize（逐条会每加一个别名就重建整张位图，正是用户要求避免的分配浪费）。
bool 别名表::确保覆盖(std::int32_t 编号) {
    if (编号 < 0) {
        return false;
    }
    const std::size_t 需要 = static_cast<std::size_t>(编号) + 1;
    const std::size_t 当前 = m_位图.成员数();
    if (需要 <= 当前) {
        return true;
    }
    std::size_t 新容量 = 当前 * 2;
    if (新容量 < 需要) {
        新容量 = 需要;
    }
    if (新容量 < 当前 + 64) {
        新容量 = 当前 + 64;
    }
    // 保留原始数据：旧位原样留在位图里，只有新增的字填 0
    m_位图.重置(新容量, false, true);
    return true;
}

bool 别名表::设置(std::int32_t 编号, std::int32_t 别名槽) {
    if (!确保覆盖(编号)) {
        return false;
    }
    m_表[编号] = 别名槽;
    m_位图.置位(static_cast<std::size_t>(编号));
    return true;
}

bool 别名表::取(std::int32_t 编号, std::int32_t& 别名槽) const {
    const auto 项 = m_表.find(编号);
    if (项 == m_表.end()) {
        return false;
    }
    别名槽 = 项->second;
    return true;
}

// 旧源 搜索查询:2471-2477：先判位图上限，再判位图 —— 两步都是 O(1)，不进 map
bool 别名表::含(std::int32_t 编号) const {
    if (编号 < 0) {
        return false;
    }
    const std::size_t 索 = static_cast<std::size_t>(编号);
    if (索 >= m_位图.成员数()) {
        return false;  // 位图未覆盖 = 必然无别名
    }
    return m_位图.取位(索);
}

bool 别名表::移除(std::int32_t 编号) {
    if (编号 < 0) {
        return false;
    }
    const std::size_t 索 = static_cast<std::size_t>(编号);
    if (索 < m_位图.成员数()) {
        m_位图.置位(索, false);
    }
    return m_表.erase(编号) > 0;
}

std::size_t 别名表::成员数() const noexcept { return m_表.size(); }

void 别名表::全部清空() noexcept {
    m_表.clear();
    m_位图.清空();
}

void 别名表::导出(std::vector<std::uint8_t>& 输出) const {
    追加小端(输出, 别名表魔数, 4);
    追加小端(输出, static_cast<std::uint32_t>(m_表.size()), 4);
    for (const auto& [编号, 槽] : m_表) {
        追加小端(输出, static_cast<std::uint32_t>(编号), 4);
        追加小端(输出, static_cast<std::uint32_t>(槽), 4);
    }
}

别名导入结果 别名表::导入(const std::uint8_t* 数据, std::size_t 可用长度, std::size_t 槽数,
                          const std::function<bool(std::int32_t, std::int32_t)>& 有效) {
    别名导入结果 结果;
    if (数据 == nullptr || 可用长度 < 8) {
        return 结果;
    }
    if (读小端(数据, 4) != 别名表魔数) {
        return 结果;
    }
    const std::int32_t 数量 = static_cast<std::int32_t>(读小端(数据 + 4, 4));
    if (数量 < 0 || static_cast<std::size_t>(数量) > 槽数) {
        return 结果;
    }
    // 64 位口径求长，防 32 位乘回绕使守卫失效（数据库:4956）
    const std::uint64_t 段需长度 = 8 + static_cast<std::uint64_t>(数量) * 8;
    if (段需长度 > 可用长度) {
        return 结果;
    }

    m_表.clear();  // 先清后灌：避免上次残留与本次混表（幽灵别名）
    m_位图.清空();
    std::int32_t 最大编号 = -1;
    for (std::size_t i = 0; i < static_cast<std::size_t>(数量); ++i) {
        const std::int32_t 编号 = static_cast<std::int32_t>(读小端(数据 + 8 + i * 8, 4));
        const std::int32_t 别名槽 = static_cast<std::int32_t>(读小端(数据 + 12 + i * 8, 4));
        if (编号 < 0 || (有效 && !有效(编号, 别名槽))) {
            ++结果.剔除数;
            continue;
        }
        m_表[编号] = 别名槽;
        if (编号 > 最大编号) {
            最大编号 = 编号;
        }
    }
    // 一次按最大编号建位图，再批量置位 —— 不走逐条扩容
    if (最大编号 >= 0) {
        m_位图.重置(static_cast<std::size_t>(最大编号) + 1, false, false);
        for (const auto& [编号, 槽] : m_表) {
            m_位图.置位(static_cast<std::size_t>(编号));
        }
    }
    结果.消费字节 = static_cast<std::int64_t>(段需长度);
    return 结果;
}

}  // namespace 迅捷搜::存储
