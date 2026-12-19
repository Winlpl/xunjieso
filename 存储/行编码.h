// 存储/行编码.h
// 旧源：数据库:11600-11780（写出数据：每行 1B 掩码头 + [大小在位时 1B 值字节数] + 字段数据）
//        数据库:11835-11930（加载数据：掩码头 bit7=NULL 行哨兵，bits0-6=可选字段稀疏掩码）
//        数据库:11733-11764（索引/父索引(整数型) 与 文件编号(长整数型) 皆 zigzag 差分 varint）
//        数据库:11700-11716（时间字段 1B 标记(bit7=符号, 低7位=字节数) + 差分绝对值低 N 字节）
//
// 语义约束：
//   - 差分参照 = 上一行还原值，跨行累积，**NULL 行不更新**（写读两端一致）；
//   - 必建 4 字段（文件名索引/文件类型/父索引/文件编号）恒在位，bits0-6 只描述字段表索引 4 起的可选字段；
//   - 文件大小在位时，其值字节数 N(1~6) 紧跟在掩码头之后写出，再写其余字段。
#pragma once

#include "../工具/变长整数.h"
#include "字段表.h"

#include <cstddef>
#include <cstdint>
#include <vector>
#include <array>

namespace 迅捷搜::存储 {

// 可选字段最多 7 个（掩码头 bits0-6）。
inline constexpr std::size_t 最大可选字段 = 7;

// 行数据 = 行宽字节，字段按字段表偏移摆放。
class 行编码器 {
public:
    explicit 行编码器(const 字段表& 表);

    bool 有效() const { return m_有效; }

    // 空行 = true → 只写 1B 0x80，参照不更新。
    // 可选在位掩码 bit k → 字段表索引 (4 + k) 在位（超出可选字段数的位被忽略）。
    bool 写行(std::vector<std::uint8_t>& 出, const std::uint8_t* 行, std::uint8_t 可选在位掩码, bool 空行);

    // v2.4 掩码列格式：掩码已由独立 RLE 流提供，行载荷不再写 1B 掩码头。
    // 空行不写任何字节（消费 0）；参照不更新。
    bool 写行载荷(std::vector<std::uint8_t>& 出, const std::uint8_t* 行, std::uint8_t 可选在位掩码, bool 空行);

    // v2.4 评分字典：最多 255 项，码 1..255；码 0 = 转义 + 原始 2B 值。
    // 不设置或空字典时评分按原始 2B 写出（仅供单元测试的旧写法）。
    void 设置评分字典(const std::vector<std::uint16_t>& 字典);

    void 重置();

private:
    bool 写时间差分(std::vector<std::uint8_t>& 出, std::int64_t 当前, std::int64_t& 参照);
    bool 写大小(std::vector<std::uint8_t>& 出, const std::uint8_t* 行, std::uint32_t 偏移);

    const 字段表& m_表;
    bool m_有效 = false;
    std::uint32_t m_文件名偏移 = 0;
    std::uint32_t m_父偏移 = 0;
    std::uint32_t m_编号偏移 = 0;
    std::uint32_t m_大小偏移 = 0;
    std::uint32_t m_修改偏移 = 0;
    std::uint32_t m_创建偏移 = 0;
    std::uint32_t m_访问偏移 = 0;
    std::uint32_t m_大小字段索引 = 0;
    bool m_有大小 = false;
    std::uint32_t m_评分偏移 = 0;
    std::uint32_t m_评分长度 = 0;
    bool m_有评分字典 = false;
    std::array<std::uint8_t, 65536> m_评分码{};
    std::int64_t m_参照文件名 = 0;
    std::int64_t m_参照父 = 0;
    std::int64_t m_参照编号 = 0;
    std::int64_t m_参照修改 = 0;
    std::int64_t m_参照创建 = 0;
    std::int64_t m_参照访问 = 0;
};

class 行解码器 {
public:
    explicit 行解码器(const 字段表& 表);

    bool 有效() const { return m_有效; }

    // 读一行到 行（行宽字节，调用方清零或由本函数整体写满）。
    // 空行 → 空行 = true，行内容清零，参照不更新。
    bool 读行(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::uint8_t* 行,
              std::uint8_t& 可选在位掩码, bool& 空行);

    // v2.4 掩码列格式：掩码由调用方从 RLE 流解出，载荷首字节不再是掩码。
    // 空行（掩码 bit7=1）消费 0 字节并清零行；非空掩码 bit7 必须为 0。
    bool 读行载荷(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::uint8_t* 行,
                  std::uint8_t 可选在位掩码, bool 空行);

    // v2.4 评分字典；字典为空时评分按原始 2B 读。
    void 设置评分字典(const std::vector<std::uint16_t>& 字典);

    void 重置();

private:
    // 解码类型在构造时按字段名解析一次；读行只按数组顺序走，不再逐行比较字段名。
    enum class 解码类型 : std::uint8_t {
        文件名差分,
        父索引差分,
        文件编号差分,
        修改时间差分,
        创建时间差分,
        访问时间差分,
        原样,
        文件大小,  // 已在掩码头之后单独读取，循环里只跳过
        文件评分字典,
    };

    struct 解码项 {
        解码类型 类型 = 解码类型::原样;
        std::uint32_t 偏移 = 0;
        std::uint32_t 长度 = 0;
        std::uint8_t 掩码位 = 0;  // 0 = 必建字段；非 0 = 可选字段在位掩码位
    };

    bool 读时间差分(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::int64_t& 参照,
                    std::int64_t& 还原);
    bool 读大小(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::uint8_t* 行);
    std::int64_t& 取差分参照(解码类型 类型) noexcept;

    std::vector<解码项> m_解码项;
    std::uint32_t m_行宽 = 0;
    bool m_有效 = false;
    std::uint32_t m_大小偏移 = 0;
    std::uint32_t m_大小长度 = 0;
    std::uint32_t m_大小字段索引 = 0;
    bool m_有大小 = false;
    bool m_有评分字典 = false;
    std::vector<std::uint16_t> m_评分字典;
    std::int64_t m_参照文件名 = 0;
    std::int64_t m_参照父 = 0;
    std::int64_t m_参照编号 = 0;
    std::int64_t m_参照修改 = 0;
    std::int64_t m_参照创建 = 0;
    std::int64_t m_参照访问 = 0;
};

// 行内字段读写（小端有符号，长度 1~8）。
std::int64_t 读行字段(const std::uint8_t* 行, std::uint32_t 偏移, std::uint32_t 长度) noexcept;
void 写行字段(std::uint8_t* 行, std::uint32_t 偏移, std::uint32_t 长度, std::int64_t 值) noexcept;

}  // namespace 迅捷搜::存储
