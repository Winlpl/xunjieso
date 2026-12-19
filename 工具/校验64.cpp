// 工具/校验64.cpp
// 旧源：算法:2150-2160（crc = crc64_tab[(uint8_t)crc ^ byte] ^ (crc >> 8)）
#include "校验64.h"

namespace 迅捷搜::工具 {

std::uint64_t 计算校验64(std::uint64_t 初值, const void* 数据, std::size_t 长度) noexcept {
    if (数据 == nullptr || 长度 == 0) {
        return 初值;
    }
    const std::uint8_t* 字节 = static_cast<const std::uint8_t*>(数据);
    std::uint64_t 值 = 初值;
    for (std::size_t 序号 = 0; 序号 < 长度; ++序号) {
        值 = 细节::校验表[(值 ^ 字节[序号]) & 0xFFULL] ^ (值 >> 8);
    }
    return 值;
}

std::uint64_t 计算路径校验64(std::string_view UTF8路径) noexcept {
    return 计算校验64(0, UTF8路径.data(), UTF8路径.size());
}

}  // namespace 迅捷搜::工具
