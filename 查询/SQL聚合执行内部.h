// 查询/SQL聚合执行内部.h
// 紧凑聚合路径共用的计数组与索引表；只被 SQL聚合执行_紧凑*.cpp 包含。
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {

// 路径父键直出专用稠密整数索引：5M 次查找 + 58 万插入，std::unordered_map
// 每槽一次指针跳转；这里用连续键/值数组 + 线性探测，槽数按预估组数取 2 的幂，
// 负载约 0.56，通常 1~2 次探测命中。表生命周期只在扫描函数内，不挂到结果对象。
struct 路径组索引 {
    static constexpr std::int32_t 空键 = std::numeric_limits<std::int32_t>::min();
    std::vector<std::int32_t> 键;
    std::vector<std::int32_t> 值;
    std::size_t 掩码 = 0;
    std::size_t 已有 = 0;

    void 初始化(std::size_t 预估组数) {
        std::size_t 容量 = 1;
        while (容量 < 预估组数) 容量 <<= 1;
        if (容量 < 16) 容量 = 16;
        键.assign(容量, 空键);
        值.assign(容量, -1);
        掩码 = 容量 - 1;
        已有 = 0;
    }
    static std::size_t 哈希(std::int32_t 键值) {
        std::uint32_t x = static_cast<std::uint32_t>(键值);
        x ^= x >> 16;
        x *= 0x7feb352dU;
        x ^= x >> 15;
        x *= 0x846ca68bU;
        x ^= x >> 16;
        return static_cast<std::size_t>(x);
    }
    std::size_t 找槽(std::int32_t 键值) const {
        std::size_t i = 哈希(键值) & 掩码;
        while (键[i] != 空键 && 键[i] != 键值) i = (i + 1) & 掩码;
        return i;
    }
    std::int32_t 查找(std::int64_t 键值64) const {
        const std::int32_t 键值 = static_cast<std::int32_t>(键值64);
        const std::size_t i = 找槽(键值);
        return 键[i] == 键值 ? 值[i] : -1;
    }
    void 扩容() {
        std::vector<std::int32_t> 旧键 = std::move(键);
        std::vector<std::int32_t> 旧值 = std::move(值);
        初始化(旧键.size() * 2);
        for (std::size_t i = 0; i < 旧键.size(); ++i) {
            if (旧键[i] != 空键) {
                const std::size_t 槽 = 找槽(旧键[i]);
                键[槽] = 旧键[i];
                值[槽] = 旧值[i];
                ++已有;
            }
        }
    }
    void 插入(std::int64_t 键值64, std::int32_t 组号) {
        if ((已有 + 1) * 10 > 键.size() * 7) 扩容();   /* 负载 >0.7 才翻倍 */
        const std::int32_t 键值 = static_cast<std::int32_t>(键值64);
        const std::size_t i = 找槽(键值);
        键[i] = 键值;
        值[i] = 组号;
        ++已有;
    }
};

// 单列整数键 + 纯 COUNT(*) + ORDER BY + LIMIT 的紧凑计数表项：
// 不为每个唯一键建完整 SQL聚合分组项（后者含 22 项组统计/去重集合/字符串，
// 4.7M 个唯一 FName 会瞬时吃掉约 2GB）；这里只存首成员/计数/首次出现序，
// 排完前 K 组后再为最终组补成员与组统计。
struct 紧凑计数组 {
    std::int32_t 首成员ID = -1;
    std::int32_t 计数 = 0;
    std::int32_t 首次序 = 0;
    std::int64_t 整数和 = 0;
    std::int64_t 最小值 = 0;
    std::int64_t 最大值 = 0;
    bool 有值 = false;
};

// 多聚合版（COUNT/SUM/AVG/MIN/MAX 最多 4 个）：同一直方表内每组内联聚合状态。
struct 紧凑聚合状态 {
    std::int32_t 计数 = 0;
    std::int64_t 值 = 0;
    bool 有值 = false;
};
struct 紧凑多计数组 {
    std::int32_t 首成员ID = -1;
    std::int32_t 计数 = 0;
    std::int32_t 首次序 = 0;
    std::int32_t 聚合数 = 0;
    紧凑聚合状态 聚合[4];
};

// D-232/D-236：紧凑计数表的"索引后端 + 稠密组数组"两层结构。
// 旧实现按名字池槽数整表定容（4.7M 槽 × 48B = 230MB 瞬时；多聚合 112B = 520MB），
// 而真正被触碰的键往往只有几千。索引后端二选一：
//   稀疏索引表——槽界键（文件名/父名/根目录：键 = 名槽或行 ID < 槽数）直索引，
//               4096 键/块的 uint32 表（首触才分配 16KB 块，0=未触碰），O(1) 无哈希；
//   哈希索引表——无界键（数值/时间列：文件大小可到 2^63）开放 unordered_map。
// 组状态统一放 计数表 的稠密组数组（只随实际组数增长）；**外部只存组下标**——
// 组数组增长会搬移元素，存指针会悬垂。
// 块用 new[]/delete[] 是刻意的：工程全局 operator new[]/delete[] 已转发 平台::内存，
// 仍走统一分配层；不要改成裸 std::malloc 或绕开全局 operator new。
class 稀疏索引表 {
public:
    explicit 稀疏索引表(std::size_t 总键数)
        : m_块数((总键数 + 块键 - 1) / 块键), m_块表(m_块数, nullptr) {}
    ~稀疏索引表() {
        for (std::uint32_t* 块 : m_块表) {
            delete[] 块;
        }
    }
    稀疏索引表(const 稀疏索引表&) = delete;
    稀疏索引表& operator=(const 稀疏索引表&) = delete;

    // 取键的索引；不存在则分配。返回 {稠密组下标, 是否新建}。
    std::pair<std::uint32_t, bool> 组下标(std::size_t 键) {
        std::uint32_t*& 块 = m_块表[键 / 块键];
        if (块 == nullptr) {
            块 = new std::uint32_t[块键]{};  // 值初始化：全 0
        }
        std::uint32_t& 槽 = 块[键 % 块键];
        if (槽 == 0) {
            槽 = m_下一码++;
            return {槽 - 1, true};
        }
        return {槽 - 1, false};
    }

private:
    static constexpr std::size_t 块键 = 4096;
    std::size_t m_块数;
    std::vector<std::uint32_t*> m_块表;
    std::uint32_t m_下一码 = 1;  // 0 留作"未触碰"
};

// 无界整数键开放寻址哈希表：替代 std::unordered_map<int64_t,uint32_t>，避免
// 百万级分组时每键一次节点分配与指针跳转。键域由调用方先过滤无效分组键
// （int64 最小值），故可用它作为空槽哨兵。
class 扁平整数索引表 {
public:
    static constexpr std::int64_t 空键 = std::numeric_limits<std::int64_t>::min();

    static std::size_t 哈希(std::int64_t 键) {
        std::uint64_t x = static_cast<std::uint64_t>(键);
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return static_cast<std::size_t>(x ^ (x >> 31));
    }

    // 返回 {组下标, 是否新建}；新建时把新值写入表中。
    std::pair<std::uint32_t, bool> 取或插(std::int64_t 键, std::uint32_t 新值) {
        if (m_键.empty()) 初始化容量(256);
        if ((m_已有 + 1) * 10 > m_键.size() * 7) {
            扩容();
        }
        std::size_t 槽 = 哈希(键) & m_掩码;
        while (m_键[槽] != 空键 && m_键[槽] != 键) {
            槽 = (槽 + 1) & m_掩码;
        }
        if (m_键[槽] == 键) {
            return {m_值[槽], false};
        }
        m_键[槽] = 键;
        m_值[槽] = 新值;
        ++m_已有;
        return {新值, true};
    }

private:
    void 初始化容量(std::size_t 需要) {
        std::size_t 容量 = 256;
        while (容量 < 需要) 容量 <<= 1;
        m_键.assign(容量, 空键);
        m_值.assign(容量, 0);
        m_掩码 = 容量 - 1;
        m_已有 = 0;
    }
    void 扩容() {
        std::vector<std::int64_t> 旧键 = std::move(m_键);
        std::vector<std::uint32_t> 旧值 = std::move(m_值);
        初始化容量(旧键.size() * 2);
        for (std::size_t i = 0; i < 旧键.size(); ++i) {
            if (旧键[i] == 空键) continue;
            std::size_t 槽 = 哈希(旧键[i]) & m_掩码;
            while (m_键[槽] != 空键) 槽 = (槽 + 1) & m_掩码;
            m_键[槽] = 旧键[i];
            m_值[槽] = 旧值[i];
            ++m_已有;
        }
    }

    std::vector<std::int64_t> m_键;
    std::vector<std::uint32_t> m_值;
    std::size_t m_掩码 = 0;
    std::size_t m_已有 = 0;
};

template <typename 组类型>
class 计数表 {
public:
    计数表(std::size_t 槽数, bool 键槽界) : m_槽界(键槽界), m_稀疏(键槽界 ? 槽数 : 0) {}

    // 取键的组；不存在则追加。返回 {稠密组下标, 是否新建}。
    std::pair<std::uint32_t, bool> 组下标(std::int64_t 键) {
        if (m_槽界) {
            auto 结果 = m_稀疏.组下标(static_cast<std::size_t>(键));
            if (结果.second) {
                m_组表.emplace_back();  // 稀疏后端分配新码时同步建组
            }
            return 结果;
        }
        const auto 码 = static_cast<std::uint32_t>(m_组表.size());
        auto 结果 = m_哈希.取或插(键, 码);
        if (结果.second) {
            m_组表.emplace_back();
        }
        return 结果;
    }
    std::vector<组类型>& 组表() { return m_组表; }
    const std::vector<组类型>& 组表() const { return m_组表; }

private:
    bool m_槽界;
    稀疏索引表 m_稀疏;
    扁平整数索引表 m_哈希;
    std::vector<组类型> m_组表;
};

}  // namespace 迅捷搜::查询
