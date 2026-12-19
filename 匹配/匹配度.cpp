// 匹配/匹配度.cpp
#include "匹配度.h"

#include <cstdint>

#include "字符匹配.h"

namespace 迅捷搜::匹配 {

std::size_t 统计UTF8字数(std::string_view 文本) noexcept {
    if (文本.empty()) {
        return 1;  // 旧源兜底
    }
    std::size_t 数量 = 0;
    std::size_t 位 = 0;
    while (位 < 文本.size()) {
        ++数量;
        const std::size_t 长 = UTF8长度(static_cast<std::uint8_t>(文本[位]));
        位 += (长 == 0 ? 1 : 长);
    }
    return 数量 == 0 ? 1 : 数量;
}

float 计算百分比(float 分子, std::size_t 分母, float 满值) noexcept {
    if (分母 == 0) {
        return 0.0f;
    }
    return 分子 * 满值 / static_cast<float>(分母);
}

}  // namespace 迅捷搜::匹配
