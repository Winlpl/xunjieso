// 匹配/缩写.cpp
#include "缩写.h"

#include "字符匹配.h"

namespace 迅捷搜::匹配 {
namespace {

std::size_t 步长(std::string_view 文本, std::size_t 位) noexcept {
    if (位 >= 文本.size()) {
        return 0;
    }
    return UTF8长度(static_cast<std::uint8_t>(文本[位]));
}

int 读单元(std::string_view 文本, std::size_t 位) noexcept {
    if (位 >= 文本.size()) {
        return 0;
    }
    return static_cast<int>(static_cast<std::uint8_t>(文本[位]));
}

}  // namespace

bool 是否元音字母(int 单元) noexcept {
    return 单元 == 'a' || 单元 == 'e' || 单元 == 'i' || 单元 == 'o' || 单元 == 'u';
}

bool 是否ASCII字母数字(int 单元) noexcept {
    return (单元 >= 'a' && 单元 <= 'z') || (单元 >= 'A' && 单元 <= 'Z') ||
           (单元 >= '0' && 单元 <= '9');
}

int 到小写单元(int 单元) noexcept {
    return (单元 >= 'A' && 单元 <= 'Z') ? (单元 + 32) : 单元;
}

bool 是否词首(int 前一单元, int 当前单元, int 后一单元) noexcept {
    const bool 当前是数字 = 当前单元 >= '0' && 当前单元 <= '9';
    const bool 当前是字母 =
        (当前单元 >= 'A' && 当前单元 <= 'Z') || (当前单元 >= 'a' && 当前单元 <= 'z');
    if (!当前是字母 && !当前是数字) {
        return false;
    }
    if (前一单元 == 0) {
        return true;  // 串首
    }
    const bool 前一是数字 = 前一单元 >= '0' && 前一单元 <= '9';
    const bool 前一是字母 =
        (前一单元 >= 'A' && 前一单元 <= 'Z') || (前一单元 >= 'a' && 前一单元 <= 'z');
    if (!前一是字母 && !前一是数字) {
        return true;  // 空格 - _ . 汉字等
    }
    if (当前单元 >= 'A' && 当前单元 <= 'Z' &&
        ((前一单元 >= 'a' && 前一单元 <= 'z') || 前一是数字)) {
        return true;  // DeepSeek 的 S / Visual2022 的 2
    }
    if (当前单元 >= 'A' && 当前单元 <= 'Z' && 前一单元 >= 'A' && 前一单元 <= 'Z' &&
        后一单元 >= 'a' && 后一单元 <= 'z') {
        return true;  // HBuilder / CSVSample / HTTPServer
    }
    if (当前是数字 && !前一是数字) {
        return true;
    }
    // 音节首放宽：元音后「辅音+辅音」的辅音串开头算新词（Photo|shop 的 s、Wi|reshark 的 sh）
    if (当前单元 >= 'a' && 当前单元 <= 'z' && 后一单元 >= 'a' && 后一单元 <= 'z') {
        if (!是否元音字母(当前单元) && 是否元音字母(前一单元) && !是否元音字母(后一单元)) {
            return true;
        }
    }
    return false;
}

int 掩码位(int 单元) noexcept {
    if (单元 >= 'a' && 单元 <= 'z') {
        return 单元 - 'a';
    }
    if (单元 >= 'A' && 单元 <= 'Z') {
        return 单元 - 'A';
    }
    if (单元 >= '0' && 单元 <= '9') {
        return 26 + 单元 - '0';
    }
    return -1;
}

bool 掩码判死(词首字符掩码 掩码, int 目标单元) noexcept {
    if (掩码 == 0) {
        return false;
    }
    const int 位 = 掩码位(目标单元);
    if (位 < 0) {
        return false;
    }
    return ((掩码 >> 位) & 1u) == 0;
}

std::size_t 下一词首UTF8(std::string_view 文本, std::size_t 词首位) noexcept {
    std::size_t 位 = 词首位;
    while (true) {
        const std::size_t 长 = 步长(文本, 位);
        位 += (长 == 0 ? 1 : 长);
        const int 当前 = 读单元(文本, 位);
        if (当前 == 0) {
            return 文本.size();
        }
        const int 前 = 读单元(文本, 位 - 1);
        const int 后 = 读单元(文本, 位 + 1);
        if (是否词首(前, 当前, 后)) {
            return 位;
        }
    }
}

词首字符掩码 词首掩码UTF8(std::string_view 文本) noexcept {
    词首字符掩码 掩码 = 0;
    std::size_t 位 = 0;
    while (位 < 文本.size()) {
        const int 当前 = 读单元(文本, 位);
        const int 前 = (位 == 0) ? 0 : 读单元(文本, 位 - 1);
        const int 后 = 读单元(文本, 位 + 1);
        if (是否词首(前, 当前, 后)) {
            const int 号 = 掩码位(当前);
            if (号 >= 0) {
                掩码 |= (词首字符掩码{1} << 号);
            }
        }
        const std::size_t 长 = 步长(文本, 位);
        位 += (长 == 0 ? 1 : 长);
    }
    return 掩码;
}

std::size_t 词首续点UTF8(std::string_view 文本, std::string_view 表达式, std::size_t 词首位,
                        std::size_t 模位, bool 区分大小写, 词首字符掩码 掩码) noexcept {
    const int 目标单元 = 读单元(表达式, 模位);
    if (!是否ASCII字母数字(目标单元)) {
        return 下一词首UTF8(文本, 词首位);  // 星号/问号/结束符/汉字：轮不到字面比较消费
    }
    if (掩码判死(掩码, 目标单元)) {
        return 0;
    }
    const int 目标小写 = 到小写单元(目标单元);
    std::size_t 位 = 词首位;
    while (true) {
        const std::size_t 长 = 步长(文本, 位);
        位 += (长 == 0 ? 1 : 长);
        const int 当前 = 读单元(文本, 位);
        if (当前 == 0) {
            return 0;
        }
        const int 前 = 读单元(文本, 位 - 1);
        const int 后 = 读单元(文本, 位 + 1);
        if (是否词首(前, 当前, 后)) {
            if (当前 == 目标单元) {
                return 位;
            }
            if (!区分大小写 && 到小写单元(当前) == 目标小写) {
                return 位;
            }
        }
    }
}

}  // namespace 迅捷搜::匹配
