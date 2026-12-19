// 存储/名字池_排序与哈希.cpp
// 从 名字池.cpp 拆出：文本序排序、名次表、文件名比较与查重哈希维护。
#include "名字池内部.h"

#include <algorithm>
#include <cstring>
#include <oneapi/tbb/parallel_sort.h>

namespace 迅捷搜::存储 {

using namespace 名字池内部;

const std::vector<std::uint32_t>& 名字池::排序序列() const { return m_排序; }

void 名字池::构建名次表(std::vector<std::int32_t>& 名次) const {
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    if (有序数 >= m_排序.size()) {
        for (std::size_t i = 0; i < 有序数; ++i) {
            const std::uint32_t 槽 = m_排序[i];
            if (槽 < 名次.size()) {
                名次[槽] = static_cast<std::int32_t>(i);
            }
        }
        return;
    }
    const auto 比较 = [this](std::uint32_t 候选, std::string_view 文本) {
        return 文件名排在前(文本, 取文本(候选));
    };
    // D1：尾段整体按**数组序**（=降序自然序：甲 在 乙 前 ⇔ 文件名排在前(乙文本,甲文本)）
    // 稳定排序后精确赋名次 = 有序前缀中先于它的个数 + 尾段中先于它的个数。
    // 旧实现只数 j<i 的尾项——"文本相邻、后插入者文本更大"的两名会得到相同名次
    //（原版 导出映射索引 是全数组精确下标），消费方按名次并列后落到次级键，顺序偏离原版。
    // 稳定排序保证同文本按尾段原序（先插者名次小），与 取名次 的并列口径一致。
    const std::size_t 尾数 = m_排序.size() - 有序数;
    // 尾段一次取出“槽 + 文本视图”：排序、前缀归并、尾项二分都复用同一份视图，
    // 避免比较器/归并里反复 取文本（取文本 = 槽表查指针 + 2B 长度读；尾段可达槽数 1.5%，
    // 重复读会放大成数倍随机访存）。视图只在本函数内使用，不跨记录变更。
    struct 尾项 {
        std::uint32_t 槽;
        std::string_view 文本;
    };
    std::vector<尾项> 尾项表(尾数);
    for (std::size_t j = 0; j < 尾数; ++j) {
        const std::uint32_t 槽 = m_排序[有序数 + j];
        尾项表[j] = 尾项{槽, 取文本(槽)};
    }
    // D1：尾段整体按**数组序**（=降序自然序：甲 在 乙 前 ⇔ 文件名排在前(乙文本,甲文本)）
    // 稳定排序后精确赋名次 = 有序前缀中先于它的个数 + 尾段中先于它的个数。
    // 旧实现只数 j<i 的尾项——"文本相邻、后插入者文本更大"的两名会得到相同名次
    //（原版 导出映射索引 是全数组精确下标），消费方按名次并列后落到次级键，顺序偏离原版。
    // 稳定排序保证同文本按尾段原序（先插者名次小），与 取名次 的并列口径一致。
    std::stable_sort(尾项表.begin(), 尾项表.end(), [](const 尾项 &甲, const 尾项 &乙) {
        return 文件名排在前(乙.文本, 甲.文本);
    });
    // 有序前缀：名次 = 前缀下标 + 尾段中排在它前面的个数。
    // 尾部新增名字可能比前缀里的名字更大（同步新名 "zzz" 排在旧名 "b" 前），
    // 旧实现只写 i 不加尾段偏移，导致前缀项名次偏小，与 取名次 / 全排序名次不一致，
    // 文件名自然序排序（结果集 26 排序字段 / SQL ORDER BY 文件名）会错序。
    // 尾项表已按降序排好，尾段偏移随前缀下标单调递增，双指针一遍合并即可。
    std::size_t 尾前 = 0;
    for (std::size_t i = 0; i < 有序数; ++i) {
        const std::uint32_t 槽 = m_排序[i];
        const std::string_view 文本 = 取文本(槽);
        // 尾项与目标同文本时按 取名次 口径也算在它前面（尾段整段排在前缀之后）
        while (尾前 < 尾数 && !文件名排在前(尾项表[尾前].文本, 文本)) {
            ++尾前;
        }
        if (槽 < 名次.size()) {
            名次[槽] = static_cast<std::int32_t>(i + 尾前);
        }
    }
    for (std::size_t 尾位 = 0; 尾位 < 尾数; ++尾位) {
        const 尾项 &项 = 尾项表[尾位];
        if (项.槽 >= 名次.size()) {
            continue;
        }
        const auto 位 = std::lower_bound(m_排序.begin(),
                                         m_排序.begin() + static_cast<std::ptrdiff_t>(有序数),
                                         项.文本, 比较);
        const std::int64_t 名次值 = (位 - m_排序.begin()) + static_cast<std::int64_t>(尾位);
        名次[项.槽] = static_cast<std::int32_t>(名次值);
    }
}

std::int64_t 名字池::取名次(std::size_t 槽) const {
    if (槽 >= m_槽指针.size() || m_排序.empty()) {
        return 0;
    }
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    const std::string_view 目标 = 取文本(槽);
    const auto 比较 = [this](std::uint32_t 候选, std::string_view 文本) {
        return 文件名排在前(文本, 取文本(候选));
    };
    const auto 位 = std::lower_bound(m_排序.begin(),
                                     m_排序.begin() + static_cast<std::ptrdiff_t>(有序数),
                                     目标, 比较);
    std::int64_t 名次值 = 位 - m_排序.begin();
    const auto 自身位 = std::find(m_排序.begin() + static_cast<std::ptrdiff_t>(有序数),
                                  m_排序.end(), static_cast<std::uint32_t>(槽));
    const std::size_t 目标尾位 = 自身位 != m_排序.end()
                                     ? static_cast<std::size_t>(自身位 - m_排序.begin())
                                     : m_排序.size();
    for (std::size_t i = 有序数; i < m_排序.size(); ++i) {
        const std::string_view 前文本 = 取文本(m_排序[i]);
        if (文件名排在前(目标, 前文本) || (前文本 == 目标 && i < 目标尾位)) {
            ++名次值;
        }
    }
    return 名次值;
}

void 名字池::批末归并排序() {
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    const std::size_t 待排 = m_排序.size() - 有序数;
    if (待排 == 0) {
        return;
    }
    const std::size_t 阈值 = std::max<std::size_t>(4096, m_排序.size() / 64);
    if (待排 >= 阈值) {
        确保排序();
    }
}

void 名字池::全量归并排序() const { 确保排序(); }


bool 名字池::文件名排在前(std::string_view 甲, std::string_view 乙) noexcept {
    std::size_t i = 0;
    const std::size_t 甲长 = 甲.size();
    const std::size_t 乙长 = 乙.size();
    while (i < 甲长 && i < 乙长) {
        const unsigned char 甲字 = static_cast<unsigned char>(甲[i]);
        const unsigned char 乙字 = static_cast<unsigned char>(乙[i]);
        if (甲字 == 乙字 && (甲字 < '0' || 甲字 > '9')) {
            ++i;
            continue;
        }
        if (甲字 >= '0' && 甲字 <= '9' && 乙字 >= '0' && 乙字 <= '9') {
            std::size_t 甲行首 = i;
            std::size_t 乙行首 = i;
            std::size_t 甲数字 = i;
            std::size_t 乙数字 = i;
            while (甲数字 < 甲长 && 甲[甲数字] == '0') {
                ++甲数字;
            }
            while (乙数字 < 乙长 && 乙[乙数字] == '0') {
                ++乙数字;
            }
            const std::size_t 甲有效数字 = 甲数字;
            const std::size_t 乙有效数字 = 乙数字;
            while (甲数字 < 甲长 && 甲[甲数字] >= '0' && 甲[甲数字] <= '9') {
                ++甲数字;
            }
            while (乙数字 < 乙长 && 乙[乙数字] >= '0' && 乙[乙数字] <= '9') {
                ++乙数字;
            }
            const std::size_t 有效长甲 = 甲数字 - 甲有效数字;
            const std::size_t 有效长乙 = 乙数字 - 乙有效数字;
            if (有效长甲 != 有效长乙) {
                return 有效长甲 < 有效长乙;
            }
            const int 比较 = 甲.compare(甲有效数字, 有效长甲, 乙, 乙有效数字, 有效长乙);
            if (比较 != 0) {
                return 比较 < 0;
            }
            const std::size_t 总长甲 = 甲数字 - 甲行首;
            const std::size_t 总长乙 = 乙数字 - 乙行首;
            if (总长甲 != 总长乙) {
                return 总长甲 < 总长乙;
            }
            i = 甲数字;
            continue;
        }
        if (甲字 != 乙字) {
            return 甲字 < 乙字;
        }
        ++i;
    }
    return 甲长 < 乙长;
}

void 名字池::确保排序() const {
    if (m_排序有序数 > m_排序.size()) {
        m_排序有序数 = m_排序.size();
    }
    const std::size_t 待排 = m_排序.size() - m_排序有序数;
    if (待排 != 0) {
        auto 比较 = [this](std::uint32_t 甲, std::uint32_t 乙) {
            return 文件名排在前(取文本(乙), 取文本(甲));
        };
        if (m_排序有序数 == 0) {
            tbb::parallel_sort(m_排序.begin(), m_排序.end(), 比较);
            if (!m_哈希槽.empty()) {
                std::vector<std::uint32_t>().swap(m_哈希槽);
                m_哈希占用 = 0;
            }
        } else {
            auto 中 = m_排序.begin() + static_cast<std::ptrdiff_t>(m_排序有序数);
            if (待排 > 1) {
                tbb::parallel_sort(中, m_排序.end(), 比较);
            }
            std::inplace_merge(m_排序.begin(), 中, m_排序.end(), 比较);
        }
        m_排序有序数 = m_排序.size();
    }
    m_排序已排序 = true;
    尾哈希清空();  // 尾部已并入有序段，旧的尾表全部作废
}

void 名字池::重建哈希(std::size_t 容量) const {
    std::size_t 表容量 = 8;
    while (表容量 < 容量 * 2) {
        表容量 <<= 1;
    }
    std::vector<std::uint32_t> 新表(表容量, 0);
    std::size_t 占用 = 0;
    const std::uint32_t 掩码 = static_cast<std::uint32_t>(表容量 - 1);
    for (std::size_t 槽 = 0; 槽 < m_槽指针.size(); ++槽) {
        const std::uint8_t* 记录 = 取记录(槽);
        if (记录 == nullptr || 读引用(记录) == 0) {
            continue;
        }
        const std::uint32_t 哈希 = 哈希文本(取文本(槽));
        std::size_t 位置 = 哈希 & 掩码;
        while (新表[位置] != 0) {
            位置 = (位置 + 1) & 掩码;
        }
        新表[位置] = static_cast<std::uint32_t>(槽 + 1);
        ++占用;
    }
    m_哈希槽.swap(新表);
    m_哈希占用 = 占用;
}

void 名字池::确保哈希() const {
    const std::size_t 槽数 = m_槽指针.size();
    const bool 容量不足 = m_哈希槽.empty() || m_哈希槽.size() < 槽数 * 2;
    const bool 负载过高 = !m_哈希槽.empty() && (m_哈希占用 + 1) * 10 >= m_哈希槽.size() * 7;
    if (容量不足 || 负载过高) {
        重建哈希(槽数 + 1);
        // 全量哈希已覆盖全部槽，尾部哈希不再需要，立即释放。
        尾哈希清空();
    }
}

void 名字池::尾哈希清空() const {
    std::vector<std::uint32_t>().swap(m_尾哈希);
    m_尾哈希占用 = 0;
}

void 名字池::尾哈希重建() const {
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    const std::size_t 尾数 = m_排序.size() - 有序数;
    if (尾数 == 0) {
        尾哈希清空();
        return;
    }
    std::size_t 表容量 = 8;
    while (表容量 < 尾数 * 2) {
        表容量 <<= 1;
    }
    std::vector<std::uint32_t> 新表(表容量, 0);
    std::size_t 占用 = 0;
    const std::uint32_t 掩码 = static_cast<std::uint32_t>(表容量 - 1);
    for (std::size_t i = 有序数; i < m_排序.size(); ++i) {
        const std::size_t 槽 = m_排序[i];
        const std::uint8_t* 记录 = 槽 < m_槽指针.size() ? 取记录(槽) : nullptr;
        if (记录 == nullptr || 读引用(记录) == 0) {
            continue;
        }
        std::size_t 位置 = 哈希文本(取文本(槽)) & 掩码;
        while (新表[位置] != 0) {
            位置 = (位置 + 1) & 掩码;
        }
        新表[位置] = static_cast<std::uint32_t>(槽 + 1);
        ++占用;
    }
    m_尾哈希.swap(新表);
    m_尾哈希占用 = 占用;
}

void 名字池::尾哈希插入(std::size_t 槽) const {
    // 写路径维护尾哈希（追加记录 / 取或建槽，在引擎写锁内）。读路径（查找槽）已不再
    // 重建尾哈希 —— const 读路径改状态就是数据竞争 —— 所以"表不可用"必须在这里就地
    // 重建，不能再清空了等下一次查找。
    if (槽 >= m_槽指针.size()) {
        return;
    }
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    const std::size_t 尾数 = m_排序.size() - 有序数;
    const bool 容量不足 = m_尾哈希.empty() || m_尾哈希.size() < 尾数 * 2;
    const bool 负载过高 = !m_尾哈希.empty() && (m_尾哈希占用 + 1) * 10 >= m_尾哈希.size() * 7;
    if (容量不足 || 负载过高) {
        尾哈希重建();  // 重建已含本槽（它已在 m_排序 尾部）
        return;
    }
    const std::uint8_t* 记录 = 取记录(槽);
    if (记录 == nullptr || 读引用(记录) == 0) {
        return;
    }
    const std::uint32_t 掩码 = static_cast<std::uint32_t>(m_尾哈希.size() - 1);
    std::size_t 位置 = 哈希文本(取文本(槽)) & 掩码;
    while (m_尾哈希[位置] != 0) {
        位置 = (位置 + 1) & 掩码;
    }
    m_尾哈希[位置] = static_cast<std::uint32_t>(槽 + 1);
    ++m_尾哈希占用;
}


}  // namespace 迅捷搜::存储
