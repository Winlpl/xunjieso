// 存储/名字池_导入导出.cpp
// 从 名字池.cpp 拆出：文件名 blob / 引用计数段导入导出、批量建库收尾与整理。
#include "名字池内部.h"

#include "../算法/文本特征.h"
#include "../工具/字节序.h"
#include "../工具/变长整数.h"

#include <array>
#include <cstring>
#include <numeric>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>

namespace 迅捷搜::存储 {

using namespace 名字池内部;
using 工具::字节序::追加8;
using 工具::字节序::追加小端;
using 工具::字节序::读8;
using 工具::字节序::读小端;

namespace {

constexpr std::size_t 同步扩容块数上限 = 2048;

}  // namespace

bool 名字池::导出(std::vector<std::uint8_t>& 输出) const {
    std::vector<std::uint8_t> 项;
    项.reserve(m_槽指针.size() * 40);
    std::array<std::uint32_t, 名字长度直方图容量> 长度计数{};

    std::string_view 前名;
    for (std::size_t 槽 = 0; 槽 < m_槽指针.size(); ++槽) {
        const std::uint8_t* 记录 = 取记录(槽);
        if (记录 == nullptr || 读引用(记录) == 0) {
            追加小端(项, 0, 名字尺寸_文本长度);
            continue;
        }
        const std::string_view 名 = 取文本(槽);
        // 255 个成员覆盖 0..254；更长的名字统一落最后一格。它们记录 >128B，
        // 加载端本来就走 malloc，不参与块池预分配。
        const std::size_t 统计槽 = 名.size() < 名字长度直方图容量
                                       ? 名.size()
                                       : 名字长度直方图容量 - 1;
        ++长度计数[统计槽];
        const std::size_t 前缀长 = 公共前缀长(前名, 名);
        const std::size_t 后缀长 = 名.size() - 前缀长;
        追加小端(项, 0x8000u | static_cast<std::uint32_t>(后缀长), 名字尺寸_文本长度);
        追加小端(项, static_cast<std::uint32_t>(前缀长), 1);
        项.insert(项.end(), 名.begin() + static_cast<std::ptrdiff_t>(前缀长), 名.end());
        前名 = 名;
    }

    追加小端(输出, static_cast<std::uint32_t>(8 + 名字长度直方图字节 + 项.size()), 4);
    追加小端(输出, static_cast<std::uint32_t>(m_槽指针.size()), 4);
    for (const std::uint32_t 计数 : 长度计数) {
        追加小端(输出, 计数, 4);
    }
    输出.insert(输出.end(), 项.begin(), 项.end());
    return true;
}

bool 名字池::导出引用计数(std::vector<std::uint8_t>& 输出) const {
    std::vector<std::uint8_t> 负载;
    负载.reserve(m_槽指针.size());
    for (std::size_t 槽 = 0; 槽 < m_槽指针.size(); ++槽) {
        const std::uint8_t* 记录 = 取记录(槽);
        工具::追加差分变长整数(负载, 记录 == nullptr ? 0 : static_cast<std::int64_t>(读引用(记录)));
    }
    追加小端(输出, 名字引用计数魔数, 4);
    追加小端(输出, static_cast<std::uint32_t>(m_槽指针.size()), 4);
    追加8(输出, 负载.size());
    输出.insert(输出.end(), 负载.begin(), 负载.end());
    return true;
}

std::int64_t 名字池::导入(const std::uint8_t* 数据, std::size_t 数据总长度) {
    if (数据 == nullptr || 数据总长度 < 8 + 名字长度直方图字节 || !m_槽指针.empty()) {
        return -1;
    }
    m_待回收槽.clear();
    m_有效数 = 0;
    const std::uint32_t 数据长度 = 读小端(数据, 4);
    const std::uint32_t 成员数 = 读小端(数据 + 4, 4);
    if (成员数 > 数据总长度 || 数据长度 < 8 + 名字长度直方图字节 ||
        数据长度 > 数据总长度) {
        return -1;
    }
    if (static_cast<std::uint64_t>(数据长度) + 名字引用头字节 > 数据总长度) {
        return -1;
    }
    /* 每个成员至少占 2B 文本长度头（空记录也只吃这 2B）；声明成员数超过记录区
       可容纳的最小条数 = 坏库在 reserve 阶段先占一大片内存。这里先按物理下界拒载，
       正常库的成员数恒小于 数据长度/2。 */
    const std::size_t 记录区字节 = 数据长度 - (8 + 名字长度直方图字节);
    if (成员数 > 记录区字节 / 名字尺寸_文本长度) {
        return -1;
    }

    std::array<std::uint32_t, 名字长度直方图容量> 长度计数{};
    std::uint64_t 有效名总数 = 0;
    for (std::size_t i = 0; i < 长度计数.size(); ++i) {
        长度计数[i] = 读小端(数据 + 8 + i * sizeof(std::uint32_t), sizeof(std::uint32_t));
        有效名总数 += 长度计数[i];
        if (有效名总数 > 成员数) {
            return -1;
        }
    }

    if (读小端(数据 + 数据长度, 4) != 名字引用计数魔数 ||
        读小端(数据 + 数据长度 + 4, 4) != 成员数) {
        return -1;
    }
    const std::uint64_t 引用负载长 = 读8(数据 + 数据长度 + 8);
    if (引用负载长 > 数据总长度 - 数据长度 - 名字引用头字节) {
        return -1;
    }
    const std::size_t 引用起点 = 数据长度 + 名字引用头字节;
    std::size_t 引用游标 = 0;

    // v2.2：加载名字前按直方图精确预分配。只预分配记录 <=128B 的尺寸档；
    // >128B 的记录原版就走 malloc，不占块池，也不需要预分配。
    if (m_记录池 == nullptr) {
        m_记录池 = 创建记录池();
    }
    m_记录池->重置();
    std::array<std::size_t, 名字池最大块尺寸 + 1> 块数量{};
    for (std::size_t 长度 = 0; 长度 < 长度计数.size(); ++长度) {
        if (长度计数[长度] == 0) {
            continue;
        }
        const std::size_t 申请字节 = 名字偏移_文本 + 长度 + 1;  // 5 + len + 1
        const std::size_t 块尺寸 = 向上取偶(申请字节);
        if (块尺寸 > 名字池最大块尺寸) {
            continue;  // 记录 >128B：系统 malloc 兜底
        }
        块数量[块尺寸] += 长度计数[长度];
    }
    for (std::size_t 块尺寸 = 0; 块尺寸 < 块数量.size(); ++块尺寸) {
        if (块数量[块尺寸] != 0 &&
            !m_记录池->预分配(块尺寸, 块数量[块尺寸])) {
            全部清空();
            m_记录池->重置();
            return -1;
        }
    }

    m_槽指针.reserve(成员数);
    m_特征.reserve(成员数);
    m_排序.reserve(成员数);
    std::string 工作;
    std::string 参照;
    std::size_t 偏移 = 8 + 名字长度直方图字节;
    for (std::size_t i = 0; i < 成员数; ++i) {
        if (偏移 + 名字尺寸_文本长度 > 数据长度) {
            全部清空();
            return -1;
        }
        const std::uint32_t 头 = 读小端(数据 + 偏移, 名字尺寸_文本长度);
        偏移 += 名字尺寸_文本长度;
        std::int64_t 引用还原 = 0;
        std::size_t 引用消费 = 0;
        if (引用游标 > 引用负载长 ||
            !工具::读取差分变长整数(数据 + 引用起点 + 引用游标, 引用负载长 - 引用游标,
                                     0, 引用还原, 引用消费)) {
            全部清空();
            return -1;
        }
        引用游标 += 引用消费;
        if (引用还原 < 0 || 引用还原 > static_cast<std::int64_t>(名字最大引用计次)) {
            全部清空();
            return -1;
        }
        const std::uint32_t 引用计次 = static_cast<std::uint32_t>(引用还原);
        if ((头 & 0x8000u) == 0) {
            m_槽指针.push_back(0);
            m_特征.push_back(0);
            m_空闲.push_back(static_cast<std::uint32_t>(i));
            continue;
        }
        const std::size_t 后缀长 = static_cast<std::size_t>(头 & 0x7FFFu);
        if (偏移 + 1 > 数据长度) {
            全部清空();
            return -1;
        }
        const std::size_t 前缀长 = 数据[偏移];
        偏移 += 1;
        if (前缀长 > 参照.size()) {
            全部清空();
            return -1;
        }
        const std::size_t 总长 = 前缀长 + 后缀长;
        if (总长 > 名字最大文本长度 || 偏移 + 后缀长 > 数据长度) {
            全部清空();
            return -1;
        }
        工作.assign(参照, 0, 前缀长);
        if (后缀长 > 0) {
            工作.append(reinterpret_cast<const char*>(数据 + 偏移), 后缀长);
        }
        偏移 += 后缀长;

        m_槽指针.push_back(0);
        m_特征.push_back(0);
        if (!追加记录(i, 工作, 引用计次, false)) {
            全部清空();
            return -1;
        }
        std::swap(工作, 参照);
    }
    if (引用游标 != 引用负载长) {
        全部清空();
        return -1;
    }
    {
        const std::size_t 槽数 = m_槽指针.size();
        tbb::parallel_for(std::size_t{0}, 槽数, [this](std::size_t 槽) {
            if (m_槽指针[槽] != 0) {
                m_特征[槽] = 算法::从文本创建(取文本(槽));
            }
        });
    }

    m_排序.clear();
    m_排序.reserve(m_槽指针.size());
    for (std::size_t 槽 = 0; 槽 < m_槽指针.size(); ++槽) {
        if (m_槽指针[槽] != 0) {
            m_排序.push_back(static_cast<std::uint32_t>(槽));
        }
    }
    tbb::parallel_sort(m_排序.begin(), m_排序.end(), [this](std::uint32_t A, std::uint32_t B) {
        return 文件名排在前(取文本(B), 取文本(A));
    });
    m_排序已排序 = true;
    m_排序有序数 = m_排序.size();
    // 旧库 blob 可能带引用计次 0 的空洞记录：有效数只算 >0，死槽进待回收，空闲时压实。
    for (std::size_t 槽 = 0; 槽 < m_槽指针.size(); ++槽) {
        const std::uint8_t* 记录 = 取记录(槽);
        if (记录 == nullptr) {
            continue;
        }
        if (读引用(记录) > 0) {
            ++m_有效数;
        } else {
            m_待回收槽.push_back(static_cast<std::uint32_t>(槽));
        }
    }
    std::vector<std::uint32_t>().swap(m_哈希槽);
    m_哈希占用 = 0;
    if (m_记录池 != nullptr) {
        m_记录池->设置同尺寸扩容上限(同步扩容块数上限);  // 加载完成：同步期小步扩容
    }

    return static_cast<std::int64_t>(static_cast<std::uint64_t>(数据长度) + 名字引用头字节 +
                                     引用负载长);
}

void 名字池::开始批量建库() {
    if (m_记录池 != nullptr) {
        m_记录池->设置同尺寸扩容上限(0);  // 全量扫描/建库：沿用原版整池扩容，避免碎片化成百个小池
    }
    确保哈希();
}

void 名字池::结束批量建库() {
    确保排序();
    // 原版没有“收尾 shrink”步骤：指针表/特征表容量保留，块池也不还系统；
    // 这里只释放扫描期查重哈希（它是重构版的临时加速结构，不属于原版常驻结构）。
    std::vector<std::uint32_t>().swap(m_哈希槽);
    m_哈希占用 = 0;
    if (m_记录池 != nullptr) {
        m_记录池->设置同尺寸扩容上限(同步扩容块数上限);  // 进入同步期：小步扩容
    }
}

void 名字池::整理(std::vector<std::int32_t>& 映射) {
    // 先把待回收死槽压实，整理只处理有效记录；否则会把 refcount=0 的僵尸当活槽复制。
    压实回收槽();
    确保排序();
    const std::size_t 旧成员数 = m_槽指针.size();
    映射.assign(旧成员数, -1);

    std::vector<std::uint64_t> 新指针;
    std::vector<std::uint64_t> 新特征;
    新指针.reserve(m_排序.size());
    新特征.reserve(m_排序.size());
    for (std::size_t 新索引 = 0; 新索引 < m_排序.size(); ++新索引) {
        const std::size_t 旧槽 = m_排序[新索引];
        const std::uint8_t* 记录 = 取记录(旧槽);
        if (记录 == nullptr) {
            continue;
        }
        const std::size_t 新槽 = 新指针.size();
        新指针.push_back(m_槽指针[旧槽]);
        新特征.push_back(m_特征[旧槽]);
        映射[旧槽] = static_cast<std::int32_t>(新槽);
    }

    // 原版：旧指针表 Count=0（容量保留），新指针按排序序重新填入；记录地址不搬。
    m_槽指针.resize(0);
    m_槽指针.insert(m_槽指针.end(), 新指针.begin(), 新指针.end());
    m_特征.swap(新特征);
    m_排序.resize(m_槽指针.size());
    std::iota(m_排序.begin(), m_排序.end(), std::uint32_t{0});
    m_排序已排序 = true;
    m_排序有序数 = m_排序.size();
    std::vector<std::uint32_t>().swap(m_哈希槽);
    m_哈希占用 = 0;
    m_空闲.clear();
    m_待回收槽.clear();
    m_有效数 = m_槽指针.size();
}


}  // namespace 迅捷搜::存储
