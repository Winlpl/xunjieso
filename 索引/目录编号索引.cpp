#include "目录编号索引.h"

#include "../工具/字节序.h"
#include "../工具/变长整数.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace 迅捷搜::索引 {
namespace {

using 工具::字节序::追加4;
using 工具::字节序::追加8;
using 工具::字节序::读4;
using 工具::字节序::读8;

}  // namespace

目录编号索引::目录编号索引(const 存储::数据库内存& 内存) : m_数据库(内存) {}

std::int64_t 目录编号索引::取成员文件编号(std::size_t 索引) const {
    return m_数组[索引].键;  // A-1：入索引时的编号快照，不从行现读
}

std::int32_t 目录编号索引::取成员ID(std::size_t 索引) const {
    return 索引 < m_数组.size() ? m_数组[索引].值 : -1;
}

void 目录编号索引::清空() {
    m_数组.clear();
    m_待添加.clear();
    m_待删除.clear();
    m_是否升序 = true;
    m_已重建 = true;
    m_惰性待建 = false;
}

void 目录编号索引::标记惰性重建() noexcept {
    m_数组.clear();
    m_待添加.clear();
    m_待删除.clear();
    m_是否升序 = true;
    m_已重建 = false;
    m_惰性待建 = true;
}

void 目录编号索引::确保已重建() const {
    if (m_已重建 || !m_惰性待建) {
        return;
    }
    // 只在加载段缺失时进入：全表收集目录行并按文件编号排序。
    // 401ms 从 Load 回调移到首次同步映射访问/保存导出，避免拖慢启动。
    // 调用方须持引擎写锁：const 方法里 const_cast 重建会改索引状态，并发读者会看到半成品。
    (void)const_cast<目录编号索引*>(this)->重建();
}

// D-238：内存明细口径 —— 有序数组与待压实缓冲都按容量计。
// 元素为 pack(4) 的 12B 结构（键 8 + 值 4），必须用 sizeof(声明类型) 而不是估算。
std::size_t 目录编号索引::内存占用字节() const noexcept {
    return sizeof(*this) + m_数组.capacity() * sizeof(编号映射项) +
           m_待添加.capacity() * sizeof(编号映射项) +
           m_待删除.capacity() * sizeof(编号映射项);
}

namespace {
template <typename 元素>
bool 收缩向量容量(std::vector<元素>& 容器) {
    // 余量 12.5%（原 1/64）：与 vector 的 1.5~2 倍扩容系数配套，
    // 避免"缩到贴边 → 下次插入立刻扩容"的抖动（每 30 秒白付一次全量 memcpy）。
    const std::size_t 余量 = 容器.size() / 8 > 256 ? 容器.size() / 8 : 256;
    const std::size_t 目标 = 容器.size() + 余量;
    if (容器.capacity() <= 目标) {
        return false;
    }
    try {
        std::vector<元素> 新容器;
        新容器.reserve(目标);
        新容器.assign(容器.begin(), 容器.end());
        容器.swap(新容器);
    } catch (...) {
        return false;  // 空闲收缩是尽力而为，分配失败不能把同步线程打挂
    }
    return true;
}
}  // namespace

bool 目录编号索引::空闲收缩容量() {
    bool 变化 = false;
    变化 = 收缩向量容量(m_数组) || 变化;
    变化 = 收缩向量容量(m_待添加) || 变化;
    变化 = 收缩向量容量(m_待删除) || 变化;
    return 变化;
}

bool 目录编号索引::重建() {
    m_数组.clear();
    m_待添加.clear();
    m_待删除.clear();
    m_已重建 = true;
    m_惰性待建 = false;
    const std::size_t 槽数 = m_数据库.槽数();
    for (std::size_t i = 0; i < 槽数; ++i) {
        const std::int32_t ID = static_cast<std::int32_t>(i);
        if (m_数据库.取有效行地址(ID) == nullptr) {
            continue;
        }
        if (!m_数据库.是否目录(ID)) {
            continue;
        }
        const std::int64_t 编号 = m_数据库.取文件编号(ID);
        if (编号 == 0) {
            continue;  // 编号 0 等同删除标记，收进来就是永远清不掉的死槽
        }
        m_数组.emplace_back(编号, ID);
    }
    if (m_数组.empty()) {
        m_是否升序 = true;
        return true;
    }
    std::stable_sort(m_数组.begin(), m_数组.end(),
                     [](const auto& 甲, const auto& 乙) { return 甲.键 < 乙.键; });
    m_是否升序 = 取成员文件编号(0) <= 取成员文件编号(m_数组.size() - 1);
    return true;
}

std::size_t 目录编号索引::二分查找_取插入位置(std::int64_t 文件编号) const {
    std::size_t 低 = 0;
    std::size_t 高 = m_数组.size();
    while (低 < 高) {
        const std::size_t 中 = 低 + (高 - 低) / 2;
        const std::int64_t 当前 = 取成员文件编号(中);
        const bool 在目标之前 = m_是否升序 ? (当前 < 文件编号) : (当前 > 文件编号);
        if (在目标之前) {
            低 = 中 + 1;
        } else {
            高 = 中;
        }
    }
    return 低;
}

std::int32_t 目录编号索引::二分查找_取文件编号索引(std::int64_t 文件编号) const {
    if (m_数组.empty()) {
        return -1;
    }
    const std::size_t 位置 = 二分查找_取插入位置(文件编号);
    if (位置 < m_数组.size() && 取成员文件编号(位置) == 文件编号) {
        return static_cast<std::int32_t>(位置);
    }
    return -1;
}

std::int32_t 目录编号索引::二分查找_查询按ID(std::int64_t 文件编号, std::int32_t ID) const {
    const std::int32_t 索引 = 二分查找_取文件编号索引(文件编号);
    if (索引 < 0) {
        return -1;
    }
    const std::size_t 起点 = static_cast<std::size_t>(索引);
    if (m_数组[起点].值 == ID) {
        return 索引;
    }
    // 向右扫描（A-1：基表为编号快照对，恒有序无洞；保留编号 0 防御跳过 = 原版 P2-4 口径）
    for (std::size_t i = 起点 + 1; i < m_数组.size(); ++i) {
        if (m_数组[i].值 == ID) {
            return static_cast<std::int32_t>(i);
        }
        if (取成员文件编号(i) != 文件编号 && 取成员文件编号(i) != 0) {
            break;  // 编号 0 是悬空槽位，继续扫；只有非 0 且不同号才停
        }
    }
    // 向左扫描
    for (std::size_t i = 起点; i > 0; --i) {
        const std::size_t j = i - 1;
        if (m_数组[j].值 == ID) {
            return static_cast<std::int32_t>(j);
        }
        if (取成员文件编号(j) != 文件编号 && 取成员文件编号(j) != 0) {
            break;  // 同上
        }
    }
    return -1;
}

bool 目录编号索引::添加映射(std::int64_t 文件编号, std::int32_t ID) {
    if (文件编号 == 0) {
        return false;
    }
    确保已重建();
    // D-232：O(1) 入待添加缓冲（有序插入留给 批末压实）。同批先删后加/重复添加
    // 的去重留给压实的合并 pass。
    m_待添加.emplace_back(文件编号, ID);
    return true;
}

bool 目录编号索引::删除映射(std::int64_t 文件编号, std::int32_t ID) {
    if (文件编号 == 0) {
        return false;
    }
    确保已重建();
    // 先看待添加缓冲：同批"加完又删"取消待添加项；若基表同 (编号,ID) 也有旧映射，
    // 仍需补一条墓碑把它摘掉，不能让旧映射在 pending 取消后复活。
    bool 取消待添加 = false;
    // 同一 (编号,ID) 在待添加里理论上只会有一条，但压实前允许重复；全部摘掉，
    // 否则残留一条会在查找映射里把刚记下的墓碑重新“复活”。
    for (std::size_t i = m_待添加.size(); i > 0; --i) {
        if (m_待添加[i - 1].键 == 文件编号 && m_待添加[i - 1].值 == ID) {
            m_待添加.erase(m_待添加.begin() + static_cast<std::ptrdiff_t>(i - 1));
            取消待添加 = true;
        }
    }
    // A-15：已有墓碑的重复删除返回假（原版物理删除第二次返回假）
    for (const auto& 删 : m_待删除) {
        if (删.键 == 文件编号 && 删.值 == ID) {
            return false;
        }
    }
    if (二分查找_查询按ID(文件编号, ID) < 0) {
        return 取消待添加;  // 基表本来没有：取消 pending 已足够
    }
    m_待删除.emplace_back(文件编号, ID);
    return true;
}

bool 目录编号索引::删除映射整树(std::int64_t 文件编号, std::int32_t ID) {
    if (文件编号 == 0) {
        return false;
    }
    确保已重建();
    // 同批"加完又删"先取消待添加项；若该 (编号,ID) 在基表里也有旧映射，
    // 取消 pending 后必须再记墓碑才能同时摘掉基表项（否则旧映射会被保留）。
    // 待添加里的重复项一并摘掉，避免残留项把墓碑重新“复活”。
    for (std::size_t i = m_待添加.size(); i > 0; --i) {
        if (m_待添加[i - 1].键 == 文件编号 && m_待添加[i - 1].值 == ID) {
            m_待添加.erase(m_待添加.begin() + static_cast<std::ptrdiff_t>(i - 1));
        }
    }
    m_待删除.emplace_back(文件编号, ID);
    return true;
}

bool 目录编号索引::查找映射(std::int64_t 文件编号, std::vector<std::int32_t>& 返回ID数组) const {
    返回ID数组.clear();
    if (文件编号 == 0) {
        return false;
    }
    确保已重建();
    bool 有 = false;
    // 基表（已压实部分）− 待删除 + 待添加：缓冲中的增删立即对读可见（同批事件依赖）。
    // 待删/待加都是批内小缓冲，线性扫描即可。
    // 同 (编号,ID) 允许在待添加里重复堆积（压实归并会去重），但查找输出必须保持 ID 唯一：
    // 基表与待添加重叠（先压实后再次添加同项）或待添加自身重复都只返回一份。
    auto 加入唯一 = [&](std::int32_t ID) {
        if (std::find(返回ID数组.begin(), 返回ID数组.end(), ID) == 返回ID数组.end()) {
            返回ID数组.push_back(ID);
        }
        有 = true;
    };
    const std::int32_t 索引 = 二分查找_取文件编号索引(文件编号);
    if (索引 >= 0) {
        const std::size_t 起点 = static_cast<std::size_t>(索引);
        auto 记 = [&](std::size_t 位) {
            for (const auto& 删 : m_待删除) {
                if (删.键 == 文件编号 && 删.值 == m_数组[位].值) {
                    return;  // 已被待删除墓碑摘除
                }
            }
            加入唯一(m_数组[位].值);
        };
        记(起点);
        for (std::size_t i = 起点 + 1; i < m_数组.size(); ++i) {
            const std::int64_t 当前 = 取成员文件编号(i);
            if (当前 != 文件编号) {
                break;  // A-1：基表恒有序无洞（快照对），不再需要编号 0 悬空防御
            }
            记(i);
        }
        for (std::size_t i = 起点; i > 0; --i) {
            const std::size_t j = i - 1;
            const std::int64_t 当前 = 取成员文件编号(j);
            if (当前 != 文件编号) {
                break;
            }
            记(j);
        }
    }
    for (const auto& 加 : m_待添加) {
        if (加.键 == 文件编号) {
            加入唯一(加.值);
        }
    }
    return 有;
}

void 目录编号索引::批末压实() {
    if (m_待添加.empty() && m_待删除.empty()) {
        return;
    }
    // 阈值摊销：缓冲很小（个位数批次）时不付 O(N) 重建——查找映射 的合并视图已保证正确性。
    const std::size_t 阈值 = std::max<std::size_t>(4096, m_数组.size() / 64);
    if (m_待添加.size() + m_待删除.size() < 阈值) {
        return;
    }
    强制压实();
}

namespace {

// (键, 值) 全序升序：与旧实现用 std::pair 时的字典序比较完全等价（键优先、同键比 ID）。
bool 项全序升(const 编号映射项& 甲, const 编号映射项& 乙) {
    return 甲.键 < 乙.键 || (甲.键 == 乙.键 && 甲.值 < 乙.值);
}

bool 项相等(const 编号映射项& 甲, const 编号映射项& 乙) {
    return 甲.键 == 乙.键 && 甲.值 == 乙.值;
}

// 基表 − 墓碑 + 待添加 归并为有序数组（强制压实 / 导出合成 共用同一口径）。
// 墓碑须已按 (编号,ID) 排序去重；待添加先按 (编号升, ID 升) 排序去重，基表为降序时再按
// 编号降序稳定重排。
// 注意：**同编号组内不保证 ID 升序**——同编号的待添加项统一排到该编号组的组尾（归并循环
// 见 `加.键 == 编号 → break`），其 ID 可能小于组内基表项。这不影响正确性：查找映射/二分
// 按键定位到组后扫全组，导出/导入只校验键序；但不要再依赖「同编号重复添加只查队头」。
// 回归：此前待添加恒为升序，降序基表归并时队头的小编号会卡住大编号 → 产出无序数组 →
// 二分吞半区（新目录映射查不到，其子项 USN 事件按"父目录未入库"丢弃），导出段回读被判乱序拒载。
void 归并索引数组(const std::vector<编号映射项>& 基表,
                  const std::vector<编号映射项>& 墓碑,
                  std::vector<编号映射项>& 待添加, bool 升序,
                  std::vector<编号映射项>& 出) {
    std::sort(待添加.begin(), 待添加.end(), 项全序升);
    待添加.erase(std::unique(待添加.begin(), 待添加.end(), 项相等), 待添加.end());
    if (!升序) {
        std::stable_sort(待添加.begin(), 待添加.end(),
                         [](const auto& 甲, const auto& 乙) { return 甲.键 > 乙.键; });
    }
    auto 该删 = [&](std::int64_t 编号, std::int32_t ID) {
        return std::binary_search(墓碑.begin(), 墓碑.end(), 编号映射项{编号, ID}, 项全序升);
    };
    auto 加在前 = [&](std::int64_t 甲, std::int64_t 乙) {
        return 升序 ? (甲 <= 乙) : (甲 >= 乙);
    };
    出.clear();
    出.reserve(基表.size() + 待添加.size());
    std::size_t 加位 = 0;
    for (const auto& 项 : 基表) {
        const std::int64_t 编号 = 项.键;
        const std::int32_t ID = 项.值;
        if (该删(编号, ID)) {
            continue;  // 墓碑物理摘除（A-1：快照对精确匹配）
        }
        // 归并待添加：编号落在当前基表项之前的先进（升序/降序同口径）
        while (加位 < 待添加.size()) {
            const auto& 加 = 待添加[加位];
            if (加.值 == ID && 加.键 == 编号) {
                ++加位;  // 重复添加：基表已有，跳过
                continue;
            }
            if (加.键 != 编号 && 加在前(加.键, 编号)) {
                出.push_back(加);
                ++加位;
                continue;
            }
            break;
        }
        出.push_back(项);
    }
    // 尾部剩余待添加
    while (加位 < 待添加.size()) {
        出.push_back(待添加[加位]);
        ++加位;
    }
}

}  // namespace

void 目录编号索引::强制压实() {
    if (m_待添加.empty() && m_待删除.empty()) {
        return;
    }
    // 待删除以 (编号,ID) 排序后二分判定；待添加与基表按方向归并（见 归并索引数组）。
    std::sort(m_待删除.begin(), m_待删除.end(), 项全序升);
    m_待删除.erase(std::unique(m_待删除.begin(), m_待删除.end(), 项相等), m_待删除.end());
    std::vector<编号映射项> 新数组;
    归并索引数组(m_数组, m_待删除, m_待添加, m_是否升序, 新数组);
    m_数组.swap(新数组);
    if (m_数组.empty()) {
        m_是否升序 = true;
    } else {
        m_是否升序 = 取成员文件编号(0) <= 取成员文件编号(m_数组.size() - 1);
    }
    m_待添加.clear();
    m_待删除.clear();
}

void 目录编号索引::合成全量(std::vector<std::int32_t>& 输出) const {
    确保已重建();
    // 导出用：基表−待删除+待添加 一次性合成有序全量（不改内部状态）。
    std::vector<编号映射项> 待删 = m_待删除;
    std::sort(待删.begin(), 待删.end(), 项全序升);
    待删.erase(std::unique(待删.begin(), 待删.end(), 项相等), 待删.end());
    std::vector<编号映射项> 待加 = m_待添加;
    std::vector<编号映射项> 全量;
    归并索引数组(m_数组, 待删, 待加, m_是否升序, 全量);
    输出.clear();
    输出.reserve(全量.size());
    for (const auto& 项 : 全量) {
        输出.push_back(项.值);
    }
}

bool 目录编号索引::导出目录索引(std::vector<std::uint8_t>& 输出) const {
    // D-232：导出前合成基表+缓冲的全量视图（不落墓碑/漏待加）
    std::vector<std::int32_t> 全量;
    合成全量(全量);
    // v2.4：目录 ID 升序数组改存「相对前一个 ID 的差分 zigzag + LEB128」，
    // 不再写死 4 字节；ID 跨度变大时 varint 会自动扩宽，不做任何固定宽度截断。
    std::vector<std::uint8_t> 负载;
    负载.reserve(全量.size() * 3);
    std::int64_t 前一ID = 0;
    for (const std::int32_t ID : 全量) {
        工具::追加差分变长整数(负载, static_cast<std::int64_t>(ID) - 前一ID);
        前一ID = ID;
    }
    输出.clear();
    输出.reserve(16 + 负载.size());
    追加4(输出, 文件编号索引落盘魔数);
    追加4(输出, static_cast<std::uint32_t>(全量.size()));
    追加8(输出, static_cast<std::uint64_t>(负载.size()));
    输出.insert(输出.end(), 负载.begin(), 负载.end());
    return true;
}

std::ptrdiff_t 目录编号索引::导入目录索引(const std::uint8_t* 数据, std::size_t 可用长度) {
    if (数据 == nullptr || 可用长度 < 16) {
        return -1;
    }
    if (读4(数据) != 文件编号索引落盘魔数) {
        return -1;
    }
    const std::uint32_t n = 读4(数据 + 4);
    const std::uint64_t 负载长 = 读8(数据 + 8);
    const std::uint64_t 段需要长度 = 16ull + 负载长;  // 64 位求长防回绕
    if (段需要长度 > 可用长度) {
        return -1;
    }

    m_数组.clear();
    m_待添加.clear();
    m_待删除.clear();
    m_已重建 = true;
    m_惰性待建 = false;
    if (n == 0) {
        m_是否升序 = true;
        return 负载长 == 0 ? static_cast<std::ptrdiff_t>(段需要长度) : -static_cast<std::ptrdiff_t>(段需要长度);
    }
    // 每个差分至少 1B；数量大于负载长度说明头损坏，但段长已知，返回负段长让调用方前移后重建。
    if (n > 负载长) {
        return -static_cast<std::ptrdiff_t>(段需要长度);
    }

    // 同一目录 ID 在段里重复出现时，取成员/查找映射会各返回多次；按槽位位图拒载该段，
    // 让加载端按行重建（行表本身每槽唯一，重建后必然无重复）。n<=1 无需分配位图。
    std::vector<std::uint8_t> 目录ID见过;
    if (n > 1) {
        目录ID见过.assign((m_数据库.槽数() + 7) / 8, 0);
    }
    // 逐项校验后再落数组：段载荷来自文件，垃圾 ID（越界/空行/非目录）会让 取文件编号 消费错误行
    std::vector<编号映射项> 临时;
    临时.reserve(n);
    bool 有升序违例 = false;
    bool 有降序违例 = false;
    bool 是否首项 = true;
    std::int64_t 前项编号 = 0;
    std::size_t 负载已用 = 0;
    std::int64_t 前一ID = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        std::int64_t 导入ID64 = 0;
        std::size_t 消费 = 0;
        if (!工具::读取差分变长整数(数据 + 16 + 负载已用,
                                    static_cast<std::size_t>(负载长) - 负载已用,
                                    前一ID, 导入ID64, 消费)) {
            return -static_cast<std::ptrdiff_t>(段需要长度);
        }
        负载已用 += 消费;
        if (导入ID64 < std::numeric_limits<std::int32_t>::min() ||
            导入ID64 > std::numeric_limits<std::int32_t>::max()) {
            return -static_cast<std::ptrdiff_t>(段需要长度);
        }
        const std::int32_t 导入ID = static_cast<std::int32_t>(导入ID64);
        前一ID = 导入ID64;
        if (!m_数据库.是否目录(导入ID)) {
            return -static_cast<std::ptrdiff_t>(段需要长度);  // 段已对齐，负值让调用方前移后兜底重建
        }
        if (!目录ID见过.empty()) {
            const std::size_t ID位 = static_cast<std::size_t>(导入ID);
            const std::size_t 字节 = ID位 >> 3;
            const std::uint8_t 掩码 = static_cast<std::uint8_t>(1u << (ID位 & 7u));
            if ((目录ID见过[字节] & 掩码) != 0) {
                return -static_cast<std::ptrdiff_t>(段需要长度);
            }
            目录ID见过[字节] |= 掩码;
        }
        const std::int64_t 本项编号 = m_数据库.取文件编号(导入ID);
        if (是否首项) {
            是否首项 = false;
        } else {
            if (本项编号 < 前项编号) {
                有升序违例 = true;
            }
            if (本项编号 > 前项编号) {
                有降序违例 = true;
            }
        }
        前项编号 = 本项编号;
        临时.emplace_back(本项编号, 导入ID);
    }
    if (负载已用 != 负载长) {
        return -static_cast<std::ptrdiff_t>(段需要长度);  // 尾随垃圾
    }
    if (有升序违例 && 有降序违例) {
        return -static_cast<std::ptrdiff_t>(段需要长度);  // 乱序 = 载荷损坏
    }
    m_数组 = std::move(临时);
    m_是否升序 = 取成员文件编号(0) <= 取成员文件编号(m_数组.size() - 1);
    return static_cast<std::ptrdiff_t>(段需要长度);
}

}  // namespace 迅捷搜::索引
