// 存储/文档抽取/Word二进制文本.cpp
#include "Word二进制文本.h"

#include <vector>

#include "字节读取.h"

namespace 迅捷搜::存储::文档抽取 {
namespace {

constexpr std::uint16_t Word标识 = 0xA5EC;
constexpr std::uint16_t 最低Fib版本 = 0x00C1;  // Word 97（nFib=193）

// 处理 Word 正文控制字符：域代码（0x13/0x14/0x15）只输出域结果；表格/段落控制符映射为制表/换行。
class Word文本处理器 {
public:
    explicit Word文本处理器(文本输出& 输出) : m_输出(输出) {}

    bool 处理码点(std::uint32_t 码点) {
        if (码点 == 0x13) {
            if (m_域栈.size() < 64) {
                m_域栈.push_back(true);
            }
            return !m_输出.已满();
        }
        if (码点 == 0x14) {
            if (!m_域栈.empty()) {
                m_域栈.back() = false;
            }
            return !m_输出.已满();
        }
        if (码点 == 0x15) {
            if (!m_域栈.empty()) {
                m_域栈.pop_back();
            }
            return !m_输出.已满();
        }
        if (!m_域栈.empty() && m_域栈.back()) {
            return !m_输出.已满();  // 域指令段不输出
        }
        switch (码点) {
            case 0x0D:
            case 0x0B:
            case 0x0C:
            case 0x0A:
            case 0x0E:
                return m_输出.追加码点('\n');
            case 0x07:
            case 0x09:
                return m_输出.追加码点('\t');
            case 0x1E:
                return m_输出.追加码点('-');
            case 0:
            case 0x1F:
                return !m_输出.已满();
            default:
                break;
        }
        if (码点 < 0x20) {
            return !m_输出.已满();  // 其余控制字符/对象锚点跳过
        }
        return m_输出.追加码点(码点);
    }

private:
    文本输出& m_输出;
    std::vector<bool> m_域栈;
};

}  // namespace

bool 抽取Word二进制文本(const 复合文档& 文档, 文本输出& 输出, const 取消函数& 取消) {
    const 复合文档目录项* 主文档项 = 文档.查找流("WordDocument");
    if (主文档项 == nullptr) {
        return false;
    }
    std::string 主文档;
    if (!文档.读取流(*主文档项, 主文档) || 主文档.size() < 0x20) {
        return false;
    }
    const unsigned char* 主数据 = reinterpret_cast<const unsigned char*>(主文档.data());
    if (读小端16(主数据 + 0x00) != Word标识) {
        return false;
    }
    const std::uint16_t nFib = 读小端16(主数据 + 0x02);
    if (nFib < 最低Fib版本) {
        return false;  // Word 6.0 / 95 旧格式不在 v1 范围
    }
    const std::uint16_t 标志 = 读小端16(主数据 + 0x0A);
    if ((标志 & 0x0100u) != 0) {
        return false;  // fEncrypted：加密文档不抽取
    }
    const bool 使用一表流 = (标志 & 0x0200u) != 0;

    // 解析 FIB 变长区域，定位 fcClx / lcbClx。
    std::size_t 偏移 = 0x20;
    if (偏移 + 2 > 主文档.size()) {
        return false;
    }
    const std::uint16_t csw = 读小端16(主数据 + 偏移);
    偏移 += 2;
    if (偏移 + static_cast<std::size_t>(csw) * 2 + 2 > 主文档.size()) {
        return false;
    }
    偏移 += static_cast<std::size_t>(csw) * 2;
    const std::uint16_t cslw = 读小端16(主数据 + 偏移);
    偏移 += 2;
    if (偏移 + static_cast<std::size_t>(cslw) * 4 + 2 > 主文档.size() || cslw < 4) {
        return false;
    }
    偏移 += static_cast<std::size_t>(cslw) * 4;
    const std::uint16_t cbRgFcLcb = 读小端16(主数据 + 偏移);
    偏移 += 2;
    if (cbRgFcLcb <= 33) {
        return false;
    }
    const std::size_t 所需对表字节 = static_cast<std::size_t>(cbRgFcLcb) * 8;
    if (偏移 + 所需对表字节 > 主文档.size()) {
        return false;
    }
    const std::uint32_t fcClx = 读小端32(主数据 + 偏移 + 33 * 8);
    const std::uint32_t lcbClx = 读小端32(主数据 + 偏移 + 33 * 8 + 4);

    std::string 表流;
    if (!文档.读取流(使用一表流 ? "1Table" : "0Table", 表流)) {
        // 少数文档 fWhichTblStm 与真实表流名不一致，做一次对侧兜底。
        if (!文档.读取流(使用一表流 ? "0Table" : "1Table", 表流)) {
            return false;
        }
    }
    if (fcClx > 表流.size() || lcbClx > 表流.size() - fcClx || lcbClx < 4) {
        return false;
    }
    const unsigned char* 表数据 = reinterpret_cast<const unsigned char*>(表流.data());
    std::size_t 位置 = fcClx;
    const std::size_t Clx结束 = static_cast<std::size_t>(fcClx) + lcbClx;

    // 跳过任意数量的 Prc（0x01），找到 Pcdt（0x02）。
    if (已请求取消(取消)) {
        return false;
    }
    while (位置 < Clx结束 && 表数据[位置] == 0x01) {
        if (位置 + 3 > Clx结束) {
            return false;
        }
        const std::uint16_t 块长 = 读小端16(表数据 + 位置 + 1);
        位置 += 3 + static_cast<std::size_t>(块长);
    }
    if (位置 + 5 > Clx结束 || 表数据[位置] != 0x02) {
        return false;
    }
    const std::uint32_t Plc长度 = 读小端32(表数据 + 位置 + 1);
    位置 += 5;
    if (Plc长度 < 4 || 位置 + Plc长度 > Clx结束) {
        return false;
    }
    const std::size_t 总长度 = Plc长度;
    if ((总长度 - 4) % 12 != 0) {
        return false;
    }
    const std::size_t 片段数 = (总长度 - 4) / 12;
    if (片段数 == 0) {
        return true;
    }
    const unsigned char* Cp表 = 表数据 + 位置;
    const unsigned char* Pcd表 = 表数据 + 位置 + (片段数 + 1) * 4;

    Word文本处理器 处理器(输出);
    for (std::size_t 片段 = 0; 片段 < 片段数; ++片段) {
        if (已请求取消(取消)) {
            return false;
        }
        const std::uint32_t 起Cp = 读小端32(Cp表 + 片段 * 4);
        const std::uint32_t 止Cp = 读小端32(Cp表 + (片段 + 1) * 4);
        if (止Cp < 起Cp) {
            return false;
        }
        const std::uint64_t 字符数 = static_cast<std::uint64_t>(止Cp - 起Cp);
        if (字符数 == 0) {
            continue;
        }
        const unsigned char* Pcd = Pcd表 + 片段 * 8;
        const std::uint32_t 原始Fc = 读小端32(Pcd + 2);
        const bool 压缩 = (原始Fc & 0x40000000u) != 0;
        const std::uint32_t Fc = 原始Fc & 0x3FFFFFFFu;
        const std::uint64_t 起始字节 = 压缩 ? (static_cast<std::uint64_t>(Fc) / 2) : static_cast<std::uint64_t>(Fc);
        const std::uint64_t 字节数 = 压缩 ? 字符数 : 字符数 * 2;
        if (起始字节 > 主文档.size() || 字节数 > 主文档.size() - 起始字节) {
            return false;
        }
        const unsigned char* 片段数据 = 主数据 + 起始字节;
        if (压缩) {
            std::size_t 索引 = 0;
            while (索引 < 字节数) {
                const unsigned char 字节 = 片段数据[索引];
                if (字节 < 0x20) {
                    if (!处理器.处理码点(字节)) {
                        if (输出.已满()) {
                            return true;
                        }
                        return false;
                    }
                } else if (字节 >= 0x80 && 字节 <= 0x9F) {
                    文本输出 单字节(4);
                    单字节.追加CP1252(&字节, 1);
                    if (!输出.追加UTF8(单字节.文本())) {
                        return true;
                    }
                } else {
                    if (!输出.追加码点(字节)) {
                        return true;
                    }
                }
                ++索引;
            }
        } else {
            std::size_t 索引 = 0;
            while (索引 + 1 < 字节数) {
                const std::uint32_t 单元 =
                    static_cast<std::uint32_t>(片段数据[索引]) |
                    (static_cast<std::uint32_t>(片段数据[索引 + 1]) << 8);
                索引 += 2;
                std::uint32_t 码点 = 单元;
                if (单元 >= 0xD800 && 单元 <= 0xDBFF && 索引 + 1 < 字节数) {
                    const std::uint32_t 低位 =
                        static_cast<std::uint32_t>(片段数据[索引]) |
                        (static_cast<std::uint32_t>(片段数据[索引 + 1]) << 8);
                    if (低位 >= 0xDC00 && 低位 <= 0xDFFF) {
                        码点 = 0x10000 + ((单元 - 0xD800) << 10) + (低位 - 0xDC00);
                        索引 += 2;
                    } else {
                        码点 = 0xFFFD;
                    }
                } else if (单元 >= 0xD800 && 单元 <= 0xDFFF) {
                    码点 = 0xFFFD;
                }
                if (!处理器.处理码点(码点)) {
                    if (输出.已满()) {
                        return true;
                    }
                    return false;
                }
            }
        }
        if (输出.已满()) {
            return true;
        }
        if (!输出.追加码点('\n')) {
            if (输出.已满()) {
                return true;
            }
            return false;
        }
    }
    return true;
}

}  // namespace 迅捷搜::存储::文档抽取