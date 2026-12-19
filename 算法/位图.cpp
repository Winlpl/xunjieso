// 算法/位图.cpp
// 只放分配与重置；热路径（取位 / 置位 / 取字 / 或字 / 遍历置位）在 位图.h 内联。
#include "位图.h"

#include <cassert>

namespace 迅捷搜::算法 {

void 位图::重置(std::size_t 成员数, bool 初始值, bool 保留原始数据) {
    // 旧源 算法:5128-5129：按 64 对齐向上取整（旧源以字节计 64 位 ≈ 8 字节，这里直接按字对齐）
    const std::size_t 字数 = (成员数 + 位图字掩码) >> 位图字移位;
    const std::uint64_t 填充 = 初始值 ? ~0ull : 0ull;
    if (保留原始数据) {
        m_字.resize(字数, 填充);  // 旧元素原样保留，只给新增的字填初值
    } else {
        m_字.assign(字数, 填充);
    }
    // 未使用的高位必须恒 0：初值=真时最后一字整字填 ~0 会把超出 成员数 的位留成 1，
    // 导致 统计置位 多计、序列化位图校验失败（读位图 要求尾部未用位为 0）。
    const std::size_t 尾位 = 成员数 & 位图字掩码;
    if (初始值 && 尾位 != 0 && 字数 != 0) {
        m_字.back() &= (1ull << 尾位) - 1ull;
    }
    m_成员数 = 成员数;
}

void 位图::清空() noexcept {
    m_字.clear();
    m_字.shrink_to_fit();
    m_成员数 = 0;
}

void 位图::插入位(std::size_t 索引, bool 值) {
    assert(索引 <= m_成员数);
    const std::size_t 新成员数 = m_成员数 + 1;
    const std::size_t 新字数 = (新成员数 + 位图字掩码) >> 位图字移位;
    m_字.resize(新字数, 0);
    const std::size_t 字索引 = 索引 >> 位图字移位;
    const std::size_t 位偏移 = 索引 & 位图字掩码;
    const std::uint64_t 低位掩码 = (位偏移 == 0) ? 0ull : ((1ull << 位偏移) - 1ull);
    // 先处理受影响的后续字（高位方向），此时前一字仍是旧值。
    for (std::size_t w = 新字数; w > 字索引 + 1; --w) {
        const std::size_t i = w - 1;
        const std::uint64_t 当前 = m_字[i];
        const std::uint64_t 前一 = m_字[i - 1];
        m_字[i] = (当前 << 1) | (前一 >> 63);
    }
    const std::uint64_t 当前 = m_字[字索引];
    m_字[字索引] = (当前 & 低位掩码) | ((当前 & ~低位掩码) << 1) |
                   (值 ? (1ull << 位偏移) : 0ull);
    m_成员数 = 新成员数;
}

void 位图::删除位(std::size_t 索引) noexcept {
    assert(索引 < m_成员数);
    const std::size_t 旧字数 = m_字.size();
    const std::size_t 新成员数 = m_成员数 - 1;
    const std::size_t 新字数 = (新成员数 + 位图字掩码) >> 位图字移位;
    const std::size_t 字索引 = 索引 >> 位图字移位;
    const std::size_t 位偏移 = 索引 & 位图字掩码;
    const std::uint64_t 低位掩码 = (位偏移 == 0) ? 0ull : ((1ull << 位偏移) - 1ull);
    // 从低位字向高位字处理（高位字尚未被修改）；最后再裁掉多余尾字。
    // 低位掩码只对删除位所在的首字生效：后续字整体右移一位，
    // 否则后续字低 位偏移 个位会被错误保留、移位后的位会被掩码丢弃。
    for (std::size_t w = 字索引; w < 新字数; ++w) {
        const std::uint64_t 当前 = m_字[w];
        const std::uint64_t 下一 = (w + 1 < 旧字数) ? m_字[w + 1] : 0ull;
        m_字[w] = (w == 字索引)
                      ? ((当前 & 低位掩码) | ((当前 >> 1) & ~低位掩码) | ((下一 & 1ull) << 63))
                      : ((当前 >> 1) | ((下一 & 1ull) << 63));
    }
    m_字.resize(新字数);
    m_成员数 = 新成员数;
}

std::size_t 位图::统计置位() const noexcept {
    std::size_t 计 = 0;
    for (const std::uint64_t 字 : m_字) {
        计 += static_cast<std::size_t>(std::popcount(字));
    }
    return 计;
}

}  // namespace 迅捷搜::算法
