// 工具/变长整数.h
// 旧源：数据库:11418（写出差分varint）、数据库:11466（行数据字段编码说明）
// 语义：zigzag 后按 LEB128 写；差分参照在 NULL 行不更新（写读两端一致）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace 迅捷搜::工具 {

// zigzag：非负 = 2n；负 = -2n-1（算术式，纯加减，不依赖移位的符号语义）。
// 用 (v+1) 取反再乘 2 加 1，保证 INT64_MIN 不溢出。
constexpr std::uint64_t 之字编码(std::int64_t 有符号值) noexcept {
    if (有符号值 < 0) {
        return static_cast<std::uint64_t>(-(有符号值 + 1)) * 2ULL + 1ULL;
    }
    return static_cast<std::uint64_t>(有符号值) * 2ULL;
}

// 逆变换：(u >> 1) 再按最低位取负号。
constexpr std::int64_t 之字解码(std::uint64_t 无符号值) noexcept {
    const std::int64_t 符号 = -static_cast<std::int64_t>(无符号值 & 1ULL);
    return static_cast<std::int64_t>(无符号值 >> 1) ^ 符号;
}

// 追加一个差分值（zigzag + LEB128）。字节序列与旧实现逐字节相同。
// 64 位 zigzag 最多 10 字节。
void 追加差分变长整数(std::vector<std::uint8_t>& 输出, std::int64_t 差分);

// 追加一个无符号值（纯 LEB128，不做 zigzag），供掩码运行长度等非差分场景使用。
void 追加无符号变长整数(std::vector<std::uint8_t>& 输出, std::uint64_t 值);

// 读取无符号 LEB128（不含 zigzag），供时间差分等非 zigzag 场景复用。
// 返回 false = 数据截断或超长（>10 字节，或第 10 字节超过 1 位有效值）。
bool 读取无符号变长整数(const std::uint8_t* 数据, std::size_t 可用长度,
                        std::uint64_t& 值, std::size_t& 消费字节) noexcept;

// 读取一个差分值并与参照相加得到还原值。
// 参照传上一行的还原值；NULL 行调用方必须**不更新**参照（旧实现写读两端一致）。
bool 读取差分变长整数(const std::uint8_t* 数据, std::size_t 可用长度,
                      std::int64_t 参照, std::int64_t& 还原值,
                      std::size_t& 消费字节) noexcept;

}  // namespace 迅捷搜::工具
