// 存储/文档抽取/复合文档.cpp
#include "复合文档.h"

#include <algorithm>

#include "UTF转换.h"
#include "Zip容器.h"
#include "字节读取.h"

namespace 迅捷搜::存储::文档抽取 {
namespace {

constexpr unsigned char CFB签名[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
constexpr std::uint32_t 目录项链上限 = 1024u * 1024u;  // FAT 项上限的宽松哨兵

std::size_t 取目录项名长(const unsigned char* 项) {
    const std::uint16_t 名长 = 读小端16(项 + 0x40);
    if (名长 < 2 || 名长 > 64 || (名长 & 1) != 0) {
        return 0;
    }
    return 名长 - 2;  // 去掉结尾的 UTF-16 NUL
}

}  // namespace

bool 复合文档::取扇区(std::uint32_t 扇区号, const unsigned char** 数据, std::size_t* 可用长度) const {
    if (扇区号 >= 0xFFFFFFFAu) {
        return false;
    }
    const std::uint64_t 偏移 = (static_cast<std::uint64_t>(扇区号) + 1) * static_cast<std::uint64_t>(m_扇区大小);
    if (偏移 >= m_原始.size() || m_原始.size() - 偏移 < 4) {
        return false;
    }
    const std::size_t 实际可用 = static_cast<std::size_t>(
        std::min<std::uint64_t>(m_扇区大小, static_cast<std::uint64_t>(m_原始.size() - 偏移)));
    *数据 = reinterpret_cast<const unsigned char*>(m_原始.data() + 偏移);
    *可用长度 = 实际可用;
    return true;
}

bool 复合文档::组装FAT() {
    if (m_原始.size() < 512) {
        return false;
    }
    const unsigned char* 头 = reinterpret_cast<const unsigned char*>(m_原始.data());
    for (int 索引 = 0; 索引 < 8; ++索引) {
        if (头[索引] != CFB签名[索引]) {
            return false;
        }
    }
    const std::uint16_t 扇区位移 = 读小端16(头 + 0x1E);
    const std::uint16_t 迷你扇区位移 = 读小端16(头 + 0x20);
    if ((扇区位移 != 9 && 扇区位移 != 12) || 迷你扇区位移 != 6) {
        return false;
    }
    m_扇区大小 = 1u << 扇区位移;
    m_迷你扇区大小 = 1u << 迷你扇区位移;
    if (m_原始.size() < m_扇区大小) {
        return false;
    }
    m_迷你截止 = 读小端32(头 + 0x38);
    if (m_迷你截止 == 0) {
        return false;
    }
    const std::uint32_t FAT扇区数 = 读小端32(头 + 0x2C);
    const std::uint32_t 首目录扇区 = 读小端32(头 + 0x30);
    const std::uint32_t 首迷你FAT扇区 = 读小端32(头 + 0x3C);
    const std::uint32_t 迷你FAT扇区数 = 读小端32(头 + 0x40);
    const std::uint32_t 首DIFAT扇区 = 读小端32(头 + 0x44);
    const std::uint32_t DIFAT扇区数 = 读小端32(头 + 0x48);

    const std::uint32_t 每扇区FAT项 = m_扇区大小 / 4;
    const std::uint32_t 每扇区DIFAT项 = 每扇区FAT项 - 1;
    if (FAT扇区数 == 0 || FAT扇区数 > 1024u * 1024u || 每扇区FAT项 == 0) {
        return false;
    }

    // 收集 FAT 所在扇区号：头部 109 项 + DIFAT 链。
    std::vector<std::uint32_t> FAT扇区号表;
    FAT扇区号表.reserve(FAT扇区数);
    for (std::uint32_t 索引 = 0; 索引 < 109 && FAT扇区号表.size() < FAT扇区数; ++索引) {
        const std::uint32_t 值 = 读小端32(头 + 0x4C + 索引 * 4);
        if (值 == 空闲扇区) {
            continue;
        }
        FAT扇区号表.push_back(值);
    }
    std::uint32_t 当前DIFAT = 首DIFAT扇区;
    std::uint32_t 已走DIFAT = 0;
    while (FAT扇区号表.size() < FAT扇区数 && 当前DIFAT != 链结束 && 当前DIFAT != 空闲扇区 &&
           已走DIFAT < DIFAT扇区数 && 已走DIFAT < 1024u * 1024u) {
        const unsigned char* 数据 = nullptr;
        std::size_t 可用 = 0;
        if (!取扇区(当前DIFAT, &数据, &可用) || 可用 < m_扇区大小) {
            return false;
        }
        for (std::uint32_t 索引 = 0; 索引 < 每扇区DIFAT项 && FAT扇区号表.size() < FAT扇区数; ++索引) {
            const std::uint32_t 值 = 读小端32(数据 + 索引 * 4);
            if (值 != 空闲扇区) {
                FAT扇区号表.push_back(值);
            }
        }
        当前DIFAT = 读小端32(数据 + 每扇区DIFAT项 * 4);
        ++已走DIFAT;
    }
    if (FAT扇区号表.size() < FAT扇区数) {
        return false;
    }

    // 读取 FAT 表。
    m_FAT.clear();
    m_FAT.reserve(static_cast<std::size_t>(FAT扇区数) * 每扇区FAT项);
    for (std::uint32_t 索引 = 0; 索引 < FAT扇区数; ++索引) {
        const unsigned char* 数据 = nullptr;
        std::size_t 可用 = 0;
        if (!取扇区(FAT扇区号表[索引], &数据, &可用)) {
            return false;
        }
        const std::size_t 项数 = 可用 / 4;
        for (std::size_t 项 = 0; 项 < 项数; ++项) {
            m_FAT.push_back(读小端32(数据 + 项 * 4));
        }
        // 末尾短扇区按空闲补齐，保证索引稳定。
        for (std::size_t 项 = 项数; 项 < 每扇区FAT项; ++项) {
            m_FAT.push_back(空闲扇区);
        }
    }

    // 目录链：不依赖目录项里的 size 字段，按 FAT 链读到链结束。
    std::string 目录数据;
    {
        std::uint32_t 扇区 = 首目录扇区;
        std::uint32_t 步数 = 0;
        while (扇区 != 链结束) {
            if (扇区 >= m_FAT.size() || 步数 > 目录项链上限) {
                return false;
            }
            const unsigned char* 数据 = nullptr;
            std::size_t 可用 = 0;
            if (!取扇区(扇区, &数据, &可用)) {
                return false;
            }
            目录数据.append(reinterpret_cast<const char*>(数据), 可用);
            if (目录数据.size() > 16u * 1024u * 1024u) {
                return false;
            }
            扇区 = m_FAT[扇区];
            ++步数;
        }
    }
    m_目录项.clear();
    const std::size_t 目录项数 = 目录数据.size() / 128;
    for (std::size_t 索引 = 0; 索引 < 目录项数; ++索引) {
        const unsigned char* 项 = reinterpret_cast<const unsigned char*>(目录数据.data() + 索引 * 128);
        const std::uint8_t 类型 = 项[0x42];
        if (类型 != 1 && 类型 != 2 && 类型 != 5) {
            continue;
        }
        const std::size_t 名长 = 取目录项名长(项);
        复合文档目录项 目录项;
        目录项.类型 = 类型;
        if (名长 > 0) {
            目录项.名 = UTF16LE转UTF8(项, 名长);
        }
        目录项.起始扇区 = 读小端32(项 + 0x74);
        const std::uint64_t 低32 = 读小端32(项 + 0x78);
        const std::uint64_t 高32 = 读小端32(项 + 0x7C);
        目录项.大小 = (高32 << 32) | 低32;
        if (扇区位移 == 9) {
            // v3 规范：stream size 只用低 32 位，高 32 位可能为垃圾值。
            目录项.大小 = 低32;
        }
        if (目录项.大小 > 0x7FFFFFFFFFFFFFFFull) {
            目录项.大小 = 0;
            if (类型 == 2) {
                continue;
            }
        }
        m_目录项.push_back(std::move(目录项));
    }
    if (m_目录项.empty()) {
        return false;
    }

    // 迷你流 = 根目录项描述的常规流。
    const 复合文档目录项* 根项 = nullptr;
    for (const auto& 目录项 : m_目录项) {
        if (目录项.类型 == 5) {
            根项 = &目录项;
            break;
        }
    }
    if (根项 == nullptr) {
        return false;
    }
    m_迷你流.clear();
    if (根项->大小 > 0 && 根项->起始扇区 != 链结束 && 根项->起始扇区 != 空闲扇区) {
        if (根项->大小 > 256u * 1024u * 1024u) {
            return false;
        }
        if (!读取FAT链(根项->起始扇区, 根项->大小, m_迷你流)) {
            return false;
        }
    }

    // 迷你 FAT 表。
    m_迷你FAT.clear();
    if (迷你FAT扇区数 > 0 && 首迷你FAT扇区 != 链结束 && 首迷你FAT扇区 != 空闲扇区) {
        std::string 迷你FAT数据;
        std::uint32_t 扇区 = 首迷你FAT扇区;
        std::uint32_t 步数 = 0;
        while (扇区 != 链结束 && 步数 < 迷你FAT扇区数 + 16u) {
            if (扇区 >= m_FAT.size() || 步数 > 迷你FAT扇区数 + 64u) {
                return false;
            }
            const unsigned char* 数据 = nullptr;
            std::size_t 可用 = 0;
            if (!取扇区(扇区, &数据, &可用)) {
                return false;
            }
            迷你FAT数据.append(reinterpret_cast<const char*>(数据), 可用);
            if (迷你FAT数据.size() > 64u * 1024u * 1024u) {
                return false;
            }
            扇区 = m_FAT[扇区];
            ++步数;
        }
        const std::size_t 项数 = 迷你FAT数据.size() / 4;
        m_迷你FAT.reserve(项数);
        for (std::size_t 索引 = 0; 索引 < 项数; ++索引) {
            m_迷你FAT.push_back(读小端32(reinterpret_cast<const unsigned char*>(迷你FAT数据.data() + 索引 * 4)));
        }
    }
    return true;
}

bool 复合文档::打开(std::string_view 原始字节) {
    m_原始 = 原始字节;
    m_已打开 = false;
    m_FAT.clear();
    m_迷你FAT.clear();
    m_迷你流.clear();
    m_目录项.clear();
    if (!组装FAT()) {
        return false;
    }
    m_已打开 = true;
    return true;
}

const 复合文档目录项* 复合文档::查找流(std::string_view 名) const noexcept {
    for (const auto& 目录项 : m_目录项) {
        if (目录项.类型 == 2 && 条目名相等(目录项.名, 名)) {
            return &目录项;
        }
    }
    return nullptr;
}

bool 复合文档::读取FAT链(std::uint32_t 起始扇区, std::uint64_t 期望字节数, std::string& 输出) const {
    输出.clear();
    if (期望字节数 == 0) {
        return true;
    }
    if (期望字节数 > 256u * 1024u * 1024u) {
        return false;
    }
    输出.reserve(static_cast<std::size_t>(期望字节数));
    std::uint32_t 扇区 = 起始扇区;
    std::uint32_t 步数 = 0;
    const std::uint32_t 步数上限 = static_cast<std::uint32_t>(m_FAT.size()) + 2u;
    while (输出.size() < 期望字节数) {
        if (扇区 >= m_FAT.size() || 步数 >= 步数上限) {
            return false;
        }
        const unsigned char* 数据 = nullptr;
        std::size_t 可用 = 0;
        if (!取扇区(扇区, &数据, &可用)) {
            return false;
        }
        const std::size_t 剩余 = static_cast<std::size_t>(期望字节数 - 输出.size());
        输出.append(reinterpret_cast<const char*>(数据), std::min(可用, 剩余));
        const std::uint32_t 下一个 = m_FAT[扇区];
        ++步数;
        if (输出.size() >= 期望字节数) {
            break;
        }
        if (下一个 == 链结束 || 下一个 == 空闲扇区) {
            return false;  // 链比声明的流长度短
        }
        扇区 = 下一个;
    }
    return true;
}

bool 复合文档::读取流(const 复合文档目录项& 项, std::string& 输出, std::size_t 上限) const {
    输出.clear();
    if (!m_已打开 || 项.类型 != 2) {
        return false;
    }
    if (项.大小 > 上限) {
        return false;
    }
    if (项.大小 == 0) {
        return true;
    }
    if (项.大小 < m_迷你截止) {
        if (m_迷你FAT.empty() || m_迷你扇区大小 == 0) {
            return false;
        }
        std::uint32_t 扇区 = 项.起始扇区;
        std::uint32_t 步数 = 0;
        const std::uint32_t 步数上限 = static_cast<std::uint32_t>(m_迷你FAT.size()) + 2u;
        输出.reserve(static_cast<std::size_t>(项.大小));
        while (输出.size() < 项.大小) {
            if (扇区 >= m_迷你FAT.size() || 步数 >= 步数上限) {
                return false;
            }
            const std::uint64_t 偏移 = static_cast<std::uint64_t>(扇区) * m_迷你扇区大小;
            if (偏移 >= m_迷你流.size()) {
                return false;
            }
            const std::size_t 可用 = static_cast<std::size_t>(
                std::min<std::uint64_t>(m_迷你扇区大小, static_cast<std::uint64_t>(m_迷你流.size() - 偏移)));
            const std::size_t 剩余 = static_cast<std::size_t>(项.大小 - 输出.size());
            输出.append(m_迷你流.data() + 偏移, std::min(可用, 剩余));
            const std::uint32_t 下一个 = m_迷你FAT[扇区];
            ++步数;
            if (输出.size() >= 项.大小) {
                break;
            }
            if (下一个 == 链结束 || 下一个 == 空闲扇区) {
                return false;
            }
            扇区 = 下一个;
        }
        return true;
    }
    return 读取FAT链(项.起始扇区, 项.大小, 输出);
}

bool 复合文档::读取流(std::string_view 名, std::string& 输出, std::size_t 上限) const {
    const 复合文档目录项* 项 = 查找流(名);
    if (项 == nullptr) {
        输出.clear();
        return false;
    }
    return 读取流(*项, 输出, 上限);
}

}  // namespace 迅捷搜::存储::文档抽取