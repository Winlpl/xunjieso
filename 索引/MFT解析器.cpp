#include "MFT记录.h"

#include <cstring>

namespace 迅捷搜::索引 {
namespace {

constexpr std::uint32_t MFT记录魔数 = 0x454C4946u;      // 'FILE'
constexpr std::uint32_t 属性_STANDARD_INFORMATION = 0x10;
constexpr std::uint32_t 属性_FILE_NAME = 0x30;
constexpr std::uint32_t 属性_END = 0xFFFFFFFFu;
constexpr std::uint32_t 属性_DATA = 0x80;
constexpr std::size_t MFT块字节 = 512;

std::uint16_t 读16(const std::uint8_t* 址) noexcept {
    return static_cast<std::uint16_t>(址[0] | (址[1] << 8));
}
std::uint32_t 读32(const std::uint8_t* 址) noexcept {
    return static_cast<std::uint32_t>(址[0]) | (static_cast<std::uint32_t>(址[1]) << 8) |
           (static_cast<std::uint32_t>(址[2]) << 16) | (static_cast<std::uint32_t>(址[3]) << 24);
}
std::uint64_t 读64(const std::uint8_t* 址) noexcept {
    return static_cast<std::uint64_t>(读32(址)) | (static_cast<std::uint64_t>(读32(址 + 4)) << 32);
}
void 写16(std::uint8_t* 址, std::uint16_t 值) noexcept {
    址[0] = static_cast<std::uint8_t>(值 & 0xFF);
    址[1] = static_cast<std::uint8_t>((值 >> 8) & 0xFF);
}

// 解码 NTFS 运行表（0x00 结束；项头低 4 位=长度字节数，高 4 位=偏移字节数）
void 解码运行表(const std::uint8_t* 数据, std::size_t 位置, std::size_t 尾, std::vector<MFT数据段>& 输出) {
    std::int64_t 当前LCN = 0;
    while (位置 < 尾) {
        const std::uint8_t 头 = 数据[位置++];
        if (头 == 0) {
            break;
        }
        const std::size_t 长度字节 = 头 & 0x0F;
        const std::size_t 偏移字节 = (头 >> 4) & 0x0F;
        if (长度字节 == 0 || 长度字节 > 8 || 偏移字节 > 8 || 位置 + 长度字节 + 偏移字节 > 尾) {
            break;
        }
        std::uint64_t 簇数 = 0;
        for (std::size_t i = 0; i < 长度字节; ++i) {
            簇数 |= static_cast<std::uint64_t>(数据[位置 + i]) << (8 * i);
        }
        // 偏移按无符号累再加符号位：累加全程放进 uint64 避开“有符号左移溢出”UB；
        // 8 字节偏移本身就是完整 int64，不能再按 1<<64 做符号扩展（旧写法既 UB 又错 1）。
        std::uint64_t 偏移无符号 = 0;
        for (std::size_t i = 0; i < 偏移字节; ++i) {
            偏移无符号 |= static_cast<std::uint64_t>(数据[位置 + 长度字节 + i]) << (8 * i);
        }
        std::int64_t 偏移 = 0;
        if (偏移字节 == 8) {
            偏移 = static_cast<std::int64_t>(偏移无符号);
        } else if (偏移字节 > 0 && (数据[位置 + 长度字节 + 偏移字节 - 1] & 0x80) != 0) {
            const std::uint64_t 符号扩位 = ~((std::uint64_t{1} << (8 * 偏移字节)) - 1);
            偏移 = static_cast<std::int64_t>(偏移无符号 | 符号扩位);
        } else {
            偏移 = static_cast<std::int64_t>(偏移无符号);
        }
        位置 += 长度字节 + 偏移字节;
        当前LCN += 偏移;
        MFT数据段 段;
        段.起始簇 = 当前LCN;
        段.簇数 = static_cast<std::int64_t>(簇数);
        输出.push_back(段);
    }
}

}  // namespace

bool UTF16LE转UTF8(const std::uint8_t* 数据, std::size_t 字节数, std::string& 输出) {
    输出.clear();
    if (数据 == nullptr || 字节数 < 2) {
        return false;
    }
    const std::size_t 单元数 = 字节数 / 2;
    for (std::size_t i = 0; i < 单元数; ++i) {
        const std::uint16_t 单元 = 读16(数据 + 2 * i);
        char 缓冲[4];
        std::size_t 写出 = 0;
        if (单元 >= 0xD800 && 单元 <= 0xDBFF) {  // 高代理
            if (i + 1 >= 单元数) {
                return false;
            }
            const std::uint16_t 低 = 读16(数据 + 2 * (i + 1));
            if (低 < 0xDC00 || 低 > 0xDFFF) {
                return false;
            }
            ++i;
            const std::uint32_t 码点 = 0x10000u + (((static_cast<std::uint32_t>(单元) - 0xD800u) << 10) |
                                                    (static_cast<std::uint32_t>(低) - 0xDC00u));
            缓冲[0] = static_cast<char>(0xF0 | (码点 >> 18));
            缓冲[1] = static_cast<char>(0x80 | ((码点 >> 12) & 0x3F));
            缓冲[2] = static_cast<char>(0x80 | ((码点 >> 6) & 0x3F));
            缓冲[3] = static_cast<char>(0x80 | (码点 & 0x3F));
            写出 = 4;
        } else if (单元 < 0x80) {
            缓冲[0] = static_cast<char>(单元);
            写出 = 1;
        } else if (单元 >= 0xDC00 && 单元 <= 0xDFFF) {
            return false;  // 孤立低位代理：不得编成 3 字节非法 UTF-8（ED Bx xx）
        } else if (单元 < 0x800) {
            缓冲[0] = static_cast<char>(0xC0 | (单元 >> 6));
            缓冲[1] = static_cast<char>(0x80 | (单元 & 0x3F));
            写出 = 2;
        } else {
            缓冲[0] = static_cast<char>(0xE0 | (单元 >> 12));
            缓冲[1] = static_cast<char>(0x80 | ((单元 >> 6) & 0x3F));
            缓冲[2] = static_cast<char>(0x80 | (单元 & 0x3F));
            写出 = 3;
        }
        输出.append(缓冲, 写出);
    }
    return true;
}

bool 解析MFT记录(const std::uint8_t* 数据, std::size_t 长度, MFT记录& 输出) {
    输出 = MFT记录{};
    if (数据 == nullptr || 长度 < 0x30) {
        return false;
    }
    if (读32(数据) != MFT记录魔数) {
        return false;
    }
    const std::uint16_t usa偏移 = 读16(数据 + 4);
    const std::uint16_t usa项数 = 读16(数据 + 6);
    const std::uint32_t 使用长 = 读32(数据 + 0x18);
    if (使用长 < 0x30 || 使用长 > 长度 || usa项数 == 0) {
        return false;
    }
    const std::size_t usa长 = 2 + 2 * static_cast<std::size_t>(usa项数 - 1);
    if (static_cast<std::size_t>(usa偏移) + usa长 > 长度) {
        return false;
    }

    // USA fixup：覆盖整条记录（MFT 块固定 512），末尾块尾以「记录长」为界。
    // 不能用「使用长」：记录 0（$MFT 自身）等条目的 UseInUse 常小于记录长，
    // 块尾 510/1022 会被误判越界 → 整条解析失败 → 运行表拿不到（真盘实测缺陷）。
    std::vector<std::uint8_t> 副本(数据, 数据 + 长度);
    const std::uint16_t 校验字 = 读16(副本.data() + usa偏移);
    for (std::size_t i = 0; i + 1 < usa项数; ++i) {
        const std::size_t 块尾 = (i + 1) * MFT块字节 - 2;
        if (块尾 + 2 > 长度) {
            return false;
        }
        if (i == 0 && 读16(副本.data() + 块尾) != 校验字) {
            return false;
        }
        写16(副本.data() + 块尾, 读16(副本.data() + usa偏移 + 2 + 2 * i));
    }

    输出.flags = 读16(副本.data() + 0x16);
    输出.有效 = (输出.flags & 0x0001u) != 0;
    输出.目录 = (输出.flags & 0x0002u) != 0;
    // 旧源 mft_enum.cpp:1016 MakeFileId：FILEID = 序列号<<48 | 记录号低48位。
    // 0x10 是记录头里的序列号（复用次数），0x2C 是 32 位 MFT 记录号。
    const std::uint16_t 序列号 = 读16(副本.data() + 0x10);
    const std::uint32_t 记录号 = 读32(副本.data() + 0x2C);
    输出.文件编号 = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(序列号) << 48) |
        (static_cast<std::uint64_t>(记录号) & 0x0000FFFFFFFFFFFFull));
    const std::uint64_t 基引用 = 读64(副本.data() + 0x20);
    // P3-1：基引用是完整 FILEID，判扩展记录也必须看完整值（与 mft_enum 的
    // BaseFileRecord != 0 同口径）；不能只折低 48 位判，否则高 16 位非 0、
    // 低 48 位为 0 的基引用会被误判成普通记录。
    输出.扩展记录 = 基引用 != 0;
    输出.源文件编号 = static_cast<std::int64_t>(基引用);

    std::size_t 位置 = 读16(副本.data() + 0x14);
    while (位置 + 8 <= 使用长) {
        const std::uint32_t 类型 = 读32(副本.data() + 位置);
        if (类型 == 属性_END) {
            break;
        }
        const std::uint32_t 属性长 = 读32(副本.data() + 位置 + 4);
        if (属性长 < 16 || 位置 + 属性长 > 使用长) {
            break;
        }
        const std::uint8_t 非常驻 = 副本[位置 + 8];
        const std::uint8_t 属名长 = 副本[位置 + 9];
        const std::size_t 属性尾 = 位置 + 属性长;

        if (非常驻 == 0) {
            const std::uint32_t 值长 = 读32(副本.data() + 位置 + 16);
            const std::uint16_t 值偏移 = 读16(副本.data() + 位置 + 20);
            const std::size_t 值址 = 位置 + 值偏移;
            if (值址 + 值长 <= 属性尾) {
                if (类型 == 属性_STANDARD_INFORMATION && 值长 >= 36) {
                    输出.标准信息存在 = true;
                    输出.标准创建时间 = static_cast<std::int64_t>(读64(副本.data() + 值址));
                    输出.标准修改时间 = static_cast<std::int64_t>(读64(副本.data() + 值址 + 8));
                    输出.标准访问时间 = static_cast<std::int64_t>(读64(副本.data() + 值址 + 24));
                    输出.标准文件属性 = static_cast<std::int32_t>(读32(副本.data() + 值址 + 32));
                } else if (类型 == 属性_FILE_NAME && 值长 >= 66) {
                    MFT文件名项 项;
                    // 旧源 枚举文件:500 直接使用完整 parentFileReference（含序列号高 16 位）。
                    项.父目录编号 = static_cast<std::int64_t>(读64(副本.data() + 值址));
                    项.创建时间 = static_cast<std::int64_t>(读64(副本.data() + 值址 + 8));
                    项.修改时间 = static_cast<std::int64_t>(读64(副本.data() + 值址 + 16));
                    项.访问时间 = static_cast<std::int64_t>(读64(副本.data() + 值址 + 32));
                    项.文件属性 = static_cast<std::int32_t>(读32(副本.data() + 值址 + 56));
                    项.命名空间 = static_cast<std::int8_t>(副本[值址 + 65]);
                    const std::uint8_t 名字长 = 副本[值址 + 64];
                    const std::size_t 名字节 = static_cast<std::size_t>(名字长) * 2;
                    if (值址 + 66 + 名字节 <= 属性尾) {
                        std::string 名;
                        if (UTF16LE转UTF8(副本.data() + 值址 + 66, 名字节, 名) && !名.empty()) {
                            项.文件名 = std::move(名);
                            输出.属性.push_back(std::move(项));
                        }
                    }
                } else if (类型 == 属性_DATA && 属名长 == 0) {
                    输出.文件大小 = static_cast<std::int64_t>(值长);
                }
            }
        } else if (类型 == 属性_DATA && 属名长 == 0 && 位置 + 56 <= 属性尾) {
            输出.文件大小 = static_cast<std::int64_t>(读64(副本.data() + 位置 + 48));
            const std::uint16_t 运行偏移 = 读16(副本.data() + 位置 + 32);
            const std::size_t 运行址 = 位置 + 运行偏移;
            if (运行偏移 != 0 && 运行址 >= 位置 + 16 && 运行址 < 属性尾) {
                解码运行表(副本.data(), 运行址, 属性尾, 输出.数据段);
            }
        }
        位置 = 属性尾;
    }
    return true;
}

}  // namespace 迅捷搜::索引
