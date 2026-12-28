// 测试/文档内容抽取测试.cpp
// Office 文档（docx/xlsx/pptx 与旧版二进制 doc/xls/ppt）抽取单测 + 引擎端到端 FileContent 检索。
// 夹具全部在内存中构造（ZIP/CFB/BIFF/FIB 手工拼装），不依赖外部二进制样本与第三方库。
#include "../xunjieso.h"

#include "../存储/文档抽取/Deflate解压.h"
#include "../存储/文档抽取/UTF转换.h"
#include "../存储/文档抽取/字节读取.h"
#include "../存储/文档抽取/复合文档.h"
#include "../存储/文档抽取/Zip容器.h"
#include "../存储/文档抽取/文档文本提取.h"
#include "../工具/摘要.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

bool 含(std::string_view 文本, std::string_view 子串) {
    return 文本.find(子串) != std::string_view::npos;
}

void 写16(std::string& 输出, std::uint16_t 值) {
    const char 字节[2] = {static_cast<char>(值 & 0xFF), static_cast<char>((值 >> 8) & 0xFF)};
    输出.append(字节, 2);
}

void 写32(std::string& 输出, std::uint32_t 值) {
    for (int 索引 = 0; 索引 < 4; ++索引) {
        输出.push_back(static_cast<char>((值 >> (索引 * 8)) & 0xFF));
    }
}

void 写64(std::string& 输出, std::uint64_t 值) {
    for (int 索引 = 0; 索引 < 8; ++索引) {
        输出.push_back(static_cast<char>((值 >> (索引 * 8)) & 0xFF));
    }
}

void 写双精度LE(std::string& 输出, double 值) {
    std::uint64_t 位 = 0;
    std::memcpy(&位, &值, sizeof(位));
    写64(输出, 位);
}


std::size_t 写记录(std::string& 流, std::uint16_t 类型, const std::string& 负载) {
    const std::size_t 负载偏移 = 流.size() + 4;
    写16(流, 类型);
    写16(流, static_cast<std::uint16_t>(负载.size()));
    流.append(负载);
    return 负载偏移;
}

// UTF-8 → UTF-16LE（支持代理对），仅测试夹具构造用。
std::string 转UTF16LE(std::string_view utf8) {
    std::string 输出;
    std::size_t 位置 = 0;
    auto 追加单元 = [&](std::uint32_t 码点) {
        if (码点 <= 0xFFFF) {
            if (码点 >= 0xD800 && 码点 <= 0xDFFF) {
                码点 = 0xFFFD;
            }
            写16(输出, static_cast<std::uint16_t>(码点));
        } else {
            码点 -= 0x10000;
            写16(输出, static_cast<std::uint16_t>(0xD800 + (码点 >> 10)));
            写16(输出, static_cast<std::uint16_t>(0xDC00 + (码点 & 0x3FF)));
        }
    };
    while (位置 < utf8.size()) {
        const unsigned char 首 = static_cast<unsigned char>(utf8[位置]);
        std::uint32_t 码点 = 0;
        std::size_t 长度 = 1;
        if (首 < 0x80) {
            码点 = 首;
        } else if ((首 & 0xE0) == 0xC0) {
            码点 = 首 & 0x1F;
            长度 = 2;
        } else if ((首 & 0xF0) == 0xE0) {
            码点 = 首 & 0x0F;
            长度 = 3;
        } else {
            码点 = 首 & 0x07;
            长度 = 4;
        }
        for (std::size_t 索引 = 1; 索引 < 长度 && 位置 + 索引 < utf8.size(); ++索引) {
            码点 = (码点 << 6) | (static_cast<unsigned char>(utf8[位置 + 索引]) & 0x3F);
        }
        位置 += 长度;
        追加单元(码点);
    }
    return 输出;
}

// ---------------- ZIP 夹具构造 ----------------

struct Zip夹具项 {
    Zip夹具项(std::string 名称 = {}, std::string 原始 = {}, std::uint16_t 压缩方法 = 0, std::string 压缩 = {})
        : 名(std::move(名称)), 数据(std::move(原始)), 方法(压缩方法), 压缩数据(std::move(压缩)) {}
    std::string 名;
    std::string 数据;       // 存储(stored)时的原始数据，或 method=8 时的未压缩数据（用于记录 usize）
    std::uint16_t 方法;
    std::string 压缩数据;   // 方法 8 时实际写入的裸 deflate 数据
};

std::string 构造ZIP(const std::vector<Zip夹具项>& 项表) {
    std::string 结果;
    struct 中心项 {
        std::string 名;
        std::uint16_t 方法 = 0;
        std::uint32_t 压缩大小 = 0;
        std::uint32_t 原始大小 = 0;
        std::uint32_t 偏移 = 0;
    };
    std::vector<中心项> 中心表;
    for (const auto& 项 : 项表) {
        const std::string& 写入数据 = (项.方法 == 8) ? 项.压缩数据 : 项.数据;
        const std::uint32_t 偏移 = static_cast<std::uint32_t>(结果.size());
        结果.append("PK\x03\x04", 4);
        写16(结果, 20);  // version needed
        写16(结果, 0);   // flags
        写16(结果, 项.方法);
        写16(结果, 0);
        写16(结果, 0x21);
        写32(结果, 0);  // crc（本引擎不校验）
        写32(结果, static_cast<std::uint32_t>(写入数据.size()));
        写32(结果, static_cast<std::uint32_t>(项.数据.size()));
        写16(结果, static_cast<std::uint16_t>(项.名.size()));
        写16(结果, 0);
        结果.append(项.名);
        结果.append(写入数据);
        中心项 记;
        记.名 = 项.名;
        记.方法 = 项.方法;
        记.压缩大小 = static_cast<std::uint32_t>(写入数据.size());
        记.原始大小 = static_cast<std::uint32_t>(项.数据.size());
        记.偏移 = 偏移;
        中心表.push_back(std::move(记));
    }
    const std::uint32_t 目录偏移 = static_cast<std::uint32_t>(结果.size());
    for (const auto& 记 : 中心表) {
        结果.append("PK\x01\x02", 4);
        写16(结果, 20);
        写16(结果, 20);
        写16(结果, 0);
        写16(结果, 记.方法);
        写16(结果, 0);
        写16(结果, 0x21);
        写32(结果, 0);
        写32(结果, 记.压缩大小);
        写32(结果, 记.原始大小);
        写16(结果, static_cast<std::uint16_t>(记.名.size()));
        写16(结果, 0);
        写16(结果, 0);
        写16(结果, 0);
        写16(结果, 0);
        写32(结果, 0);
        写32(结果, 记.偏移);
        结果.append(记.名);
    }
    const std::uint32_t 目录大小 = static_cast<std::uint32_t>(结果.size()) - 目录偏移;
    结果.append("PK\x05\x06", 4);
    写16(结果, 0);
    写16(结果, 0);
    写16(结果, static_cast<std::uint16_t>(中心表.size()));
    写16(结果, static_cast<std::uint16_t>(中心表.size()));
    写32(结果, 目录大小);
    写32(结果, 目录偏移);
    写16(结果, 0);
    return 结果;
}

// ---------------- CFB（OLE2）夹具构造 ----------------

struct Cfb夹具流 {
    std::string 名;
    std::string 数据;
};

// 单目录扇区 + 单 FAT 扇区；<4096 的流进迷你流（单迷你 FAT 扇区），其余走常规 FAT 链。
std::string 构造CFB(const std::vector<Cfb夹具流>& 流表) {
    constexpr std::size_t 扇区大小 = 512;
    constexpr std::size_t 迷你扇区大小 = 64;
    constexpr std::uint32_t 链结束 = 0xFFFFFFFEu;
    constexpr std::uint32_t 空闲 = 0xFFFFFFFFu;
    constexpr std::uint32_t 专用FAT = 0xFFFFFFFDu;

    std::vector<std::string> 扇区;  // 扇区号 = 下标；扇区 0 留给目录
    扇区.emplace_back(扇区大小, '\0');
    std::vector<std::uint32_t> FAT(扇区大小 / 4, 空闲);
    FAT[0] = 链结束;  // 目录链：扇区 0 即末尾

    auto 分配常规数据 = [&](const std::string& 数据) -> std::uint32_t {
        if (数据.empty()) {
            return 链结束;
        }
        const std::size_t 扇区数 = (数据.size() + 扇区大小 - 1) / 扇区大小;
        const std::uint32_t 起始 = static_cast<std::uint32_t>(扇区.size());
        for (std::size_t 索引 = 0; 索引 < 扇区数; ++索引) {
            std::string 块(扇区大小, '\0');
            const std::size_t 偏移 = 索引 * 扇区大小;
            const std::size_t 拷贝 = std::min(扇区大小, 数据.size() - 偏移);
            块.replace(0, 拷贝, 数据, 偏移, 拷贝);
            const std::uint32_t 当前扇区 = static_cast<std::uint32_t>(扇区.size());
            扇区.push_back(std::move(块));
            FAT[当前扇区] = (索引 + 1 < 扇区数) ? (当前扇区 + 1) : 链结束;
        }
        return 起始;
    };

    // 1) 小流打包进迷你流
    std::string 迷你流;
    std::vector<std::uint32_t> 迷你FAT;
    struct 流位置 {
        std::uint32_t 起始;
        std::uint64_t 大小;
    };
    std::vector<流位置> 位置表(流表.size(), 流位置{链结束, 0});
    for (std::size_t 索引 = 0; 索引 < 流表.size(); ++索引) {
        const auto& 流 = 流表[索引];
        位置表[索引].大小 = 流.数据.size();
        if (流.数据.empty()) {
            continue;
        }
        if (流.数据.size() < 4096) {
            const std::uint32_t 迷你起始 = static_cast<std::uint32_t>(迷你FAT.size());
            位置表[索引].起始 = 迷你起始;
            const std::size_t 迷你扇区数 = (流.数据.size() + 迷你扇区大小 - 1) / 迷你扇区大小;
            const std::size_t 原大小 = 迷你流.size();
            迷你流.resize(原大小 + 迷你扇区数 * 迷你扇区大小, '\0');
            迷你流.replace(原大小, 流.数据.size(), 流.数据);
            for (std::size_t 迷你 = 0; 迷你 < 迷你扇区数; ++迷你) {
                迷你FAT.push_back(迷你 + 1 < 迷你扇区数 ? 迷你起始 + static_cast<std::uint32_t>(迷你) + 1 : 链结束);
            }
        }
    }
    // 2) 迷你流本体按常规流写扇区
    const std::uint32_t 迷你流起始 = 分配常规数据(迷你流);
    // 3) 迷你 FAT 扇区
    std::uint32_t 迷你FAT起始 = 链结束;
    std::uint32_t 迷你FAT扇区数 = 0;
    if (!迷你FAT.empty()) {
        std::string 表数据(扇区大小, '\0');
        for (std::size_t 索引 = 0; 索引 < 扇区大小 / 4; ++索引) {
            const std::uint32_t 项 = 索引 < 迷你FAT.size() ? 迷你FAT[索引] : 空闲;
            for (int 字节 = 0; 字节 < 4; ++字节) {
                表数据[索引 * 4 + static_cast<std::size_t>(字节)] = static_cast<char>((项 >> (字节 * 8)) & 0xFF);
            }
        }
        迷你FAT起始 = static_cast<std::uint32_t>(扇区.size());
        const std::uint32_t 当前扇区 = static_cast<std::uint32_t>(扇区.size());
        扇区.push_back(表数据);
        FAT[当前扇区] = 链结束;
        迷你FAT扇区数 = 1;
    }
    // 4) 大流按常规 FAT 链写扇区
    for (std::size_t 索引 = 0; 索引 < 流表.size(); ++索引) {
        if (流表[索引].数据.size() >= 4096) {
            位置表[索引].起始 = 分配常规数据(流表[索引].数据);
        }
    }
    // 5) FAT 扇区
    const std::uint32_t FAT扇区 = static_cast<std::uint32_t>(扇区.size());
    FAT[FAT扇区] = 专用FAT;
    std::string FAT数据(扇区大小, '\0');
    for (std::size_t 索引 = 0; 索引 < 扇区大小 / 4; ++索引) {
        const std::uint32_t 项 = FAT[索引];
        for (int 字节 = 0; 字节 < 4; ++字节) {
            FAT数据[索引 * 4 + static_cast<std::size_t>(字节)] = static_cast<char>((项 >> (字节 * 8)) & 0xFF);
        }
    }
    扇区.push_back(FAT数据);

    // 6) 目录扇区（扇区 0）：根项 + 各流项
    auto 填目录项 = [](std::string& 目标, std::size_t 下标, const std::string& 名, std::uint8_t 类型,
                      std::uint32_t 起始扇区, std::uint64_t 大小, std::uint32_t 子项) {
        const std::size_t 基 = 下标 * 128;
        std::fill(目标.begin() + static_cast<std::ptrdiff_t>(基),
                  目标.begin() + static_cast<std::ptrdiff_t>(基 + 128), '\0');
        const std::string 名16 = 转UTF16LE(名);
        const std::size_t 拷贝 = std::min<std::size_t>(名16.size(), 62);
        目标.replace(基, 拷贝, 名16, 0, 拷贝);
        const std::uint16_t 名长 = static_cast<std::uint16_t>(拷贝 + 2);
        目标[基 + 0x40] = static_cast<char>(名长 & 0xFF);
        目标[基 + 0x41] = static_cast<char>((名长 >> 8) & 0xFF);
        目标[基 + 0x42] = static_cast<char>(类型);
        目标[基 + 0x43] = 1;  // black
        for (std::uint32_t 指针字段 : {0x44u, 0x48u, 0x4Cu}) {
            目标[基 + 指针字段] = static_cast<char>(0xFF);
            目标[基 + 指针字段 + 1] = static_cast<char>(0xFF);
            目标[基 + 指针字段 + 2] = static_cast<char>(0xFF);
            目标[基 + 指针字段 + 3] = static_cast<char>(0xFF);
        }
        if (子项 != 0xFFFFFFFFu) {
            目标[基 + 0x4C] = static_cast<char>(子项 & 0xFF);
            目标[基 + 0x4D] = static_cast<char>((子项 >> 8) & 0xFF);
            目标[基 + 0x4E] = static_cast<char>((子项 >> 16) & 0xFF);
            目标[基 + 0x4F] = static_cast<char>((子项 >> 24) & 0xFF);
        }
        for (int 字节 = 0; 字节 < 4; ++字节) {
            目标[基 + 0x74 + static_cast<std::size_t>(字节)] = static_cast<char>((起始扇区 >> (字节 * 8)) & 0xFF);
            目标[基 + 0x78 + static_cast<std::size_t>(字节)] = static_cast<char>((大小 >> (字节 * 8)) & 0xFF);
        }
    };
    填目录项(扇区[0], 0, "Root Entry", 5, 迷你流起始, 迷你流.size(), 流表.empty() ? 0xFFFFFFFFu : 1u);
    for (std::size_t 索引 = 0; 索引 < 流表.size(); ++索引) {
        填目录项(扇区[0], 索引 + 1, 流表[索引].名, 2, 位置表[索引].起始, 位置表[索引].大小, 0xFFFFFFFFu);
    }

    // 7) 头 512 字节 + 各扇区
    std::string 输出(512, '\0');
    static constexpr unsigned char 签名[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    for (int 索引 = 0; 索引 < 8; ++索引) {
        输出[static_cast<std::size_t>(索引)] = static_cast<char>(签名[索引]);
    }
    auto 写头16 = [&](std::size_t 偏移, std::uint16_t 值) {
        输出[偏移] = static_cast<char>(值 & 0xFF);
        输出[偏移 + 1] = static_cast<char>((值 >> 8) & 0xFF);
    };
    auto 写头32 = [&](std::size_t 偏移, std::uint32_t 值) {
        for (int 字节 = 0; 字节 < 4; ++字节) {
            输出[偏移 + static_cast<std::size_t>(字节)] = static_cast<char>((值 >> (字节 * 8)) & 0xFF);
        }
    };
    写头16(0x18, 0x003E);  // minor
    写头16(0x1A, 3);       // major v3
    写头16(0x1C, 0xFFFE);  // little-endian byte order
    写头16(0x1E, 9);       // sector shift 512
    写头16(0x20, 6);       // mini sector shift 64
    写头32(0x28, 0);       // num dir sectors (v3 固定 0)
    写头32(0x2C, 1);       // num FAT sectors
    写头32(0x30, 0);       // first dir sector
    写头32(0x34, 0);       // transaction
    写头32(0x38, 4096);    // mini cutoff
    写头32(0x3C, 迷你FAT起始);
    写头32(0x40, 迷你FAT扇区数);
    写头32(0x44, 链结束);  // first DIFAT
    写头32(0x48, 0);       // num DIFAT
    for (std::size_t 索引 = 0; 索引 < 109; ++索引) {
        写头32(0x4C + 索引 * 4, 索引 == 0 ? FAT扇区 : 空闲);
    }
    for (const auto& 块 : 扇区) {
        输出.append(块);
    }
    return 输出;
}

// ---------------- Word 二进制夹具 ----------------

std::string 造Word二进制(const std::string& 独特词) {
    std::string 正文 = "中文正文第一段：" + 独特词 + "\r表格单元A\x07""B\t制表\x13 HYPERLINK \"隐藏指令\" \x14链接显示文字\x15\r";
    const std::string 压缩文本 = "Compressed Piece\r";
    const std::string 正文16 = 转UTF16LE(正文);
    std::string 主文档(5000, '\0');
    主文档[0] = static_cast<char>(0xEC);
    主文档[1] = static_cast<char>(0xA5);
    主文档[2] = static_cast<char>(0xC1);
    主文档[3] = 0x00;
    主文档[0x0A] = 0x00;
    主文档[0x0B] = 0x02;  // fWhichTblStm = 1
    std::size_t 位置 = 0x20;
    auto 写主16 = [&](std::size_t 偏移, std::uint16_t 值) {
        主文档[偏移] = static_cast<char>(值 & 0xFF);
        主文档[偏移 + 1] = static_cast<char>((值 >> 8) & 0xFF);
    };
    auto 写主32 = [&](std::size_t 偏移, std::uint32_t 值) {
        for (int 字节 = 0; 字节 < 4; ++字节) {
            主文档[偏移 + static_cast<std::size_t>(字节)] = static_cast<char>((值 >> (字节 * 8)) & 0xFF);
        }
    };
    写主16(位置, 14);  // csw
    位置 += 2 + 14 * 2;
    写主16(位置, 22);  // cslw
    位置 += 2 + 22 * 4;
    写主16(位置, 34);  // cbRgFcLcb
    位置 += 2;
    const std::size_t 对表起始 = 位置;
    constexpr std::size_t 压缩偏移 = 0x400;
    constexpr std::size_t 正文偏移 = 0x500;
    std::memcpy(主文档.data() + 压缩偏移, 压缩文本.data(), 压缩文本.size());
    std::memcpy(主文档.data() + 正文偏移, 正文16.data(), 正文16.size());
    const std::uint32_t 压缩字符数 = static_cast<std::uint32_t>(压缩文本.size());
    const std::uint32_t 正文字符数 = static_cast<std::uint32_t>(正文16.size() / 2);
    const std::uint32_t Plc长度 = 4 * 3 + 8 * 2;
    std::string 表流;
    表流.push_back('\x02');
    写32(表流, Plc长度);
    写32(表流, 0);
    写32(表流, 压缩字符数);
    写32(表流, 压缩字符数 + 正文字符数);
    // PCD 0：压缩单字节片段，fc = 文件偏移*2，bit30=fCompressed
    写16(表流, 0);
    写32(表流, 0x40000000u | static_cast<std::uint32_t>(压缩偏移 * 2));
    写16(表流, 0);
    // PCD 1：UTF-16LE 片段
    写16(表流, 0);
    写32(表流, static_cast<std::uint32_t>(正文偏移));
    写16(表流, 0);
    写主32(对表起始 + 33 * 8, 0);  // fcClx
    写主32(对表起始 + 33 * 8 + 4, static_cast<std::uint32_t>(表流.size()));  // lcbClx
    return 构造CFB({{"WordDocument", 主文档}, {"1Table", 表流}});
}

// ---------------- Excel 二进制夹具 ----------------

std::string 造Excel二进制(const std::string& 独特词) {
    std::string 流;
    std::string BOF负载(16, '\0');
    BOF负载[0] = 0x00;
    BOF负载[1] = 0x06;  // BIFF8
    BOF负载[2] = 0x05;
    写记录(流, 0x0809, BOF负载);

    // BOUNDSHEET 名称「销售表」
    std::string 表名 = 转UTF16LE("销售表");
    std::string 表名记录负载;
    写32(表名记录负载, 0);  // 占位 lbPlyPos
    写16(表名记录负载, 0);
    表名记录负载.push_back(3);
    表名记录负载.push_back(1);  // UTF-16LE
    表名记录负载.append(表名);
    const std::size_t 表名负载偏移 = 写记录(流, 0x0085, 表名记录负载);

    // SST + CONTINUE：2 个共享串，第二个跨 CONTINUE 切分
    std::string SST负载;
    写32(SST负载, 2);
    写32(SST负载, 2);
    const std::string 串0 = 转UTF16LE("中文共享");
    写16(SST负载, 4);
    SST负载.push_back(1);
    SST负载.append(串0);
    写16(SST负载, 8);
    SST负载.push_back(0);
    SST负载.append("ABC");
    写记录(流, 0x00FC, SST负载);
    std::string CONTINUE负载;
    CONTINUE负载.push_back(0);
    CONTINUE负载.append("DEFGH");
    写记录(流, 0x003C, CONTINUE负载);
    写记录(流, 0x000A, {});

    const std::uint32_t 工作表偏移 = static_cast<std::uint32_t>(流.size());
    std::string 表BOF(16, '\0');
    表BOF[0] = 0x00;
    表BOF[1] = 0x06;
    表BOF[2] = 0x10;
    写记录(流, 0x0809, 表BOF);

    auto 写LABELSST = [&](std::uint16_t 行, std::uint16_t 列, std::uint32_t 索引) {
        std::string 负载;
        写16(负载, 行);
        写16(负载, 列);
        写16(负载, 0);
        写32(负载, 索引);
        写记录(流, 0x00FD, 负载);
    };
    写LABELSST(0, 0, 1);
    写LABELSST(0, 1, 0);

    // LABEL 内联 Unicode 字符串
    {
        std::string 负载;
        写16(负载, 1);
        写16(负载, 0);
        写16(负载, 0);
        const std::string 文本16 = 转UTF16LE("内联文本" + 独特词);
        写16(负载, static_cast<std::uint16_t>(文本16.size() / 2));
        负载.push_back(1);
        负载.append(文本16);
        写记录(流, 0x0204, 负载);
    }
    // NUMBER 123.45
    {
        std::string 负载;
        写16(负载, 1);
        写16(负载, 1);
        写16(负载, 0);
        写双精度LE(负载, 123.45);
        写记录(流, 0x0203, 负载);
    }
    // RK 整数 42
    {
        std::string 负载;
        写16(负载, 2);
        写16(负载, 0);
        写16(负载, 0);
        写32(负载, (42u << 2) | 2u);
        写记录(流, 0x027E, 负载);
    }
    // MULRK 7 / 9
    {
        std::string 负载;
        写16(负载, 3);
        写16(负载, 0);
        写16(负载, 0);
        写32(负载, (7u << 2) | 2u);
        写16(负载, 0);
        写32(负载, (9u << 2) | 2u);
        写16(负载, 1);
        写记录(流, 0x00BD, 负载);
    }
    // FORMULA 字符串结果 + STRING
    {
        std::string 负载(20, '\0');
        负载[0] = 4;  // row=4
        负载[2] = 0;
        负载[4] = 0;
        负载[6] = 0;  // result type = string
        负载[12] = static_cast<char>(0xFF);
        负载[13] = static_cast<char>(0xFF);
        写记录(流, 0x0006, 负载);
        std::string 串负载;
        写16(串负载, 4);
        串负载.push_back(1);
        串负载.append(转UTF16LE("公式结果"));
        写记录(流, 0x0207, 串负载);
    }
    // BOOLERR TRUE
    {
        std::string 负载;
        写16(负载, 5);
        写16(负载, 0);
        写16(负载, 0);
        负载.push_back(1);
        负载.push_back(0);
        写记录(流, 0x0205, 负载);
    }
    写记录(流, 0x000A, {});
    for (int 字节 = 0; 字节 < 4; ++字节) {
        流[表名负载偏移 + static_cast<std::size_t>(字节)] = static_cast<char>((工作表偏移 >> (字节 * 8)) & 0xFF);
    }
    流.resize(5000, '\0');  // 走常规 FAT 链（>=4096）
    return 构造CFB({{"Workbook", 流}});
}

// ---------------- PowerPoint 二进制夹具 ----------------

std::string 造PowerPoint二进制(const std::string& 独特词) {
    std::string 容器;
    std::string 文字16 = 转UTF16LE("幻灯片中文标题：" + 独特词);
    std::string 文字记录;
    写16(文字记录, 0);          // recVer=0
    写16(文字记录, 0x0FA0);     // TextCharsAtom
    写32(文字记录, static_cast<std::uint32_t>(文字16.size()));
    文字记录.append(文字16);
    std::string 字节记录;
    写16(字节记录, 0);
    写16(字节记录, 0x0FA8);     // TextBytesAtom
    写32(字节记录, 12);
    字节记录.append("English Text", 12);
    容器.append(文字记录);
    容器.append(字节记录);
    std::string 顶层;
    写16(顶层, 0x000F);          // recVer=0xF 容器
    写16(顶层, 0x03E8);
    写32(顶层, static_cast<std::uint32_t>(容器.size()));
    顶层.append(容器);
    return 构造CFB({{"PowerPoint Document", 顶层}});
}

// ---------------- OOXML 夹具 ----------------

std::string 造WordXML夹具(const std::string& 独特词) {
    const std::string 正文XML =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>"
        "<w:p><w:r><w:t>第一段 &amp; 实体 &#x4E2D;文 " + 独特词 + "</w:t><w:tab/><w:t>制表后</w:t></w:r></w:p>"
        "<w:p><w:r><w:t xml:space=\"preserve\">第二段 &lt;标签&gt;</w:t><w:br/><w:t>换行后</w:t></w:r></w:p>"
        "</w:body></w:document>";
    const std::string 页眉XML =
        "<w:hdr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:p><w:r><w:t>页眉内容</w:t></w:r></w:p></w:hdr>";
    return 构造ZIP({
        {"word/header1.xml", 页眉XML},
        {"word/document.xml", 正文XML},
    });
}

std::string 造ExcelXML夹具(const std::string& 独特词) {
    const std::string 共享串XML =
        "<sst><si><t>共享甲</t></si>"
        "<si><r><t>富文本</t></r><r><t>乙</t></r></si>"
        "<si><t xml:space=\"preserve\"> 带空格 </t></si>"
        "<si><t>" + 独特词 + "</t></si></sst>";
    const std::string 工作簿XML =
        "<workbook><sheets><sheet name=\"汇总表\" sheetId=\"1\" r:id=\"rId1\"/>"
        "<sheet name=\"明细 &amp; 表\" sheetId=\"2\" r:id=\"rId2\"/></sheets></workbook>";
    const std::string 表1XML =
        "<worksheet><sheetData>"
        "<row r=\"1\"><c r=\"A1\" t=\"s\"><v>0</v></c><c r=\"B1\" t=\"s\"><v>2</v></c>"
        "<c r=\"C1\"><v>42.5</v></c><c r=\"D1\" t=\"str\"><v>缓存公式</v></c></row>"
        "</sheetData></worksheet>";
    const std::string 表2XML =
        "<worksheet><sheetData>"
        "<row r=\"1\"><c r=\"A1\" t=\"s\"><v>1</v></c>"
        "<c r=\"B1\" t=\"inlineStr\"><is><t>内联单元格</t></is></c>"
        "<c r=\"C1\" t=\"b\"><v>1</v></c>"
        "<c r=\"D1\" t=\"s\"><v>3</v></c></row>"
        "</sheetData></worksheet>";
    return 构造ZIP({
        {"xl/worksheets/sheet2.xml", 表2XML},
        {"xl/worksheets/sheet1.xml", 表1XML},
        {"xl/workbook.xml", 工作簿XML},
        {"xl/sharedStrings.xml", 共享串XML},
    });
}

std::string 造PowerPointXML夹具(const std::string& 独特词) {
    const std::string 页2 =
        "<p:sld><p:cSld><p:spTree><p:sp><p:txBody>"
        "<a:p><a:r><a:t>第二页文字 " + 独特词 + "</a:t></a:r></a:p>"
        "</p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
    const std::string 页10 =
        "<p:sld><p:cSld><p:spTree><p:sp><p:txBody>"
        "<a:p><a:r><a:t>第十页文字</a:t></a:r></a:p>"
        "</p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
    return 构造ZIP({
        {"ppt/slides/slide10.xml", 页10},
        {"ppt/slides/slide2.xml", 页2},
    });
}

// ---------------- 单测 ----------------

void 测试UTF与Deflate() {
    using namespace 迅捷搜::存储::文档抽取;
    {
        文本输出 输出(64);
        const unsigned char 代理对[] = {0x3D, 0xD8, 0x00, 0xDE};
        输出.追加UTF16LE(代理对, sizeof(代理对));
        断言(输出.文本() == "\xF0\x9F\x98\x80", "UTF-16LE 代理对转 UTF-8");
        const unsigned char 欧元[] = {0x80};
        输出.追加CP1252(欧元, sizeof(欧元));
        断言(含(输出.文本(), "\xE2\x82\xAC"), "CP1252 0x80 → 欧元符号");
        const unsigned char 重音[] = {0xE9};
        输出.追加Latin1(重音, sizeof(重音));
        断言(含(输出.文本(), "\xC3\xA9"), "Latin-1 0xE9 → é");
        文本输出 小(4);
        小.追加UTF8("中文");
        断言(小.文本() == "中", "UTF-8 上限截断在字符边界");
        断言(小.已满(), "截断后标记已满");
        文本输出 数值(32);
        数值.追加数值(123.45);
        断言(数值.文本() == "123.45", "数值 to_chars 输出");
        文本输出 整数(32);
        整数.追加数值(42.0);
        断言(整数.文本() == "42", "整数值输出为整数文本");
    }
    {
        const char 压缩字节[] = {
            '\x73', '\x49', '\x4D', '\xCB', '\x49', '\x2C', '\x49', '\x7D', '\xB6', '\xB5', '\xFB', '\xC5', '\xFA',
            '\xA9', '\xEF', '\xF7', '\xCC', '\x7A', '\xB1', '\xBF', '\xF5', '\x59', '\xEF', '\xF6', '\x67', '\x13',
            '\xE6', '\x3C', '\x9B', '\xD6', '\xFE', '\x6C', '\xE1', '\xE2', '\x67', '\x5D', '\x7B', '\x9F', '\xF6',
            '\x4F', '\x73', '\x19', '\x55', '\x34', '\x1A', '\x04', '\xD3', '\x86', '\x6C', '\x10', '\x00', '\x00'};
        std::string 原文;
        for (int 次数 = 0; 次数 < 20; ++次数) {
            原文 += "Deflate测试：迅捷搜文档抽取";
        }
        std::string 解压结果;
        const auto 结果 = 解压裸Deflate(reinterpret_cast<const unsigned char*>(压缩字节), sizeof(压缩字节), 解压结果,
                                      1024 * 1024, {});
        断言(结果 == 解压结果::成功, "裸 deflate 解压成功");
        断言(解压结果 == 原文, "裸 deflate 解压内容一致");
        std::string 小输出;
        断言(解压裸Deflate(reinterpret_cast<const unsigned char*>(压缩字节), sizeof(压缩字节), 小输出, 100, {}) ==
                   解压结果::超出上限,
               "裸 deflate 输出上限生效");
        std::string 取消输出;
        断言(解压裸Deflate(reinterpret_cast<const unsigned char*>(压缩字节), sizeof(压缩字节), 取消输出,
                          1024 * 1024, []() { return true; }) == 解压结果::已取消,
               "裸 deflate 取消立即返回");
        std::string 坏流;
        const unsigned char 坏字节[4] = {0xFF, 0xFF, 0xFF, 0xFF};
        断言(解压裸Deflate(坏字节, sizeof(坏字节), 坏流, 1000, {}) == 解压结果::流损坏, "坏 deflate 流返回损坏");
    }
}

void 测试OOXML抽取() {
    using namespace 迅捷搜::存储;
    {
        const std::string 包 = 造WordXML夹具("独特苹果");
        std::string 文本;
        断言(抽取文档文本("报告.DOCX", 包, 文本), "docx 抽取成功（扩展名大小写不敏感）");
        断言(含(文本, "第一段 & 实体 中文 独特苹果"), "docx 实体解码与正文");
        断言(含(文本, "制表后"), "docx w:t 后续片段");
        断言(含(文本, "\t制表后"), "docx w:tab 制表符");
        断言(含(文本, "第二段 <标签>"), "docx 转义实体");
        断言(含(文本, "\n换行后"), "docx w:br 换行");
        if (!含(文本, "页眉内容")) {
            std::printf("  [调试] docx 抽取文本：%s\n", 文本.c_str());
        }
        断言(含(文本, "页眉内容"), "docx 页眉部件");
        断言(!含(文本, "\r"), "输出无 CR");
    }
    {
        // deflate 压缩的 docx：直接内嵌 zlib 生成的裸 deflate 数据
        const unsigned char 压缩XML[] = {
            0xB3, 0x29, 0xB7, 0x4A, 0xC9, 0x4F, 0x2E, 0xCD, 0x4D, 0xCD, 0x2B, 0xB1, 0xB3, 0x29, 0xB7, 0x4A,
            0xCA, 0x4F, 0xA9, 0x04, 0xD1, 0x05, 0x20, 0xA2, 0x08, 0x44, 0x94, 0xD8, 0x3D, 0xED, 0xEB, 0x7E,
            0xBE, 0x67, 0xE5, 0xD3, 0x9E, 0xD6, 0x67, 0x6B, 0x17, 0x3F, 0x9B, 0xD6, 0x6E, 0xA3, 0x0F, 0x12,
            0x04, 0x91, 0x45, 0x60, 0xB2, 0x00, 0x4C, 0x42, 0x34, 0xEA, 0x23, 0x99, 0x06, 0x00};
        Zip夹具项 项;
        项.名 = "word/document.xml";
        项.方法 = 8;
        项.数据 = "<w:document><w:body><w:p><w:r><w:t>压缩包正文</w:t></w:r></w:p></w:body></w:document>";
        项.压缩数据.assign(reinterpret_cast<const char*>(压缩XML), sizeof(压缩XML));
        const std::string 包 = 构造ZIP({项});
        std::string 文本;
        断言(抽取文档文本("压缩.docx", 包, 文本), "deflate 条目 docx 抽取成功");
        断言(含(文本, "压缩包正文"), "deflate 条目正文内容");
    }
    {
        const std::string 包 = 造ExcelXML夹具("独特香蕉");
        std::string 文本;
        断言(抽取文档文本("表格.xlsx", 包, 文本), "xlsx 抽取成功");
        断言(含(文本, "[Excel 工作表：汇总表]"), "xlsx 工作表名1");
        断言(含(文本, "[Excel 工作表：明细 & 表]"), "xlsx 工作表名2 实体解码");
        断言(含(文本, "共享甲"), "xlsx 共享串");
        断言(含(文本, "富文本乙"), "xlsx 富文本共享串拼接");
        断言(含(文本, " 带空格 "), "xlsx 保留空格");
        断言(含(文本, "42.5"), "xlsx 数值单元格");
        断言(含(文本, "缓存公式"), "xlsx t=str 单元格");
        断言(含(文本, "内联单元格"), "xlsx inlineStr 单元格");
        断言(含(文本, "TRUE"), "xlsx 布尔单元格");
        断言(含(文本, "独特香蕉"), "xlsx 共享串含独特词");
        const auto 位置1 = 文本.find("汇总表");
        const auto 位置2 = 文本.find("明细 & 表");
        断言(位置1 != std::string::npos && 位置2 != std::string::npos && 位置1 < 位置2, "xlsx 工作表按编号排序");
    }
    {
        const std::string 包 = 造PowerPointXML夹具("独特葡萄");
        std::string 文本;
        断言(抽取文档文本("幻灯片.pptx", 包, 文本), "pptx 抽取成功");
        断言(含(文本, "第二页文字 独特葡萄"), "pptx 第 2 页文字");
        断言(含(文本, "第十页文字"), "pptx 第 10 页文字");
        const auto 位置2 = 文本.find("[PPT 第 2 页]");
        const auto 位置10 = 文本.find("[PPT 第 10 页]");
        断言(位置2 != std::string::npos && 位置10 != std::string::npos && 位置2 < 位置10, "pptx 幻灯片按数字排序");
    }
    {
        // 加密 docx 实际是 CFB 容器（EncryptionInfo/EncryptedPackage）→ 识别失败且输出清空
        const std::string 加密包 = 构造CFB({{"EncryptionInfo", "加密元数据"}, {"EncryptedPackage", "密文数据"}});
        std::string 文本 = "残留内容";
        断言(!抽取文档文本("加密.docx", 加密包, 文本), "加密 docx 返回失败");
        断言(文本.empty(), "失败时输出清空");
        std::string 坏文本 = "残留内容";
        断言(!抽取文档文本("坏.docx", "PK\x03\x04不是完整zip", 坏文本), "损坏 zip 返回失败");
        断言(坏文本.empty(), "损坏 zip 输出清空");
        std::string 占位 = "残留内容";
        断言(!抽取文档文本("普通.txt", 造WordXML夹具("x"), 占位), "非文档扩展名直接拒绝");
        断言(占位.empty(), "非文档扩展名输出清空");
    }
    {
        const std::string 包 = 造WordXML夹具("截断词");
        std::string 小;
        断言(抽取文档文本("截断.docx", 包, 小, 6), "上限截断仍返回成功");
        断言(小.size() <= 6, "上限截断字节数不超上限");
        断言(小 == "\n第", "上限截断按 UTF-8 字符边界保留完整字符");
        std::string 取消文本 = "残留";
        断言(!抽取文档文本("取消.docx", 包, 取消文本, 文档正文上限, []() { return true; }), "取消返回失败");
        断言(取消文本.empty(), "取消时输出清空");
    }
}

void 测试旧版二进制抽取() {
    using namespace 迅捷搜::存储;
    {
        const std::string 包 = 造Word二进制("独特旧文档");
        std::string 文本;
        断言(抽取文档文本("旧文档.doc", 包, 文本), "doc 抽取成功");
        断言(含(文本, "中文正文第一段：独特旧文档"), "doc UTF-16LE 片段");
        断言(含(文本, "Compressed Piece"), "doc 压缩单字节片段");
        断言(含(文本, "表格单元A\tB\t制表"), "doc 单元格/制表控制符映射");
        断言(含(文本, "链接显示文字"), "doc 域结果保留");
        断言(!含(文本, "HYPERLINK") && !含(文本, "隐藏指令"), "doc 域指令段跳过");
        断言(!含(文本, "\r"), "doc 输出无 CR");
    }
    {
        const std::string 包 = 造Excel二进制("独特旧表格");
        std::string 文本;
        断言(抽取文档文本("旧表格.xls", 包, 文本), "xls 抽取成功");
        断言(含(文本, "销售表"), "xls 工作表名");
        断言(含(文本, "ABCDEFGH"), "xls SST 跨 CONTINUE 拼接");
        断言(含(文本, "中文共享"), "xls SST UTF-16LE 共享串");
        断言(含(文本, "内联文本独特旧表格"), "xls LABEL 内联串");
        断言(含(文本, "123.45"), "xls NUMBER 数值");
        断言(含(文本, "42"), "xls RK 整数");
        断言(含(文本, "7") && 含(文本, "9"), "xls MULRK 多值");
        断言(含(文本, "公式结果"), "xls FORMULA+STRING");
        断言(含(文本, "TRUE"), "xls BOOLERR");
        断言(含(文本, "ABCDEFGH\t中文共享"), "xls 同行单元格以制表符分隔");
    }
    {
        const std::string 包 = 造PowerPoint二进制("独特旧演示");
        std::string 文本;
        断言(抽取文档文本("旧演示.ppt", 包, 文本), "ppt 抽取成功");
        断言(含(文本, "幻灯片中文标题：独特旧演示"), "ppt TextCharsAtom UTF-16LE");
        断言(含(文本, "English Text"), "ppt TextBytesAtom");
    }
    {
        // 扩展名为 .doc 但实际是 docx（ZIP）也应按容器识别
        const std::string 包 = 造WordXML夹具("改名文档");
        std::string 文本;
        断言(抽取文档文本("改名.doc", 包, 文本), "doc 扩展名 + ZIP 容器按 OOXML 抽取");
        断言(含(文本, "改名文档"), "改名文档正文");
        // 非 Office 扩展名不被当作文档
        std::string 占位 = "x";
        断言(!抽取文档文本("说明.docx.txt", 造WordXML夹具("x"), 占位), "多后缀取最后扩展名");
        断言(占位.empty(), "多后缀非文档输出清空");
    }
}

int 跑SQL(xjs_result* 结果, const std::string& sql) {
    int 指纹 = -1;
    std::thread 线程([&] { 指纹 = xjs_result_Query(结果, sql.c_str(), 2, nullptr, TRUE); });
    线程.join();
    return 指纹;
}

int 跑筛选搜索(xjs_result* 结果, const std::string& 关键词, const std::string& 筛选JSON) {
    int 指纹 = -1;
    std::thread 线程([&] {
        指纹 = xjs_result_Query(结果, 关键词.c_str(), XJS_KEYWORD_WILDCARD, 筛选JSON.c_str(), TRUE);
    });
    线程.join();
    return 指纹;
}

bool 查询单个文件(xjs_result* 结果, const std::string& sql, const char* 期望文件) {
    const int 指纹 = 跑SQL(结果, sql);
    if (指纹 <= 0) {
        return false;
    }
    if (xjs_result_GetSQLRowCount(结果) != 1) {
        return false;
    }
    const char* 值 = xjs_result_GetSQLTextValue(结果, 0, 0);
    return 值 != nullptr && std::strcmp(值, 期望文件) == 0;
}

struct 读取前回调状态 {
    std::mutex 锁;
    int 次数 = 0;
    int 命中次数 = 0;
    int 最近指纹 = 0;
    int 最近ID = -1;
    long long 最近大小 = 0;
    int 动作 = 0;
    std::string 目标后缀;
    std::string 最近路径;
};

int XJS_CALL 读取前回调(void* 用户, xjs_engine*, xjs_result*, int 搜索指纹, int 文件ID,
                        const char* 文件路径, long long 文件大小) {
    auto* 状态 = static_cast<读取前回调状态*>(用户);
    const std::string 路径 = 文件路径 != nullptr ? 文件路径 : "";
    std::lock_guard<std::mutex> 守卫(状态->锁);
    ++状态->次数;
    if (状态->最近指纹 == 0) {
        状态->最近指纹 = 搜索指纹;
    }
    const bool 目标 = 状态->目标后缀.empty() ||
                      (路径.size() >= 状态->目标后缀.size() &&
                       路径.compare(路径.size() - 状态->目标后缀.size(), 状态->目标后缀.size(),
                                  状态->目标后缀) == 0);
    if (!目标) {
        return 0;
    }
    ++状态->命中次数;
    状态->最近指纹 = 搜索指纹;
    状态->最近ID = 文件ID;
    状态->最近路径 = 路径;
    状态->最近大小 = 文件大小;
    return 状态->动作;
}

struct 读取后记录 {
    int 指纹 = 0;
    int ID = -1;
    std::string 路径;
    int 状态 = XJS_CONTENT_READ_OK;
    long long 正文字节 = 0;
    long long 耗时毫秒 = -1;
};

struct 读取后回调状态 {
    std::mutex 锁;
    std::vector<读取后记录> 记录;
    int 次数 = 0;
};

void XJS_CALL 读取后回调(void* 用户, xjs_engine*, xjs_result*, int 搜索指纹, int 文件ID,
                        const char* 文件路径, int 状态, long long 正文字节, long long 耗时毫秒) {
    auto* 表 = static_cast<读取后回调状态*>(用户);
    std::lock_guard<std::mutex> 守卫(表->锁);
    ++表->次数;
    读取后记录 项;
    项.指纹 = 搜索指纹;
    项.ID = 文件ID;
    项.路径 = 文件路径 != nullptr ? 文件路径 : "";
    项.状态 = 状态;
    项.正文字节 = 正文字节;
    项.耗时毫秒 = 耗时毫秒;
    表->记录.push_back(std::move(项));
}

// 取最近一条路径含片段且状态匹配的记录（期望状态 < 0 表示任意状态）。
bool 取读取后记录(const 读取后回调状态& 表, std::string_view 路径片段, int 期望状态,
               读取后记录& 出) {
    std::lock_guard<std::mutex> 守卫(const_cast<std::mutex&>(表.锁));
    for (auto 轮 = 表.记录.rbegin(); 轮 != 表.记录.rend(); ++轮) {
        if ((期望状态 < 0 || 轮->状态 == 期望状态) && 含(轮->路径, 路径片段)) {
            出 = *轮;
            return true;
        }
    }
    return false;
}

void 测试引擎端到端() {
    namespace fs = std::filesystem;
    std::error_code 错误;
    const auto 时间 = std::chrono::steady_clock::now().time_since_epoch().count();
    auto 从UTF8 = [](const std::string& 文本) {
        const std::u8string 字节(reinterpret_cast<const char8_t*>(文本.data()), 文本.size());
        return fs::path(字节);
    };
    // 不能放系统临时目录：Windows 默认黑名单屏蔽 %LOCALAPPDATA%\Temp\*，FileContent 会读不到。
    const fs::path 根 = fs::current_path() / 从UTF8("xjs_doc_extract_" + std::to_string(时间));
    fs::remove_all(根, 错误);
    fs::create_directories(根, 错误);
    auto 写文件到 = [&](const fs::path& 路径, const std::string& 内容) {
        std::ofstream 文件(路径, std::ios::binary | std::ios::trunc);
        文件.write(内容.data(), static_cast<std::streamsize>(内容.size()));
    };
    auto 写文件 = [&](const std::string& 名, const std::string& 内容) { 写文件到(根 / 从UTF8(名), 内容); };
    写文件("报告.docx", 造WordXML夹具("独特苹果关键词DOCX"));
    写文件("表格.xlsx", 造ExcelXML夹具("独特香蕉关键词XLSX"));
    写文件("旧文档.doc", 造Word二进制("独特旧文档关键词DOC"));
    写文件("旧表格.xls", 造Excel二进制("独特旧表格关键词XLS"));
    写文件("幻灯片.pptx", 造PowerPointXML夹具("独特葡萄关键词PPTX"));
    写文件("旧演示.ppt", 造PowerPoint二进制("独特旧演示关键词PPT"));
    写文件("普通.txt", "普通文本内容");
    写文件("特殊.cust", "独特绕过白名单词BYPASS");
    写文件("伪装.docx", "伪装关键词不是压缩包也不是复合文档");
    写文件("损坏.docx", "PK\x03\x04损坏的压缩包内容");
    // 回归：不同目录下的同名目录/同名文件（如 node_modules/node_modules、多个 index.js）必须共享名字池槽位，
    // 否则按路径反查会因行引用的槽位与查重槽位不一致而失败；顺带覆盖深层相对路径的父链拼接。
    const fs::path 重复甲目录 = 根 / 从UTF8("重复甲") / 从UTF8("子");
    const fs::path 重复乙目录 = 根 / 从UTF8("重复乙") / 从UTF8("子");
    fs::create_directories(重复甲目录, 错误);
    fs::create_directories(重复乙目录, 错误);
    写文件到(重复甲目录 / 从UTF8("同名.txt"), "重复目录甲独特内容");
    写文件到(重复乙目录 / 从UTF8("同名.txt"), "重复目录乙独特内容");
    auto 转路径串 = [](const fs::path& 路径) {
        const std::u8string 字节 = 路径.u8string();
        return std::string(字节.begin(), 字节.end());
    };
    const std::string 重复甲路径 = 转路径串(重复甲目录 / 从UTF8("同名.txt"));
    const std::string 重复乙路径 = 转路径串(重复乙目录 / 从UTF8("同名.txt"));

    std::string 转义;
    const std::u8string 根UTF8 = 根.u8string();
    const std::string 特殊路径 = [&] {
        const std::u8string 字节 = (根 / 从UTF8("特殊.cust")).u8string();
        return std::string(字节.begin(), 字节.end());
    }();
    for (const char 字符 : std::string(根UTF8.begin(), 根UTF8.end())) {
        if (字符 == '\\' || 字符 == '"') {
            转义.push_back('\\');
        }
        转义.push_back(字符);
    }
    const std::string 路径JSON = "[\"" + 转义 + "\"]";

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "端到端：xjs_Create");
    if (引擎 == nullptr) {
        fs::remove_all(根, 错误);
        return;
    }
    {
        const char* 限制 = xjs_db_GetFileReadLimitJSON(引擎);
        const char* const 办公扩展[] = {
            "*.doc",  "*.dot",  "*.docx", "*.docm", "*.dotx", "*.dotm", "*.xls",  "*.xlt",  "*.xlsx",
            "*.xlsm", "*.xltx", "*.xltm", "*.ppt",  "*.pot",  "*.pptx", "*.pptm", "*.potx", "*.potm"};
        bool 办公扩展齐全 = true;
        for (const char* 扩展 : 办公扩展) {
            const std::string 片段 = std::string("\"通配符\":\"") + 扩展 + "\"";
            办公扩展齐全 = 办公扩展齐全 && std::strstr(限制, 片段.c_str()) != nullptr;
        }
        断言(限制 != nullptr && std::strstr(限制, "\"读取大小限制\":5") != nullptr && 办公扩展齐全,
             "默认读取限制：单文件 5MB，默认白名单含 Office 扩展名");
    }
    断言(xjs_db_ScanPath(引擎, 路径JSON.c_str(), FALSE) == TRUE, "端到端：扫描夹具目录");
    断言(xjs_db_GetFileCount(引擎) >= 9, "端到端：夹具入库数量");
    {
        const int 重复甲ID = xjs_db_GetFileIdByPath(引擎, 重复甲路径.c_str());
        const int 重复乙ID = xjs_db_GetFileIdByPath(引擎, 重复乙路径.c_str());
        断言(重复甲ID >= 0 && 重复乙ID >= 0 && 重复甲ID != 重复乙ID,
             "端到端：不同目录同名目录与同名文件按路径反查命中且互相区分");
    }

    xjs_result* 结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr, "端到端：创建结果对象");
    if (结果 != nullptr) {
        断言(查询单个文件(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'", "报告.docx"),
             "端到端：docx FileContent 命中");
        断言(查询单个文件(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特香蕉关键词XLSX%'", "表格.xlsx"),
             "端到端：xlsx FileContent 命中");
        断言(查询单个文件(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特旧文档关键词DOC%'", "旧文档.doc"),
             "端到端：doc FileContent 命中");
        断言(查询单个文件(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特旧表格关键词XLS%'", "旧表格.xls"),
             "端到端：xls FileContent 命中");
        断言(查询单个文件(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特葡萄关键词PPTX%'", "幻灯片.pptx"),
             "端到端：pptx FileContent 命中");
        断言(查询单个文件(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特旧演示关键词PPT%'", "旧演示.ppt"),
             "端到端：ppt FileContent 命中");
        {
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%伪装关键词%'");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 0, "端到端：伪装 docx 不命中");
        }
        {
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%普通文本内容%'");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 &&
                     std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "普通.txt") == 0,
                 "端到端：普通文本 FileContent 命中（对照）");
        }
        {
            const int 指纹 = 跑SQL(结果, "SELECT FileContent FROM alltable WHERE FName = '旧文档.doc'");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1, "端到端：SELECT FileContent 返回 1 行");
            const char* 内容 = xjs_result_GetSQLTextValue(结果, 0, 0);
            断言(内容 != nullptr && 含(内容, "独特旧文档关键词DOC") && 含(内容, "链接显示文字"),
                 "端到端：SELECT FileContent 是抽取后的正文");
            if (内容 != nullptr) {
                const std::string 摘要 = 迅捷搜::工具::计算MD5大写(std::string_view(内容));
                const std::string 摘要SQL = 摘要;
                const std::string WHERE句 =
                    "SELECT FName FROM alltable WHERE FName = '旧文档.doc' AND MD5(FileContent) = '" + 摘要SQL + "'";
                const int 谓词指纹 = 跑SQL(结果, WHERE句);
                断言(谓词指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 &&
                         std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "旧文档.doc") == 0,
                     "端到端：WHERE MD5(FileContent) 按抽取正文求值");
                const int 投影指纹 = 跑SQL(结果, "SELECT MD5(FileContent) FROM alltable WHERE FName = '旧文档.doc'");
                const char* 投影摘要 = xjs_result_GetSQLTextValue(结果, 0, 0);
                断言(投影指纹 > 0 && 投影摘要 != nullptr && 摘要 == 投影摘要,
                     "端到端：SELECT MD5(FileContent) 与正文同口径");
            }
        }
        {
            // 精确搜索：docx 里的页眉/符号不应把 docx 的独特词带到其它文件
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%' ORDER BY FName");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1, "端到端：docx 关键词唯一命中");
        }
        {
            // 即将读取文件内容回调：默认白名单外的 特殊.cust 不参与内容搜索
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特绕过白名单词BYPASS%'");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 0,
                 "读取前回调：未注册时白名单外文件不参与内容搜索");
        }
        {
            // 返回 2：跳过黑白名单限制参与搜索
            读取前回调状态 状态;
            状态.动作 = XJS_BEFORE_READ_CONTENT_BYPASS_LIMIT;
            状态.目标后缀 = "特殊.cust";
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, reinterpret_cast<const void*>(&读取前回调), &状态) == TRUE,
                 "读取前回调：注册返回 2 回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特绕过白名单词BYPASS%'");
            断言(指纹 > 0 && 状态.次数 > 0 && 状态.命中次数 == 1 &&
                     状态.最近指纹 == 指纹 && 状态.最近ID >= 0 && 状态.最近大小 >= 0 &&
                     含(状态.最近路径, "特殊.cust"),
                 "读取前回调：返回 2 的参数与命中白名单外文件");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 &&
                     std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "特殊.cust") == 0,
                 "读取前回调：返回 2 跳过白名单后读到正文");
        }
        {
            // 非SQL“内容包含”过滤同样走读取前回调
            读取前回调状态 状态;
            状态.动作 = XJS_BEFORE_READ_CONTENT_BYPASS_LIMIT;
            状态.目标后缀 = "特殊.cust";
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, reinterpret_cast<const void*>(&读取前回调), &状态) == TRUE,
                 "读取前回调：注册内容包含过滤返回 2 回调");
            const int 指纹 = 跑筛选搜索(结果, "*", R"json({"内容包含":"独特绕过白名单词BYPASS"})json");
            const int 特殊ID = xjs_db_GetFileIdByPath(引擎, 特殊路径.c_str());
            断言(指纹 > 0 && 状态.命中次数 == 1 && 特殊ID >= 0 &&
                     xjs_result_GetCount(结果) == 1 && xjs_result_GetFileId(结果, 0) == 特殊ID,
                 "读取前回调：内容包含过滤返回 2 跳过白名单命中");
        }
        {
            读取前回调状态 状态;
            状态.动作 = XJS_BEFORE_READ_CONTENT_FORCE_MATCH;
            状态.目标后缀 = "特殊.cust";
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, reinterpret_cast<const void*>(&读取前回调), &状态) == TRUE,
                 "读取前回调：注册内容包含过滤返回 3 回调");
            const int 指纹 = 跑筛选搜索(结果, "*", R"json({"内容包含":"根本不存在的强制命中词"})json");
            const int 特殊ID = xjs_db_GetFileIdByPath(引擎, 特殊路径.c_str());
            断言(指纹 > 0 && 状态.命中次数 == 1 && 特殊ID >= 0 &&
                     xjs_result_GetCount(结果) == 1 && xjs_result_GetFileId(结果, 0) == 特殊ID,
                 "读取前回调：内容包含过滤返回 3 无条件命中");
        }
        {
            // 返回 1：禁止读取搜索（不命中）
            读取前回调状态 状态;
            状态.动作 = XJS_BEFORE_READ_CONTENT_FORBID;
            状态.目标后缀 = "报告.docx";
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, reinterpret_cast<const void*>(&读取前回调), &状态) == TRUE,
                 "读取前回调：注册返回 1 回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'");
            断言(指纹 > 0 && 状态.命中次数 >= 1 && 状态.最近指纹 == 指纹 &&
                     含(状态.最近路径, "报告.docx") && 状态.最近大小 >= 0,
                 "读取前回调：返回 1 触发参数");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 0,
                 "读取前回调：返回 1 禁止读取后不命中");
        }
        {
            // 返回 3：无条件命中（引擎不读文件）；目标文件在白名单外也能命中
            读取前回调状态 状态;
            状态.动作 = XJS_BEFORE_READ_CONTENT_FORCE_MATCH;
            状态.目标后缀 = "特殊.cust";
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, reinterpret_cast<const void*>(&读取前回调), &状态) == TRUE,
                 "读取前回调：注册返回 3 回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%根本不存在的强制命中词%'");
            断言(指纹 > 0 && 状态.命中次数 == 1 && 状态.最近指纹 == 指纹 &&
                     状态.最近ID >= 0 && 状态.最近大小 >= 0 && 含(状态.最近路径, "特殊.cust"),
                 "读取前回调：返回 3 触发参数");
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 &&
                     std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "特殊.cust") == 0,
                 "读取前回调：返回 3 无需读盘直接命中");
            const int 其它指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%强制命中%' AND FName = '不存在.docx'");
            断言(其它指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 0,
                 "读取前回调：返回 3 不绕过其它非内容条件");
        }
        {
            // 注销回调后恢复正常；非法返回值按 0 处理
            读取前回调状态 状态;
            状态.动作 = 99;
            状态.目标后缀 = "报告.docx";
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, reinterpret_cast<const void*>(&读取前回调), &状态) == TRUE,
                 "读取前回调：注册非法返回值回调");
             const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'");
            断言(指纹 > 0 && 状态.命中次数 >= 1 && xjs_result_GetSQLRowCount(结果) == 1 &&
                     std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "报告.docx") == 0,
                 "读取前回调：其它返回值按 0 保持默认");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取前回调：注销回调");
            const int 再查指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'");
            断言(再查指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1,
                 "读取前回调：注销后默认内容搜索恢复");
        }
        {
            // 只注册读取后回调（不注册读取前回调）：状态、正文字节数、耗时与搜索指纹
            读取后回调状态 状态;
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取后回调), &状态) == TRUE,
                 "读取后回调：注册回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'");
            读取后记录 记;
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1,
                 "读取后回调：只注册后回调不影响 SQL 命中");
            断言(取读取后记录(状态, "报告.docx", XJS_CONTENT_READ_OK, 记) &&
                     记.指纹 == 指纹 && 记.ID >= 0 && 记.正文字节 > 0 && 记.耗时毫秒 >= 0 &&
                     含(记.路径, "报告.docx"),
                 "读取后回调：docx 成功状态/指纹/正文字节/耗时参数");
            断言(取读取后记录(状态, "损坏.docx", XJS_CONTENT_READ_EXTRACT_FAILED, 记) &&
                     记.正文字节 == 0,
                 "读取后回调：损坏文档报告抽取失败");
            断言(取读取后记录(状态, "伪装.docx", XJS_CONTENT_READ_EXTRACT_FAILED, 记) &&
                     记.正文字节 == 0,
                 "读取后回调：伪装文档报告抽取失败");
            断言(取读取后记录(状态, "特殊.cust", XJS_CONTENT_READ_RULE_SKIPPED, 记) &&
                     记.正文字节 == 0,
                 "读取后回调：默认名单外报告规则跳过");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：注销回调");
        }
        {
            // 读取前返回 2（跳过名单）后读取成功，触发读取后成功状态
            读取前回调状态 前;
            前.动作 = XJS_BEFORE_READ_CONTENT_BYPASS_LIMIT;
            前.目标后缀 = "特殊.cust";
            读取后回调状态 后;
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取前回调), &前) == TRUE,
                 "读取后回调：注册返回 2 的读取前回调");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取后回调), &后) == TRUE,
                 "读取后回调：注册配套读取后回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特绕过白名单词BYPASS%'");
            读取后记录 记;
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 &&
                     std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "特殊.cust") == 0,
                 "读取后回调：读取前返回 2 后仍命中名单外文件");
            断言(取读取后记录(后, "特殊.cust", XJS_CONTENT_READ_OK, 记) && 记.指纹 == 指纹 &&
                     记.ID >= 0 && 记.正文字节 > 0 && 记.耗时毫秒 >= 0,
                 "读取后回调：读取前返回 2 绕过名单读取成功");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, nullptr, nullptr) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：注销成对回调");
        }
        {
            // 读取前返回 1（禁止读取）不读盘，目标文件不得出现读取后回调
            读取前回调状态 前;
            前.动作 = XJS_BEFORE_READ_CONTENT_FORBID;
            前.目标后缀 = "报告.docx";
            读取后回调状态 后;
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取前回调), &前) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT,
                                          reinterpret_cast<const void*>(&读取后回调), &后) == TRUE,
                 "读取后回调：注册返回 1 的读取前回调与后回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'");
            读取后记录 记;
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 0,
                 "读取后回调：读取前返回 1 仍不命中");
            断言(前.命中次数 >= 1 && !取读取后记录(后, "报告.docx", -1, 记),
                 "读取后回调：读取前返回 1 未读盘不触发目标后回调");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, nullptr, nullptr) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：注销返回 1 测试回调");
        }
        {
            // 读取前返回 3（无条件命中）不读盘，也不得触发目标文件的读取后回调
            读取前回调状态 前;
            前.动作 = XJS_BEFORE_READ_CONTENT_FORCE_MATCH;
            前.目标后缀 = "特殊.cust";
            读取后回调状态 后;
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取前回调), &前) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT,
                                          reinterpret_cast<const void*>(&读取后回调), &后) == TRUE,
                 "读取后回调：注册返回 3 的读取前回调与后回调");
            const int 指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%根本不存在的强制命中词%'");
            读取后记录 记;
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 &&
                     std::strcmp(xjs_result_GetSQLTextValue(结果, 0, 0), "特殊.cust") == 0,
                 "读取后回调：读取前返回 3 无条件命中");
            断言(前.命中次数 == 1 && !取读取后记录(后, "特殊.cust", -1, 记),
                 "读取后回调：读取前返回 3 未读盘不触发目标后回调");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, nullptr, nullptr) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：注销返回 3 测试回调");
        }
        {
            // 非 SQL 的“内容包含”过滤也触发读取后回调（读取前返回 2 绕过名单后成功）
            读取前回调状态 前;
            前.动作 = XJS_BEFORE_READ_CONTENT_BYPASS_LIMIT;
            前.目标后缀 = "特殊.cust";
            读取后回调状态 后;
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取前回调), &前) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT,
                                          reinterpret_cast<const void*>(&读取后回调), &后) == TRUE,
                 "读取后回调：注册内容包含过滤回调");
            const int 指纹 = 跑筛选搜索(结果, "*", R"json({"内容包含":"独特绕过白名单词BYPASS"})json");
            const int 特殊ID = xjs_db_GetFileIdByPath(引擎, 特殊路径.c_str());
            读取后记录 记;
            断言(指纹 > 0 && 特殊ID >= 0 && xjs_result_GetCount(结果) == 1 &&
                     xjs_result_GetFileId(结果, 0) == 特殊ID,
                 "读取后回调：内容包含过滤仍命中名单外文件");
            断言(取读取后记录(后, "特殊.cust", XJS_CONTENT_READ_OK, 记) && 记.指纹 == 指纹 &&
                     记.ID >= 0 && 记.正文字节 > 0 && 记.耗时毫秒 >= 0,
                 "读取后回调：内容包含过滤读取成功触发后回调");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, nullptr, nullptr) == TRUE &&
                     xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：注销内容包含过滤回调");
        }
        {
            // 纯 SELECT FileContent 投影不按内容条件求值，不触发读取后回调
            读取后回调状态 后;
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT,
                                       reinterpret_cast<const void*>(&读取后回调), &后) == TRUE,
                 "读取后回调：注册投影测试回调");
            const int 指纹 = 跑SQL(结果, "SELECT FileContent FROM alltable WHERE FName = '报告.docx'");
            const char* 正文 = xjs_result_GetSQLTextValue(结果, 0, 0);
            断言(指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1 && 正文 != nullptr &&
                     含(正文, "独特苹果关键词DOCX"),
                 "读取后回调：纯 SELECT FileContent 投影仍可取值");
            断言(后.次数 == 0, "读取后回调：纯 SELECT FileContent 投影不触发后回调");
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：注销投影测试回调");
        }
        {
            // 注销后默认内容搜索恢复
            断言(xjs_result_SetCallback(结果, XJS_RESULT_EVENT_AFTER_READ_CONTENT, nullptr, nullptr) == TRUE,
                 "读取后回调：最终注销");
            const int 再查指纹 = 跑SQL(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%独特苹果关键词DOCX%'");
            断言(再查指纹 > 0 && xjs_result_GetSQLRowCount(结果) == 1,
                 "读取后回调：注销后默认内容搜索恢复");
        }
        xjs_result_Destroy(结果);
    }
    xjs_Destroy(引擎);
    fs::remove_all(根, 错误);
}

std::vector<std::string> 查询文件名列(xjs_result* 结果, const std::string& sql) {
    std::vector<std::string> 名称;
    const int 指纹 = 跑SQL(结果, sql);
    if (指纹 <= 0) {
        return 名称;
    }
    const int 行数 = xjs_result_GetSQLRowCount(结果);
    for (int 行 = 0; 行 < 行数; ++行) {
        const char* 值 = xjs_result_GetSQLTextValue(结果, 0, 行);
        if (值 != nullptr) {
            名称.emplace_back(值);
        }
    }
    return 名称;
}

bool 含名称(const std::vector<std::string>& 名称, const std::string& 目标) {
    return std::find(名称.begin(), 名称.end(), 目标) != 名称.end();
}

// 可选真实文档实测：设置环境变量 XJS_DOC_REAL_DIR 指向含 doc/docx/xls/xlsx/ppt/pptx 的目录。
// 验收用（LibreOffice 生成的真实文件），不随仓库保存二进制样本；未设环境变量时跳过。
void 测试真实样本目录(const std::filesystem::path& 根) {
    namespace fs = std::filesystem;
    auto 窄文本 = [](const fs::path& 路径) {
        const std::u8string 串 = 路径.u8string();
        return std::string(串.begin(), 串.end());
    };
    std::printf("[真实样本] 目录=%s\n", 窄文本(根).c_str());
    const std::vector<std::pair<std::string, std::vector<std::string>>> 期望表 = {
        {"doc", {"真实合同标题", "独特真实词甲", "超链接可见文字", "表格左上"}},
        {"docx", {"真实合同标题", "独特真实词甲", "超链接可见文字", "表格左上"}},
        {"xls", {"销售总表中文词", "公式字符串结果词", "第二张 表", "第二表独特真实词乙", "SharedSecond", "1234.5"}},
        {"xlsx", {"销售总表中文词", "公式字符串结果词", "第二张 表", "第二表独特真实词乙", "SharedSecond", "1234.5"}},
        {"ppt", {"真实演示第一页词甲", "真实演示第二页独特词丙"}},
        {"pptx", {"真实演示第一页词甲", "真实演示第二页独特词丙"}},
    };
    int 文件数 = 0;
    std::error_code 错误;
    for (const auto& 项 : fs::recursive_directory_iterator(根, 错误)) {
        if (!项.is_regular_file()) {
            continue;
        }
        const std::string 名 = 窄文本(项.path().filename());
        const std::size_t 点 = 名.rfind('.');
        if (点 == std::string::npos) {
            continue;
        }
        const std::string 扩展 = 名.substr(点 + 1);
        const auto 期望 = std::find_if(期望表.begin(), 期望表.end(),
                                       [&](const auto& 条) { return 条.first == 扩展; });
        if (期望 == 期望表.end()) {
            continue;
        }
        ++文件数;
        std::ifstream 入(项.path(), std::ios::binary);
        std::string 数据((std::istreambuf_iterator<char>(入)), std::istreambuf_iterator<char>());
        std::string 文本;
        const bool 成功 = 迅捷搜::存储::抽取文档文本(名, 数据, 文本);
        std::printf("  %s (%zu 字节) 抽取=%zu 字节\n", 名.c_str(), 数据.size(), 文本.size());
        断言(成功, (名 + " 真实文件抽取成功").c_str());
        for (const std::string& 词 : 期望->second) {
            const bool 命中 = 含(文本, 词);
            if (!命中) {
                std::printf("    [缺失] %s | 抽取文本前 300 字节：%.300s\n", 词.c_str(), 文本.c_str());
            }
            断言(命中, (名 + " 命中「" + 词 + "」").c_str());
        }
    }
    断言(文件数 >= 6, "真实样本：找到 6 种格式样本");

    std::string 转义;
    const fs::path 绝对 = fs::absolute(根);
    const std::u8string 根UTF8 = 绝对.u8string();
    for (const char 字符 : std::string(根UTF8.begin(), 根UTF8.end())) {
        if (字符 == '\\' || 字符 == '"') {
            转义.push_back('\\');
        }
        转义.push_back(字符);
    }
    const std::string 路径JSON = "[\"" + 转义 + "\"]";
    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr && xjs_db_ScanPath(引擎, 路径JSON.c_str(), FALSE) == TRUE, "真实样本：引擎扫描");
    if (引擎 != nullptr) {
        xjs_result* 结果 = xjs_result_Create(引擎);
        if (结果 != nullptr) {
            const auto 文档命中 =
                查询文件名列(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%真实合同标题%'");
            // 样本目录里的 .html 源文件同样含标题文本，属于正常命中；只核对 Office 文档集合。
            auto 办公命中 = [](const std::vector<std::string>& 名称) {
                std::vector<std::string> 结果;
                for (const auto& 名 : 名称) {
                    const std::size_t 点 = 名.rfind('.');
                    if (点 == std::string::npos) continue;
                    const std::string 扩展 = 名.substr(点 + 1);
                    if (扩展 == "doc" || 扩展 == "docx" || 扩展 == "dot" || 扩展 == "dotx" ||
                        扩展 == "xls" || 扩展 == "xlsx" || 扩展 == "ppt" || 扩展 == "pptx") {
                        结果.push_back(名);
                    }
                }
                return 结果;
            };
            const auto 文档办公 = 办公命中(文档命中);
            断言(含名称(文档办公, "真实文档.doc") && 含名称(文档办公, "真实文档.docx") && 文档办公.size() == 2,
                 "真实样本：doc/docx FileContent 搜索命中且不误中");
            const auto 表格命中 =
                查询文件名列(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%第二表独特真实词乙%'");
            const auto 表格办公 = 办公命中(表格命中);
            断言(含名称(表格办公, "真实表格.xls") && 含名称(表格办公, "真实表格.xlsx") && 表格办公.size() == 2,
                 "真实样本：xls/xlsx FileContent 搜索命中且不误中");
            const auto 演示命中 =
                查询文件名列(结果, "SELECT FName FROM alltable WHERE FileContent LIKE '%真实演示第二页独特词丙%'");
            const auto 演示办公 = 办公命中(演示命中);
            断言(含名称(演示办公, "真实演示.ppt") && 含名称(演示办公, "真实演示.pptx") && 演示办公.size() == 2,
                 "真实样本：ppt/pptx FileContent 搜索命中且不误中");
            xjs_result_Destroy(结果);
        }
        xjs_Destroy(引擎);
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== 文档内容抽取测试 ===\n");
    try {
        std::printf("[1/4] UTF/Deflate\n");
        测试UTF与Deflate();
        std::printf("[2/4] OOXML\n");
        测试OOXML抽取();
        std::printf("[3/4] 旧版二进制\n");
        测试旧版二进制抽取();
        std::printf("[4/4] 引擎端到端\n");
        测试引擎端到端();
        if (const char* 真实目录 = std::getenv("XJS_DOC_REAL_DIR"); 真实目录 != nullptr && *真实目录 != '\0') {
            std::printf("[5/5] 真实文档样本\n");
            测试真实样本目录(std::filesystem::path(真实目录));
        }
    } catch (const std::exception& 异常) {
        std::printf("  [异常] %s\n", 异常.what());
        return 2;
    }
    std::printf("=== 文档内容抽取测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}