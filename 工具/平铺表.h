// 工具/平铺表.h
// 批内临时平铺哈希表（开放寻址 + 线性探测），内存走 大页分配器（平台::内存::申请大块）：
//   - 整表一次整块申请、批末一次整块释放，内存直接还给系统——零逐节点堆分配/释放
//     （std::unordered_map 每插入一项一次节点分配，全量建表一次几万节点）；
//   - 键 = 0 视为空槽，调用方编码键时保证非 0；
//   - 非线程安全（仅同步消费线程使用）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "../平台/平台.h"

namespace 迅捷搜::工具 {

class 平铺表 {
public:
    // 值类型固定 int32；键 64 位。空槽键=0。
    using 键类型 = std::uint64_t;
    using 值类型 = std::int32_t;

    explicit 平铺表(平台::大页分配器& 分配器) noexcept : m_分配器(分配器) {}
    平铺表(const 平铺表&) = delete;
    平铺表& operator=(const 平铺表&) = delete;
    ~平铺表() { 重置(); }

    // 释放整表内存（批末调用，还给系统）
    void 重置() {
        if (m_键 != nullptr) {
            m_分配器.释放(m_键, m_容量 * sizeof(键类型));
            m_键 = nullptr;
        }
        if (m_值 != nullptr) {
            m_分配器.释放(m_值, m_容量 * sizeof(值类型));
            m_值 = nullptr;
        }
        m_容量 = 0;
        m_成员数 = 0;
    }

    // 查找；命中返回值指针，未命中返回 nullptr
    const 值类型* 查找(键类型 键) const noexcept {
        if (m_容量 == 0 || 键 == 0) {
            return nullptr;
        }
        std::size_t 槽 = 键 & (m_容量 - 1);
        while (true) {
            if (m_键[槽] == 键) {
                return &m_值[槽];
            }
            if (m_键[槽] == 0) {
                return nullptr;  // 空槽：探测链断裂即不存在
            }
            槽 = (槽 + 1) & (m_容量 - 1);
        }
    }

    // 覆盖式写入（存在则改值）
    bool 插入(键类型 键, 值类型 值) {
        if (键 == 0) {
            return false;
        }
        if (m_容量 == 0 || (m_成员数 + 1) * 10 >= m_容量 * 7) {  // 装载因子 ≥0.7 先扩
            if (!扩容(m_容量 == 0 ? 初始容量 : m_容量 * 2)) {
                return false;
            }
        }
        std::size_t 槽 = 键 & (m_容量 - 1);
        while (true) {
            if (m_键[槽] == 0) {
                m_键[槽] = 键;
                m_值[槽] = 值;
                ++m_成员数;
                return true;
            }
            if (m_键[槽] == 键) {
                m_值[槽] = 值;
                return true;
            }
            槽 = (槽 + 1) & (m_容量 - 1);
        }
    }

    // 仅当键不存在时写入（建表语义：保留首个）；返回是否新插入
    bool 插入若不存在(键类型 键, 值类型 值) {
        if (键 == 0) {
            return false;
        }
        if (m_容量 == 0 || (m_成员数 + 1) * 10 >= m_容量 * 7) {
            if (!扩容(m_容量 == 0 ? 初始容量 : m_容量 * 2)) {
                return false;
            }
        }
        std::size_t 槽 = 键 & (m_容量 - 1);
        while (true) {
            if (m_键[槽] == 0) {
                m_键[槽] = 键;
                m_值[槽] = 值;
                ++m_成员数;
                return true;
            }
            if (m_键[槽] == 键) {
                return false;
            }
            槽 = (槽 + 1) & (m_容量 - 1);
        }
    }

    std::size_t 成员数() const noexcept { return m_成员数; }

private:
    bool 扩容(std::size_t 新容量) {
        auto* 新键 = static_cast<键类型*>(m_分配器.分配(新容量 * sizeof(键类型)));
        auto* 新值 = static_cast<值类型*>(m_分配器.分配(新容量 * sizeof(值类型)));
        if (新键 == nullptr || 新值 == nullptr) {
            if (新键 != nullptr) m_分配器.释放(新键, 新容量 * sizeof(键类型));
            if (新值 != nullptr) m_分配器.释放(新值, 新容量 * sizeof(值类型));
            return false;
        }
        for (std::size_t i = 0; i < 新容量; ++i) {
            新键[i] = 0;
        }
        // 旧成员重散列
        for (std::size_t i = 0; i < m_容量; ++i) {
            const 键类型 键 = m_键[i];
            if (键 == 0) {
                continue;
            }
            std::size_t 槽 = 键 & (新容量 - 1);
            while (新键[槽] != 0) {
                槽 = (槽 + 1) & (新容量 - 1);
            }
            新键[槽] = 键;
            新值[槽] = m_值[i];
        }
        if (m_键 != nullptr) {
            m_分配器.释放(m_键, m_容量 * sizeof(键类型));
        }
        if (m_值 != nullptr) {
            m_分配器.释放(m_值, m_容量 * sizeof(值类型));
        }
        m_键 = 新键;
        m_值 = 新值;
        m_容量 = 新容量;
        return true;
    }

    static constexpr std::size_t 初始容量 = 1u << 12;  // 4096 槽 ≈ 48KB，批内按需倍增

    平台::大页分配器& m_分配器;
    键类型* m_键 = nullptr;
    值类型* m_值 = nullptr;
    std::size_t m_容量 = 0;
    std::size_t m_成员数 = 0;
};

}  // namespace 迅捷搜::工具
