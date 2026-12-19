// 工具/大页数组.h
// 旧源：C_数组:565-808（大页基本数组模板类）、:777-799（1.25 倍扩容与"实际字节"回填）
// 口径：
//   - 扩容策略 新容量 = 预分配 + (预分配 >> 2)，不足则取目标总数（1.25 倍）；
//   - 预分配只增不减（旧 预分配尺寸 属性写入直接返回）；
//   - 从指针复制 = 覆盖语义、按需申请不预留；
//   - 释放必须带长度（PAL 的 munmap 需要）。
// 与旧实现的唯一差异（决策 D-026）：旧 内存大页_申请内存 会回填"实际分配字节"，
// 容量 = 实际字节/成员尺寸（可能大于请求）；本 PAL 不做对齐放大，容量按请求值。
// 数据正确性不受影响，只影响后续扩容的时机。
#pragma once

#include "../平台/平台.h"

#include <cstddef>
#include <cstring>

namespace 迅捷搜::工具 {

template <typename 成员类型>
class 大页数组 {
public:
    explicit 大页数组(平台::大页分配器& 分配器) noexcept : m_分配器(分配器) {}
    ~大页数组() { 清理(); }

    大页数组(const 大页数组&) = delete;
    大页数组& operator=(const 大页数组&) = delete;

    // 预留只增不减；目标 <= 当前容量时什么都不做（旧 预分配尺寸 属性语义）。
    bool 预留(std::size_t 目标成员数) {
        if (目标成员数 <= m_预分配) {
            return true;
        }
        return 扩容保留(目标成员数);
    }

    // 追加：容量不足时按 1.25 倍扩容并把旧数据搬过去。
    bool 从指针添加(const 成员类型* 源, std::size_t 数量) {
        if (源 == nullptr || 数量 == 0) {
            return false;  // 旧实现：成员数<=0 || 源==0 → 假
        }
        const std::size_t 目标总数 = m_成员数 + 数量;
        if (目标总数 > m_预分配) {
            std::size_t 新容量 = m_预分配 + (m_预分配 >> 2);
            if (新容量 < 目标总数) {
                新容量 = 目标总数;
            }
            if (!扩容保留(新容量)) {
                return false;
            }
        }
        std::memcpy(m_指针 + m_成员数, 源, 数量 * sizeof(成员类型));
        m_成员数 = 目标总数;
        return true;
    }

    // 覆盖：按需申请、不预留、不保留旧数据（旧 从指针复制成员 语义）。
    bool 从指针复制(const 成员类型* 源, std::size_t 数量) {
        if (源 == nullptr) {
            return 数量 == 0;
        }
        if (数量 == 0) {
            m_成员数 = 0;
            return true;
        }
        if (数量 > m_预分配) {
            void* 新块 = m_分配器.分配(数量 * sizeof(成员类型));
            if (新块 == nullptr) {
                return false;  // 申请失败保留旧块（旧实现同样在申请失败处直接返回假）
            }
            if (m_指针 != nullptr) {
                m_分配器.释放(m_指针, m_预分配 * sizeof(成员类型));
            }
            m_指针 = static_cast<成员类型*>(新块);
            m_预分配 = 数量;
        }
        std::memcpy(m_指针, 源, 数量 * sizeof(成员类型));
        m_成员数 = 数量;
        return true;
    }

    // 尾插一个成员（旧 加入成员 语义）；容量不足按 1.25 倍扩容。
    bool 加入成员(const 成员类型& 值) {
        if (m_成员数 + 1 > m_预分配) {
            std::size_t 新容量 = m_预分配 + (m_预分配 >> 2);
            if (新容量 < m_成员数 + 1) {
                新容量 = m_成员数 + 1;
            }
            if (!扩容保留(新容量)) {
                return false;
            }
        }
        m_指针[m_成员数] = 值;
        ++m_成员数;
        return true;
    }

    // 旧 取成员值/置成员值：越界读返回默认值；越界写返回假。
    成员类型 取成员值(std::size_t 下标) const noexcept {
        return 下标 < m_成员数 ? m_指针[下标] : 成员类型{};
    }
    bool 置成员值(std::size_t 下标, const 成员类型& 值) noexcept {
        if (下标 >= m_成员数) {
            return false;
        }
        m_指针[下标] = 值;
        return true;
    }

    void 清理() {
        if (m_指针 != nullptr) {
            m_分配器.释放(m_指针, m_预分配 * sizeof(成员类型));
            m_指针 = nullptr;
        }
        m_成员数 = 0;
        m_预分配 = 0;
    }

    成员类型* 数据() noexcept { return m_指针; }
    const 成员类型* 数据() const noexcept { return m_指针; }
    std::size_t 成员数() const noexcept { return m_成员数; }
    std::size_t 预分配容量() const noexcept { return m_预分配; }

    // 空闲收缩：容量明显高于成员数时搬到“成员数 + 1/64 余量”的精确块，释放扩容高水位。
    // 调用方须保证没有并发读者（同步消费者在引擎写锁内、队列空闲时调用）。
    bool 收缩到成员数() {
        const std::size_t 余量 = m_成员数 / 64 > 64 ? m_成员数 / 64 : 64;
        const std::size_t 目标 = m_成员数 + 余量;
        if (m_预分配 <= 目标) {
            return false;
        }
        if (目标 == 0) {
            if (m_指针 != nullptr) {
                m_分配器.释放(m_指针, m_预分配 * sizeof(成员类型));
                m_指针 = nullptr;
            }
            m_预分配 = 0;
            return true;
        }
        void* 新块 = m_分配器.分配(目标 * sizeof(成员类型));
        if (新块 == nullptr) {
            return false;
        }
        if (m_成员数 > 0) {
            std::memcpy(新块, m_指针, m_成员数 * sizeof(成员类型));
        }
        if (m_指针 != nullptr) {
            m_分配器.释放(m_指针, m_预分配 * sizeof(成员类型));
        }
        m_指针 = static_cast<成员类型*>(新块);
        m_预分配 = 目标;
        return true;
    }

private:
    bool 扩容保留(std::size_t 目标容量) {
        void* 新块 = m_分配器.分配(目标容量 * sizeof(成员类型));
        if (新块 == nullptr) {
            return false;
        }
        if (m_指针 != nullptr) {
            if (m_成员数 > 0) {
                std::memcpy(新块, m_指针, m_成员数 * sizeof(成员类型));
            }
            m_分配器.释放(m_指针, m_预分配 * sizeof(成员类型));
        }
        m_指针 = static_cast<成员类型*>(新块);
        m_预分配 = 目标容量;
        return true;
    }

    平台::大页分配器& m_分配器;
    成员类型* m_指针 = nullptr;
    std::size_t m_成员数 = 0;
    std::size_t m_预分配 = 0;
};

}  // namespace 迅捷搜::工具
