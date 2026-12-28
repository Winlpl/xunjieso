// 存储/文档抽取/Excel二进制文本.cpp
#include "Excel二进制文本.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "字节读取.h"

namespace 迅捷搜::存储::文档抽取 {
namespace {

constexpr std::uint16_t 记录BOF = 0x0809;
constexpr std::uint16_t 记录EOF = 0x000A;
constexpr std::uint16_t 记录BOUNDSHEET = 0x0085;
constexpr std::uint16_t 记录SST = 0x00FC;
constexpr std::uint16_t 记录CONTINUE = 0x003C;
constexpr std::uint16_t 记录FILEPASS = 0x002F;
constexpr std::uint16_t 记录FORMULA = 0x0006;
constexpr std::uint16_t 记录LABELSST = 0x00FD;
constexpr std::uint16_t 记录LABEL = 0x0204;
constexpr std::uint16_t 记录RSTRING = 0x00D6;
constexpr std::uint16_t 记录STRING = 0x0207;
constexpr std::uint16_t 记录NUMBER = 0x0203;
constexpr std::uint16_t 记录RK = 0x027E;
constexpr std::uint16_t 记录MULRK = 0x00BD;
constexpr std::uint16_t 记录BOOLERR = 0x0205;

constexpr std::size_t 共享串存储上限字节 = 8u * 1024u * 1024u;
constexpr std::size_t 单字符串上限字节 = 64u * 1024u;
constexpr std::uint32_t 共享串数量上限 = 1000000;
constexpr std::uint32_t 无效行标记 = 0xFFFFFFFFu;

double 位模式转double(std::uint64_t 位) {
    double 值 = 0.0;
    static_assert(sizeof(double) == 8, "需要 IEEE 754 64 位 double");
    std::memcpy(&值, &位, sizeof(值));
    return 值;
}

double 解码RK(std::uint32_t rk) {
    const bool 除以100 = (rk & 0x01u) != 0;
    const bool 是整数 = (rk & 0x02u) != 0;
    double 值 = 0.0;
    if (是整数) {
        const std::int32_t 有符号 = static_cast<std::int32_t>(rk & 0xFFFFFFFCu);
        值 = static_cast<double>(有符号 >> 2);
    } else {
        const std::uint64_t 位 = static_cast<std::uint64_t>(rk & 0xFFFFFFFCu) << 32;
        值 = 位模式转double(位);
    }
    if (除以100) {
        值 /= 100.0;
    }
    return 值;
}

std::string 数值转文本(double 数值) {
    文本输出 临时(64);
    临时.追加数值(数值);
    return 临时.取走文本();
}

// SST 跨 CONTINUE 分段读取器：原始字段跨段不消耗标志字节；字符数据进入新段时由调用方额外读 1 字节选项。
class SST分段读取器 {
public:
    explicit SST分段读取器(std::vector<std::string_view> 段) : m_段(std::move(段)) {}

    bool 读原始(unsigned char* 目标, std::size_t 数量) {
        while (数量 > 0) {
            if (m_段号 >= m_段.size()) {
                return false;
            }
            const std::string_view& 当前 = m_段[m_段号];
            if (m_偏 >= 当前.size()) {
                ++m_段号;
                m_偏 = 0;
                continue;
            }
            const std::size_t 可读 = 当前.size() - m_偏;
            const std::size_t 本次 = std::min(数量, 可读);
            if (目标 != nullptr) {
                std::memcpy(目标, 当前.data() + m_偏, 本次);
                目标 += 本次;
            }
            m_偏 += 本次;
            数量 -= 本次;
        }
        return true;
    }

    bool 跳过(std::size_t 数量) { return 读原始(nullptr, 数量); }

    bool 当前段已到末尾() const {
        return m_段号 >= m_段.size() || m_偏 >= m_段[m_段号].size();
    }

    bool 切换下一段() {
        if (m_段号 + 1 >= m_段.size()) {
            return false;
        }
        ++m_段号;
        m_偏 = 0;
        return true;
    }

private:
    std::vector<std::string_view> m_段;
    std::size_t m_段号 = 0;
    std::size_t m_偏 = 0;
};

bool 解析SST(const std::vector<std::string_view>& 分段, std::vector<std::string>& 共享串, const 取消函数& 取消) {
    if (分段.empty() || 分段[0].size() < 8) {
        return false;
    }
    const unsigned char* 首段 = reinterpret_cast<const unsigned char*>(分段[0].data());
    const std::uint32_t 唯一串数 = 读小端32(首段 + 4);
    if (唯一串数 > 共享串数量上限) {
        return false;
    }
    共享串.reserve(std::min<std::size_t>(唯一串数, 65536));
    SST分段读取器 读取器(分段);
    unsigned char 头[8] = {};
    if (!读取器.读原始(头, 8)) {
        return false;
    }
    std::size_t 已存字节 = 0;
    for (std::uint32_t 序号 = 0; 序号 < 唯一串数; ++序号) {
        if ((序号 & 0xFFu) == 0 && 已请求取消(取消)) {
            return false;
        }
        unsigned char 前置[3] = {};
        if (!读取器.读原始(前置, 3)) {
            return false;
        }
        const std::uint16_t 字符数 = 读小端16(前置);
        const unsigned char 标志 = 前置[2];
        std::uint16_t 富文本段数 = 0;
        std::uint32_t 扩展字节数 = 0;
        if ((标志 & 0x08u) != 0) {
            unsigned char 缓冲[2] = {};
            if (!读取器.读原始(缓冲, 2)) {
                return false;
            }
            富文本段数 = 读小端16(缓冲);
        }
        if ((标志 & 0x04u) != 0) {
            unsigned char 缓冲[4] = {};
            if (!读取器.读原始(缓冲, 4)) {
                return false;
            }
            扩展字节数 = 读小端32(缓冲);
        }
        bool 双字节 = (标志 & 0x01u) != 0;
        文本输出 临时(单字符串上限字节);
        std::uint32_t 待配对高位 = 0;
        auto 追加UTF16单元 = [&](std::uint32_t 单元) {
            if (待配对高位 != 0) {
                if (单元 >= 0xDC00 && 单元 <= 0xDFFF) {
                    const std::uint32_t 码点 = 0x10000 + ((待配对高位 - 0xD800) << 10) + (单元 - 0xDC00);
                    临时.追加码点(码点);
                    待配对高位 = 0;
                    return;
                }
                临时.追加码点(0xFFFD);
                待配对高位 = 0;
            }
            if (单元 >= 0xD800 && 单元 <= 0xDBFF) {
                待配对高位 = 单元;
            } else if (单元 >= 0xDC00 && 单元 <= 0xDFFF) {
                临时.追加码点(0xFFFD);
            } else {
                临时.追加码点(单元);
            }
        };
        for (std::uint32_t 字符 = 0; 字符 < 字符数; ++字符) {
            if (读取器.当前段已到末尾()) {
                if (!读取器.切换下一段()) {
                    return false;
                }
                unsigned char 续标志 = 0;
                if (!读取器.读原始(&续标志, 1)) {
                    return false;
                }
                双字节 = (续标志 & 0x01u) != 0;
            }
            if (双字节) {
                unsigned char 两字节[2] = {};
                if (!读取器.读原始(两字节, 2)) {
                    return false;
                }
                const std::uint32_t 单元 =
                    static_cast<std::uint32_t>(两字节[0]) | (static_cast<std::uint32_t>(两字节[1]) << 8);
                追加UTF16单元(单元);
            } else {
                unsigned char 单字节 = 0;
                if (!读取器.读原始(&单字节, 1)) {
                    return false;
                }
                临时.追加码点(单字节);
            }
        }
        if (待配对高位 != 0) {
            临时.追加码点(0xFFFD);
        }
        if (富文本段数 > 0) {
            if (!读取器.跳过(static_cast<std::size_t>(富文本段数) * 4)) {
                return false;
            }
        }
        if (扩展字节数 > 0) {
            if (!读取器.跳过(static_cast<std::size_t>(扩展字节数))) {
                return false;
            }
        }
        const std::string 值 = 临时.文本();
        if (已存字节 + 值.size() <= 共享串存储上限字节) {
            共享串.push_back(值);
            已存字节 += 值.size();
        } else {
            共享串.emplace_back();
        }
    }
    return true;
}

// 解析单元格内联的 XLUnicodeRichExtendedString / XLUnicodeString（LABEL/RSTRING）。返回 false = 格式越界。
bool 解码内联字符串(const unsigned char* 数据, std::size_t 长度, std::size_t 偏移, 文本输出& 输出) {
    if (数据 == nullptr || 偏移 > 长度 || 长度 - 偏移 < 3) {
        return false;
    }
    std::size_t 位置 = 偏移;
    const std::uint16_t 字符数 = 读小端16(数据 + 位置);
    位置 += 2;
    const unsigned char 标志 = 数据[位置++];
    if ((标志 & 0x08u) != 0) {
        if (位置 + 2 > 长度) {
            return false;
        }
        位置 += 2;
    }
    if ((标志 & 0x04u) != 0) {
        if (位置 + 4 > 长度) {
            return false;
        }
        位置 += 4;
    }
    const bool 双字节 = (标志 & 0x01u) != 0;
    const std::size_t 字节数 = static_cast<std::size_t>(字符数) * (双字节 ? 2u : 1u);
    if (字节数 > 长度 - 位置) {
        return false;
    }
    if (双字节) {
        输出.追加UTF16LE(数据 + 位置, 字节数);
    } else {
        输出.追加Latin1(数据 + 位置, 字节数);
    }
    return true;
}

struct 工作表信息 {
    std::uint32_t 偏移 = 0;
    std::string 名称;
};

class 单元格写入器 {
public:
    explicit 单元格写入器(文本输出& 输出) : m_输出(输出) {}

    void 换表() {
        if (m_上次行 != 无效行标记) {
            m_输出.追加码点('\n');
            m_上次行 = 无效行标记;
        }
    }

    void 追加(std::uint32_t 行, std::string_view 文本) {
        if (文本.empty() || m_输出.已满()) {
            return;
        }
        if (m_上次行 != 无效行标记) {
            m_输出.追加码点(行 == m_上次行 ? '\t' : '\n');
        }
        m_上次行 = 行;
        m_输出.追加UTF8(文本);
    }

private:
    文本输出& m_输出;
    std::uint32_t m_上次行 = 无效行标记;
};

bool 追加表头(文本输出& 输出, const std::string& 名称) {
    if (!输出.追加UTF8("\n[工作表]")) {
        return false;
    }
    if (!名称.empty()) {
        if (!输出.追加UTF8(":")) {
            return false;
        }
        if (!输出.追加UTF8(名称)) {
            return false;
        }
    }
    return 输出.追加UTF8("]\n");
}

}  // namespace

bool 抽取Excel二进制文本(const 复合文档& 文档, 文本输出& 输出, const 取消函数& 取消) {
    const 复合文档目录项* 工作簿项 = 文档.查找流("Workbook");
    if (工作簿项 == nullptr) {
        return false;  // Book（BIFF5 及更早）不在 v1 范围
    }
    std::string 工作簿;
    if (!文档.读取流(*工作簿项, 工作簿) || 工作簿.size() < 8) {
        return false;
    }
    const unsigned char* 数据 = reinterpret_cast<const unsigned char*>(工作簿.data());
    const std::size_t 总长 = 工作簿.size();

    std::vector<std::string> 共享串;
    std::vector<工作表信息> 工作表列表;
    bool 见过BOF = false;
    std::size_t 位置 = 0;
    while (位置 + 4 <= 总长) {
        if (已请求取消(取消)) {
            return false;
        }
        const std::uint16_t 类型 = 读小端16(数据 + 位置);
        const std::uint16_t 记录长 = 读小端16(数据 + 位置 + 2);
        const std::size_t 负载 = 位置 + 4;
        if (负载 + 记录长 > 总长) {
            return false;
        }
        if (类型 == 记录BOF) {
            if (!见过BOF) {
                if (记录长 < 4 || 读小端16(数据 + 负载) != 0x0600) {
                    return false;  // 非 BIFF8
                }
                见过BOF = true;
            }
        } else if (类型 == 记录FILEPASS) {
            return false;  // 加密工作簿
        } else if (类型 == 记录BOUNDSHEET) {
            if (记录长 >= 6) {
                工作表信息 信息;
                信息.偏移 = 读小端32(数据 + 负载);
                if (记录长 >= 8) {
                    const std::size_t 字符数 = 数据[负载 + 6];
                    const unsigned char 标志 = 数据[负载 + 7];
                    const bool 双字节 = (标志 & 0x01u) != 0;
                    const std::size_t 字节数 = 字符数 * (双字节 ? 2u : 1u);
                    if (字节数 <= 记录长 - 8) {
                        if (双字节) {
                            信息.名称 = UTF16LE转UTF8(数据 + 负载 + 8, 字节数);
                        } else {
                            文本输出 名称(1024);
                            名称.追加Latin1(数据 + 负载 + 8, 字节数);
                            信息.名称 = 名称.取走文本();
                        }
                    }
                }
                工作表列表.push_back(std::move(信息));
            }
        } else if (类型 == 记录SST) {
            std::vector<std::string_view> 分段;
            分段.emplace_back(工作簿.data() + 负载, 记录长);
            std::size_t 后续 = 负载 + 记录长;
            while (后续 + 4 <= 总长 && 读小端16(数据 + 后续) == 记录CONTINUE) {
                const std::uint16_t 续长 = 读小端16(数据 + 后续 + 2);
                if (后续 + 4 + 续长 > 总长) {
                    return false;
                }
                分段.emplace_back(工作簿.data() + 后续 + 4, 续长);
                后续 += 4 + 续长;
            }
            if (!解析SST(分段, 共享串, 取消)) {
                return false;
            }
            位置 = 后续;
            continue;
        } else if (类型 == 记录EOF) {
            位置 = 负载 + 记录长;
            break;
        }
        位置 = 负载 + 记录长;
    }
    if (!见过BOF) {
        return false;
    }

    for (const 工作表信息& 工作表 : 工作表列表) {
        if (已请求取消(取消)) {
            return false;
        }
        if (!追加表头(输出, 工作表.名称)) {
            return true;  // 输出已满，按截断成功处理
        }
        单元格写入器 写入器(输出);
        std::uint32_t 待定字符串行 = 无效行标记;
        std::size_t 当前 = 工作表.偏移;
        if (当前 + 4 > 总长) {
            continue;
        }
        while (当前 + 4 <= 总长) {
            const std::uint16_t 类型 = 读小端16(数据 + 当前);
            const std::uint16_t 记录长 = 读小端16(数据 + 当前 + 2);
            const std::size_t 负载 = 当前 + 4;
            if (负载 + 记录长 > 总长) {
                break;
            }
            if (类型 == 记录EOF) {
                break;
            }
            if (类型 == 记录LABELSST && 记录长 >= 10) {
                const std::uint32_t 行 = 读小端16(数据 + 负载);
                const std::uint32_t 索引 = 读小端32(数据 + 负载 + 6);
                if (索引 < 共享串.size()) {
                    写入器.追加(行, 共享串[索引]);
                }
            } else if ((类型 == 记录LABEL || 类型 == 记录RSTRING) && 记录长 >= 9) {
                const std::uint32_t 行 = 读小端16(数据 + 负载);
                文本输出 临时(单字符串上限字节);
                if (解码内联字符串(数据, 负载 + 记录长, 负载 + 6, 临时)) {
                    写入器.追加(行, 临时.文本());
                }
            } else if (类型 == 记录STRING && 记录长 >= 3) {
                文本输出 临时(单字符串上限字节);
                if (解码内联字符串(数据, 负载 + 记录长, 负载, 临时)) {
                    if (待定字符串行 != 无效行标记) {
                        写入器.追加(待定字符串行, 临时.文本());
                    } else {
                        写入器.追加(0, 临时.文本());
                    }
                    待定字符串行 = 无效行标记;
                }
            } else if (类型 == 记录NUMBER && 记录长 >= 14) {
                const std::uint32_t 行 = 读小端16(数据 + 负载);
                const double 数值 = 位模式转double(读小端64(数据 + 负载 + 6));
                写入器.追加(行, 数值转文本(数值));
            } else if (类型 == 记录RK && 记录长 >= 10) {
                const std::uint32_t 行 = 读小端16(数据 + 负载);
                const double 数值 = 解码RK(读小端32(数据 + 负载 + 6));
                写入器.追加(行, 数值转文本(数值));
            } else if (类型 == 记录MULRK && 记录长 >= 12) {
                const std::uint32_t 行 = 读小端16(数据 + 负载);
                const std::size_t 可放 = (记录长 - 6) / 6;  // 去掉 row + colFirst + colLast
                for (std::size_t 序 = 0; 序 < 可放; ++序) {
                    const std::size_t 项偏移 = 负载 + 4 + 序 * 6;
                    const double 数值 = 解码RK(读小端32(数据 + 项偏移 + 2));
                    写入器.追加(行, 数值转文本(数值));
                }
            } else if (类型 == 记录BOOLERR && 记录长 >= 8) {
                if (数据[负载 + 7] == 0) {
                    const std::uint32_t 行 = 读小端16(数据 + 负载);
                    写入器.追加(行, 数据[负载 + 6] != 0 ? "TRUE" : "FALSE");
                }
            } else if (类型 == 记录FORMULA && 记录长 >= 20) {
                const std::uint32_t 行 = 读小端16(数据 + 负载);
                const std::uint16_t 标记 = 读小端16(数据 + 负载 + 12);
                if (标记 == 0xFFFF) {
                    const unsigned char 结果类型 = 数据[负载 + 6];
                    if (结果类型 == 0) {
                        待定字符串行 = 行;
                    } else if (结果类型 == 1) {
                        写入器.追加(行, 数据[负载 + 8] != 0 ? "TRUE" : "FALSE");
                    }
                } else {
                    const double 数值 = 位模式转double(读小端64(数据 + 负载 + 6));
                    写入器.追加(行, 数值转文本(数值));
                }
            }
            当前 = 负载 + 记录长;
            if (输出.已满()) {
                return true;
            }
        }
        写入器.换表();
        if (输出.已满()) {
            return true;
        }
    }
    return true;
}

}  // namespace 迅捷搜::存储::文档抽取