// 匹配/通配内核.cpp
// 旧源：蜗牛模块 文本操作
//   :13573-13854  w_文本指针_模糊匹配UTF8 —— 权威主循环（UTF-8 轨，数据库字段直接匹配）
//     · :13643 表达式结束：文本也结束才成功，否则落回溯中心
//     · :13659 '*'：折叠连续星号；尾部星号=剩余文本全中；记回溯点并清空缩写栈
//     · :13687 '?'：吃一个完整字符，断缩写连吃锚，匹配字数 +0.5
//     · :13705 ASCII 快路径 + 英文混合缩写两分叉（①跳词 ②吃字，均走 词首续点 链折叠）
//     · :13756 大小写归一匹配；:13804 多字节走 __模糊匹配_比较UTF8字符
//     · :13820 回溯中心：先退缩写栈，栈空再让最后一个 '*' 多吃一个完整字符
//   :12438 写出匹配度（计算百分比(匹配字数, 字符数, 100)）
//   :8906 w_文本指针_通配符匹配W（双指针 + 星号回溯，UTF-16 轨，本实现在其一轨上合并）
#include "通配内核.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "匹配掩码.h"
#include "匹配度.h"
#include "字符匹配.h"
#include "缩写.h"

namespace 迅捷搜::匹配 {
namespace {

constexpr std::size_t 无效位 = static_cast<std::size_t>(-1);
constexpr int 缩写栈深 = 16;

struct 码点 {
    std::uint32_t 值 = 0;
    std::size_t 字节数 = 1;
};

码点 取码点(std::string_view 串, std::size_t 位) {
    if (位 >= 串.size()) {
        return {0, 1};
    }
    const std::uint32_t 首 = static_cast<std::uint8_t>(串[位]);
    if (首 < 0x80u) {
        return {首, 1};
    }
    if ((首 & 0xE0u) == 0xC0u && 位 + 1 < 串.size()) {
        return {((首 & 0x1Fu) << 6) | (static_cast<std::uint8_t>(串[位 + 1]) & 0x3Fu), 2};
    }
    if ((首 & 0xF0u) == 0xE0u && 位 + 2 < 串.size()) {
        return {((首 & 0x0Fu) << 12) | ((static_cast<std::uint8_t>(串[位 + 1]) & 0x3Fu) << 6) |
                    (static_cast<std::uint8_t>(串[位 + 2]) & 0x3Fu),
                3};
    }
    if ((首 & 0xF8u) == 0xF0u && 位 + 3 < 串.size()) {
        return {((首 & 0x07u) << 18) | ((static_cast<std::uint8_t>(串[位 + 1]) & 0x3Fu) << 12) |
                    ((static_cast<std::uint8_t>(串[位 + 2]) & 0x3Fu) << 6) |
                    (static_cast<std::uint8_t>(串[位 + 3]) & 0x3Fu),
                4};
    }
    return {首, 1};  // 非法首字节按单字节处理，保证不死循环
}

struct 文本项 {
    std::uint32_t 值 = 0;
    std::size_t 偏移 = 0;
    std::size_t 字节数 = 1;
};

std::vector<文本项> 拆文本(std::string_view 文本) {
    std::vector<文本项> 表;
    表.reserve(文本.size());
    std::size_t 位 = 0;
    while (位 < 文本.size()) {
        const 码点 当前 = 取码点(文本, 位);
        表.push_back({当前.值, 位, 当前.字节数});
        位 += 当前.字节数;
    }
    return 表;
}

bool 是星号(const 码点& 当前, std::uint32_t 掩码) {
    return 当前.值 == '*' && (掩码 & 掩码_星号) != 0;
}

bool 是问号(const 码点& 当前, std::uint32_t 掩码) {
    return 当前.值 == '?' && (掩码 & 掩码_问号) != 0;
}

// 从 文[文起] 起，按 模式[模起..模止) 逐字符匹配；返回消耗的文本码点数（0=不匹配）
std::size_t 段匹配(std::string_view 模式, std::size_t 模起, std::size_t 模止,
                  const std::vector<文本项>& 文, std::size_t 文起, std::uint32_t 掩码) {
    std::size_t 模位 = 模起;
    std::size_t 文位 = 文起;
    const bool 反斜杠转义 = (掩码 & 掩码_反斜杠转义) != 0;
    const bool 区分大小写 = (掩码 & 掩码_区分大小写) != 0;
    while (模位 < 模止) {
        if (文位 >= 文.size()) {
            return 0;
        }
        if (反斜杠转义 && 模式[模位] == '\\' && 模位 + 1 < 模止) {
            const 码点 字 = 取码点(模式, 模位 + 1);
            if (模位 + 1 + 字.字节数 > 模止) {
                return 0;  // 段边界切在码点内部
            }
            const 文本项 &文项 = 文[文位];
            bool 命中 = (文项.值 == 字.值 && 文项.字节数 == 字.字节数);
            if (!命中 && !区分大小写 && 字.字节数 == 1 && 文项.字节数 == 1 &&
                文项.值 < 128 && 字.值 < 128) {
                auto 折 = [](std::uint32_t 值) {
                    return (值 >= 'A' && 值 <= 'Z') ? 值 + 32u : 值;
                };
                命中 = (折(文项.值) == 折(字.值));
            }
            if (!命中) return 0;
            ++文位;
            模位 += 1 + 字.字节数;
            continue;
        }
        const 码点 模 = 取码点(模式, 模位);
        if (模位 + 模.字节数 > 模止) {
            return 0;  // 段边界切在码点内部
        }
        if (是问号(模, 掩码)) {
            模位 += 模.字节数;
            ++文位;
            continue;
        }
        const 单字符命中 命中 =
            匹配UTF8字符(文[文位].值, 文[文位].字节数, 模式, 模位, 模.字节数, 掩码);
        if (!命中.命中) {
            return 0;
        }
        模位 += 命中.表达式字节;
        ++文位;
    }
    return 文位 - 文起;
}

}  // namespace

bool 通配是否匹配EX(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码,
                    float* 匹配度) {
    // 零分配：文本与表达式都按字节游标推进，码点长度查 UTF8长度 表现算（旧源 :13573 同为指针推进）
    const bool 缩写开 = (掩码 & 掩码_英文缩写) != 0;
    const bool 区分大小写 = (掩码 & 掩码_区分大小写) != 0;

    // 整趟一次 O(n) 建词首掩码；只用于把「全文没有这个词首」的续点扫描一次判死（旧源 :13631）
    词首字符掩码 词首掩码 = 0;
    if (缩写开) {
        词首掩码 = 词首掩码UTF8(文本);
    }

    std::size_t 模位 = 0;
    std::size_t 文位 = 0;
    std::size_t 星号模 = 无效位;  // 回溯点：'*' 之后的表达式位置
    std::size_t 星号文 = 0;
    bool 存在回溯点 = false;
    float 匹配字数 = 0.0f;
    float 星号字数 = 0.0f;

    std::size_t 缩写栈文[缩写栈深] = {};
    std::size_t 缩写栈模[缩写栈深] = {};
    float 缩写栈字数[缩写栈深] = {};
    int 缩写栈顶 = 0;
    bool 缩写延续 = false;

    const auto 写匹配度 = [&]() {
        if (匹配度 != nullptr) {
            *匹配度 = 计算百分比(匹配字数, 统计UTF8字数(文本), 100.0f);
        }
    };

    while (true) {
        // 0. 表达式结束（旧源 :13643）
        if (模位 >= 模式.size()) {
            if (文位 >= 文本.size()) {
                写匹配度();
                return true;  // 双双结束
            }
            // 文本有剩余 → 落回溯中心
        } else {
            const std::uint8_t 模首 = static_cast<std::uint8_t>(模式[模位]);
            const std::uint8_t 模长 = UTF8长度(模首);

            // 1.5 LIKE 编译专用：'\' + 下一字符按字面匹配（\* \? \\ \% \_）。
            // 普通搜索词不置该掩码位，反斜杠仍按普通字面字符走下面的字符匹配。
            if ((掩码 & 掩码_反斜杠转义) != 0 && 模首 == '\\' && 模位 + 1 < 模式.size()) {
                const std::uint8_t 字 = static_cast<std::uint8_t>(模式[模位 + 1]);
                bool 命中 = false;
                if (文位 < 文本.size()) {
                    const std::uint8_t 文 = static_cast<std::uint8_t>(文本[文位]);
                    命中 = (字 == 文);
                    if (!命中 && !区分大小写 && 字 < 128 && 文 < 128) {
                        const std::uint8_t 甲 = (字 >= 'A' && 字 <= 'Z')
                                                    ? static_cast<std::uint8_t>(字 + 32)
                                                    : 字;
                        const std::uint8_t 乙 = (文 >= 'A' && 文 <= 'Z')
                                                    ? static_cast<std::uint8_t>(文 + 32)
                                                    : 文;
                        命中 = (甲 == 乙);
                    }
                }
                if (命中) {
                    ++文位;
                    模位 += 2;
                    匹配字数 += 1.0f;
                    缩写延续 = false;
                    continue;
                }
                // 转义前缀未命中时不能把反斜杠当普通字面回退，否则 LIKE 转义 a 会误命中反斜杠+a。
                goto 回溯中心;
            }

            // 1. '*'（旧源 :13659）
            if (模长 == 1 && 模首 == '*' && (掩码 & 掩码_星号) != 0) {
                while (模位 + 1 < 模式.size() && 模式[模位 + 1] == '*') {
                    ++模位;  // 折叠连续星号
                }
                if (模位 + 1 >= 模式.size()) {
                    写匹配度();  // 尾部星号：剩余文本全中
                    return true;
                }
                星号模 = 模位 + 1;
                星号文 = 文位;
                星号字数 = 匹配字数;
                存在回溯点 = true;
                缩写栈顶 = 0;  // 新的 '*' 吞掉此前所有缩写分叉（旧源 :13678-13679）
                缩写延续 = false;
                ++模位;
                continue;
            }

            if (文位 < 文本.size()) {
                const std::uint8_t 文首 = static_cast<std::uint8_t>(文本[文位]);
                const std::uint8_t 文长 = UTF8长度(文首);

                // 2. '?'（旧源 :13687）
                if (模长 == 1 && 模首 == '?' && (掩码 & 掩码_问号) != 0) {
                    文位 += 文长;
                    ++模位;
                    缩写延续 = false;  // 通配消耗接不上「从词首连吃」这条锚
                    匹配字数 += 0.5f;
                    continue;
                }

                // 3. ASCII 快路径 + 英文混合缩写（旧源 :13705）
                bool 缩写可分叉 = false;
                bool 缩写词首 = false;
                if (缩写开 && 文首 < 128 && 模首 < 128 &&
                    是否ASCII字母数字(static_cast<int>(模首))) {
                    const int 当前单元 = static_cast<int>(文首);
                    const int 前一单元 = (文位 == 0) ? 0 : static_cast<int>(static_cast<std::uint8_t>(文本[文位 - 1]));
                    // 文位+1 可能越界（string_view 的 operator[] 对 pos==size 是 UB）；
                    // 文末按"无后随单元"处理（与 缩写.cpp 读单元 的边界口径一致）。
                    const int 后一单元 = (文位 + 1 < 文本.size())
                                             ? static_cast<int>(static_cast<std::uint8_t>(文本[文位 + 1]))
                                             : 0;
                    缩写词首 = 是否词首(前一单元, 当前单元, 后一单元);
                    if (缩写栈顶 < 缩写栈深 && (缩写词首 || 缩写延续)) {
                        缩写可分叉 = true;
                        // ① 跳词：同一个表达式字符到后面第一个能对上的词首再试（旧源 :13724）
                        const std::size_t 续 =
                            词首续点UTF8(文本, 模式, 文位, 模位, 区分大小写, 词首掩码);
                        if (续 != 0) {
                            缩写栈文[缩写栈顶] = 续;
                            缩写栈模[缩写栈顶] = 模位;
                            缩写栈字数[缩写栈顶] = 匹配字数;
                            ++缩写栈顶;
                        }
                    }
                }

                if (文长 == 1 && 模长 == 1) {
                    bool 字面命中 = 文首 == 模首;
                    if (!字面命中 && !区分大小写) {
                        const std::uint8_t 甲 = (文首 >= 'A' && 文首 <= 'Z') ? static_cast<std::uint8_t>(文首 + 32) : 文首;
                        const std::uint8_t 乙 = (模首 >= 'A' && 模首 <= 'Z') ? static_cast<std::uint8_t>(模首 + 32) : 模首;
                        字面命中 = (甲 == 乙);
                    }
                    if (字面命中) {
                        // ② 吃字：把当前字符当作整词首字母吃掉（旧源 :13736）
                        if (缩写可分叉 && 缩写词首 && 缩写栈顶 < 缩写栈深) {
                            const std::size_t 续 =
                                词首续点UTF8(文本, 模式, 文位, 模位 + 1, 区分大小写, 词首掩码);
                            if (续 != 0) {
                                缩写栈文[缩写栈顶] = 续;
                                缩写栈模[缩写栈顶] = 模位 + 1;
                                缩写栈字数[缩写栈顶] = 匹配字数;
                                ++缩写栈顶;
                            }
                        }
                        ++文位;
                        ++模位;
                        缩写延续 = 缩写词首 || 缩写延续;  // 连吃锚只由 ASCII 字面这一步往下传
                        匹配字数 += 1.0f;
                        continue;
                    }
                } else {
                    // 4. 多字节：拼音/首拼/全角/简繁（旧源 :13804）
                    const std::uint32_t 文码 = 解码UTF8(文本, 文位, 文长);
                    const 单字符命中 命中 =
                        匹配UTF8字符(文码, 文长, 模式, 模位, 模长, 掩码);
                    if (命中.命中) {
                        模位 += 命中.表达式字节;
                        文位 += 文长;
                        缩写延续 = false;  // 进了拼音/全角/简繁这条道，英文连吃锚断开
                        匹配字数 += 1.0f;
                        continue;
                    }
                }
            }
        }

    回溯中心:
        // 5. 统一回溯中心（旧源 :13820）
        if (缩写栈顶 > 0) {
            --缩写栈顶;
            缩写延续 = false;  // 换分支就是换锚点
            文位 = 缩写栈文[缩写栈顶];
            模位 = 缩写栈模[缩写栈顶];
            匹配字数 = 缩写栈字数[缩写栈顶];
            continue;
        }
        if (存在回溯点) {
            if (星号文 >= 文本.size()) {
                return false;  // 回溯源也耗尽
            }
            // P2-39 / 匹配算法 星号回溯分支：换锚点时必须清掉英文连吃锚。
            缩写延续 = false;
            星号文 += UTF8长度(static_cast<std::uint8_t>(文本[星号文]));
            文位 = 星号文;
            模位 = 星号模;
            匹配字数 = 星号字数;
            continue;
        }
        return false;
    }
}

bool 通配是否匹配(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码) {
    return 通配是否匹配EX(文本, 模式, 掩码, nullptr);
}

float 通配匹配度(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码) {
    float 度 = 0.0f;
    if (!通配是否匹配EX(文本, 模式, 掩码, &度)) {
        return 0.0f;
    }
    return 度;
}

通配结果 通配匹配(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码) {
    通配结果 结果;
    float 度 = 0.0f;
    if (!通配是否匹配EX(文本, 模式, 掩码, &度)) {
        return 结果;
    }
    结果.命中 = true;
    结果.匹配度 = 度;

    const std::vector<文本项> 文 = 拆文本(文本);

    // 按星号切段；段内问号/字面逐字符推进，段间由星号任意跳跃。
    // 贪心最左段匹配与 通配是否匹配EX 的星号回溯**不等价**：`*aa*aaa` 对 `aaaa` 布尔命中，
    // 但段1 `aa` 落 0 之后段2 `aaa` 已无处可落。旧实现在这里 clear() 整个片段表
    //（注释自认"理论上不会发生"）—— 实际会发生，高亮静默丢失。
    // 这里加回溯：某段落空时退到上一段、让它起点右移一位重试。回溯有上限，
    // 病态输入不会拖死（超限才退回旧行为：清空片段）。
    struct 段记录 {
        std::size_t 段起;    // 本段在模式里的起点
        std::size_t 段止;    // 本段在模式里的终点（下一个星号 / 模式尾）
        std::size_t 采用起;  // 本次落定的起始文位
    };
    std::vector<段记录> 栈;
    constexpr std::size_t 回溯上限 = 64;
    std::size_t 回溯次数 = 0;

    std::size_t 文位 = 0;
    std::size_t 段起 = 0;
    std::size_t 模位 = 0;
    for (;;) {
        // 推进到下一个段界（星号或模式尾）
        bool 到尾 = false;
        std::size_t 段止 = 模位;
        std::size_t 星号字节 = 0;
        for (;;) {
            到尾 = (模位 == 模式.size());
            if (!到尾 && (掩码 & 掩码_反斜杠转义) != 0 && 模式[模位] == '\\' &&
                模位 + 1 < 模式.size()) {
                // `\x` 是字面量：即使 x 是 `*` 也不能当段界；跳过整个被转义码点。
                const 码点 字 = 取码点(模式, 模位 + 1);
                const std::size_t 后 = 模位 + 1 + 字.字节数;
                模位 = (后 <= 模式.size()) ? 后 : 模式.size();
                continue;
            }
            const 码点 模 = 到尾 ? 码点{0, 1} : 取码点(模式, 模位);
            if (到尾 || 是星号(模, 掩码)) {
                段止 = 模位;
                星号字节 = 到尾 ? 0 : 模.字节数;
                break;
            }
            模位 += 模.字节数;
        }
        if (段止 == 段起) {  // 连续星号或空段
            if (到尾) {
                break;
            }
            段起 = 段止 + 星号字节;
            模位 = 段起;
            continue;
        }
        bool 落定 = false;
        std::size_t 采用起 = 0;
        for (std::size_t 起 = 文位; 起 <= 文.size(); ++起) {
            const std::size_t 消耗 = 段匹配(模式, 段起, 段止, 文, 起, 掩码);
            if (消耗 != 0) {
                const std::size_t 字节起 = 文[起].偏移;
                const std::size_t 尾序 = 起 + 消耗;
                const std::size_t 字节尾 = (尾序 < 文.size()) ? 文[尾序].偏移 : 文本.size();
                结果.片段.push_back({字节起, 字节尾 - 字节起});
                采用起 = 起;
                文位 = 尾序;
                落定 = true;
                break;
            }
        }
        if (落定) {
            栈.push_back({段起, 段止, 采用起});
            if (到尾) {
                break;
            }
            段起 = 段止 + 星号字节;
            模位 = 段起;
            continue;
        }
        // 本段落空：回溯上一段，让它起点右移一位重试。
        if (栈.empty() || 回溯次数 >= 回溯上限) {
            结果.片段.clear();  // 栈空（第一段就落空）或回溯超限：退回旧行为
            break;
        }
        ++回溯次数;
        const 段记录 上 = 栈.back();
        栈.pop_back();
        结果.片段.pop_back();  // 撤销上一段落定的片段
        段起 = 上.段起;
        模位 = 上.段止;         // 下一轮内层循环立即得到 段止 = 上.段止
        文位 = 上.采用起 + 1;   // 上一段右移一位
    }
    return 结果;
}

}  // namespace 迅捷搜::匹配
