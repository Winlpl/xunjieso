// 结果/Lua统计列.cpp
// 旧源：src/搜索结果:852-980（列/数组）、:5337-5414（薄壳转发）、:5345-5359（文本字典）。
#include "Lua统计列.h"

#include <algorithm>

namespace 迅捷搜::结果 {

// ---------------------------------------------------------------------------
// 列（旧源 LUA执行统计结果）
// ---------------------------------------------------------------------------
void Lua统计列集合::列::扩容(std::size_t 槽数) {
    if (槽数 <= 容量) {
        return;  // 旧源：容量已够就不重建（保留旧值）
    }
    auto 新值 = std::make_unique<std::atomic<std::int64_t>[]>(槽数);
    auto 新写 = std::make_unique<std::atomic<std::uint8_t>[]>(槽数);
    for (std::size_t i = 0; i < 槽数; ++i) {
        新值[i].store(0, std::memory_order_relaxed);
        新写[i].store(0, std::memory_order_relaxed);
    }
    if (容量 > 0) {
        for (std::size_t i = 0; i < 容量; ++i) {
            新值[i].store(统计值[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            新写[i].store(写过[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
    }
    统计值.swap(新值);
    写过.swap(新写);
    容量 = 槽数;
}

bool Lua统计列集合::列::取已写(std::int64_t ID) const {
    if (ID < 0 || static_cast<std::size_t>(ID) >= 容量) {
        return false;
    }
    return 写过[static_cast<std::size_t>(ID)].load(std::memory_order_acquire) != 0;
}

std::int64_t Lua统计列集合::列::取统计值(std::int64_t ID) const {
    if (ID < 0 || static_cast<std::size_t>(ID) >= 容量) {
        return 0;
    }
    return 统计值[static_cast<std::size_t>(ID)].load(std::memory_order_acquire);
}

bool Lua统计列集合::列::置(std::int64_t ID, std::int64_t 值) {
    if (ID < 0 || static_cast<std::size_t>(ID) >= 容量) {
        return false;  // 旧源：越界/未分配 → 假（脚本该知道这行写不进去）
    }
    统计值[static_cast<std::size_t>(ID)].store(值, std::memory_order_release);
    写过[static_cast<std::size_t>(ID)].store(1, std::memory_order_release);
    return true;
}

bool Lua统计列集合::列::加(std::int64_t ID, std::int64_t 增量, std::int64_t &新值) {
    if (ID < 0 || static_cast<std::size_t>(ID) >= 容量) {
        return false;
    }
    写过[static_cast<std::size_t>(ID)].store(1, std::memory_order_release);  // 旧源先标记再原子加
    统计值[static_cast<std::size_t>(ID)].fetch_add(增量, std::memory_order_acq_rel);
    新值 = 统计值[static_cast<std::size_t>(ID)].load(std::memory_order_acquire);
    return true;
}

// ---------------------------------------------------------------------------
// 列集合（旧源 LUA执行统计结果数组）
// ---------------------------------------------------------------------------
Lua统计列集合::Lua统计列集合() {
    m_列.reserve(列数上限);  // 旧源 预分配尺寸=列数上限：避免加入成员时大页数组整体搬迁
}

Lua统计列集合::列 *Lua统计列集合::取列(int 列索引) {
    if (列索引 < 0 || static_cast<std::size_t>(列索引) >= m_列.size()) {
        return nullptr;
    }
    return &m_列[static_cast<std::size_t>(列索引)];
}

const Lua统计列集合::列 *Lua统计列集合::取列(int 列索引) const {
    if (列索引 < 0 || static_cast<std::size_t>(列索引) >= m_列.size()) {
        return nullptr;
    }
    return &m_列[static_cast<std::size_t>(列索引)];
}

int Lua统计列集合::取主键索引(std::string_view 主键) const {
    for (std::size_t i = 0; i < m_列.size(); ++i) {
        if (m_列[i].主键 == 主键) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int Lua统计列集合::建列(std::string_view 主键, std::int32_t 列类型, std::size_t 槽数) {
    // G-9：原版 src\搜索结果:5329-5332 主键长度==0 → 返回 -1（output_建列 报
    // 「建列失败(名为空…)」）；重构旧注释"允许空名"是对原版的误读，空名拒绝。
    if (主键.empty()) {
        return -1;
    }
    const int 已有 = 取主键索引(主键);
    if (已有 != -1) {
        // 旧源：名已存在直接返回索引（不改类型），只按槽数补容量
        m_列[static_cast<std::size_t>(已有)].扩容(槽数);
        return 已有;
    }
    if (m_列.size() >= 列数上限) {
        return -1;
    }
    列 空列;
    空列.主键.assign(主键);
    空列.列类型 = 列类型;
    空列.扩容(槽数);
    m_列.push_back(std::move(空列));
    return static_cast<int>(m_列.size() - 1);
}

int Lua统计列集合::取列类型(int 列索引) const {
    const 列 *列 = 取列(列索引);
    return 列 == nullptr ? -1 : 列->列类型;
}

bool Lua统计列集合::置统计值(int 列索引, std::int64_t ID, std::int64_t 值) {
    列 *列 = 取列(列索引);
    return 列 != nullptr && 列->置(ID, 值);
}

bool Lua统计列集合::取统计值(int 列索引, std::int64_t ID, std::int64_t &值) const {
    const 列 *列 = 取列(列索引);
    if (列 == nullptr || !列->取已写(ID)) {
        return false;  // 旧源：没写过/越界 → 假（脚本拿到 nil）
    }
    值 = 列->取统计值(ID);
    return true;
}

bool Lua统计列集合::加统计值(int 列索引, std::int64_t ID, std::int64_t 增量, std::int64_t &新值) {
    列 *列 = 取列(列索引);
    return 列 != nullptr && 列->加(ID, 增量, 新值);
}

void Lua统计列集合::清空() {
    m_列.clear();
    std::lock_guard<std::mutex> 锁(m_文本锁);
    m_文本字典.clear();
    m_文本数组.clear();
}

std::string_view Lua统计列集合::取列名(int 列索引) const {
    const 列 *列 = 取列(列索引);
    return 列 == nullptr ? std::string_view{} : std::string_view(列->主键);
}

std::int64_t Lua统计列集合::文本入号(std::string_view 文本) {
    std::lock_guard<std::mutex> 锁(m_文本锁);
    // 旧源 哈希表.尝试取值：同串恒同号；空串照样登记（脚本存空标签是合法值）
    auto 命中 = m_文本字典.find(std::string(文本));
    if (命中 != m_文本字典.end()) {
        return 命中->second;
    }
    const std::int64_t 号 = static_cast<std::int64_t>(m_文本数组.size());
    m_文本数组.emplace_back(文本);
    m_文本字典.emplace(std::string(文本), 号);
    return 号;
}

bool Lua统计列集合::取文本(std::int64_t 号, std::string &文本) const {
    std::lock_guard<std::mutex> 锁(m_文本锁);
    if (号 < 0 || static_cast<std::size_t>(号) >= m_文本数组.size()) {
        return false;
    }
    文本 = m_文本数组[static_cast<std::size_t>(号)];  // 必须拷贝：数组扩容会搬迁
    return true;
}

}  // namespace 迅捷搜::结果
