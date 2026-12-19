// 公共/JSON读取.cpp
#include "JSON读取.h"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>

namespace 迅捷搜::公共 {
namespace {

constexpr int 最大深度 = 64;

class 读取器 {
public:
    读取器(std::string_view 文本) : m_文本(文本) {}

    bool 解析(JSON值& 根, std::string& 错误) {
        跳过空白();
        if (!解析值(根, 0, 错误)) {
            return false;
        }
        跳过空白();
        if (m_位 != m_文本.size()) {
            错误 = "JSON 尾随多余内容";
            return false;
        }
        return true;
    }

private:
    std::string_view m_文本;
    std::size_t m_位 = 0;

    void 跳过空白() {
        while (m_位 < m_文本.size()) {
            const char 字符 = m_文本[m_位];
            if (字符 == ' ' || 字符 == '\t' || 字符 == '\n' || 字符 == '\r') {
                ++m_位;
                continue;
            }
            break;
        }
    }

    bool 解析值(JSON值& 值, int 深度, std::string& 错误) {
        if (深度 > 最大深度) {
            错误 = "JSON 嵌套过深";
            return false;
        }
        跳过空白();
        if (m_位 >= m_文本.size()) {
            错误 = "JSON 意外结束";
            return false;
        }
        const char 字符 = m_文本[m_位];
        if (字符 == '{') {
            return 解析对象(值, 深度, 错误);
        }
        if (字符 == '[') {
            return 解析数组(值, 深度, 错误);
        }
        if (字符 == '"') {
            值.类型 = JSON类型::字符串;
            return 解析字符串(值.字符串, 错误);
        }
        if (字符 == 't' || 字符 == 'f') {
            return 解析布尔(值, 错误);
        }
        if (字符 == 'n') {
            if (m_文本.substr(m_位, 4) != "null") {
                错误 = "JSON 非法字面量";
                return false;
            }
            m_位 += 4;
            值.类型 = JSON类型::空;
            return true;
        }
        return 解析数字(值, 错误);
    }

    bool 解析对象(JSON值& 值, int 深度, std::string& 错误) {
        值.类型 = JSON类型::对象;
        ++m_位;  // '{'
        跳过空白();
        if (m_位 < m_文本.size() && m_文本[m_位] == '}') {
            ++m_位;
            return true;
        }
        while (m_位 < m_文本.size()) {
            跳过空白();
            if (m_文本[m_位] != '"') {
                错误 = "JSON 对象键必须是字符串";
                return false;
            }
            std::string 键;
            if (!解析字符串(键, 错误)) {
                return false;
            }
            跳过空白();
            if (m_位 >= m_文本.size() || m_文本[m_位] != ':') {
                错误 = "JSON 对象缺少冒号";
                return false;
            }
            ++m_位;
            值.对象键.push_back(std::move(键));
            值.对象值.emplace_back();
            if (!解析值(值.对象值.back(), 深度 + 1, 错误)) {
                return false;
            }
            跳过空白();
            if (m_位 >= m_文本.size()) {
                错误 = "JSON 对象意外结束";
                return false;
            }
            if (m_文本[m_位] == ',') {
                ++m_位;
                continue;
            }
            if (m_文本[m_位] == '}') {
                ++m_位;
                return true;
            }
            错误 = "JSON 对象成员后缺少逗号或右花括号";
            return false;
        }
        错误 = "JSON 对象意外结束";
        return false;
    }

    bool 解析数组(JSON值& 值, int 深度, std::string& 错误) {
        值.类型 = JSON类型::数组;
        ++m_位;  // '['
        跳过空白();
        if (m_位 < m_文本.size() && m_文本[m_位] == ']') {
            ++m_位;
            return true;
        }
        while (m_位 < m_文本.size()) {
            值.数组.emplace_back();
            if (!解析值(值.数组.back(), 深度 + 1, 错误)) {
                return false;
            }
            跳过空白();
            if (m_位 >= m_文本.size()) {
                错误 = "JSON 数组意外结束";
                return false;
            }
            if (m_文本[m_位] == ',') {
                ++m_位;
                continue;
            }
            if (m_文本[m_位] == ']') {
                ++m_位;
                return true;
            }
            错误 = "JSON 数组元素后缺少逗号或右方括号";
            return false;
        }
        错误 = "JSON 数组意外结束";
        return false;
    }

    bool 解析字符串(std::string& 目标, std::string& 错误) {
        ++m_位;  // '"'
        目标.clear();
        while (m_位 < m_文本.size()) {
            const char 字符 = m_文本[m_位];
            if (字符 == '"') {
                ++m_位;
                return true;
            }
            if (字符 == '\\') {
                ++m_位;
                if (m_位 >= m_文本.size()) {
                    break;
                }
                const char 转义 = m_文本[m_位];
                ++m_位;
                switch (转义) {
                    case '"': 目标.push_back('"'); break;
                    case '\\': 目标.push_back('\\'); break;
                    case '/': 目标.push_back('/'); break;
                    // P2-41：原版支持大写 \R\N\T，不支持 \b/\f。
                    case 'n':
                    case 'N': 目标.push_back('\n'); break;
                    case 'r':
                    case 'R': 目标.push_back('\r'); break;
                    case 't':
                    case 'T': 目标.push_back('\t'); break;
                    case 'u': {
                        if (m_位 + 4 > m_文本.size()) {
                            错误 = "JSON \\u 转义不完整";
                            return false;
                        }
                        std::uint32_t 码点 = 0;
                        for (int 序 = 0; 序 < 4; ++序) {
                            const char 十六 = m_文本[m_位 + 序];
                            码点 <<= 4;
                            if (十六 >= '0' && 十六 <= '9') {
                                码点 |= static_cast<std::uint32_t>(十六 - '0');
                            } else if (十六 >= 'a' && 十六 <= 'f') {
                                码点 |= static_cast<std::uint32_t>(十六 - 'a' + 10);
                            } else if (十六 >= 'A' && 十六 <= 'F') {
                                码点 |= static_cast<std::uint32_t>(十六 - 'A' + 10);
                            } else {
                                错误 = "JSON \\u 转义出现非十六进制字符";
                                return false;
                            }
                        }
                        m_位 += 4;
                        // 高代理 + 低代理 合并；落单的代理不能编成 UTF-8 —— UTF-8 规范禁止代理区编码，
                        // 编出来的死字节（ED A0 80 一类）会让路径比较永远不命中且全程无错
                        if (码点 >= 0xD800u && 码点 <= 0xDBFFu) {
                            if (m_位 + 6 > m_文本.size() || m_文本[m_位] != '\\' ||
                                m_文本[m_位 + 1] != 'u') {
                                错误 = "JSON \\u 转义出现孤立高位代理";
                                return false;
                            }
                            std::uint32_t 低 = 0;
                            for (int 序 = 0; 序 < 4; ++序) {
                                const char 十六 = m_文本[m_位 + 2 + 序];
                                低 <<= 4;
                                if (十六 >= '0' && 十六 <= '9') {
                                    低 |= static_cast<std::uint32_t>(十六 - '0');
                                } else if (十六 >= 'a' && 十六 <= 'f') {
                                    低 |= static_cast<std::uint32_t>(十六 - 'a' + 10);
                                } else if (十六 >= 'A' && 十六 <= 'F') {
                                    低 |= static_cast<std::uint32_t>(十六 - 'A' + 10);
                                } else {
                                    错误 = "JSON \\u 转义出现非十六进制字符";
                                    return false;
                                }
                            }
                            if (低 < 0xDC00u || 低 > 0xDFFFu) {
                                错误 = "JSON \\u 转义：高位代理后未跟低位代理";
                                return false;
                            }
                            码点 = 0x10000u + ((码点 - 0xD800u) << 10) + (低 - 0xDC00u);
                            m_位 += 6;
                        } else if (码点 >= 0xDC00u && 码点 <= 0xDFFFu) {
                            错误 = "JSON \\u 转义出现孤立低位代理";
                            return false;
                        }
                        // 码点 → UTF-8
                        if (码点 < 0x80u) {
                            目标.push_back(static_cast<char>(码点));
                        } else if (码点 < 0x800u) {
                            目标.push_back(static_cast<char>(0xC0u | (码点 >> 6)));
                            目标.push_back(static_cast<char>(0x80u | (码点 & 0x3Fu)));
                        } else if (码点 < 0x10000u) {
                            目标.push_back(static_cast<char>(0xE0u | (码点 >> 12)));
                            目标.push_back(static_cast<char>(0x80u | ((码点 >> 6) & 0x3Fu)));
                            目标.push_back(static_cast<char>(0x80u | (码点 & 0x3Fu)));
                        } else {
                            目标.push_back(static_cast<char>(0xF0u | (码点 >> 18)));
                            目标.push_back(static_cast<char>(0x80u | ((码点 >> 12) & 0x3Fu)));
                            目标.push_back(static_cast<char>(0x80u | ((码点 >> 6) & 0x3Fu)));
                            目标.push_back(static_cast<char>(0x80u | (码点 & 0x3Fu)));
                        }
                        break;
                    }
                    default:
                        错误 = "JSON 非法转义";
                        return false;
                }
                continue;
            }
            if (static_cast<unsigned char>(字符) < 0x20u) {
                错误 = "JSON 字符串含未转义控制字符";
                return false;
            }
            目标.push_back(字符);
            ++m_位;
        }
        错误 = "JSON 字符串未闭合";
        return false;
    }

    bool 解析布尔(JSON值& 值, std::string& 错误) {
        if (m_文本.substr(m_位, 4) == "true") {
            值.类型 = JSON类型::布尔;
            值.布尔 = true;
            m_位 += 4;
            return true;
        }
        if (m_文本.substr(m_位, 5) == "false") {
            值.类型 = JSON类型::布尔;
            值.布尔 = false;
            m_位 += 5;
            return true;
        }
        错误 = "JSON 非法布尔字面量";
        return false;
    }

    bool 解析数字(JSON值& 值, std::string& 错误) {
        const std::size_t 起 = m_位;
        if (m_位 < m_文本.size() && (m_文本[m_位] == '-' || m_文本[m_位] == '+')) {
            ++m_位;
        }
        bool 有数字 = false;
        while (m_位 < m_文本.size() && std::isdigit(static_cast<unsigned char>(m_文本[m_位]))) {
            ++m_位;
            有数字 = true;
        }
        if (m_位 < m_文本.size() && m_文本[m_位] == '.') {
            ++m_位;
            while (m_位 < m_文本.size() && std::isdigit(static_cast<unsigned char>(m_文本[m_位]))) {
                ++m_位;
                有数字 = true;
            }
        }
        if (!有数字) {
            错误 = "JSON 非法数字或未知起始字符";
            return false;
        }
        if (m_位 < m_文本.size() && (m_文本[m_位] == 'e' || m_文本[m_位] == 'E')) {
            ++m_位;
            if (m_位 < m_文本.size() && (m_文本[m_位] == '-' || m_文本[m_位] == '+')) {
                ++m_位;
            }
            bool 指数有数字 = false;
            while (m_位 < m_文本.size() && std::isdigit(static_cast<unsigned char>(m_文本[m_位]))) {
                ++m_位;
                指数有数字 = true;
            }
            if (!指数有数字) {
                错误 = "JSON 数字指数部分非法";
                return false;
            }
        }
        值.类型 = JSON类型::数字;
        const std::string 文本 = std::string(m_文本.substr(起, m_位 - 起));
        值.数字 = std::strtod(文本.c_str(), nullptr);
        // 纯整数（无小数点/指数）额外保留 int64 原值：超出范围回落 double 口径
        if (文本.find_first_of(".eE") == std::string::npos) {
            std::int64_t 整数 = 0;
            const char *首 = 文本.data();
            const char *尾 = 文本.data() + 文本.size();
            const auto 结果 = std::from_chars(首, 尾, 整数);
            if (结果.ec == std::errc() && 结果.ptr == 尾) {
                值.是整数 = true;
                值.整数值 = 整数;
            }
        }
        return true;
    }
};

}  // namespace

const JSON值* JSON值::取(std::string_view 键) const {
    if (类型 != JSON类型::对象) {
        return nullptr;
    }
    // P2-41 / vpkg_json.cpp：重复键后写覆盖，取最后一个。
    for (std::size_t 序 = 对象键.size(); 序 > 0; --序) {
        if (对象键[序 - 1] == 键) {
            return &对象值[序 - 1];
        }
    }
    return nullptr;
}

std::string_view JSON值::取文本(std::string_view 键) const {
    const JSON值* 子 = 取(键);
    if (子 == nullptr || 子->类型 != JSON类型::字符串) {
        return {};
    }
    return 子->字符串;
}

bool JSON值::取布尔(std::string_view 键, bool 默认值) const {
    const JSON值* 子 = 取(键);
    if (子 == nullptr || 子->类型 != JSON类型::布尔) {
        return 默认值;
    }
    return 子->布尔;
}

namespace {

// P2-41 / vpkg_json.cpp:970-1710：容错预处理（字符串内不处理）：
// `//`、`/* */` 注释；全角 ｛｝：，；尾逗号。
std::string 容错预处理(std::string_view 文本) {
    std::string 输出;
    输出.reserve(文本.size());
    bool 字符串内 = false;
    bool 转义中 = false;
    std::size_t 位 = 0;
    while (位 < 文本.size()) {
        const char 字符 = 文本[位];
        if (字符串内) {
            输出.push_back(字符);
            if (转义中) {
                转义中 = false;
            } else if (字符 == '\\') {
                转义中 = true;
            } else if (字符 == '"') {
                字符串内 = false;
            }
            ++位;
            continue;
        }
        if (字符 == '"') {
            字符串内 = true;
            输出.push_back(字符);
            ++位;
            continue;
        }
        if (字符 == '/' && 位 + 1 < 文本.size()) {
            if (文本[位 + 1] == '/') {
                位 += 2;
                while (位 < 文本.size() && 文本[位] != '\n') ++位;
                continue;
            }
            if (文本[位 + 1] == '*') {
                位 += 2;
                while (位 + 1 < 文本.size() &&
                       !(文本[位] == '*' && 文本[位 + 1] == '/')) {
                    ++位;
                }
                位 = (位 + 1 < 文本.size()) ? 位 + 2 : 文本.size();
                continue;
            }
        }
        // 尾逗号：逗号后（跳过空白）紧跟 } 或 ] 则丢弃。
        if (字符 == ',') {
            std::size_t 看 = 位 + 1;
            while (看 < 文本.size() && (文本[看] == ' ' || 文本[看] == '\t' ||
                                         文本[看] == '\n' || 文本[看] == '\r')) {
                ++看;
            }
            if (看 < 文本.size() && (文本[看] == '}' || 文本[看] == ']')) {
                ++位;
                continue;
            }
        }
        // 全角标点（3 字节 UTF-8）：EF BD 9B/9D、EF BC 9A/8C。
        if (字符 == '\xEF' && 位 + 2 < 文本.size()) {
            const unsigned char 二 = static_cast<unsigned char>(文本[位 + 1]);
            const unsigned char 三 = static_cast<unsigned char>(文本[位 + 2]);
            if (二 == 0xBD && 三 == 0x9B) { 输出.push_back('{'); 位 += 3; continue; }
            if (二 == 0xBD && 三 == 0x9D) { 输出.push_back('}'); 位 += 3; continue; }
            if (二 == 0xBC && 三 == 0x9A) { 输出.push_back(':'); 位 += 3; continue; }
            if (二 == 0xBC && 三 == 0x8C) { 输出.push_back(','); 位 += 3; continue; }
        }
        输出.push_back(字符);
        ++位;
    }
    return 输出;
}

}  // namespace

bool 解析JSON(std::string_view 文本, JSON值& 根, std::string& 错误) {
    // UTF-8 BOM：外部从文件/资源里原样读来的 JSON 常带 EF BB BF，不跳会让解析器当成非法起始字节
    if (文本.size() >= 3 && static_cast<unsigned char>(文本[0]) == 0xEF &&
        static_cast<unsigned char>(文本[1]) == 0xBB &&
        static_cast<unsigned char>(文本[2]) == 0xBF) {
        文本.remove_prefix(3);
    }
    const std::string 预处理 = 容错预处理(文本);
    读取器 器{预处理};
    return 器.解析(根, 错误);
}

}  // namespace 迅捷搜::公共
