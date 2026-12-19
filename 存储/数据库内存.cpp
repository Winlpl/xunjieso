#include "数据库内存.h"

#include "区块表.h"
#include "行编码.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace 迅捷搜::存储 {

数据库内存::数据库内存(const 字段表& 表)
    : m_表(表), m_行宽(表.行宽()), m_分配器(迅捷搜::平台::创建大页分配器()) {
    m_文件名偏移 = 表.取偏移(字段_文件名索引);
    m_文件类型偏移 = 表.取偏移(字段_文件类型);
    m_父偏移 = 表.取偏移(字段_父索引);
    m_编号偏移 = 表.取偏移(字段_文件编号);
    if (const 字段* 文件名项 = 表.取(字段_文件名索引); 文件名项 != nullptr) m_文件名长度 = 文件名项->长度;
    if (const 字段* 父项 = 表.取(字段_父索引); 父项 != nullptr) m_父长度 = 父项->长度;
    if (const 字段* 编号项 = 表.取(字段_文件编号); 编号项 != nullptr) m_编号长度 = 编号项->长度;
    if (const 字段* 评分项 = 表.取(字段_文件评分); 评分项 != nullptr) m_文件评分长度 = 评分项->长度;
    if (const 字段* 大小项 = 表.取(字段_文件大小); 大小项 != nullptr) m_文件大小长度 = 大小项->长度;
    // 可选字段：存在标志 + 偏移一次缓存，热路径不再按字段名查表。
    m_有文件评分 = 表.取(字段_文件评分) != nullptr;
    m_有文件大小 = 表.取(字段_文件大小) != nullptr;
    m_有修改时间 = 表.取(字段_修改时间) != nullptr;
    m_有创建时间 = 表.取(字段_创建时间) != nullptr;
    m_有访问时间 = 表.取(字段_访问时间) != nullptr;
    m_有文件属性 = 表.取(字段_文件属性) != nullptr;
    m_文件评分偏移 = 表.取偏移(字段_文件评分);
    m_文件大小偏移 = 表.取偏移(字段_文件大小);
    m_修改时间偏移 = 表.取偏移(字段_修改时间);
    m_创建时间偏移 = 表.取偏移(字段_创建时间);
    m_访问时间偏移 = 表.取偏移(字段_访问时间);
    if (const 字段* 修改项 = 表.取(字段_修改时间); 修改项 != nullptr) m_修改时间长度 = 修改项->长度;
    if (const 字段* 创建项 = 表.取(字段_创建时间); 创建项 != nullptr) m_创建时间长度 = 创建项->长度;
    if (const 字段* 访问项 = 表.取(字段_访问时间); 访问项 != nullptr) m_访问时间长度 = 访问项->长度;
    m_文件属性偏移 = 表.取偏移(字段_文件属性);
    // 每块页数 = 块字节/4KB = 32 × 行宽（131072×行宽 恒为 4KB 的整数倍，页面永不跨块）。
    m_每块页数 = 单块页数(m_行宽);
}

数据库内存::~数据库内存() {
    释放全部区块();
}

bool 数据库内存::预建区块(std::size_t 总槽数, bool 写哨兵) {
    if (m_行宽 == 0 && 总槽数 > 0) {
        return false;  // 行宽未知，无法分配
    }
    const std::size_t 需要块数 = static_cast<std::size_t>(
        (static_cast<std::uint64_t>(总槽数) + 区块行数 - 1) / 区块行数);
    const std::size_t 块字节 = static_cast<std::size_t>(区块行数) * m_行宽;

    if (m_块.size() < 需要块数) {
        m_块.resize(需要块数);  // 先占位再填充，避免元素搬移时重复构造
    }
    // 页状态表随块数一次建齐（全 0 = 已提交）。
    // 必须用 resize 而不是 assign：resize 保留已有块的状态，assign 会把"已归还"全清成"已提交"，
    // 一旦将来出现"归还后再预建/扩容"的调用顺序，读已归还页会直接访问未提交地址（AV）。
    if (m_每块页数 != 0) {
        const std::size_t 页总 = 需要块数 * m_每块页数;
        if (m_页状态.size() < 页总) {
            m_页状态.resize(页总, std::uint8_t{0});
        }
    }
    for (std::size_t i = 0; i < 需要块数; ++i) {
        if (m_块[i].数据 == nullptr) {
            m_块[i].数据 = static_cast<std::uint8_t*>(m_分配器->分配(块字节, false));
            if (m_块[i].数据 == nullptr) {
                return false;
            }
            // 旧源纪律「新槽尾插并写 -2 哨兵（防新块全 0 误判有效）」同样适用于预建块：
            // 全 0 行的 文件名索引=0 会被 取有效行地址 当成有效行（默认查询顺序全库重导
            // 即踩此坑）。新块每行写 -2，分配/加载路径随后覆写真实值。
            // PAL 普通提交（VirtualAlloc/mmap）返回清零页，这里只补哨兵。
            if (写哨兵 && m_文件名偏移 + 4 <= m_行宽) {
                for (std::size_t 行 = 0; 行 < static_cast<std::size_t>(区块行数); ++行) {
                    写行字段(m_块[i].数据 + 行 * m_行宽, m_文件名偏移, 4, 空行哨兵);
                }
            }
        }
    }
    m_槽数 = 总槽数;
    return true;
}

void 数据库内存::释放全部区块() {
    const std::size_t 块字节 = static_cast<std::size_t>(区块行数) * m_行宽;
    if (m_分配器 != nullptr) {
        for (auto& 块 : m_块) {
            if (块.数据 != nullptr) {
                m_分配器->释放(块.数据, 块字节);
                块.数据 = nullptr;
            }
        }
    }
    m_块.clear();
    m_空ID.clear();
    m_页状态.clear();
    m_页状态.shrink_to_fit();
    m_已归还页数 = 0;
    m_槽数 = 0;
}

std::size_t 数据库内存::内存占用字节() const noexcept {
    const std::size_t 块字节 = static_cast<std::size_t>(区块行数) * m_行宽;
    std::size_t 字节 = sizeof(*this) + m_块.capacity() * sizeof(行区块) +
                      m_空ID.size() * sizeof(std::int32_t) + 页状态字节();
    for (const auto& 块 : m_块) {
        if (块.数据 != nullptr) {
            字节 += 块字节;
        }
    }
    // 已归还页已不是进程提交内存，实占口径扣掉；页状态表本身仍计入（38KB 量级）。
    const std::size_t 归还字节 = m_已归还页数 * 内存页字节;
    return 归还字节 < 字节 ? 字节 - 归还字节 : 0;
}

// D-329：空ID复用队列不随库落盘（旧源也没有该段），必须在加载成功后按空行哨兵重建。
// 否则删除留下的洞永远不被复用，新增文件只能尾插：实测 528 万有效行被撑到 755 万槽，
// 行区/文件编号索引/默认查询序全部按 755 万分配，多占约 90MB 提交。
void 数据库内存::重建空ID队列() {
    m_空ID.clear();
    if (m_槽数 == 0 || m_行宽 == 0) return;
    for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(m_槽数); ++ID) {
        if (取有效行地址(ID) == nullptr) {
            m_空ID.push_back(ID);
        }
    }
}

bool 数据库内存::确保区块(std::int32_t ID) {    if (m_行宽 == 0) {
        return false;
    }
    const std::size_t 块号 = static_cast<std::size_t>(区块号(static_cast<std::uint64_t>(ID)));
    const std::size_t 块字节 = static_cast<std::size_t>(区块行数) * m_行宽;
    if (块号 >= m_块.size()) {
        m_块.resize(块号 + 1);
    }
    if (m_每块页数 != 0 && m_页状态.size() < m_块.size() * m_每块页数) {
        m_页状态.resize(m_块.size() * m_每块页数, std::uint8_t{0});
    }
    if (m_块[块号].数据 == nullptr) {
        m_块[块号].数据 = static_cast<std::uint8_t*>(m_分配器->分配(块字节, false));
        if (m_块[块号].数据 == nullptr) {
            return false;
        }
    }
    return true;
}

std::int32_t 数据库内存::分配ID(bool 允许复用) {
    std::int32_t ID = -1;
    const bool 复用 = 允许复用 && !m_空ID.empty();
    if (复用) {
        ID = m_空ID.front();
        m_空ID.pop_front();
    } else {
        if (m_槽数 >= static_cast<std::size_t>((std::numeric_limits<std::int32_t>::max)())) {
            return -1;
        }
        ID = static_cast<std::int32_t>(m_槽数);
        if (!确保区块(ID)) {
            return -1;
        }
        ++m_槽数;
    }

    // 复用槽保持 -2（"已消费的空槽"）；新块全 0 若不写哨兵会被误判有效行
    std::uint8_t* 行 = 取可写行地址(ID);
    if (行 == nullptr) {
        // 取不到可写行（复用槽的页已被 释放空闲页 归还 / 页状态异常）：此时 ID 既不在
        // 空ID 队列也不有效 = 永久丢失，可分配 ID 空间单调萎缩。两种来源都要回滚：
        // 复用槽压回队首让下次再试；新块把 槽数 退回去（该行还没被任何行使用）。
        if (复用) {
            m_空ID.push_front(ID);
        } else {
            --m_槽数;
        }
        return -1;
    }
    写窄字段值(行, m_文件名偏移, m_文件名长度, 空行哨兵);
    return ID;
}

bool 数据库内存::释放ID(std::int32_t ID) {
    std::uint8_t* 行 = 取有效行地址(ID);
    if (行 == nullptr) {
        return false;  // 无效 ID / 重复释放：不会二次入队，m_空ID 天然以槽数为上限
    }
    std::memset(行, 0, m_行宽);
    写窄字段值(行, m_文件名偏移, m_文件名长度, 空行哨兵);
    m_空ID.push_back(ID);
    return true;
}

std::int64_t 数据库内存::读字段(std::int32_t ID, std::string_view 名称) const noexcept {
    const 字段* 项 = m_表.取(名称);
    const std::uint8_t* 行 = 取有效行地址(ID);
    if (项 == nullptr || 行 == nullptr) {
        return 0;
    }
    // 时间字段按 D10 口径零扩展，与原版 数据库:8079-8095 一致（「零初始化 int64 再
    // 内存复制 5 字节」，不补符号）：盘符根 -1 哨兵原版即读回 2^40-1，与原版显示一致。
    // 热路径同口径见 数据库内存.h 读有符号字段值 case 5 与 行编码.cpp 读时间字段 ——
    // 这三处必须一起改，单改读字段会让按名读与热路径给出不同的值。
    // 父索引固定 4 字节（字段表 校验核心字段 强制），走 读行字段 的 4B 有符号直读，
    // -1 根哨兵自然成立；不再保留 3B 历史库的哨兵兼容。
    // 文件大小等其它字段走 读行字段（6B 零扩展），避免 ≥2^47 的超大值被读成负数。
    if (项->类型 == 字段数据类型::时间) {
        return 读有符号字段值(行, 项->偏移, 项->长度);
    }
    // 按名兜底：字段表若把某个时间列的 类型 标成了非"时间"，仍走有符号时间读法，
    // 不让它落到 读行字段 的无符号路径上（6B 大小专用，会把时间读错）。
    if (项->名称 == 字段_修改时间 || 项->名称 == 字段_创建时间 || 项->名称 == 字段_访问时间) {
        return 读有符号字段值(行, 项->偏移, 项->长度);
    }
    return 读行字段(行, 项->偏移, 项->长度);
}

void 数据库内存::写字段(std::int32_t ID, std::string_view 名称, std::int64_t 值) noexcept {
    const 字段* 项 = m_表.取(名称);
    std::uint8_t* 行 = 取可写行地址(ID);  // 写路径允许激活空行（旧 数据库_置* 在写文件名索引时激活）
    if (项 == nullptr || 行 == nullptr) {
        return;
    }
    写行字段(行, 项->偏移, 项->长度, 值);
}

const 字段* 数据库内存::取字段项(std::string_view 名称) const noexcept {
    return m_表.取(名称);
}

void 数据库内存::写字段(std::int32_t ID, const 字段* 项, std::int64_t 值) noexcept {
    if (项 == nullptr) return;
    std::uint8_t* 行 = 取可写行地址(ID);
    if (行 == nullptr) return;
    写行字段(行, 项->偏移, 项->长度, 值);
}

std::int64_t 数据库内存::取文件大小(std::int32_t ID) const noexcept {
    if (!m_有文件大小) return 0;
    const std::uint8_t* 行 = 取有效行地址(ID);
    return 行 == nullptr ? 0 : 读行字段(行, m_文件大小偏移, m_文件大小长度);
}

void 数据库内存::置文件大小(std::int32_t ID, std::int64_t 值) noexcept {
    if (!m_有文件大小) return;
    std::uint8_t* 行 = 取可写行地址(ID);
    if (行 != nullptr) 写行字段(行, m_文件大小偏移, m_文件大小长度, 值);
}

std::int64_t 数据库内存::取修改时间(std::int32_t ID) const noexcept {
    if (!m_有修改时间) return 0;
    const std::uint8_t* 行 = 取有效行地址(ID);
    return 行 == nullptr ? 0 : 读有符号字段值(行, m_修改时间偏移, m_修改时间长度);
}

std::int64_t 数据库内存::取创建时间(std::int32_t ID) const noexcept {
    if (!m_有创建时间) return 0;
    const std::uint8_t* 行 = 取有效行地址(ID);
    return 行 == nullptr ? 0 : 读有符号字段值(行, m_创建时间偏移, m_创建时间长度);
}

std::int64_t 数据库内存::取访问时间(std::int32_t ID) const noexcept {
    if (!m_有访问时间) return 0;
    const std::uint8_t* 行 = 取有效行地址(ID);
    return 行 == nullptr ? 0 : 读有符号字段值(行, m_访问时间偏移, m_访问时间长度);
}

std::int64_t 数据库内存::取文件属性(std::int32_t ID) const noexcept {
    if (!m_有文件属性) return 0;
    const std::uint8_t* 行 = 取有效行地址(ID);
    return 行 == nullptr ? 0 : 读行字段(行, m_文件属性偏移, 2);
}

bool 数据库内存::是否目录(std::int32_t ID) const noexcept { return 取文件类型(ID) == 文件类型_目录; }

// ============================================================================
// B 空页归还（无损）：整页都是空行 → MEM_DECOMMIT 还给系统
// ============================================================================
// 语义要点：
//  - 页=4KB，块字节恒为 4096×(32×行宽)，页面永不跨块；
//  - 归还条件 = 页内"相交的活行数"为 0（跨页活行把起止两页都算有活行）且页内没有
//    "行首在页尾、哨兵会写出行尾"的行（否则重新提交时补哨兵会越界写坏邻页）；
//  - 归还后页内行一律按空行（取行地址返回空），保存镜像按空行编码 → 落盘字节不变；
//  - 写路径（分配/写字段）落到已归还页时先 提交大块页 再补页内哨兵；
//  - 只允许在无并发写者的窗口调用（加载收口，持引擎写锁）。
bool 数据库内存::确保页提交(std::size_t 页号) {
    if (页号 >= m_页状态.size() || m_页状态[页号] == 0) {
        return true;  // 无记录/本来就已提交
    }
    if (m_每块页数 == 0 || m_分配器 == nullptr) {
        return false;
    }
    const std::size_t 块号 = 页号 / m_每块页数;
    const std::size_t 页内 = 页号 % m_每块页数;
    if (块号 >= m_块.size() || m_块[块号].数据 == nullptr) {
        return false;
    }
    std::uint8_t* 页地址 = m_块[块号].数据 + 页内 * 内存页字节;
    if (!m_分配器->提交页(页地址, 内存页字节)) {
        return false;  // 提交失败：状态保持"已归还"，该页行继续按空行读（不丢数据、只丢这次写）
    }
    m_页状态[页号] = 0;
    if (m_已归还页数 != 0) {
        --m_已归还页数;
    }
    补页内哨兵(块号, 页内);
    return true;
}

void 数据库内存::补页内哨兵(std::size_t 块号, std::size_t 页内) {
    // 重新提交得到零填页；空行 = 哨兵 + 全 0，所以除哨兵外不需要重写任何字节。
    // 行首落在本页的行必须全部补回哨兵，否则 0 会被当成"文件名索引 0"的有效行。
    const std::size_t 哨兵宽 = m_文件名偏移 + m_文件名长度;
    if (哨兵宽 >= 内存页字节 || m_行宽 == 0) {
        return;  // 行宽异常（真实字段表不可能），不猜
    }
    const std::size_t 页起 = 页内 * 内存页字节;
    const std::size_t 页止 = 页起 + 内存页字节;
    const std::size_t 首行 = (页起 + m_行宽 - 1) / m_行宽;              // 第一个行首 >= 页起
    const std::size_t 末行 = (页止 - 哨兵宽) / m_行宽;                  // 最后一个哨兵不出页的行
    std::uint8_t* 块基 = m_块[块号].数据;
    for (std::size_t 行 = 首行; 行 <= 末行 && 行 < 区块行数; ++行) {
        写窄字段值(块基 + 行 * m_行宽, m_文件名偏移, m_文件名长度, 空行哨兵);
    }
}

数据库内存::空页归还结果 数据库内存::归还全空页() {
    空页归还结果 结果;
    if (m_行宽 == 0 || m_每块页数 == 0 || m_块.empty() || m_页状态.empty() ||
        m_分配器 == nullptr) {
        return 结果;
    }
    std::vector<std::uint16_t> 页活行(m_每块页数, std::uint16_t{0});
    const std::size_t 哨兵宽 = m_文件名偏移 + m_文件名长度;
    if (哨兵宽 >= 内存页字节) {
        return 结果;  // 行首哨兵本身跨页（真实字段表不可能）：整页归还不安全，直接不做
    }
    for (std::size_t 块号 = 0; 块号 < m_块.size(); ++块号) {
        if (m_块[块号].数据 == nullptr) {
            continue;
        }
        const std::size_t 块首 = 块号 * 区块行数;
        if (块首 >= m_槽数) {
            continue;
        }
        const std::size_t 剩余 = m_槽数 - 块首;
        const std::size_t 块内行数 = 剩余 < 区块行数 ? 剩余 : 区块行数;
        std::fill(页活行.begin(), 页活行.end(), std::uint16_t{0});
        for (std::size_t 行 = 0; 行 < 块内行数; ++行) {
            // 走 取行地址：已归还页返回空 → 按空行计（重复调用幂等，也不会读已丢弃页）。
            const std::uint8_t* 行指针 = 取行地址(static_cast<std::int32_t>(块首 + 行));
            if (行指针 == nullptr) {
                continue;
            }
            if (读有符号字段值(行指针, m_文件名偏移, m_文件名长度) == 空行哨兵) {
                continue;
            }
            const std::size_t 偏移 = 行 * m_行宽;
            const std::size_t 起页 = 偏移 >> 12;
            ++页活行[起页];
            const std::size_t 末页 = (偏移 + m_行宽 - 1) >> 12;
            if (末页 != 起页) {
                ++页活行[末页];
            }
        }
        const std::size_t 页基 = 块号 * m_每块页数;
        for (std::size_t 页内 = 0; 页内 < m_每块页数; ++页内) {
            ++结果.扫描页;
            if (页活行[页内] != 0 || m_页状态[页基 + 页内] != 0) {
                continue;
            }
            const std::size_t 页起 = 页内 * 内存页字节;
            // ① 本页最后一行的哨兵不能伸到下一页：否则重新提交本页时无法补出完整哨兵，
            //    而重新提交下一页又会把这半截哨兵清零（空行变成"索引 65534"的幽灵活行）。
            const std::size_t 页尾行 = (页起 + 内存页字节 - 1) / m_行宽;
            const std::size_t 安全末行 = (页起 + 内存页字节 - 哨兵宽) / m_行宽;
            if (页尾行 > 安全末行) {
                continue;
            }
            // ② 对称方向：上一页最后一行若哨兵跨进本页，本页同样不能归还。
            //    （行宽 ≥ 哨兵宽，所以最多只有一行会跨页界。）
            if (页起 > 0) {
                const std::size_t 前行 = (页起 - 1) / m_行宽;  // 起点在本页之前的最后一行
                if (前行 * m_行宽 + 哨兵宽 > 页起) {
                    continue;
                }
            }
            std::uint8_t* 页地址 = m_块[块号].数据 + 页起;
            if (!m_分配器->归还页(页地址, 内存页字节)) {
                ++结果.失败页;
                continue;
            }
            m_页状态[页基 + 页内] = 1;
            ++m_已归还页数;
            ++结果.归还页;
        }
    }
    结果.归还字节 = 结果.归还页 * 内存页字节;
    return 结果;
}

}  // namespace 迅捷搜::存储
