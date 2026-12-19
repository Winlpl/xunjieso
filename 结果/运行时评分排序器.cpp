// 结果/运行时评分排序器.cpp
#include "运行时评分排序器.h"

#include <mutex>

namespace 迅捷搜::结果 {

int 运行时评分排序器::添加路径(std::string_view 路径, std::int16_t 分数) {
    运行时评分规则 规则;
    规则.ID = m_ID.fetch_add(1, std::memory_order_relaxed) + 1;
    规则.匹配值.assign(路径);
    规则.增减分数 = 分数;
    std::unique_lock<std::shared_mutex> 锁(m_锁);
    m_路径数组.push_back(std::move(规则));
    return static_cast<int>(m_路径数组.back().ID);
}

int 运行时评分排序器::添加后缀(std::string_view 后缀, std::int16_t 分数) {
    运行时评分规则 规则;
    规则.ID = m_ID.fetch_add(1, std::memory_order_relaxed) + 1;
    规则.匹配值.assign(后缀);
    规则.增减分数 = 分数;
    std::unique_lock<std::shared_mutex> 锁(m_锁);
    m_后缀数组.push_back(std::move(规则));
    return static_cast<int>(m_后缀数组.back().ID);
}

bool 运行时评分排序器::是否需要二次排序() const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    return !m_路径数组.empty() || !m_后缀数组.empty();
}

std::vector<运行时评分规则> 运行时评分排序器::取路径规则() const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    return m_路径数组;
}

std::vector<运行时评分规则> 运行时评分排序器::取后缀规则() const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    return m_后缀数组;
}

}  // namespace 迅捷搜::结果
