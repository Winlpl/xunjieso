// 工具/变长整数.cpp
// 旧源：数据库:11418-11463（写出差分varint 的逐字节语义）
#include "变长整数.h"

namespace 迅捷搜::工具 {

void 追加差分变长整数(std::vector<std::uint8_t>& 输出, std::int64_t 差分) {
    // 工作变量必须无符号：有符号右移会符号填充，导致续位判断永不成立（旧实现踩过，写出 11 字节坏流）
    std::uint64_t 工作 = 之字编码(差分);
    while (工作 >= 0x80ULL) {
        输出.push_back(static_cast<std::uint8_t>((工作 & 0x7FULL) | 0x80ULL));
        工作 >>= 7;
    }
    输出.push_back(static_cast<std::uint8_t>(工作));
}

void 追加无符号变长整数(std::vector<std::uint8_t>& 输出, std::uint64_t 值) {
    while (值 >= 0x80ULL) {
        输出.push_back(static_cast<std::uint8_t>((值 & 0x7FULL) | 0x80ULL));
        值 >>= 7;
    }
    输出.push_back(static_cast<std::uint8_t>(值));
}

bool 读取无符号变长整数(const std::uint8_t* 数据, std::size_t 可用长度,
                        std::uint64_t& 值, std::size_t& 消费字节) noexcept {
    值 = 0;
    消费字节 = 0;
    if (数据 == nullptr) {
        return false;
    }
    for (std::size_t 序号 = 0; 序号 < 10; ++序号) {
        if (序号 >= 可用长度) {
            return false;  // 截断
        }
        const std::uint8_t 字节 = 数据[序号];
        if (序号 == 9) {
            // P2-41 / 数据库:12046-12090：第 10 字节不校验位 1-6（自然溢出），只查续位。
            if ((字节 & 0x80U) != 0) {
                return false;
            }
            值 |= static_cast<std::uint64_t>(字节 & 0x01ULL) << 63;
        } else {
            值 |= static_cast<std::uint64_t>(字节 & 0x7FULL) << (7 * 序号);
        }
        if ((字节 & 0x80U) == 0) {
            消费字节 = 序号 + 1;
            return true;
        }
    }
    return false;
}

bool 读取差分变长整数(const std::uint8_t* 数据, std::size_t 可用长度,
                      std::int64_t 参照, std::int64_t& 还原值,
                      std::size_t& 消费字节) noexcept {
    std::uint64_t 无符号值 = 0;
    if (!读取无符号变长整数(数据, 可用长度, 无符号值, 消费字节)) {
        还原值 = 参照;
        return false;
    }
    还原值 = 参照 + 之字解码(无符号值);
    return true;
}

}  // namespace 迅捷搜::工具
