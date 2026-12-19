// 结果/Lua统计列.h
// 旧源：src/搜索结果:852-980 `LUA执行统计结果` / `LUA执行统计结果数组`，
//       :1018-1023 结果对象的列集合与文本字典，:5309-5414 薄壳转发。
//
// output 表的一列 = 文件ID → 长整数 的稠密数组（与旧源 枚举文件.m_ID_父编号数组 同思路：
// 直写直读，免全库规模哈希）。文本列不另吃内存：值存的是结果对象共享文本字典里的号。
// 列结构（建列/扩容/清空）只发生在 -3 脚本顶层或 -4 单线程期；并行评估期只改值不改结构。
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::结果 {

class Lua统计列集合 {
public:
    // 旧源 LUA执行统计结果.列_数值 / 列_文本
    static constexpr std::int32_t 列_数值 = 0;
    static constexpr std::int32_t 列_文本 = 1;
    // 旧源 LUA执行统计结果数组.列数上限：每列按槽数常驻，450 万槽≈36MB 值+9MB 标记
    static constexpr std::size_t 列数上限 = 8;

    // 一列：值数组 + 写过标记。原子访问避免宿主读/脚本写的数据竞争；
    // 旧源用普通写 + InterlockedExchangeAdd64 + 字节标记，语义等价。
    struct 列 {
        std::string 主键;
        std::int32_t 列类型 = 列_数值;
        std::unique_ptr<std::atomic<std::int64_t>[]> 统计值;
        std::unique_ptr<std::atomic<std::uint8_t>[]> 写过;
        std::size_t 容量 = 0;

        void 扩容(std::size_t 槽数);  // 只在建列时刻调用；保留旧值
        bool 取已写(std::int64_t ID) const;
        std::int64_t 取统计值(std::int64_t ID) const;  // 调用方先查 取已写
        bool 置(std::int64_t ID, std::int64_t 值);
        bool 加(std::int64_t ID, std::int64_t 增量, std::int64_t &新值);
    };

    Lua统计列集合();
    Lua统计列集合(const Lua统计列集合 &) = delete;
    Lua统计列集合 &operator=(const Lua统计列集合 &) = delete;

    // 旧源 取主键索引：不存在返回 -1
    int 取主键索引(std::string_view 主键) const;
    // 旧源 建列：名已在（不改类型，只按槽数补容量）直接返回索引；超上限返回 -1；空名返回 -1
    int 建列(std::string_view 主键, std::int32_t 列类型, std::size_t 槽数);
    // 旧源 取列类型：-1 = 列索引无效
    int 取列类型(int 列索引) const;

    bool 置统计值(int 列索引, std::int64_t ID, std::int64_t 值);
    bool 取统计值(int 列索引, std::int64_t ID, std::int64_t &值) const;
    bool 加统计值(int 列索引, std::int64_t ID, std::int64_t 增量, std::int64_t &新值);

    void 清空();  // 列 + 文本字典/文本数组一起清（旧源 统计列_清空）

    std::size_t 取列数() const { return m_列.size(); }
    // 内存明细（D-238 估）：列结构 + 共享文本字典/文本数组 的容量字节。
    std::size_t 内存占用字节() const noexcept {
        std::size_t b = m_列.capacity() * sizeof(列);
        b += m_文本数组.capacity() * sizeof(std::string);
        for (const auto &s : m_文本数组) b += s.capacity();
        b += m_文本字典.size() * (sizeof(std::string) + sizeof(std::int64_t) + 2 * sizeof(void *));
        for (const auto &kv : m_文本字典) b += kv.first.capacity();
        return b;
    }
    std::string_view 取列名(int 列索引) const;

    // 旧源 Lua_文本入号 / Lua_取文本：同串恒同号（空串也登记）；取文本必须拷贝，数组会扩容搬迁
    std::int64_t 文本入号(std::string_view 文本);
    bool 取文本(std::int64_t 号, std::string &文本) const;

private:
    列 *取列(int 列索引);
    const 列 *取列(int 列索引) const;

    std::vector<列> m_列;
    mutable std::mutex m_文本锁;
    std::unordered_map<std::string, std::int64_t> m_文本字典;
    std::vector<std::string> m_文本数组;
};

}  // namespace 迅捷搜::结果
