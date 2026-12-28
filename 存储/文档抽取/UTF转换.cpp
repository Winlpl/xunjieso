// 存储/文档抽取/UTF转换.cpp
#include "UTF转换.h"

#include <charconv>
#include <cmath>
#include <limits>

namespace 迅捷搜::存储::文档抽取 {
namespace {

// Windows-1252 在 0x80-0x9F 区间与 Latin-1 的差异；0 表示该字节未定义，按 U+FFFD 处理。
constexpr std::uint16_t CP1252高位表[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017D, 0,
    0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178,
};

std::size_t UTF8编码长度(std::uint32_t 码点) {
    if (码点 <= 0x7F) {
        return 1;
    }
    if (码点 <= 0x7FF) {
        return 2;
    }
    if (码点 <= 0xFFFF) {
        return 3;
    }
    return 4;
}

void 写入UTF8编码(std::string& 输出, std::uint32_t 码点) {
    if (码点 <= 0x7F) {
        输出.push_back(static_cast<char>(码点));
    } else if (码点 <= 0x7FF) {
        输出.push_back(static_cast<char>(0xC0 | (码点 >> 6)));
        输出.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
    } else if (码点 <= 0xFFFF) {
        输出.push_back(static_cast<char>(0xE0 | (码点 >> 12)));
        输出.push_back(static_cast<char>(0x80 | ((码点 >> 6) & 0x3F)));
        输出.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
    } else {
        输出.push_back(static_cast<char>(0xF0 | (码点 >> 18)));
        输出.push_back(static_cast<char>(0x80 | ((码点 >> 12) & 0x3F)));
        输出.push_back(static_cast<char>(0x80 | ((码点 >> 6) & 0x3F)));
        输出.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
    }
}

bool 是有效码点(std::uint32_t 码点) {
    if (码点 > 0x10FFFF) {
        return false;
    }
    return !(码点 >= 0xD800 && 码点 <= 0xDFFF);
}

std::size_t 安全UTF8截断长度(std::string_view 文本, std::size_t 允许长度) {
    if (允许长度 >= 文本.size()) {
        return 文本.size();
    }
    if (允许长度 == 0) {
        return 0;
    }
    std::size_t 起始 = 允许长度 - 1;
    while (起始 > 0 && (static_cast<unsigned char>(文本[起始]) & 0xC0) == 0x80) {
        --起始;
    }
    const unsigned char 首字节 = static_cast<unsigned char>(文本[起始]);
    std::size_t 需要 = 1;
    if ((首字节 & 0xE0) == 0xC0) {
        需要 = 2;
    } else if ((首字节 & 0xF0) == 0xE0) {
        需要 = 3;
    } else if ((首字节 & 0xF8) == 0xF0) {
        需要 = 4;
    }
    if (起始 + 需要 > 允许长度) {
        return 起始;
    }
    return 允许长度;
}

}  // namespace

文本输出::文本输出(std::size_t 上限字节) : m_上限(上限字节) {}

bool 文本输出::检查还能追加(std::size_t 字节数) {
    if (m_已满) {
        return false;
    }
    if (m_文本.size() + 字节数 > m_上限) {
        m_已满 = true;
        return false;
    }
    return true;
}

bool 文本输出::追加码点内部(std::uint32_t 码点, bool 允许截断) {
    if (!是有效码点(码点)) {
        码点 = 0xFFFD;
    }
    const std::size_t 需要 = UTF8编码长度(码点);
    if (m_已满) {
        return false;
    }
    if (m_文本.size() + 需要 > m_上限) {
        m_已满 = true;
        if (!允许截断) {
            return false;
        }
        // 尽量放入能放下的替代字符，保持输出合法 UTF-8。
        if (m_文本.size() < m_上限) {
            写入UTF8编码(m_文本, 0xFFFD);
        }
        return false;
    }
    写入UTF8编码(m_文本, 码点);
    return true;
}

bool 文本输出::追加码点(std::uint32_t 码点) {
    return 追加码点内部(码点, true);
}

bool 文本输出::追加UTF8(std::string_view 文本) {
    if (文本.empty() || m_已满) {
        return 文本.empty();
    }
    if (m_文本.size() + 文本.size() <= m_上限) {
        m_文本.append(文本);
        return true;
    }
    const std::size_t 允许总长 = m_上限 - m_文本.size();
    const std::size_t 实际采纳 = 安全UTF8截断长度(文本, 允许总长);
    m_文本.append(文本.substr(0, 实际采纳));
    m_已满 = true;
    return false;
}

bool 文本输出::追加Latin1(const unsigned char* 数据, std::size_t 长度) {
    if (数据 == nullptr) {
        return 长度 == 0;
    }
    for (std::size_t 索引 = 0; 索引 < 长度; ++索引) {
        if (!追加码点(数据[索引])) {
            return false;
        }
    }
    return true;
}

bool 文本输出::追加CP1252(const unsigned char* 数据, std::size_t 长度) {
    if (数据 == nullptr) {
        return 长度 == 0;
    }
    for (std::size_t 索引 = 0; 索引 < 长度; ++索引) {
        const unsigned char 字节 = 数据[索引];
        std::uint32_t 码点 = 字节;
        if (字节 >= 0x80 && 字节 <= 0x9F) {
            const std::uint16_t 映射 = CP1252高位表[字节 - 0x80];
            码点 = (映射 == 0) ? 0xFFFD : 映射;
        }
        if (!追加码点(码点)) {
            return false;
        }
    }
    return true;
}

bool 文本输出::追加UTF16LE(const unsigned char* 数据, std::size_t 字节数) {
    if (数据 == nullptr) {
        return 字节数 == 0;
    }
    std::size_t 偏移 = 0;
    bool 全成功 = true;
    while (偏移 + 1 < 字节数) {
        const std::uint32_t 单元 =
            static_cast<std::uint32_t>(数据[偏移]) | (static_cast<std::uint32_t>(数据[偏移 + 1]) << 8);
        偏移 += 2;
        std::uint32_t 码点 = 单元;
        if (单元 >= 0xD800 && 单元 <= 0xDBFF) {
            if (偏移 + 1 < 字节数) {
                const std::uint32_t 低位 =
                    static_cast<std::uint32_t>(数据[偏移]) | (static_cast<std::uint32_t>(数据[偏移 + 1]) << 8);
                if (低位 >= 0xDC00 && 低位 <= 0xDFFF) {
                    码点 = 0x10000 + ((单元 - 0xD800) << 10) + (低位 - 0xDC00);
                    偏移 += 2;
                } else {
                    码点 = 0xFFFD;
                }
            } else {
                码点 = 0xFFFD;
            }
        } else if (单元 >= 0xDC00 && 单元 <= 0xDFFF) {
            码点 = 0xFFFD;
        }
        if (!追加码点(码点)) {
            全成功 = false;
            break;
        }
    }
    return 全成功 && (偏移 == 字节数);
}

bool 文本输出::追加UTF16BE(const unsigned char* 数据, std::size_t 字节数) {
    if (数据 == nullptr) {
        return 字节数 == 0;
    }
    std::size_t 偏移 = 0;
    bool 全成功 = true;
    while (偏移 + 1 < 字节数) {
        const std::uint32_t 单元 =
            (static_cast<std::uint32_t>(数据[偏移]) << 8) | static_cast<std::uint32_t>(数据[偏移 + 1]);
        偏移 += 2;
        std::uint32_t 码点 = 单元;
        if (单元 >= 0xD800 && 单元 <= 0xDBFF) {
            if (偏移 + 1 < 字节数) {
                const std::uint32_t 低位 =
                    (static_cast<std::uint32_t>(数据[偏移]) << 8) | static_cast<std::uint32_t>(数据[偏移 + 1]);
                if (低位 >= 0xDC00 && 低位 <= 0xDFFF) {
                    码点 = 0x10000 + ((单元 - 0xD800) << 10) + (低位 - 0xDC00);
                    偏移 += 2;
                } else {
                    码点 = 0xFFFD;
                }
            } else {
                码点 = 0xFFFD;
            }
        } else if (单元 >= 0xDC00 && 单元 <= 0xDFFF) {
            码点 = 0xFFFD;
        }
        if (!追加码点(码点)) {
            全成功 = false;
            break;
        }
    }
    return 全成功 && (偏移 == 字节数);
}

bool 文本输出::追加数值(double 数值) {
    if (!std::isfinite(数值)) {
        return true;
    }
    // 整数值优先输出整数形式，避免 1.0E+06 这类写法影响检索体验。
    if (数值 == std::floor(数值) && std::fabs(数值) < 1e15) {
        char 缓冲[32];
        const auto 结果 = std::to_chars(缓冲, 缓冲 + sizeof(缓冲), static_cast<long long>(数值));
        if (结果.ec == std::errc()) {
            return 追加UTF8(std::string_view(缓冲, static_cast<std::size_t>(结果.ptr - 缓冲)));
        }
    }
    char 缓冲[64];
    const auto 结果 = std::to_chars(缓冲, 缓冲 + sizeof(缓冲), 数值);
    if (结果.ec != std::errc()) {
        return true;
    }
    return 追加UTF8(std::string_view(缓冲, static_cast<std::size_t>(结果.ptr - 缓冲)));
}

std::string ASCII小写(std::string_view 文本) {
    std::string 结果;
    结果.reserve(文本.size());
    for (const char 字符 : 文本) {
        if (字符 >= 'A' && 字符 <= 'Z') {
            结果.push_back(static_cast<char>(字符 - 'A' + 'a'));
        } else {
            结果.push_back(字符);
        }
    }
    return 结果;
}

std::string UTF16LE转UTF8(const unsigned char* 数据, std::size_t 字节数) {
    if (数据 == nullptr) {
        return {};
    }
    std::string 结果;
    std::size_t 偏移 = 0;
    while (偏移 + 1 < 字节数) {
        const std::uint32_t 单元 =
            static_cast<std::uint32_t>(数据[偏移]) | (static_cast<std::uint32_t>(数据[偏移 + 1]) << 8);
        偏移 += 2;
        if (单元 == 0) {
            break;
        }
        std::uint32_t 码点 = 单元;
        if (单元 >= 0xD800 && 单元 <= 0xDBFF) {
            if (偏移 + 1 < 字节数) {
                const std::uint32_t 低位 =
                    static_cast<std::uint32_t>(数据[偏移]) | (static_cast<std::uint32_t>(数据[偏移 + 1]) << 8);
                if (低位 >= 0xDC00 && 低位 <= 0xDFFF) {
                    码点 = 0x10000 + ((单元 - 0xD800) << 10) + (低位 - 0xDC00);
                    偏移 += 2;
                } else {
                    码点 = 0xFFFD;
                }
            } else {
                码点 = 0xFFFD;
            }
        } else if (单元 >= 0xDC00 && 单元 <= 0xDFFF) {
            码点 = 0xFFFD;
        }
        写入UTF8编码(结果, 码点);
        if (结果.size() > 1024) {
            break;
        }
    }
    return 结果;
}

}  // namespace 迅捷搜::存储::文档抽取