// 索引/父目录子链_导入导出.cpp
// XJSL 子链段落盘：位图、块槽长/槽值 LEB128、兄弟链差分 zigzag 负载的导出与导入校验。
#include "父目录子链.h"
#include "父目录子链内部.h"

#include "../工具/字节序.h"
#include "../工具/变长整数.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace 迅捷搜::索引 {
namespace {

using 工具::字节序::追加4;
using 工具::字节序::追加8;
using 工具::字节序::读4;
using 工具::字节序::读4有符号;
using 工具::字节序::读8;

using 内部::字节置位数;
using 内部::上取2幂;

}  // namespace

bool 父目录子链索引::导出子链(std::vector<std::uint8_t>& 输出) const {
    输出.clear();
    const std::uint32_t 有效字节 = static_cast<std::uint32_t>((m_位图有效长 + 7) / 8);
    追加4(输出, 子链落盘魔数);
    追加4(输出, 有效字节);
    for (std::uint32_t i = 0; i < 有效字节; ++i) {
        输出.push_back(i < m_位图.size() ? m_位图[i] : static_cast<std::uint8_t>(0));
    }

    const std::uint32_t 块数 = static_cast<std::uint32_t>(m_块槽长.成员数());
    追加4(输出, 块数);
    // v2.4：块槽长 0..512，改无符号 LEB128（1~2B），不再固定 4B。
    for (std::size_t 块 = 0; 块 < m_块槽长.成员数(); ++块) {
        工具::追加无符号变长整数(输出, static_cast<std::uint64_t>(m_块槽长.取成员值(块)));
    }
    // v2.4：槽值是子 ID（可在任意块），不再固定 4B。0 = -1 墓碑；
    // 其余写「子 ID + 1」的纯 LEB128，按 ID 规模自动 1~5B，不截断。
    for (std::size_t 块 = 0; 块 < m_块槽长.成员数(); ++块) {
        const std::int64_t 块指针 = m_块槽指针.取成员值(块);
        const std::size_t 槽长 = static_cast<std::size_t>(m_块槽长.取成员值(块));
        if (块指针 == 0) {
            continue;
        }
        const auto* 槽 = reinterpret_cast<const std::int32_t*>(static_cast<std::uintptr_t>(块指针));
        for (std::size_t i = 0; i < 槽长; ++i) {
            // 槽值存的是子 ID，可落在任意块，不能按父块基址折算偏移。
            // 统一写 0 = -1 墓碑；其余 = 子 ID + 1 的纯 LEB128（3~4B 为主，极大 ID 自动扩宽）。
            const std::uint64_t 编码 = 槽[i] < 0 ? 0 : static_cast<std::uint64_t>(槽[i]) + 1;
            工具::追加无符号变长整数(输出, 编码);
        }
    }

    // v2.4：兄弟链 next 数组不再写死 4 字节。0 = -1（无兄弟）；其余存
    // 「next - i」的 zigzag + LEB128 动态宽度。大量 i-1/i-2 只占 1B，
    // 畸形大跨度会自动扩到 2/3/4/5 字节，不会截断。
    std::vector<std::uint8_t> 下一负载;
    下一负载.reserve(下一个数量() * 2);
    for (std::size_t i = 0; i < 下一个数量(); ++i) {
        const std::int64_t 下一 = static_cast<std::int64_t>(m_下一个[i]);
        std::int64_t 编码 = 0;
        if (下一 != -1) {
            const std::int64_t 差分 = 下一 - static_cast<std::int64_t>(i);
            编码 = static_cast<std::int64_t>(工具::之字编码(差分)) + 1;
        }
        工具::追加差分变长整数(下一负载, 编码);
    }
    追加4(输出, static_cast<std::uint32_t>(下一个数量()));
    追加8(输出, static_cast<std::uint64_t>(下一负载.size()));
    输出.insert(输出.end(), 下一负载.begin(), 下一负载.end());
    return true;
}

std::ptrdiff_t 父目录子链索引::导入子链(const std::uint8_t* 数据, std::size_t 可用长度) {
    m_前驱表.clear();  // 导入是整体替换：旧 ID 的前驱表一律作废，后续按需重建
    m_前驱表触发计数.clear();
    if (数据 == nullptr || 可用长度 < 12) {
        return -1;
    }
    if (读4(数据) != 子链落盘魔数) {
        return -1;  // 旧格式子链无魔数（开头是头长≈行数）→ 兜底重建
    }
    const std::int32_t 有效字节原 = 读4有符号(数据 + 4);
    if (有效字节原 < 0 || static_cast<std::size_t>(12) + static_cast<std::size_t>(有效字节原) > 可用长度) {
        return -1;
    }
    const std::size_t 有效字节 = static_cast<std::size_t>(有效字节原);
    // 旧源 文件编号哈希:833/:863：块数夹在位图之后，不能与前面的位图连续读；
    // 逐块校验失败不退化为 -1（避免末段损坏被误判为整库无效而清库）。
    if (12 + 有效字节 > 可用长度) {
        return -1;
    }
    const std::int32_t 块数原 = 读4有符号(数据 + 8 + 有效字节);
    if (块数原 < 0 || static_cast<std::size_t>(块数原) > 可用长度 / 2) {
        return -1;
    }
    const std::size_t 块数 = static_cast<std::size_t>(块数原);

    // v2.4：块槽长 0..512 的 LEB128 序列（每项 1~2B），逐项解出后再定位槽数据。
    std::vector<std::size_t> 槽长表(块数, 0);
    std::size_t 槽长合计 = 0;
    std::size_t 偏移 = 12 + 有效字节;
    for (std::size_t 块 = 0; 块 < 块数; ++块) {
        std::uint64_t 槽长值 = 0;
        std::size_t 消费 = 0;
        if (!工具::读取无符号变长整数(数据 + 偏移, 可用长度 - 偏移, 槽长值, 消费)) {
            return -1;
        }
        偏移 += 消费;
        if (槽长值 > 块内ID数) {
            return -1;
        }
        槽长表[块] = static_cast<std::size_t>(槽长值);
        槽长合计 += 槽长表[块];
    }
    const std::size_t 槽数据起点 = 偏移;

    清空();
    if (块数 > 0 && !确保块表(块数 - 1)) {
        清空();
        return -1;
    }

    // 槽值扫描：0 = -1 墓碑；其余 = 子 ID + 1（子 ID 可在任意块）。
    bool 槽值坏 = false;
    for (std::size_t 块 = 0; 块 < 块数; ++块) {
        for (std::size_t i = 0; i < 槽长表[块]; ++i) {
            std::uint64_t 槽码 = 0;
            std::size_t 消费 = 0;
            if (!工具::读取无符号变长整数(数据 + 偏移, 可用长度 - 偏移, 槽码, 消费)) {
                清空();
                return -1;
            }
            偏移 += 消费;
            if (槽码 > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + 1ULL) {
                槽值坏 = true;
            }
        }
    }
    std::size_t 消费长 = 偏移;
    if (可用长度 - 消费长 < 12) {
        清空();
        return -1;  // [4B 下一长][8B 下一负载长] 放不下
    }
    const std::int32_t 下一长原 = 读4有符号(数据 + 消费长);
    const std::uint64_t 下一负载长 = 读8(数据 + 消费长 + 4);
    const std::size_t 下一头起点 = 消费长;
    if (下一长原 < 0 || 12ull + 下一负载长 > 可用长度 - 消费长) {
        清空();
        return -1;
    }
    const std::size_t 下一长 = static_cast<std::size_t>(下一长原);
    if (下一长 > 下一负载长) {
        清空();
        return -static_cast<std::ptrdiff_t>(消费长 + 12 + 下一负载长);
    }
    const std::size_t 下一负载起点 = 消费长 + 12;
    消费长 += 12 + static_cast<std::size_t>(下一负载长);  // 段总长确定，下方校验失败按此负返回
    if (槽值坏) {
        清空();
        return -static_cast<std::ptrdiff_t>(消费长);
    }

    // 块表覆盖范围之外的位图字节必须全 0：置位位超出块数时 置位目录 会因"位已置"提前返回、永不补建块表
    std::size_t 尾部置位数 = 0;
    for (std::size_t 字节 = 块数 * 64; 字节 < 有效字节; ++字节) {
        尾部置位数 += 字节置位数(数据[8 + 字节]);
    }
    if (尾部置位数 != 0) {
        清空();
        return -static_cast<std::ptrdiff_t>(消费长);
    }

    偏移 = 槽数据起点;
    // 每个子 ID 只能挂在一个父目录的一条兄弟链上；重复槽位或链内重复/成环都会让
    // 子树遍历反复产出同一 ID。槽值只是各目录的链头（普通目录的槽值是其子链首子，
    // 自身也可能是别的父目录下的兄弟节点），因此校验必须沿 next 走完整条链。
    // 1=已遍历；每条链从头走到 -1，撞到已访问节点即说明重复挂载或成环。
    std::vector<std::uint8_t> 链状态;
    if (下一长 > 0) {
        链状态.assign(下一长, 0);
    }
    for (std::size_t 块 = 0; 块 < 块数; ++块) {
        const std::size_t 本槽长 = 槽长表[块];
        // 逐块交叉校验：本块位图置位数必须等于槽长，否则块内前缀槽号会越过本块槽长/容量
        std::size_t 块置位数 = 0;
        const std::size_t 位图块起始 = 块 * 64;
        std::size_t 位图块结束 = 位图块起始 + 64;
        if (位图块结束 > 有效字节) {
            位图块结束 = 有效字节;
        }
        for (std::size_t 字节 = 位图块起始; 字节 < 位图块结束; ++字节) {
            块置位数 += 字节置位数(数据[8 + 字节]);
        }
        if (块置位数 != 本槽长) {
            清空();
            return -static_cast<std::ptrdiff_t>(消费长);
        }
        if (本槽长 > 0) {
            const std::size_t 容量 = 上取2幂(本槽长);
            std::int32_t* 槽 = 分配块槽(容量, 本槽长, nullptr);
            if (槽 == nullptr) {
                清空();
                return -1;  // P2-5：池分配失败=偏移不可前移，不是"已对齐的负消费长"
            }
            for (std::size_t i = 0; i < 本槽长; ++i) {
                std::uint64_t 槽码 = 0;
                std::size_t 消费 = 0;
                if (!工具::读取无符号变长整数(数据 + 偏移, 下一头起点 - 偏移,
                                               槽码, 消费)) {
                    清空();
                    return -static_cast<std::ptrdiff_t>(消费长);
                }
                偏移 += 消费;
                if (槽码 == 0) {
                    槽[i] = -1;
                } else if (槽码 <= static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + 1ULL) {
                    const std::int32_t 子ID = static_cast<std::int32_t>(槽码 - 1);
                    if (子ID < 0 || static_cast<std::size_t>(子ID) >= 下一长) {
                        清空();
                        return -static_cast<std::ptrdiff_t>(消费长);
                    }
                    槽[i] = 子ID;
                } else {
                    清空();
                    return -static_cast<std::ptrdiff_t>(消费长);
                }
            }
            (void)m_块槽指针.置成员值(块, static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(槽)));
            (void)m_块槽长.置成员值(块, static_cast<std::int32_t>(本槽长));
            (void)m_块槽容量.置成员值(块, static_cast<std::int32_t>(容量));
        }
    }
    if (偏移 != 下一头起点) {
        清空();
        return -static_cast<std::ptrdiff_t>(消费长);
    }
    if (槽长合计 > 有效字节 * 8) {
        清空();
        return -static_cast<std::ptrdiff_t>(消费长);
    }

    if (下一长 == 0) {
        if (下一负载长 != 0) {
            清空();
            return -static_cast<std::ptrdiff_t>(消费长);
        }
    } else {
        确保_容量(static_cast<std::int32_t>(下一长));
        if (下一长 > m_下一个数量) {
            清空();
            return -1;  // 兄弟链容量申请失败：偏移不可前移
        }
        std::size_t 负载已用 = 0;
        for (std::size_t i = 0; i < 下一长; ++i) {
            std::int64_t 编码 = 0;
            std::size_t 消费 = 0;
            if (!工具::读取差分变长整数(数据 + 下一负载起点 + 负载已用,
                                        static_cast<std::size_t>(下一负载长) - 负载已用,
                                        0, 编码, 消费)) {
                清空();
                return -static_cast<std::ptrdiff_t>(消费长);
            }
            负载已用 += 消费;
            std::int32_t 下一 = -1;
            if (编码 != 0) {
                if (编码 < 0) {
                    清空();
                    return -static_cast<std::ptrdiff_t>(消费长);
                }
                const std::int64_t 差分 = 工具::之字解码(static_cast<std::uint64_t>(编码 - 1));
                const std::int64_t 还原 = static_cast<std::int64_t>(i) + 差分;
                if (还原 < std::numeric_limits<std::int32_t>::min() ||
                    还原 > std::numeric_limits<std::int32_t>::max()) {
                    清空();
                    return -static_cast<std::ptrdiff_t>(消费长);
                }
                下一 = static_cast<std::int32_t>(还原);
            }
            m_下一个[i] = 下一;
        }
        if (负载已用 != 下一负载长) {
            清空();
            return -static_cast<std::ptrdiff_t>(消费长);
        }
    }

    // 兄弟链校验（只看槽位里在链上的链头；摘除后残留的 next 数组槽不影响遍历）：
    // 从每个目录槽的链头沿 next 走到 -1，节点必须落在 [0, 下一长) 且全局只访问一次；
    // 重复访问 = 同一子 ID 挂到两条链/链内成环，畸形段拒载，加载端会按行重建。
    for (std::size_t 块 = 0; 块 < 块数; ++块) {
        const std::size_t 本槽长 = 槽长表[块];
        if (本槽长 == 0) {
            continue;
        }
        const auto* 槽 = reinterpret_cast<const std::int32_t*>(
            static_cast<std::uintptr_t>(m_块槽指针.取成员值(块)));
        if (槽 == nullptr) {
            continue;
        }
        for (std::size_t i = 0; i < 本槽长; ++i) {
             std::int32_t 当前 = 槽[i];
            while (当前 >= 0) {
                if (static_cast<std::size_t>(当前) >= 下一长 ||
                    链状态[static_cast<std::size_t>(当前)] != 0) {
                    清空();
                    return -static_cast<std::ptrdiff_t>(消费长);  // 越界 / 重复挂载 / 成环
                }
                链状态[static_cast<std::size_t>(当前)] = 1;
                当前 = m_下一个[static_cast<std::size_t>(当前)];
            }
        }
    }

    if (有效字节 > 0) {
        m_位图.assign(有效字节, 0);
        for (std::size_t i = 0; i < 有效字节; ++i) {
            m_位图[i] = 数据[8 + i];
        }
        m_位图有效长 = 有效字节 * 8;
    }
    return static_cast<std::ptrdiff_t>(消费长);
}

}  // namespace 迅捷搜::索引
