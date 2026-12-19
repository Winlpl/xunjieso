// 存储/默认查询顺序_删除与压实.cpp
// 行释放路径的缓冲删除与两阶段物理压实。
#include "默认查询顺序.h"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <vector>

namespace 迅捷搜::存储 {

// 行释放专用（旧源 同步删除走 删除ID数组EX，vpkg_数据库.cpp:2999）：
// D-225：改为**缓冲式**（O(1) 记进 m_待删除ID），不再逐条 vector::erase —— 逐条 erase 要
// memmove 整段数组（470 万行实测 385µs/条、单条最长 1.76ms，且全在写锁里），删除风暴里
// K 条事件 = K 次 O(N)，GUI 读锁被反复挡。批末 压实待删除() 把 K 条合并成一次 O(N) 单遍压实；
// 直读默认视图的"随删随净"由 同步消费者 在通知宿主前压实保证。
void 默认查询顺序::移除ID(std::int32_t ID) {
    删除ID(ID);
}

// 行释放批量：逐条记缓冲（各自 O(1)，含"新行还在延迟缓冲"的就地摘除），批末一次压实
void 默认查询顺序::移除ID数组(const std::vector<std::int32_t> &IDs) {
    if (IDs.empty() || !m_已构建) {
        return;
    }
    // 小批沿用逐条路径，避免为几条删除建临时容器。
    if (IDs.size() <= 8) {
        for (const std::int32_t ID : IDs) {
            删除ID(ID);
        }
        return;
    }
    // 大批删除（整棵子树/删除风暴）：m_待插入 可能已积压上千条新行，逐条 删除ID
    // 会对每个 ID 线性扫一遍待插入数组（K 条 × M 条 = 平方级）。这里排序一次、
    // 单遍 remove_if，既省 CPU 又保持"添加后立刻删除"的行不会漏摘。
    bool 缓冲变动 = false;
    if (!m_待插入.empty()) {
        std::vector<std::int32_t> 待摘(IDs);
        std::sort(待摘.begin(), 待摘.end());
        待摘.erase(std::unique(待摘.begin(), 待摘.end()), 待摘.end());
        const auto 新尾 = std::remove_if(
            m_待插入.begin(), m_待插入.end(),
            [&待摘](std::int32_t ID) { return std::binary_search(待摘.begin(), 待摘.end(), ID); });
        if (新尾 != m_待插入.end()) {
            m_待插入.erase(新尾, m_待插入.end());
            重建待插入集();  // 缓冲被就地摘过：集合必须同步（D-445）
            m_暂存有效.store(false, std::memory_order_release);
            缓冲变动 = true;
        }
    }
    // 主数组不动，只记删除缓冲；批末一次 O(N) 压实（与逐条路径同口径）。
    // 负 ID 与逐条 删除ID 一致：直接忽略（否则压实位图会按负下标越界）。
    std::size_t 有效数 = 0;
    for (const std::int32_t ID : IDs) {
        if (ID >= 0) ++有效数;
    }
    if (有效数 != 0) {
        m_待删除ID.reserve(m_待删除ID.size() + 有效数);
        for (const std::int32_t ID : IDs) {
            if (ID >= 0) m_待删除ID.push_back(ID);
        }
        缓冲变动 = true;
    }
    if (缓冲变动) {
        ++m_缓冲版本;
    }
    m_暂存有效.store(false, std::memory_order_release);
}

// 旧源 :4488 清理删除标记（D-225：就地单遍压实，不再新建整份数组）。
// 只按 ID 过滤、不做排序键比较，行已释放也安全。
// B5：墓碑下标表已删，本函数只服务 m_待删除ID 缓冲（压实后主数组不含已删行）。
void 默认查询顺序::压实待删除() {
    准备压实();
    确认压实();
}

// D-225 两阶段压实：分段容器下不再需要"读锁内建 19MB 暂存"，
// 准备阶段只做一次 O(D) 的去重并把"有待压实"标记立起来；真正的剔除在写锁内按段做
// （段内就地压实，只有真删到东西的段才重写），与旧实现的 O(N) 单遍过滤成本同量级。
void 默认查询顺序::准备压实() {
    m_暂存有效.store(false, std::memory_order_release);  // 乒乓暂存已停用，顺手复位
    if (!m_已构建 || m_待删除ID.empty()) {
        m_压实待办 = false;
        return;
    }
    m_压实待办 = true;
}

// 写锁内：按删除集剔除各段，然后把扁平视图同步过来（删除必须立刻可见，否则宿主直读会拿到已释放行）。
bool 默认查询顺序::确认压实() {
    if (!m_压实待办) {
        return false;
    }
    m_压实待办 = false;
    if (!m_已构建 || m_待删除ID.empty()) {
        m_待删除ID.clear();
        return false;
    }
    std::unordered_set<std::int32_t> 删除集;
    删除集.reserve(m_待删除ID.size() * 2);
    for (const std::int32_t ID : m_待删除ID) {
        if (ID >= 0) {
            删除集.insert(ID);
        }
    }
    段剔除(删除集);
    同步视图();
    m_待删除ID.clear();
    ++m_缓冲版本;  // 待删缓冲已清：此前准备的归并删除集作废，需重新准备
    m_最后提交时刻 = std::chrono::steady_clock::now();  // D-236：空闲归还判闲依据
    return true;
}

}  // namespace 迅捷搜::存储
