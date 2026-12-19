// 结果/用户输入.h
// 旧源：搜索查询:1655-1856 `搜索输入管理器`（搜索词 / 搜索类型 / 搜索筛选 JSON / 指纹）
#pragma once

#include "../查询/搜索参数.h"  // 搜索类型 / 搜索设置 / 搜索筛选条件

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace 迅捷搜::查询 {
class 搜索筛选条件;  // 完整定义在 查询/查询参数.h（已包含）
}

namespace 迅捷搜::结果 {

// 旧源 m_搜索筛选 的结构化形态（JSON：{"搜索范围":[{"路径","递归子目录"}],"内容包含","Lua时间预算毫秒"}）
struct 搜索筛选条目 {
    std::string 路径;
    bool 递归子目录 = true;
};

struct 搜索筛选 {
    std::vector<搜索筛选条目> 搜索范围;
    std::string 内容包含;         // 名称+内容组合搜索的正文词；空=不启用
    // 0=不限；正值=本次预算（keywordType -3 按单文件 / -4 按整趟解释）；负值按不限收敛（取Lua时间预算毫秒）
    std::int64_t Lua时间预算毫秒 = 0;

    // 旧源 :1850 m_搜索筛选.从JSON载入 的本层映射。
    // 语义 = **整体替换**（per-query 参数，不是 setter 的增量语义）：空文本/没写的键一律按"不启用"，
    // 绝不沿用上一趟 —— 否则 NULL(空) 清除不掉已设的范围，用户关掉"搜索范围"后仍然受限。
    // JSON 非法或键类型不对 => 返回 false 且本对象不被改动（调用方按参数无效整趟拒绝）。
    bool 从JSON载入(const std::string &JSON文本);
};

// 旧源 `搜索输入管理器`：写内容 → 指纹自增 → 搜索线程消费 → 完成时 置搜索完成指纹。
// 是否可搜索 = 完成指纹 != 本次指纹（有待处理的搜索请求）。
class 用户输入管理器 {
public:
    // 旧源 :1837 写内容（异步搜索入口）：任务组停止 → 词/筛选/类型同临界区写入 → 指纹+1。
    // 返回搜索指纹；0 = 筛选 JSON 非法（不写词/不改类型/不增指纹，旧搜索保持不动）。
    // 筛选 JSON 整体替换（见 搜索筛选::从JSON载入）：空文本 = 清空范围/内容词/预算。
    std::int32_t 写内容(std::string_view 文本, 查询::搜索类型 类型, const std::string &筛选JSON);

    // 旧源 :1828 取内容
    std::string 取内容() const;
    // 旧源 :1819 搜索词 属性读
    std::string 搜索词() const { return 取内容(); }
    // 旧源 :1750 搜索词是否为空
    bool 搜索词是否为空() const;

    // 旧源 :1687 搜索类型 属性读/写
    查询::搜索类型 搜索类型() const { return static_cast<查询::搜索类型>(m_搜索类型.load(std::memory_order_relaxed)); }
    void 置搜索类型(查询::搜索类型 值) { m_搜索类型.store(static_cast<std::int32_t>(值), std::memory_order_relaxed); }
    // 旧源 :1698 取用户输入类型（SQL语句 不应该使用此方法来检测哦：非通配/正则回退通配符）
    查询::搜索类型 取用户输入类型() const;

    // 旧源 :1712 置搜索完成指纹
    // B2 补：只接受当代次的收尾。被覆盖的旧任务（搜索指纹已过期）迟到调用时忽略，
    // 否则会把新一代的完成指纹写回旧值 → xjs_result_IsCompleted(新指纹) 假完成。
    void 置搜索完成指纹(std::int32_t 指纹) {
        if (指纹 != 取本次搜索指纹()) {
            return;
        }
        m_搜索完成指纹.store(指纹, std::memory_order_release);
    }
    // 旧源 :1718 是否可搜索：有待处理的搜索请求
    bool 是否可搜索() const { return m_搜索完成指纹.load(std::memory_order_acquire) != m_搜索指纹.load(std::memory_order_relaxed); }
    // 旧源 :1727 是否搜索完成(指纹)：指纹不一致 或 已完成
    bool 是否搜索完成(std::int32_t 指纹) const;
    // 旧源 :1745 取本次搜索指纹
    std::int32_t 取本次搜索指纹() const { return m_搜索指纹.load(std::memory_order_relaxed); }

    // 旧源 :1759 拷贝搜索条件（数据库须处于读锁内）：锁内拷范围条目 → 锁外路径→ID 解析。
    // 路径→ID 解析器由调用方注入（数据库_取文件路径ID，本层不依赖）；nullptr 则跳过未解析项。
    查询::搜索筛选条件 拷贝搜索条件(std::int32_t (*路径转ID)(const std::string &)) const;
    const 搜索筛选 &取搜索筛选() const { return m_筛选; }
    // 跨线程快照：持锁拷贝（搜索线程装配筛选条件时避免读到半写状态）
    搜索筛选 取搜索筛选副本() const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        return m_筛选;
    }
    // 旧源 :1801 取Lua时间预算毫秒（负数按不限收敛为 0）
    std::int64_t 取Lua时间预算毫秒() const;

private:
    mutable std::mutex m_互斥锁;
    std::string m_搜索词;
    搜索筛选 m_筛选;
    std::atomic<std::int32_t> m_搜索类型{0};           // 旧源 m_搜索类型方法 原子整数
    std::atomic<std::int32_t> m_搜索指纹{0};           // 本次搜索指纹（写内容自增）
    std::atomic<std::int32_t> m_搜索完成指纹{0};       // 最近完成的指纹
};

}  // namespace 迅捷搜::结果
