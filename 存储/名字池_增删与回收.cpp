// 存储/名字池_增删与回收.cpp
// 从 名字池.cpp 拆出：查重建槽、引用加减、删除归零、待回收压实与整理。
#include "名字池内部.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace 迅捷搜::存储 {

using namespace 名字池内部;

std::int32_t 名字池::查找槽(std::string_view 名) const {
    if (m_槽指针.empty()) {
        return -1;
    }
    if (!m_哈希槽.empty()) {
        const std::uint32_t 掩码 = static_cast<std::uint32_t>(m_哈希槽.size() - 1);
        std::size_t 位置 = 哈希文本(名) & 掩码;
        while (m_哈希槽[位置] != 0) {
            const std::size_t 槽 = static_cast<std::size_t>(m_哈希槽[位置] - 1);
            const std::uint8_t* 记录 = 槽 < m_槽指针.size() ? 取记录(槽) : nullptr;
            if (记录 != nullptr && 读引用(记录) > 0 && 取文本(槽) == 名) {
                return static_cast<std::int32_t>(槽);
            }
            位置 = (位置 + 1) & 掩码;
        }
        return -1;
    }
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    if (有序数 != m_排序.size()) {
        // 读路径只「用」尾哈希，绝不「建」：查找槽 是 const，且在引擎读锁下被多个线程并发
        // 调用（xjs_db_GetFileIdByPath / 路径窄化 / 结果查询 / Lua 表），重建会 swap
        // m_尾哈希 —— 那是数据竞争。尾哈希由写路径（尾哈希插入 / 归并 / 压实）负责维护，
        // 这里只在表不可用时退化为只读的线性扫尾。
        const std::size_t 尾数 = m_排序.size() - 有序数;
        const bool 尾哈希可用 = !m_尾哈希.empty() && m_尾哈希.size() >= 尾数 * 2 &&
                              (m_尾哈希占用 + 1) * 10 < m_尾哈希.size() * 7;
        if (尾哈希可用) {
            const std::uint32_t 掩码 = static_cast<std::uint32_t>(m_尾哈希.size() - 1);
            std::size_t 位置 = 哈希文本(名) & 掩码;
            while (m_尾哈希[位置] != 0) {
                const std::size_t 槽 = static_cast<std::size_t>(m_尾哈希[位置] - 1);
                if (槽 < m_槽指针.size()) {
                    const std::uint8_t* 记录 = 取记录(槽);
                    if (记录 != nullptr && 读引用(记录) > 0 && 取文本(槽) == 名) {
                        return static_cast<std::int32_t>(槽);
                    }
                }
                位置 = (位置 + 1) & 掩码;
            }
            // 尾哈希是精确表：未命中就说明尾部没有，直接去有序前缀二分，不再线性扫尾。
        } else {
            for (std::size_t i = 有序数; i < m_排序.size(); ++i) {
                const std::uint8_t* 记录 = 取记录(m_排序[i]);
                if (记录 != nullptr && 读引用(记录) > 0 && 取文本(m_排序[i]) == 名) {
                    return static_cast<std::int32_t>(m_排序[i]);
                }
            }
        }
    }
    if (有序数 != 0) {
        const auto 比较 = [this](std::uint32_t 槽, std::string_view 目标) {
            return 文件名排在前(目标, 取文本(槽));
        };
        auto 位 = std::lower_bound(m_排序.begin(),
                                    m_排序.begin() + static_cast<std::ptrdiff_t>(有序数),
                                    名, 比较);
        while (位 != m_排序.begin() + static_cast<std::ptrdiff_t>(有序数) && 取文本(*位) == 名) {
            const std::uint8_t* 记录 = 取记录(*位);
            if (记录 != nullptr && 读引用(记录) > 0) {
                return static_cast<std::int32_t>(*位);
            }
            ++位;
        }
    }
    return -1;
}

std::int32_t 名字池::新建(std::string_view 名) {
    if (名.size() > 名字最大文本长度) {
        return -1;
    }
    const std::int32_t 已有槽 = 查找槽(名);
    if (已有槽 >= 0) {
        std::uint8_t* 记录 = 取记录(static_cast<std::size_t>(已有槽));
        const std::uint32_t 引用计次 = 读引用(记录);
        // 到顶即永久锁名：允许新行继续引用这个已有槽，但计数不再增加。
        if (引用计次 >= 名字最大引用计次) {
            return 已有槽;
        }
        写引用(记录, 引用计次 + 1);
        return 已有槽;
    }
    return 新建_唯一(名);
}

std::int32_t 名字池::查找文本(std::string_view 名) const {
    if (名.size() > 名字最大文本长度) {
        return -1;
    }
    return 查找槽(名);
}

std::int32_t 名字池::新建_唯一(std::string_view 名) {
    if (名.size() > 名字最大文本长度) {
        return -1;
    }

    std::size_t 槽 = 0;
    bool 新槽 = false;
    if (!m_空闲.empty()) {
        槽 = m_空闲.back();
        m_空闲.pop_back();
    } else {
        槽 = m_槽指针.size();
        if (!确保槽容量(槽 + 1)) {
            return -1;
        }
        m_槽指针.push_back(0);
        m_特征.push_back(0);
        新槽 = true;
    }

    if (!追加记录(槽, 名, 1)) {
        if (新槽) {
            m_槽指针.pop_back();
            m_特征.pop_back();
        } else {
            m_空闲.push_back(static_cast<std::uint32_t>(槽));
        }
        return -1;
    }

    if (m_排序.size() == m_排序.capacity()) {
        m_排序.reserve(m_排序.size() + std::max<std::size_t>(4096, m_排序.size() / 16));
    }
    m_排序.push_back(static_cast<std::uint32_t>(槽));
    ++m_有效数;

    if (!m_哈希槽.empty()) {
        if ((m_哈希占用 + 1) * 10 >= m_哈希槽.size() * 7) {
            重建哈希(m_槽指针.size() + 1);
        } else {
            const std::uint32_t 掩码 = static_cast<std::uint32_t>(m_哈希槽.size() - 1);
            std::size_t 位置 = 哈希文本(名) & 掩码;
            while (m_哈希槽[位置] != 0) {
                位置 = (位置 + 1) & 掩码;
            }
            m_哈希槽[位置] = static_cast<std::uint32_t>(槽 + 1);
            ++m_哈希占用;
        }
    } else {
        尾哈希插入(槽);  // 全量哈希未建时，尾部哈希增量吸收新名字，避免下次查找线性扫尾
    }
    return static_cast<std::int32_t>(槽);
}

bool 名字池::引用加(std::size_t 槽, std::int32_t 增量) {
    std::uint8_t* 记录 = 取记录(槽);
    if (记录 == nullptr) {
        return false;
    }
    const std::uint32_t 旧值 = 读引用(记录);
    // 锁定名：任何非零增减都不执行，值永远是 名字最大引用计次。
    if (旧值 == 名字最大引用计次) {
        return 增量 == 0;
    }
    const std::int64_t 新值 = static_cast<std::int64_t>(旧值) + 增量;
    if (新值 < 0 || 新值 > static_cast<std::int64_t>(名字最大引用计次)) {
        return false;
    }
    写引用(记录, static_cast<std::uint32_t>(新值));
    // 引用计次 0↔正 的穿越必须同步有效数/回收缓冲，否则统计失真：
    // 0→正 = 复活（压实看见 0<引用 会跳过，记录不释放）；正→0 = 需要压实回收。
    if (旧值 == 0 && 新值 > 0) {
        ++m_有效数;
    } else if (旧值 > 0 && 新值 == 0) {
        if (m_有效数 > 0) {
            --m_有效数;
        }
        m_待回收槽.push_back(static_cast<std::uint32_t>(槽));
    }
    return true;
}

std::size_t 名字池::查找排序位置(std::size_t 槽) const noexcept {
    if (槽 >= m_槽指针.size() || m_排序.empty()) {
        return std::size_t(-1);
    }
    const std::string_view 文本 = 取文本(槽);
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    const auto 比较 = [this](std::uint32_t 候选, std::string_view 目标) {
        return 文件名排在前(目标, 取文本(候选));
    };
    auto 位 = std::lower_bound(m_排序.begin(),
                                m_排序.begin() + static_cast<std::ptrdiff_t>(有序数),
                                文本, 比较);
    while (位 != m_排序.begin() + static_cast<std::ptrdiff_t>(有序数) && 取文本(*位) == 文本) {
        if (*位 == 槽) {
            return static_cast<std::size_t>(位 - m_排序.begin());
        }
        ++位;
    }
    for (std::size_t i = 有序数; i < m_排序.size(); ++i) {
        if (m_排序[i] == 槽) {
            return i;
        }
    }
    return std::size_t(-1);
}

void 名字池::摘除排序槽(std::size_t 槽) {
    const std::size_t 位置 = 查找排序位置(槽);
    if (位置 == std::size_t(-1)) {
        return;
    }
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    m_排序.erase(m_排序.begin() + static_cast<std::ptrdiff_t>(位置));
    if (位置 < 有序数) {
        m_排序有序数 = 有序数 - 1;
    } else if (m_排序有序数 > m_排序.size()) {
        m_排序有序数 = m_排序.size();
    }
    // 尾部换位/缩短后旧开放寻址表不再可靠；写路径就地重建（读路径不再重建，见 查找槽）。
    尾哈希重建();
}

std::int32_t 名字池::删除引用(std::size_t 槽) {
    std::uint8_t* 记录 = 取记录(槽);
    if (记录 == nullptr) {
        return -1;
    }
    const std::uint32_t 引用计次 = 读引用(记录);
    // 锁定名：不递减、不入待回收，值永远是 名字最大引用计次。
    if (引用计次 == 名字最大引用计次) {
        return static_cast<std::int32_t>(名字最大引用计次);
    }
    if (引用计次 == 0) {
        return 0;
    }
    if (引用计次 > 1) {
        写引用(记录, 引用计次 - 1);
        return static_cast<std::int32_t>(引用计次 - 1);
    }
    写引用(记录, 0);
    // D-335：删除风暴下不再逐条摘排序（O(N) memmove）/还记录；只 O(1) 记入待回收缓冲，
    // 文本继续留在排序表里维持二分单调性，批末阈值或空闲收缩时一次压实。
    m_待回收槽.push_back(static_cast<std::uint32_t>(槽));
    if (m_有效数 > 0) {
        --m_有效数;
    }
    return 0;
}

void 名字池::批末清理回收槽() {
    if (m_待回收槽.size() < 回收阈值()) {
        return;  // 未达阈值：保持 O(1) 入缓冲，避免每批都付 O(N) 压实
    }
    压实回收槽();
}

void 名字池::压实回收槽() {
    if (m_待回收槽.empty()) {
        return;
    }
    // 分配失败就保持死槽缓冲，下一次空闲收缩再试；绝不让 bad_alloc 打死同步线程。
    std::unordered_set<std::uint32_t> 死集;
    try {
        死集.reserve(m_待回收槽.size() * 2 + 1);
        for (const std::uint32_t 槽 : m_待回收槽) {
            if (槽 >= m_槽指针.size()) {
                continue;
            }
            const std::uint8_t* 记录 = 取记录(槽);
            // 只在压实时刻仍无引用才算死槽：删除引用后又被 引用加 复活的槽
            // 若按“进过待回收”就释放，会把仍被引用的记录释放掉（取文本悬垂/内容丢失）。
            if (记录 != nullptr && 读引用(记录) > 0) {
                continue;
            }
            死集.insert(槽);
        }
        m_空闲.reserve(m_空闲.size() + m_待回收槽.size());
    } catch (...) {
        return;
    }
    const std::size_t 有序数 = std::min(m_排序有序数, m_排序.size());
    std::size_t 写 = 0;
    std::size_t 有序写 = 0;
    for (std::size_t 读 = 0; 读 < m_排序.size(); ++读) {
        const std::uint32_t 槽 = m_排序[读];
        if (死集.find(槽) != 死集.end()) {
            continue;
        }
        m_排序[写++] = 槽;
        if (读 < 有序数) {
            ++有序写;
        }
    }
    m_排序.resize(写);
    m_排序有序数 = 有序写;
    // 排序表已缩短/换位，旧开放寻址表不再可靠；写路径就地重建。
    // 重建的分配失败同样不得打死同步线程：排序表已压缩（下次重试幂等），缓冲保留等下次空闲再试。
    try {
        尾哈希重建();
    } catch (...) {
        return;
    }
    for (const std::uint32_t 槽 : m_待回收槽) {
        const auto 死位 = 死集.find(槽);
        if (死位 == 死集.end()) {
            continue;  // 已复活或越界：保留记录/排序位置，不还槽
        }
        死集.erase(死位);  // 同一槽重复入缓冲也只还一次，空闲表不得重复发放
        std::uint8_t* 记录 = 取记录(槽);
        if (记录 != nullptr) {
            释放记录(记录);
        }
        m_槽指针[槽] = 0;
        m_特征[槽] = 0;
        m_空闲.push_back(槽);
    }
    m_待回收槽.clear();
}


}  // namespace 迅捷搜::存储
