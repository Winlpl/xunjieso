// 存储/文档抽取/Deflate解压.cpp
// 从 ai-assistant/ai_file.cpp 的独立实现移植并收口：显式小端位读取、全部边界检查、支持上限与取消检查。
#include "Deflate解压.h"

#include <cstdint>
#include <string>

namespace 迅捷搜::存储::文档抽取 {
namespace {

struct 位读取器 {
    const unsigned char* 数据 = nullptr;
    std::size_t 长度 = 0;
    std::size_t 位置 = 0;
    unsigned 缓冲 = 0;
    int 位计数 = 0;

    int 取位(int 需要) {
        if (需要 == 0) {
            return 0;
        }
        if (需要 < 0 || 需要 > 24) {
            return -1;
        }
        while (位计数 < 需要) {
            if (位置 >= 长度) {
                return -1;
            }
            缓冲 |= static_cast<unsigned>(数据[位置++]) << 位计数;
            位计数 += 8;
        }
        const int 值 = static_cast<int>(缓冲 & ((1u << 需要) - 1));
        缓冲 >>= 需要;
        位计数 -= 需要;
        return 值;
    }

    void 对齐字节() {
        缓冲 = 0;
        位计数 = 0;
    }
};

struct 霍夫曼表 {
    short 计数[16] = {};
    short 符号[288] = {};
};

// 规范霍夫曼建表；返回 <0 = 超订（坏流），否则为剩余码空间（未满表允许）。
int 建霍夫曼表(霍夫曼表& 表, const short* 长度, int 数量) {
    for (int 索引 = 0; 索引 < 16; ++索引) {
        表.计数[索引] = 0;
    }
    for (int 索引 = 0; 索引 < 数量; ++索引) {
        表.计数[长度[索引]]++;
    }
    if (表.计数[0] == 数量) {
        return 0;  // 全零 = 空表
    }
    int 剩余 = 1;
    for (int 长度值 = 1; 长度值 <= 15; ++长度值) {
        剩余 <<= 1;
        剩余 -= 表.计数[长度值];
        if (剩余 < 0) {
            return -1;
        }
    }
    short 偏移[16] = {};
    偏移[1] = 0;
    for (int 长度值 = 1; 长度值 < 15; ++长度值) {
        偏移[长度值 + 1] = static_cast<short>(偏移[长度值] + 表.计数[长度值]);
    }
    for (int 索引 = 0; 索引 < 数量; ++索引) {
        if (长度[索引] != 0) {
            表.符号[偏移[长度[索引]]++] = static_cast<short>(索引);
        }
    }
    return 剩余;
}

int 解码符号(位读取器& 输入, const 霍夫曼表& 表) {
    int 码 = 0;
    int 首码 = 0;
    int 索引基 = 0;
    for (int 长度 = 1; 长度 <= 15; ++长度) {
        const int 位 = 输入.取位(1);
        if (位 < 0) {
            return -1;
        }
        码 |= 位;
        const int 数量 = 表.计数[长度];
        if (码 - 数量 < 首码) {
            return 表.符号[索引基 + (码 - 首码)];
        }
        索引基 += 数量;
        首码 += 数量;
        首码 <<= 1;
        码 <<= 1;
    }
    return -1;
}

constexpr short 长度基数[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr short 长度额外位[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                  2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr short 距离基数[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,   97,   129,
                                 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr short 距离额外位[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                  6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// 固定表：RFC 1951 §3.2.6 显式码值（长度区间互不为前缀）。
int 固定字面码(位读取器& 输入) {
    int 码 = 0;
    for (int 长度 = 1; 长度 <= 9; ++长度) {
        const int 位 = 输入.取位(1);
        if (位 < 0) {
            return -1;
        }
        码 = (码 << 1) | 位;
        if (长度 == 7 && 码 <= 23) {
            return 256 + 码;
        }
        if (长度 == 8) {
            if (码 >= 48 && 码 <= 191) {
                return 码 - 48;
            }
            if (码 >= 192 && 码 <= 199) {
                return 280 + (码 - 192);
            }
        }
        if (长度 == 9 && 码 >= 400) {
            return 144 + (码 - 400);
        }
    }
    return -1;
}

int 固定距离码(位读取器& 输入) {
    int 码 = 0;
    for (int 长度 = 0; 长度 < 5; ++长度) {
        const int 位 = 输入.取位(1);
        if (位 < 0) {
            return -1;
        }
        码 = (码 << 1) | 位;
    }
    return 码 < 30 ? 码 : -1;
}

int 解压块(位读取器& 输入, const 霍夫曼表* 字面表, const 霍夫曼表* 距离表, std::string& 输出, std::size_t 输出上限,
            const std::function<bool()>& 取消, std::size_t& 自上次取消检查的符号数) {
    for (;;) {
        const int 符号 = 字面表 != nullptr ? 解码符号(输入, *字面表) : 固定字面码(输入);
        if (符号 < 0) {
            return -1;
        }
        if (符号 < 256) {
            if (输出.size() >= 输出上限) {
                return -2;
            }
            输出.push_back(static_cast<char>(符号));
        } else if (符号 == 256) {
            return 0;
        } else {
            const int 长度索引 = 符号 - 257;
            if (长度索引 >= 29) {
                return -1;
            }
            const int 长度额外 = 输入.取位(长度额外位[长度索引]);
            if (长度额外 < 0) {
                return -1;
            }
            const int 匹配长度 = 长度基数[长度索引] + 长度额外;
            const int 距离索引 = 距离表 != nullptr ? 解码符号(输入, *距离表) : 固定距离码(输入);
            if (距离索引 < 0 || 距离索引 >= 30) {
                return -1;
            }
            const int 距离额外 = 输入.取位(距离额外位[距离索引]);
            if (距离额外 < 0) {
                return -1;
            }
            const int 距离 = 距离基数[距离索引] + 距离额外;
            if (static_cast<std::size_t>(距离) > 输出.size()) {
                return -1;
            }
            if (输出.size() + static_cast<std::size_t>(匹配长度) > 输出上限) {
                return -2;
            }
            const std::size_t 起点 = 输出.size() - static_cast<std::size_t>(距离);
            for (int 计数 = 0; 计数 < 匹配长度; ++计数) {
                输出.push_back(输出[起点 + static_cast<std::size_t>(计数)]);
            }
        }
        if (++自上次取消检查的符号数 >= 16384) {
            自上次取消检查的符号数 = 0;
            if (已请求取消(取消)) {
                return -3;
            }
        }
    }
}

constexpr short 码长顺序[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

}  // namespace

解压结果 解压裸Deflate(const unsigned char* 数据, std::size_t 长度, std::string& 输出, std::size_t 输出上限,
                        const std::function<bool()>& 取消) {
    输出.clear();
    if (已请求取消(取消)) {
        return 解压结果::已取消;
    }
    if (数据 == nullptr) {
        return 长度 == 0 ? 解压结果::成功 : 解压结果::流损坏;
    }
    位读取器 输入;
    输入.数据 = 数据;
    输入.长度 = 长度;
    std::size_t 自上次取消检查的符号数 = 0;
    for (;;) {
        const int 最后块 = 输入.取位(1);
        if (最后块 < 0) {
            return 解压结果::流损坏;
        }
        const int 块类型 = 输入.取位(2);
        if (块类型 < 0) {
            return 解压结果::流损坏;
        }
        if (块类型 == 0) {
            输入.对齐字节();
            if (输入.位置 + 4 > 输入.长度) {
                return 解压结果::流损坏;
            }
            const unsigned 长度值 =
                static_cast<unsigned>(输入.数据[输入.位置]) | (static_cast<unsigned>(输入.数据[输入.位置 + 1]) << 8);
            const unsigned 反码 =
                static_cast<unsigned>(输入.数据[输入.位置 + 2]) | (static_cast<unsigned>(输入.数据[输入.位置 + 3]) << 8);
            输入.位置 += 4;
            if ((长度值 ^ 0xFFFFu) != 反码) {
                return 解压结果::流损坏;
            }
            if (长度值 > 输入.长度 - 输入.位置) {
                return 解压结果::流损坏;
            }
            if (输出.size() + 长度值 > 输出上限) {
                return 解压结果::超出上限;
            }
            输出.append(reinterpret_cast<const char*>(输入.数据 + 输入.位置), 长度值);
            输入.位置 += 长度值;
        } else if (块类型 == 1 || 块类型 == 2) {
            if (块类型 == 1) {
                const int 结果 = 解压块(输入, nullptr, nullptr, 输出, 输出上限, 取消, 自上次取消检查的符号数);
                if (结果 == -3) {
                    return 解压结果::已取消;
                }
                if (结果 == -2) {
                    return 解压结果::超出上限;
                }
                if (结果 != 0) {
                    return 解压结果::流损坏;
                }
            } else {
                const int 字面数 = 输入.取位(5);
                const int 距离数 = 输入.取位(5);
                const int 码长数 = 输入.取位(4);
                if (字面数 < 0 || 距离数 < 0 || 码长数 < 0) {
                    return 解压结果::流损坏;
                }
                const int 字面符号数 = 字面数 + 257;
                const int 距离符号数 = 距离数 + 1;  // 允许 32（码 30/31 长度恒 0）
                const int 码长符号数 = 码长数 + 4;
                if (字面符号数 > 286 || 距离符号数 > 32 || 码长符号数 > 19) {
                    return 解压结果::流损坏;
                }
                short 码长[19] = {};
                for (int 索引 = 0; 索引 < 码长符号数; ++索引) {
                    const int 值 = 输入.取位(3);
                    if (值 < 0) {
                        return 解压结果::流损坏;
                    }
                    码长[码长顺序[索引]] = static_cast<short>(值);
                }
                霍夫曼表 码长表;
                if (建霍夫曼表(码长表, 码长, 19) < 0) {
                    return 解压结果::流损坏;
                }
                short 长度表[286 + 32] = {};
                int 索引 = 0;
                const int 总长度数 = 字面符号数 + 距离符号数;
                while (索引 < 总长度数) {
                    const int 符号 = 解码符号(输入, 码长表);
                    if (符号 < 0) {
                        return 解压结果::流损坏;
                    }
                    if (符号 < 16) {
                        长度表[索引++] = static_cast<short>(符号);
                        continue;
                    }
                    int 重复 = 0;
                    int 值 = 0;
                    if (符号 == 16) {
                        if (索引 == 0) {
                            return 解压结果::流损坏;
                        }
                        值 = 长度表[索引 - 1];
                        const int 位 = 输入.取位(2);
                        if (位 < 0) {
                            return 解压结果::流损坏;
                        }
                        重复 = 3 + 位;
                    } else if (符号 == 17) {
                        const int 位 = 输入.取位(3);
                        if (位 < 0) {
                            return 解压结果::流损坏;
                        }
                        重复 = 3 + 位;
                    } else if (符号 == 18) {
                        const int 位 = 输入.取位(7);
                        if (位 < 0) {
                            return 解压结果::流损坏;
                        }
                        重复 = 11 + 位;
                    } else {
                        return 解压结果::流损坏;
                    }
                    while (重复-- > 0 && 索引 < 总长度数) {
                        长度表[索引++] = static_cast<short>(值);
                    }
                }
                if (长度表[256] == 0) {
                    return 解压结果::流损坏;
                }
                霍夫曼表 字面表;
                霍夫曼表 距离表;
                if (建霍夫曼表(字面表, 长度表, 字面符号数) < 0) {
                    return 解压结果::流损坏;
                }
                if (建霍夫曼表(距离表, 长度表 + 字面符号数, 距离符号数) < 0) {
                    return 解压结果::流损坏;
                }
                const int 结果 = 解压块(输入, &字面表, &距离表, 输出, 输出上限, 取消, 自上次取消检查的符号数);
                if (结果 == -3) {
                    return 解压结果::已取消;
                }
                if (结果 == -2) {
                    return 解压结果::超出上限;
                }
                if (结果 != 0) {
                    return 解压结果::流损坏;
                }
            }
        } else {
            return 解压结果::流损坏;
        }
        if (最后块 != 0) {
            break;
        }
    }
    return 解压结果::成功;
}

}  // namespace 迅捷搜::存储::文档抽取