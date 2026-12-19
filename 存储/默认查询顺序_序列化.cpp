// 存储/默认查询顺序_序列化.cpp
// [7] 段的保存/加载：差分变长整数负载、悬空 ID 剔除与字段一致性回退。
#include "默认查询顺序.h"

#include "../工具/变长整数.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace 迅捷搜::存储 {

void 默认查询顺序::序列化(std::vector<std::uint8_t> &输出) {
    // 新库/重建库在首次保存前可能还没有执行过查询，默认序仍是"未构建"。
    // 只写标记 0 会让下次加载按数百万行全量重建（当前 5M 行约 333ms）。
    // 保存路径持引擎写锁，这里补建一次即可让首份库直接带 [7]；关闭落盘时仍写 0。
    if (!m_已构建 && m_落盘) {
        刷新();
    }
    // 落盘前必须把延迟缓冲归并进主数组：否则保存的数组会漏掉本批新增的行、
    // 并残留已删除 ID（加载端虽会剔除悬空 ID，但会置脏触发下次重建）。
    提交插入();
    auto 追加4 = [&输出](std::uint32_t 值) {
        输出.push_back(static_cast<std::uint8_t>(值 & 0xFF));
        输出.push_back(static_cast<std::uint8_t>((值 >> 8) & 0xFF));
        输出.push_back(static_cast<std::uint8_t>((值 >> 16) & 0xFF));
        输出.push_back(static_cast<std::uint8_t>((值 >> 24) & 0xFF));
    };
    if (!m_已构建 || !m_落盘) {
        输出.push_back(0);  // 未落盘标记（加载端排序重建）
        return;
    }
    // B5（2026-12-07）：提交插入() 已把待删除 ID 从主数组剔除，主数组不再有墓碑，
    // 这里直接整表写出（旧实现的「按墓碑下标跳过」分支从未被写入过，属死代码）。
    // v2.4：ID 数组改为「差分 zigzag + LEB128」动态宽度；不写死 3/4 字节，
    // 文件数量再大也只会自然扩宽，不会因为固定宽度截断。
    // 2026-12-14：扁平视图不再常驻，落盘以分段为准 —— 视图已启用且条目数一致时直接读它，
    // 否则按段摊平到临时缓冲（保存是偶发动作，一次 20MB 临时可接受）。
    const std::size_t 总数 = 条目总数();
    std::vector<std::int32_t> 快照;
    const std::vector<std::int32_t> *源 = &m_ID;
    if (!m_视图启用 || m_ID.size() != 总数) {
        快照.resize(总数);
        if (总数 != 0) {
            复制范围(0, 快照.data(), 总数);
        }
        源 = &快照;
    }
    std::vector<std::uint8_t> 负载;
    负载.reserve(源->size() * 3);
    std::int64_t 前一ID = 0;
    for (const std::int32_t ID : *源) {
        工具::追加差分变长整数(负载, static_cast<std::int64_t>(ID) - 前一ID);
        前一ID = ID;
    }
    auto 追加8 = [&输出](std::uint64_t 值) {
        for (const std::uint32_t 位移 : {0u, 8u, 16u, 24u, 32u, 40u, 48u, 56u}) {
            输出.push_back(static_cast<std::uint8_t>((值 >> 位移) & 0xFFu));
        }
    };
    输出.push_back(1);  // 标记 = 1
    追加4(static_cast<std::uint32_t>(m_排序字段));
    输出.push_back(m_排序方式 ? 1 : 0);
    追加4(static_cast<std::uint32_t>(源->size()));
    追加8(static_cast<std::uint64_t>(负载.size()));
    输出.insert(输出.end(), 负载.begin(), 负载.end());
}

// 旧源 :4662 数据库_加载默认查询顺序（[7] 段）
std::int64_t 默认查询顺序::反序列化(const std::uint8_t *数据, std::size_t 长度) {
    m_已构建.store(false, std::memory_order_release);  // 重建期间读者必须走构建锁
    m_待插入.clear();
    m_待插入集.clear();
    m_待删除ID.clear();
    m_归并待办 = false;
    m_归并删除集.clear();
    m_压实待办 = false;
    ++m_缓冲版本;
    {
        std::lock_guard 暂存守卫(m_暂存锁);
        m_暂存.clear();
        m_暂存有效.store(false, std::memory_order_release);
    }
    if (长度 < 1) {
        return -1;
    }
    const std::uint8_t 标记 = 数据[0];
    if (标记 == 0) {
        刷新();  // 加载路径持引擎写锁，排序重建所需读权限由写权限涵盖
        return 1;
    }
    if (长度 < 18) {
        return -1;  // 1+4+1+4+8
    }
    auto 读4 = [&数据](std::size_t 偏移) -> std::uint32_t {
        return static_cast<std::uint32_t>(数据[偏移]) |
               (static_cast<std::uint32_t>(数据[偏移 + 1]) << 8) |
               (static_cast<std::uint32_t>(数据[偏移 + 2]) << 16) |
               (static_cast<std::uint32_t>(数据[偏移 + 3]) << 24);
    };
    auto 读8 = [&数据](std::size_t 偏移) -> std::uint64_t {
        std::uint64_t 值 = 0;
        for (std::uint32_t i = 0; i < 8; ++i) {
            值 |= static_cast<std::uint64_t>(数据[偏移 + i]) << (i * 8);
        }
        return 值;
    };
    const std::uint32_t 字段 = 读4(1);
    const bool 方式 = 数据[5] != 0;
    const std::uint32_t 数量 = 读4(6);
    const std::uint64_t 载荷长 = 读8(10);
    if (载荷长 > 长度 - 18) {
        return -1;
    }
    // 每个差分至少占 1B；数量大于载荷字节数一定是坏段，也顺带防 reserve 被坏头撑爆。
    if (数量 > 载荷长) {
        return -1;
    }
    m_ID.clear();
    m_ID.reserve(数量);
    std::size_t 载荷已用 = 0;
    std::int64_t 前一ID = 0;
    for (std::uint32_t i = 0; i < 数量; ++i) {
        std::int64_t ID = 0;
        std::size_t 消费 = 0;
        if (!工具::读取差分变长整数(数据 + 18 + 载荷已用, static_cast<std::size_t>(载荷长) - 载荷已用,
                                    前一ID, ID, 消费)) {
            m_ID.clear();
            return -1;
        }
        载荷已用 += 消费;
        if (ID < std::numeric_limits<std::int32_t>::min() ||
            ID > std::numeric_limits<std::int32_t>::max()) {
            m_ID.clear();
            return -1;
        }
        m_ID.push_back(static_cast<std::int32_t>(ID));
        前一ID = ID;
    }
    if (载荷已用 != 载荷长) {
        m_ID.clear();
        return -1;
    }
    // 旧源 :4711-4732 校验落盘 ID 有效性：悬空 ID 剔除不拒载（保留原排序，置脏下次保存自愈）。
    // 重复 ID 同样不拒载，但不能只过滤：旧分段版丢失"准备归并失效校验"曾把槽位复用 ID
    // 写成两份，旧键副本留在段内会污染顺序/统计；发现重复直接按当前行源刷新重建（自愈），
    // 顺序与唯一性一次恢复，后续正常保存即写回干净 [7] 段。
    bool 需重建 = false;
    if (m_源 != nullptr) {
        const std::size_t 槽数 = m_源->槽数();
        m_ID.erase(std::remove_if(m_ID.begin(), m_ID.end(),
                                  [this, 槽数](std::int32_t ID) {
                                      return ID < 0 ||
                                             static_cast<std::size_t>(ID) >= 槽数 ||
                                             !m_源->行有效(ID);
                                  }),
                   m_ID.end());
        if (槽数 > 0 && !m_ID.empty()) {
            std::vector<std::uint64_t> 已见((槽数 + 63) / 64, 0);
            for (const std::int32_t ID : m_ID) {
                const std::size_t 位 = static_cast<std::size_t>(ID);
                const std::uint64_t 掩码 = std::uint64_t{1} << (位 & 63u);
                if ((已见[位 >> 6] & 掩码) != 0) {
                    需重建 = true;
                    break;
                }
                已见[位 >> 6] |= 掩码;
            }
        }
    }
    m_排序字段 = static_cast<std::int32_t>(字段);
    m_排序方式 = 方式;
    if (需重建) {
        m_ID.clear();
        m_ID.shrink_to_fit();
        刷新();
        return static_cast<std::int64_t>(18 + 载荷长);
    }
    重建分段();      // 分段容器以反序列化出的 m_ID 为基准（悬空 ID 已在上面剔除）
    // 2026-12-14：分段已拿到全部内容，扁平视图不必常驻（加载态省 19.5MB）。
    // 真正需要 m_ID 的遗留读者走 取数组() 的惰性重建；生产读路径全部已改读分段。
    // 注意：ID→段号索引（m_ID段号窄/宽）由 重建分段() 按段数选宽度建好，这里不能动它。
    m_ID.clear();
    m_ID.shrink_to_fit();
    m_视图启用 = false;
    m_段脏.store(false, std::memory_order_release);
    m_已构建 = true;
    // 旧源 :4769-4772 落盘字段/方式与当前推导不一致 → 刷新重建
    if (m_排序字段 != 取默认排序字段() || m_排序方式 != 取默认排序方式()) {
        刷新();
    }
    return static_cast<std::int64_t>(18 + 载荷长);
}

}  // namespace 迅捷搜::存储
