// 工具/校验64.h
// 旧源：算法:2078（w_校验_CRC64 的表与循环）、同步队列:409（取文件路径CRC64）
// 口径：表驱动、无初值、无异或；初值由调用方传入（旧代码一律 0）。
//      路径编号 = 对 UTF-8 路径字节算 CRC64（文本视图A 的指针/长度即 UTF-8 字节）。
#pragma once

#include "校验64表.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace 迅捷搜::工具 {

namespace 细节 {
// 表体见 校验64表.h（由 测试/tools/提取CRC64表.py 从 算法 逐项提取）。
// 旧表的 tab[1] 用常规"反射多项式现算"并不可得（曾试 0xC96C5795D7870F42 得 0xB32E4CBE03A75F6F），
// 所以这里锁定三个采样点，防止表头被误改。
static_assert(校验表[0] == 0x0000000000000000ULL, "CRC64 表[0] 必须是 0");
static_assert(校验表[1] == 0x7AD870C830358979ULL, "CRC64 表[1] 与旧表不符");
static_assert(校验表[128] == 0x95AC9329AC4BC9B5ULL, "CRC64 表[128] 与旧表不符");
static_assert(校验表[255] == 0x29B7D047EFEC8728ULL, "CRC64 表[255] 与旧表不符");
}  // namespace 细节

// 与旧 w_校验_CRC64 逐位一致：crc = 表[(crc ^ 字节) & 0xFF] ^ (crc >> 8)。
std::uint64_t 计算校验64(std::uint64_t 初值, const void* 数据, std::size_t 长度) noexcept;

// 完整路径 CRC64（UTF-8 字节口径，初值 0）。D-460 起不再用于文件编号（改用路径托管号）；保留作通用校验工具。
std::uint64_t 计算路径校验64(std::string_view UTF8路径) noexcept;

}  // namespace 迅捷搜::工具
