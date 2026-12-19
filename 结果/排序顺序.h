// 结果/排序顺序.h
// 旧源：src/搜索结果:199-470 `类 搜索结果排序顺序`
//   :204  m_等待查询ID（ID 数组，按排序字段有序）
//   :207  m_排序_从小到大（**内部方向**；对外语义由 :217 取排序方式 取反还原）
//   :218  文件名/别名的排序序号取自固定降序的文件名排序数组，内部强制「从大到小」，
//         所以用户方向必须在 :283 取反一次
//   :277  置查询顺序字段（用户入口）→ :290 置查询顺序字段_按内部方向（直通重导）
//   :436  添加查询顺序ID（ID=-1 拒绝；插入索引 -1 → 0）
//   :394  删除查询ID（二分命中则删，否则线性兜底）
//   :355  删除ID数组_列表（逐个二分 + 批量删）
//
// 二分比较（:1421-1520）：字段键相等时用平局决胜键 (目录权重<<32 | 文件名排序序号)，
// 目录权重 = 目录?1:0；数组里 -1 或 ID 无效的槽是「删除标记」，二分遇到必须跳过。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "排序类型.h"

namespace 迅捷搜::平台 {
class 线程池;
class 任务组;
}  // namespace 迅捷搜::平台

namespace 迅捷搜::结果 {

// 旧源二分直接读 文件数据库；此处注入，结果层不依赖存储层实现
struct 排序键来源 {
    virtual ~排序键来源() = default;
    virtual bool ID是否有效(std::int32_t ID) const = 0;
    // 字段键（旧源 :1448-1462）：文件评分取 int16，其余为长整数或文本键的统一数值化
    virtual std::int64_t 取字段键(std::int32_t ID, 排序字段 字段) const = 0;
    // 旧源 :1453：平局决胜键
    virtual std::uint64_t 取平局决胜键(std::int32_t ID) const = 0;
};

class 排序顺序 {
public:
    // 旧源 :237-251
    bool 初始化(排序字段 字段, bool 从小到大);

    // 旧源 :277-288：用户入口，文件名/别名取反一次后转内部方向
    bool 置查询顺序字段(排序字段 字段, bool 从小到大);

    // 旧源 :290-336：内部方向直通（刷新查询顺序用，避免二次取反）
    bool 置内部方向(排序字段 字段, bool 内部方向, std::vector<std::int32_t> 预置数组 = {});

    排序字段 当前排序字段() const noexcept { return m_当前排序字段; }
    bool 内部方向() const noexcept { return m_从小到大; }

    // 旧源 :217-225：对外语义（文件名/别名取反）
    bool 排序方式() const noexcept;

    std::size_t 元素数() const noexcept { return m_数组.size(); }
    std::int32_t 取成员(std::size_t 索引) const noexcept;
    const std::vector<std::int32_t>& 数组() const noexcept { return m_数组; }

    // 旧源 :1421：返回下界插入位置；数组为空返回 (size_t)-1
    std::size_t 二分查找_取插入索引(const 排序键来源& 来源, std::int32_t ID) const;
    // 旧源 :2102：从下界向后线性找确切 ID
    bool 二分查找_取存在索引(const 排序键来源& 来源, std::int32_t ID, std::size_t& 索引) const;

    // 旧源 :436
    bool 添加ID(const 排序键来源& 来源, std::int32_t ID);
    // 旧源 :394
    bool 删除ID(const 排序键来源& 来源, std::int32_t ID);
    // 旧源 :355
    std::size_t 删除ID数组(const 排序键来源& 来源, const std::vector<std::int32_t>& ID列表);

    // 旧源 :5511-5553 的三段式批量排序（与 搜索结果.Lua_按列排序 同口径）：
    //   ① 并行把字段键/平局决胜键算进数组   （旧源 值数组，:5511-5519）
    //   ② 并行按下标比较排序                 （旧源 索引数组，:5521-5541）
    //   ③ 并行按下标重排 ID                  （旧源 临时ID数组，:5546-5553）
    // 逐个 添加ID 的二分插入在整库重导时是 O(n²) 字节挪动，那条路径只留给增量插入。
    void 批量排序(const 排序键来源& 来源, std::vector<std::int32_t>& ID数组,
                  平台::线程池& 池, 平台::任务组& 组) const;

    void 清空(bool 释放内存 = true);

private:
    // 旧源二分比较的「前于」判定（两方向统一）
    bool 前于(const 排序键来源& 来源, std::int32_t 甲, std::int32_t 乙) const;
    bool 是删除标记(const 排序键来源& 来源, std::int32_t ID) const;

    std::vector<std::int32_t> m_数组;
    排序字段 m_当前排序字段 = 排序字段::文件评分;
    bool m_从小到大 = false;  // 内部方向
};

}  // namespace 迅捷搜::结果
