#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include "../算法/位图.h"

namespace 迅捷搜::存储 {

// 别名溢出表段（v2.0 文件末段，数据库:4903）
// [4B 魔数 1514322848][4B 成员数][每项 8B: ID(4B) + 别名索引(4B)]
inline constexpr std::uint32_t 别名表魔数 = 1514322848u;

struct 别名导入结果 {
    std::int64_t 消费字节 = -1;  // -1 = 结构性损坏（魔数/数量/长度）
    std::size_t 剔除数 = 0;      // 悬空表项（行已删/名字槽已回收/ID 越界）只剔除不拒载
};

// 别名溢出表：绝大多数行无别名，v2.0 起别名索引移出行外，用本表承载
// 导出按 ID 升序（确定性；旧实现走哈希枚举顺序，语义无关，见 D-034）
//
// 预筛（旧源 搜索查询:2471-2477）：「ID < 别名位图上限」才可能命中；
// 位图 1 bit/ID，未覆盖或未置位直接判无别名，不进 map 查找。
// 位图随 设置 按批扩容（2 倍或 +64），不逐条 resize。
class 别名表 {
public:
    bool 设置(std::int32_t 编号, std::int32_t 别名槽);
    bool 取(std::int32_t 编号, std::int32_t& 别名槽) const;
    bool 含(std::int32_t 编号) const;
    bool 移除(std::int32_t 编号);
    std::size_t 成员数() const noexcept;
    void 全部清空() noexcept;
    const std::map<std::int32_t, std::int32_t>& 全部条目() const noexcept { return m_表; }

    // 旧源 搜索参数.m_别名位图上限：编号 >= 上限 必然无别名
    [[nodiscard]] std::size_t 位图上限() const noexcept { return m_位图.成员数(); }

    // 空表也写段头
    void 导出(std::vector<std::uint8_t>& 输出) const;
    // 槽数 = 数据库中名字池槽位数（数量>槽数 必然损坏）；有效性谓词可为空
    别名导入结果 导入(const std::uint8_t* 数据, std::size_t 可用长度, std::size_t 槽数,
                      const std::function<bool(std::int32_t 编号, std::int32_t 别名槽)>& 有效);

    // 粗算常驻内存（只读诊断用，D-238 内存明细）：位图按容量 + map 节点按红黑树节点估。
    std::size_t 内存占用字节() const noexcept;

private:
    // 位图容量按批增长，返回 false 表示编号非法
    bool 确保覆盖(std::int32_t 编号);

    std::map<std::int32_t, std::int32_t> m_表;
    算法::位图 m_位图;  // 旧源 数据库.m_别名位图：1 bit/ID 预筛
};

}  // namespace 迅捷搜::存储
