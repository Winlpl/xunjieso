#include "父目录子链.h"
#include "父目录子链内部.h"

#include <cassert>
#include <cstring>

namespace 迅捷搜::索引 {
namespace {

using 内部::字节置位数;
using 内部::首槽容量;
using 内部::满槽容量;
using 内部::上取2幂;

}  // namespace

父目录子链索引::父目录子链索引()
    : m_分配器(迅捷搜::平台::创建大页分配器()),
      m_槽池(*m_分配器),
      m_块槽指针(*m_分配器),
      m_块槽长(*m_分配器),
      m_块槽容量(*m_分配器) {
    // 原版 rg_FuMuLuZiLianSuoYin::rg_NeiCunChiDuiXiangLei_KuoRongShiJian3：
    // 申请≤2048B 时新池块数 = 262144 / 申请大小，封顶 16384；块尺寸=申请大小。
    m_槽池.设置扩容策略([](std::size_t 申请大小, std::size_t& 块数量, std::size_t& 块尺寸) {
        if (申请大小 == 0 || 申请大小 > 2048) {
            return false;
        }
        块数量 = 262144 / 申请大小;
        if (块数量 > 16384) {
            块数量 = 16384;
        }
        if (块数量 == 0) {
            块数量 = 1;
        }
        块尺寸 = 申请大小;
        return true;
    });
}

父目录子链索引::~父目录子链索引() {
    if (m_下一个 != nullptr) {
        m_分配器->释放(m_下一个, m_下一个容量 * sizeof(std::int32_t));
        m_下一个 = nullptr;
    }
}

bool 父目录子链索引::位测试(std::size_t ID) const noexcept {
    const std::size_t 字节 = ID / 8;
    if (字节 >= m_位图.size()) {
        return false;
    }
    return (m_位图[字节] & static_cast<std::uint8_t>(1u << (ID & 7u))) != 0;
}

bool 父目录子链索引::确保块表(std::size_t 块号) {
    while (m_块槽长.成员数() <= 块号) {
        if (!m_块槽指针.加入成员(0) || !m_块槽长.加入成员(0) || !m_块槽容量.加入成员(0)) {
            return false;
        }
    }
    return true;
}

std::int32_t* 父目录子链索引::分配块槽(std::size_t 容量槽数, std::size_t 原槽数,
                                      const std::int32_t* 原数据) {
    // 容量按 2 的幂上取 → 块尺寸 = 容量×4B ∈ {16..2048}，恰好走池的尺寸组（原版同口径）
    void* 块 = m_槽池.分配(容量槽数 * sizeof(std::int32_t));
    if (块 == nullptr) {
        return nullptr;
    }
    auto* 槽 = static_cast<std::int32_t*>(块);
    if (原数据 != nullptr && 原槽数 > 0) {
        for (std::size_t i = 0; i < 原槽数; ++i) {
            槽[i] = 原数据[i];
        }
    }
    return 槽;
}

bool 父目录子链索引::确保下一个容量(std::size_t 目标) {
    if (目标 <= m_下一个容量) {
        if (目标 > m_下一个数量) {
            m_下一个数量 = 目标;  // 新扩部分已在申请时补 -1
        }
        return true;
    }
    std::size_t 新容量 = m_下一个容量 + (m_下一个容量 >> 2);
    if (新容量 < 目标) {
        新容量 = 目标;
    }
    if (新容量 < 1024) {
        新容量 = 1024;
    }
    void* 新块 = m_分配器->分配(新容量 * sizeof(std::int32_t), false);
    if (新块 == nullptr) {
        return false;
    }
    auto* 新数组 = static_cast<std::int32_t*>(新块);
    if (m_下一个 != nullptr && m_下一个数量 > 0) {
        std::memcpy(新数组, m_下一个, m_下一个数量 * sizeof(std::int32_t));
    }
    // 新容量尾部全部补 -1（原版 大页数组_整数 补 -1 链尾，不是 0）
    const std::size_t 补起点 = m_下一个 != nullptr ? m_下一个数量 : 0;
    std::memset(新数组 + 补起点, 0xFF, (新容量 - 补起点) * sizeof(std::int32_t));
    if (m_下一个 != nullptr) {
        m_分配器->释放(m_下一个, m_下一个容量 * sizeof(std::int32_t));
    }
    m_下一个 = 新数组;
    m_下一个容量 = 新容量;
    m_下一个数量 = 目标;
    return true;
}

void 父目录子链索引::确保_容量(std::int32_t ID容量) {
    if (ID容量 <= 0) {
        return;
    }
    (void)确保下一个容量(static_cast<std::size_t>(ID容量));
}

bool 父目录子链索引::下一个加入(std::int32_t ID) {
    const std::size_t 原 = m_下一个数量;
    if (!确保下一个容量(原 + 1)) {
        return false;
    }
    m_下一个[原] = ID;
    return true;
}

std::size_t 父目录子链索引::取块内槽号(std::int32_t ID) const {
    if (ID < 0 || static_cast<std::size_t>(ID) >= m_位图.size() * 8) {
        return 0;
    }
    const std::size_t 块起始ID = (static_cast<std::size_t>(ID) / 块内ID数) * 块内ID数;
    const std::size_t 起始字节 = 块起始ID / 8;
    const std::size_t 结束字节 = static_cast<std::size_t>(ID) / 8;
    std::size_t 计数 = 0;
    for (std::size_t 字节 = 起始字节; 字节 < 结束字节; ++字节) {
        计数 += 字节置位数(m_位图[字节]);
    }
    const std::uint32_t 余位 = static_cast<std::uint32_t>(ID) & 7u;
    if (余位 > 0) {
        计数 += 字节置位数(m_位图[结束字节] & static_cast<std::uint8_t>((1u << 余位) - 1u));
    }
    return 计数;
}

void 父目录子链索引::置位目录(std::int32_t ID) {
    if (ID < 0) {
        return;
    }
    const std::size_t 字节 = static_cast<std::size_t>(ID) / 8;
    if (字节 >= m_位图.size()) {
        m_位图.resize(字节 + 1, 0);
    }
    const std::uint8_t 掩码 = static_cast<std::uint8_t>(1u << (static_cast<std::uint32_t>(ID) & 7u));
    if ((m_位图[字节] & 掩码) != 0) {
        return;  // 已置位：幂等，常态零开销
    }

    const std::size_t 槽号 = 取块内槽号(ID);  // 置位前算前缀（不含自身）
    const std::size_t 块号 = static_cast<std::size_t>(ID) / 块内ID数;
    if (!确保块表(块号)) {
        return;
    }
    const std::int64_t 旧指针 = m_块槽指针.取成员值(块号);
    const std::size_t 旧槽数 = static_cast<std::size_t>(m_块槽长.取成员值(块号));
    const std::size_t 旧容量 = static_cast<std::size_t>(m_块槽容量.取成员值(块号));
    // 不变量：上面已确认本位未置位 ⇒ 槽号 == 本块已置位数 == 旧槽数。
    //（位图与块槽长同步维护，导入时逐块交叉校验过 块置位数 == 本槽长，见 导入子链。）
    // 用 assert 而不是 return：真被打破时开发期当场断住；写成 return 只会静默丢一个目录
    // 的槽位，把结构损坏伪装成"这个目录没有子项"。
    assert(槽号 <= 旧槽数);
    const std::size_t 新槽数 = 旧槽数 + 1;
    auto* 原槽 = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(旧指针));
    if (旧容量 >= 新槽数) {
        // 容量够：原地插入，不进池（旧容量 > 0 ⇒ 旧指针非空：只有分配过容量的块才有指针）
        for (std::size_t i = 旧槽数; i > 槽号; --i) {
            原槽[i] = 原槽[i - 1];
        }
        原槽[槽号] = -1;
        (void)m_块槽长.置成员值(块号, static_cast<std::int32_t>(新槽数));
        m_位图[字节] |= 掩码;
        if (static_cast<std::size_t>(ID) >= m_位图有效长) {
            m_位图有效长 = static_cast<std::size_t>(ID) + 1;
        }
        return;
    }
    // 容量倍增（首槽 4 = 16B，上限 512 = 2048B，全走尺寸组池）：不够则从池取新块、拷旧、还旧
    std::size_t 新容量 = (旧容量 == 0) ? 首槽容量 : 旧容量 * 2;
    if (新容量 > 满槽容量) {
        新容量 = 满槽容量;
    }
    if (新容量 < 新槽数) {  // 已在满容量块（512 槽）内：不可能超过（块内 ID 数=512）
        return;
    }
    std::int32_t* 新槽 = 分配块槽(新容量, 旧槽数, 原槽);
    if (新槽 == nullptr) {
        return;
    }
    // 块内紧凑插入：槽号之后整体后移一格（原版 倒序拷 ≤511 槽）
    for (std::size_t i = 旧槽数; i > 槽号; --i) {
        新槽[i] = 新槽[i - 1];
    }
    新槽[槽号] = -1;
    if (旧指针 != 0) {
        m_槽池.释放(reinterpret_cast<void*>(static_cast<std::uintptr_t>(旧指针)), 旧容量 * sizeof(std::int32_t));
    }
    (void)m_块槽指针.置成员值(块号, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(新槽)));
    (void)m_块槽长.置成员值(块号, static_cast<std::int32_t>(新槽数));
    (void)m_块槽容量.置成员值(块号, static_cast<std::int32_t>(新容量));
    m_位图[字节] |= 掩码;
    if (static_cast<std::size_t>(ID) >= m_位图有效长) {
        m_位图有效长 = static_cast<std::size_t>(ID) + 1;
    }
}

void 父目录子链索引::添加子ID(std::int32_t 父目录ID, std::int32_t 子ID) {
    if (子ID < 0) {
        return;
    }
    确保_容量(子ID + 1);
    置位目录(父目录ID);
    if (父目录ID < 0 || static_cast<std::size_t>(父目录ID) >= m_位图有效长) {
        return;
    }
    const std::size_t 块号 = static_cast<std::size_t>(父目录ID) / 块内ID数;
    if (块号 >= m_块槽长.成员数()) {
        return;
    }
    const std::int64_t 块指针 = m_块槽指针.取成员值(块号);
    const std::size_t 槽号 = 取块内槽号(父目录ID);
    if (块指针 == 0 || 槽号 >= static_cast<std::size_t>(m_块槽长.取成员值(块号))) {
        return;  // 防御：位图与槽池不一致
    }
    auto* 槽 = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(块指针));
    const std::int32_t 旧头 = 槽[槽号];
    if (旧头 == 子ID) {
        return;  // 已在链头：重复添加不得把头指向自己（否则遍历会反复产出同一 ID）
    }
    if (子ID >= 0 && static_cast<std::size_t>(子ID) < 下一个数量()) {
        下一个置(static_cast<std::size_t>(子ID), 旧头);
    }
    // 大目录已建前驱表：头插同步（新子成为链头，前驱恒为 -1；旧头前驱改为新子）。
    // 空表（小目录）零开销。
    if (!m_前驱表.empty()) {
        前驱表插入(父目录ID, 子ID, -1);
        if (旧头 >= 0) {
            前驱表更新前驱(父目录ID, 旧头, 子ID);
        }
    }
    槽[槽号] = 子ID;  // 头插
}

void 父目录子链索引::摘除(std::int32_t 父目录ID, std::int32_t 前一个ID, std::int32_t 子ID) {
    const std::int32_t 下一ID = 取下一兄弟(子ID);
    bool 生效 = false;
    if (前一个ID == -1) {
        if (取首子ID(父目录ID) == 子ID) {
            if (父目录ID < 0) {
                return;
            }
            const std::size_t 块号 = static_cast<std::size_t>(父目录ID) / 块内ID数;
            if (块号 >= m_块槽长.成员数()) {
                return;
            }
            const std::int64_t 块指针 = m_块槽指针.取成员值(块号);
            const std::size_t 槽号 = 取块内槽号(父目录ID);
            if (块指针 != 0 && 槽号 < static_cast<std::size_t>(m_块槽长.取成员值(块号))) {
                auto* 槽 = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(块指针));
                槽[槽号] = 下一ID;
                生效 = true;
            }
        }
    } else if (前一个ID >= 0 && static_cast<std::size_t>(前一个ID) < 下一个数量()) {
        下一个置(static_cast<std::size_t>(前一个ID), 下一ID);
        生效 = true;
    }
    // 大目录前驱表同步：摘掉的子项删桶，其后继的前驱改为摘除项的前驱。
    if (生效 && !m_前驱表.empty()) {
        前驱表删除(父目录ID, 子ID);
        if (下一ID >= 0) {
            前驱表更新前驱(父目录ID, 下一ID, 前一个ID);
        }
    }
}

void 父目录子链索引::摘除按值(std::int32_t 父目录ID, std::int32_t 子ID, bool 建前驱表) {
    // 大目录已建表：O(1) 命中即摘（表与链同步维护，见 添加子ID/摘除）。
    if (!m_前驱表.empty()) {
        const auto 表项 = m_前驱表.find(父目录ID);
        if (表项 != m_前驱表.end()) {
            std::int32_t 表前驱 = -1;
            if (前驱表查找(表项->second, 子ID, 表前驱)) {
                摘除(父目录ID, 表前驱, 子ID);
                return;
            }
        }
    }
    std::int32_t 前一个ID = -1;
    std::int32_t 当前ID = 取首子ID(父目录ID);
    // 环兜底：正常链长 < 槽数，走满上限仍未见目标 = 不在链上（损坏成环的链不再死循环）。
    const std::size_t 上限 = 走链上限();
    for (std::size_t 步 = 0; 当前ID != -1 && 步 < 上限; ++步) {
        if (当前ID == 子ID) {
            摘除(父目录ID, 前一个ID, 子ID);
            return;
        }
        // 首次在大目录里按值摘除：走到阈值仍未命中，说明目标在链深处（大目录）。
        // 累计该父目录的触发次数，达到 前驱表累计走链次数 才按当前链全量建表（一次
        // O(链长)）；之后同一父目录的摘除按值 O(1)。零星删除不建表，避免白付建表成本。
        if (建前驱表 && 步 == 前驱表最小子项数 && m_前驱表.find(父目录ID) == m_前驱表.end()) {
            std::uint16_t& 次数 = m_前驱表触发计数[父目录ID];
            if (次数 < 前驱表累计走链次数) {
                ++次数;
            }
            if (次数 >= 前驱表累计走链次数) {
                m_前驱表触发计数.erase(父目录ID);
                前驱表建立(父目录ID);
                const auto 表项 = m_前驱表.find(父目录ID);
                if (表项 != m_前驱表.end()) {
                    std::int32_t 表前驱 = -1;
                    if (前驱表查找(表项->second, 子ID, 表前驱)) {
                        摘除(父目录ID, 表前驱, 子ID);
                        return;
                    }
                }
            }
        }
        前一个ID = 当前ID;
        当前ID = 取下一兄弟(当前ID);
    }
}

std::int32_t 父目录子链索引::取首子ID(std::int32_t 父目录ID) const {
    if (父目录ID < 0 || static_cast<std::size_t>(父目录ID) >= m_位图有效长) {
        return -1;
    }
    if (!位测试(static_cast<std::size_t>(父目录ID))) {
        return -1;
    }
    const std::size_t 块号 = static_cast<std::size_t>(父目录ID) / 块内ID数;
    if (块号 >= m_块槽长.成员数()) {
        return -1;  // 位图与块表不一致（损坏）防御
    }
    const std::int64_t 块指针 = m_块槽指针.取成员值(块号);
    const std::size_t 槽号 = 取块内槽号(父目录ID);
    if (块指针 == 0 || 槽号 >= static_cast<std::size_t>(m_块槽长.取成员值(块号))) {
        return -1;
    }
    const auto* 槽 = reinterpret_cast<const std::int32_t*>(static_cast<std::uintptr_t>(块指针));
    return 槽[槽号];
}

std::int32_t 父目录子链索引::取下一兄弟(std::int32_t 子ID) const {
    if (子ID >= 0 && static_cast<std::size_t>(子ID) < 下一个数量()) {
        return 下一个取(static_cast<std::size_t>(子ID));
    }
    return -1;
}

void 父目录子链索引::清空目录子链(std::int32_t 父目录ID) {
    if (父目录ID < 0) {
        return;
    }
    // 前驱表/触发计数随父目录整链清空一并归还；即使头槽位图异常缺失也先摘表，
    // 避免整树删除后留下指向已释放子 ID 的大目录表。
    if (!m_前驱表.empty()) {
        m_前驱表.erase(父目录ID);
    }
    if (!m_前驱表触发计数.empty()) {
        m_前驱表触发计数.erase(父目录ID);
    }
    if (static_cast<std::size_t>(父目录ID) >= m_位图有效长) {
        return;
    }
    if (!位测试(static_cast<std::size_t>(父目录ID))) {
        return;
    }
    const std::size_t 块号 = static_cast<std::size_t>(父目录ID) / 块内ID数;
    if (块号 >= m_块槽长.成员数()) {
        return;
    }
    const std::int64_t 块指针 = m_块槽指针.取成员值(块号);
    const std::size_t 槽号 = 取块内槽号(父目录ID);
    if (块指针 == 0 || 槽号 >= static_cast<std::size_t>(m_块槽长.取成员值(块号))) {
        return;
    }
    auto* 槽 = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(块指针));
    槽[槽号] = -1;
}

void 父目录子链索引::清空() {
    // 块槽全部归还尺寸组池（池内存跨清空复用，原版：块槽内存全部在 m_槽内存池 内统一回收）
    for (std::size_t 块 = 0; 块 < m_块槽长.成员数(); ++块) {
        const std::int64_t 块指针 = m_块槽指针.取成员值(块);
        const std::size_t 容量 = static_cast<std::size_t>(m_块槽容量.取成员值(块));
        if (块指针 != 0 && 容量 > 0) {
            m_槽池.释放(reinterpret_cast<void*>(static_cast<std::uintptr_t>(块指针)),
                        容量 * sizeof(std::int32_t));
        }
    }
    m_块槽指针.清理();
    m_块槽长.清理();
    m_块槽容量.清理();
    m_位图.clear();
    m_位图有效长 = 0;
    if (m_下一个 != nullptr) {
        m_分配器->释放(m_下一个, m_下一个容量 * sizeof(std::int32_t));
        m_下一个 = nullptr;
    }
    m_下一个数量 = 0;
    m_下一个容量 = 0;
    m_前驱表.clear();
    m_前驱表.rehash(0);
    m_前驱表触发计数.clear();
    m_前驱表触发计数.rehash(0);
}

std::size_t 父目录子链索引::槽总数() const noexcept {
    std::size_t 合计 = 0;
    for (std::size_t 块 = 0; 块 < m_块槽长.成员数(); ++块) {
        合计 += static_cast<std::size_t>(m_块槽长.取成员值(块));
    }
    return 合计;
}

std::size_t 父目录子链索引::内存占用大小() const noexcept {
    // D-238：一律按容量计。大页数组的 预分配容量 只增不减（1.25 倍扩容），
    // 用 成员数() 会把扩容后未用的尾部空间漏掉；位图同理按 vector 容量。
    // 前驱表是可变诊断不可安全读的结构，单列 前驱表内存占用()，不计入本函数。
    std::size_t 占用 = sizeof(*this) + m_位图.capacity();
    占用 += m_槽池.池已申请字节();  // 原版 取内存占用大小：按整块区间计，不按已用槽
    占用 += m_块槽指针.预分配容量() * sizeof(std::int64_t);
    占用 += (m_块槽长.预分配容量() + m_块槽容量.预分配容量()) * sizeof(std::int32_t);
    占用 += m_下一个容量 * sizeof(std::int32_t);
    return 占用;
}

bool 父目录子链索引::空闲收缩容量() {
    bool 变化 = false;
    // 0) 前驱表：大目录摘除加速结构，空闲态整表归还（下次大目录删除再按需重建一次）。
    if (!m_前驱表.empty() || !m_前驱表触发计数.empty()) {
        m_前驱表.clear();
        m_前驱表.rehash(0);
        m_前驱表触发计数.clear();
        m_前驱表触发计数.rehash(0);
        变化 = true;
    }
    // 1) 槽池：块槽扩容/删除留下的“整池空闲”直接归还；仍被 m_块槽指针 引用的池不是全空，不受影响。
    if (m_槽池.释放全空池() != 0) {
        变化 = true;
    }
    // 2) 块表三数组：按 512 ID 一块，1.25 倍扩容后的尾部通常空着，收回。
    变化 = m_块槽指针.收缩到成员数() || 变化;
    变化 = m_块槽长.收缩到成员数() || 变化;
    变化 = m_块槽容量.收缩到成员数() || 变化;
    // 3) 兄弟链 4B/ID：新行 ID 增长一次就 1.25 倍（5.3M→6.66M，多 5.3MB），空闲时收回。
    // 余量 12.5%（原 1/64）：与扩容系数配套，避免"缩到贴边 → 下次插入立刻扩容"
    // 的抖动（此处一次收缩 = 21MB memcpy + 分配，实测单次约 5~10ms）。
    const std::size_t 余量 = m_下一个数量 / 8 > 4096 ? m_下一个数量 / 8 : 4096;
    const std::size_t 目标 = m_下一个数量 + 余量;
    if (m_下一个 != nullptr && m_下一个容量 > 目标) {
        void* 新块 = m_分配器->分配(目标 * sizeof(std::int32_t), false);
        if (新块 != nullptr) {
            auto* 新数组 = static_cast<std::int32_t*>(新块);
            if (m_下一个数量 > 0) {
                std::memcpy(新数组, m_下一个, m_下一个数量 * sizeof(std::int32_t));
            }
            std::memset(新数组 + m_下一个数量, 0xFF,
                        (目标 - m_下一个数量) * sizeof(std::int32_t));
            m_分配器->释放(m_下一个, m_下一个容量 * sizeof(std::int32_t));
            m_下一个 = 新数组;
            m_下一个容量 = 目标;
            变化 = true;
        }
    }
    return 变化;
}

}  // namespace 迅捷搜::索引
