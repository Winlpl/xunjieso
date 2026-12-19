// 索引/根ID表.h
// 旧源：数据库:4817-4900（数据库_导出根ID表 / 数据库_导入根ID表）、370（m_根ID数组）、2197-2239（文件编号_排序 重建）
//
// 根 ID 表 = 父索引 == -1 的行（各盘符根，仅几十项），供"完整路径 → 文件 ID"自顶向下定位入口。
// 落盘（v2.4，段标记 XJGR）：[4B 魔数 1514621856][4B 成员数][8B 负载长][差分 zigzag LEB128 × n]，空表也写 16B 段头。
#pragma once

#include "../存储/数据库内存.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace 迅捷搜::索引 {

inline constexpr std::uint32_t 根ID表落盘魔数 = 1514621856;  // 0x5A474BA0（段名 XJGR）

class 根ID表 {
public:
    void 加入(std::int32_t ID);
    bool 移除(std::int32_t ID);  // 找不到直接成功（幂等）
    bool 含(std::int32_t ID) const;

    std::size_t 成员数() const noexcept { return m_数组.size(); }
    std::int32_t 取成员(std::size_t 索引) const;
    const std::vector<std::int32_t>& 数组() const noexcept { return m_数组; }
    void 清空() { m_数组.clear(); }
    // 粗算常驻内存（只读诊断用，D-238 内存明细）：按容量计。
    std::size_t 内存占用字节() const noexcept {
        return sizeof(*this) + m_数组.capacity() * sizeof(std::int32_t);
    }

    // 全量重建：有效行且父索引 == -1 收进表（-2 待定/脏值不收）
    void 重建(const 存储::数据库内存& 内存);

    bool 导出根ID表(std::vector<std::uint8_t>& 输出) const;
    // 返回消费字节；-1 = 结构性失败（偏移不可前移）；负数 = 表项校验失败（绝对值 = 可前移字节数）
    std::ptrdiff_t 导入根ID表(const std::uint8_t* 数据, std::size_t 可用长度,
                              const 存储::数据库内存& 内存);

private:
    std::vector<std::int32_t> m_数组;
};

}  // namespace 迅捷搜::索引
