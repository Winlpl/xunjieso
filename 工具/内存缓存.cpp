// 工具/内存缓存.cpp
#include "内存缓存.h"
#include "线程类型.h"

#include <algorithm>
#include <chrono>

namespace 迅捷搜::工具 {

namespace {
using 时钟 = std::chrono::steady_clock;
}

内存缓存对象::内存缓存对象(int 过期秒, std::size_t 分桶数, std::size_t 最大条目)
    : m_桶(分桶数 > 0 ? 分桶数 : 1),
      m_过期秒(过期秒 > 0 ? 过期秒 : 1800),
      m_最大条目(最大条目) {
    m_清理线程 = std::thread([this] { 清理线程体(); });
}

内存缓存对象::~内存缓存对象() {
    m_停止.store(true, std::memory_order_release);
    m_清理条件.notify_all();
    if (m_清理线程.joinable()) {
        m_清理线程.join();
    }
}

void 内存缓存对象::清理线程体() {
    迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_CACHE_CLEAN);
    // 原版 多线程:4125+：专用线程每 1 秒调一次 主动清理超时缓存。
    while (!m_停止.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> 锁(m_清理等待锁);
        m_清理条件.wait_for(锁, std::chrono::seconds(1),
                            [this] { return m_停止.load(std::memory_order_relaxed); });
        锁.unlock();
        if (m_停止.load(std::memory_order_acquire)) {
            break;
        }
        主动清理超时缓存();
    }
}

std::uint64_t 内存缓存对象::计算哈希(std::string_view 文本) noexcept {
    // FNV-1a：主键是“图标大小 + 路径/后缀”，长度短，追求低延迟而不是抗碰撞攻击。
    std::uint64_t 哈希 = 1469598103934665603ULL;
    for (const char 字符 : 文本) {
        哈希 ^= static_cast<std::uint64_t>(static_cast<unsigned char>(字符));
        哈希 *= 1099511628211ULL;
    }
    return 哈希;
}

内存缓存对象::桶& 内存缓存对象::取桶(std::string_view 主键) noexcept {
    return m_桶[计算哈希(主键) % m_桶.size()];
}

bool 内存缓存对象::置字节集(std::string_view 主键, const std::vector<unsigned char>& 数据,
                            bool 是否续期) {
    if (数据.empty()) {
        return false;  // 与原版一致：空字节集不缓存，避免把失败结果写成长期空白
    }
    return 置字节集(主键, std::vector<unsigned char>(数据), 是否续期);
}

bool 内存缓存对象::置字节集(std::string_view 主键, std::vector<unsigned char>&& 数据,
                            bool 是否续期) {
    if (数据.empty() || 主键.empty()) {
        return false;
    }
    const auto 现在 = 时钟::now();
    const auto 新到期 = 现在 + std::chrono::seconds(m_过期秒);
    桶& 当前桶 = 取桶(主键);
    std::unique_lock<std::mutex> 锁(当前桶.锁);
    auto 迭代 = 当前桶.表.find(std::string(主键));
    if (迭代 != 当前桶.表.end()) {
        迭代->second.数据 = std::move(数据);
        if (是否续期) {
            迭代->second.到期时间 = 新到期;
        }
        return true;
    }
    节点 项;
    项.数据 = std::move(数据);
    项.到期时间 = 新到期;
    auto 插入位置 = 当前桶.表.emplace(std::string(主键), std::move(项)).first;
    const std::size_t 新数量 = m_条目数.fetch_add(1, std::memory_order_relaxed) + 1;
    if (m_最大条目 != 0 && 新数量 > m_最大条目) {
        if (当前桶.表.size() > 1) {
            // 本桶有旧条目：O(1) 淘汰一条旧的（跳过刚插入的新条目），不清全缓存，
            // 避免“清空→宿主整屏重取图标”的内存尖峰与 CPU 抖动。
            auto 淘汰 = 当前桶.表.begin();
            if (淘汰 == 插入位置) {
                ++淘汰;
            }
            当前桶.表.erase(淘汰);
            m_条目数.fetch_sub(1, std::memory_order_relaxed);
        } else {
            // 本桶只有刚插入的新条目：绝不能淘汰它自身——否则新键落空桶即自删、返回 true
            // 却根本没缓存，小上限缓存（路径图标 4 条/2000 桶）稳态命中率≈0。
            // 释放本桶锁后到别的非空桶淘汰一条旧条目；全程不同时持两把桶锁，避免 AB-BA 死锁。
            锁.unlock();
            for (桶& 其他桶 : m_桶) {
                if (&其他桶 == &当前桶) {
                    continue;
                }
                std::lock_guard<std::mutex> 其他锁(其他桶.锁);
                if (!其他桶.表.empty()) {
                    其他桶.表.erase(其他桶.表.begin());
                    m_条目数.fetch_sub(1, std::memory_order_relaxed);
                    break;
                }
            }
        }
    }
    return true;
}

bool 内存缓存对象::取字节集(std::string_view 主键, std::vector<unsigned char>& 数据,
                            bool 是否续期) {
    数据.clear();
    if (主键.empty()) {
        return false;
    }
    const auto 现在 = 时钟::now();
    桶& 当前桶 = 取桶(主键);
    std::lock_guard<std::mutex> 锁(当前桶.锁);
    auto 迭代 = 当前桶.表.find(std::string(主键));
    if (迭代 == 当前桶.表.end()) {
        return false;
    }
    if (迭代->second.到期时间 <= 现在) {
        当前桶.表.erase(迭代);
        m_条目数.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    数据 = 迭代->second.数据;  // 调用方拿到独立副本；PNG 指针生命周期由调用方管理
    if (是否续期) {
        迭代->second.到期时间 = 现在 + std::chrono::seconds(m_过期秒);
    }
    return true;
}

bool 内存缓存对象::是否存在(std::string_view 主键) {
    if (主键.empty()) return false;
    const auto 现在 = 时钟::now();
    桶& 当前桶 = 取桶(主键);
    std::lock_guard<std::mutex> 锁(当前桶.锁);
    auto 迭代 = 当前桶.表.find(std::string(主键));
    if (迭代 == 当前桶.表.end()) return false;
    if (迭代->second.到期时间 <= 现在) {
        当前桶.表.erase(迭代);
        m_条目数.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

bool 内存缓存对象::删除(std::string_view 主键) {
    if (主键.empty()) return false;
    桶& 当前桶 = 取桶(主键);
    std::lock_guard<std::mutex> 锁(当前桶.锁);
    const bool 已删除 = 当前桶.表.erase(std::string(主键)) != 0;
    if (已删除) {
        m_条目数.fetch_sub(1, std::memory_order_relaxed);
    }
    return 已删除;
}

std::size_t 内存缓存对象::清空缓存() {
    std::size_t 清空数量 = 0;
    for (桶& 当前桶 : m_桶) {
        std::lock_guard<std::mutex> 锁(当前桶.锁);
        清空数量 += 当前桶.表.size();
        当前桶.表.clear();
    }
    m_条目数.store(0, std::memory_order_relaxed);
    return 清空数量;
}

std::size_t 内存缓存对象::取数量() const {
    return m_条目数.load(std::memory_order_relaxed);
}

std::size_t 内存缓存对象::取内存占用() const {
    auto& 桶数组 = const_cast<std::vector<桶>&>(m_桶);
    std::size_t 占用 = 桶数组.size() * sizeof(桶);
    for (桶& 当前桶 : 桶数组) {
        std::lock_guard<std::mutex> 锁(当前桶.锁);
        for (const auto& 项 : 当前桶.表) {
            占用 += sizeof(项) + 项.first.size() + 项.second.数据.size();
        }
    }
    return 占用;
}

std::size_t 内存缓存对象::主动清理超时缓存() {
    const auto 现在 = 时钟::now();
    std::size_t 清理数量 = 0;
    for (桶& 当前桶 : m_桶) {
        std::lock_guard<std::mutex> 锁(当前桶.锁);
        for (auto 迭代 = 当前桶.表.begin(); 迭代 != 当前桶.表.end();) {
            if (迭代->second.到期时间 <= 现在) {
                迭代 = 当前桶.表.erase(迭代);
                ++清理数量;
            } else {                ++迭代;
            }
        }
    }
    if (清理数量 != 0) {
        m_条目数.fetch_sub(清理数量, std::memory_order_relaxed);
    }
    return 清理数量;
}

}  // namespace 迅捷搜::工具
