// 工具/文本编码.cpp
// 旧源：API:23-62（宽窄转换调用点）；严格校验为新增加固（决策 D-029）。
#include "文本编码.h"

namespace 迅捷搜::工具 {

bool 是合法UTF8(std::string_view 文本) noexcept {
    const unsigned char* 字节 = reinterpret_cast<const unsigned char*>(文本.data());
    const std::size_t 长度 = 文本.size();
    std::size_t 位置 = 0;
    while (位置 < 长度) {
        const unsigned char 首 = 字节[位置];
        if (首 < 0x80U) {
            ++位置;
            continue;
        }
        if (首 >= 0xC2U && 首 <= 0xDFU) {  // 0xC0/0xC1 是 overlong，拒绝
            if (位置 + 1 >= 长度 || (字节[位置 + 1] & 0xC0U) != 0x80U) {
                return false;
            }
            位置 += 2;
            continue;
        }
        if (首 >= 0xE0U && 首 <= 0xEFU) {
            if (位置 + 2 >= 长度) {
                return false;
            }
            const unsigned char 一 = 字节[位置 + 1];
            const unsigned char 二 = 字节[位置 + 2];
            if ((一 & 0xC0U) != 0x80U || (二 & 0xC0U) != 0x80U) {
                return false;
            }
            if (首 == 0xE0U && 一 < 0xA0U) {
                return false;  // overlong
            }
            if (首 == 0xEDU && 一 >= 0xA0U) {
                return false;  // UTF-16 代理区 D800-DFFF
            }
            位置 += 3;
            continue;
        }
        if (首 >= 0xF0U && 首 <= 0xF4U) {
            if (位置 + 3 >= 长度) {
                return false;
            }
            const unsigned char 一 = 字节[位置 + 1];
            const unsigned char 二 = 字节[位置 + 2];
            const unsigned char 三 = 字节[位置 + 3];
            if ((一 & 0xC0U) != 0x80U || (二 & 0xC0U) != 0x80U || (三 & 0xC0U) != 0x80U) {
                return false;
            }
            if (首 == 0xF0U && 一 < 0x90U) {
                return false;  // overlong
            }
            if (首 == 0xF4U && 一 >= 0x90U) {
                return false;  // > U+10FFFF
            }
            位置 += 4;
            continue;
        }
        return false;  // 0xF5-0xFF 与孤立续字节
    }
    return true;
}

std::size_t UTF8字符数(std::string_view 文本) noexcept {
    std::size_t 数量 = 0;
    for (const char 字符 : 文本) {
        if ((static_cast<unsigned char>(字符) & 0xC0U) != 0x80U) {
            ++数量;
        }
    }
    return 数量;
}

bool UTF16转UTF8(std::wstring_view 源, std::string& 目标, 平台::编码转换& 转换器) {
    目标.clear();
    if (源.empty()) {
        return true;
    }
    const std::size_t 字节数 = 转换器.宽转窄(源.data(), 源.size(), 目标);
    if (目标.size() > 字节数) {
        目标.resize(字节数);  // PAL 约定目标以 '\0' 收尾，这里裁掉
    }
    return 字节数 > 0;
}

bool UTF8转UTF16(std::string_view 源, std::wstring& 目标, 平台::编码转换& 转换器) {
    目标.clear();
    if (源.empty()) {
        return true;
    }
    const std::size_t 字符数 = 转换器.窄转宽(源, 目标);
    if (目标.size() > 字符数) {
        目标.resize(字符数);
    }
    return 字符数 > 0;
}

}  // namespace 迅捷搜::工具
