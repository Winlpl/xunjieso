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

// 统一主循环：bool 判定与带片段收集走同一份逻辑。
// 记录片段 = false：零分配原路径（片段输出传 nullptr，所有记录代码在编译期剔除）。
// 记录片段 = true：按实际命中路径记录被消耗的文本区间；星号边界切开片段，
// 英文缩写跳词/连吃留下的空洞自然分成多段，保证与布尔判定同一语义。
template <bool 记录片段>
bool 通配核心(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码,
              float* 匹配度, std::vector<匹配区间>* 片段输出) {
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
    std::size_t 缩写栈片数[缩写栈深] = {};
    bool 缩写栈新段[缩写栈深] = {};
    int 缩写栈顶 = 0;
    bool 缩写延续 = false;

    std::size_t 星号片数 = 0;
    bool 新段 = true;

    // 当前文本区间的 [起, 止)；与上一片段紧邻且同属一段时合并，否则新开一段。
    const auto 记片段 = [&](std::size_t 起, std::size_t 止) {
        (void)起;
        (void)止;
        if constexpr (记录片段) {
            if (!新段 && !片段输出->empty() &&
                片段输出->back().起点 + 片段输出->back().长度 == 起) {
                片段输出->back().长度 += 止 - 起;
            } else {
                片段输出->push_back({起, 止 - 起});
            }
            新段 = false;
        }
    };

    // 缩写分叉压栈：记录当前位置/字数，记录模式下同时保存片段状态。
    const auto 压缩写栈 = [&](std::size_t 续文, std::size_t 续模, float 续字数) {
        缩写栈文[缩写栈顶] = 续文;
        缩写栈模[缩写栈顶] = 续模;
        缩写栈字数[缩写栈顶] = 续字数;
        if constexpr (记录片段) {
            缩写栈片数[缩写栈顶] = 片段输出->size();
            缩写栈新段[缩写栈顶] = 新段;
        }
        ++缩写栈顶;
    };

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

            // 1.5 LIKE 编译专用：'\' + 下一个完整字符按字面匹配（\* \? \\ \% \_ 以及转义汉字）。
            // 普通搜索词不置该掩码位，反斜杠仍按普通字面字符走下面的字符匹配。
            if ((掩码 & 掩码_反斜杠转义) != 0 && 模首 == '\\' && 模位 + 1 < 模式.size()) {
                const 码点 字 = 取码点(模式, 模位 + 1);
                bool 命中 = false;
                std::size_t 文字节数 = 0;
                if (文位 < 文本.size()) {
                    const 码点 文 = 取码点(文本, 文位);
                    bool 等 = (字.值 == 文.值 && 字.字节数 == 文.字节数);
                    if (!等 && !区分大小写 && 字.字节数 == 1 && 文.字节数 == 1 &&
                        字.值 < 128 && 文.值 < 128) {
                        const auto 折 = [](std::uint32_t 值) {
                            return (值 >= 'A' && 值 <= 'Z') ? 值 + 32u : 值;
                        };
                        等 = (折(字.值) == 折(文.值));
                    }
                    if (等) {
                        命中 = true;
                        文字节数 = 文.字节数;
                    }
                }
                if (命中) {
                    const std::size_t 起 = 文位;
                    文位 += 文字节数;
                    模位 += 1 + 字.字节数;
                    匹配字数 += 1.0f;
                    缩写延续 = false;
                    记片段(起, 文位);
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
                if constexpr (记录片段) {
                    星号片数 = 片段输出->size();
                    新段 = true;  // 星号后的首个命中另起片段
                }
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
                    const std::size_t 起 = 文位;
                    文位 += 文长;
                    ++模位;
                    缩写延续 = false;  // 通配消耗接不上「从词首连吃」这条锚
                    匹配字数 += 0.5f;
                    记片段(起, 文位);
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
                            压缩写栈(续, 模位, 匹配字数);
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
                                压缩写栈(续, 模位 + 1, 匹配字数);
                            }
                        }
                        const std::size_t 起 = 文位;
                        ++文位;
                        ++模位;
                        缩写延续 = 缩写词首 || 缩写延续;  // 连吃锚只由 ASCII 字面这一步往下传
                        匹配字数 += 1.0f;
                        记片段(起, 文位);
                        continue;
                    }
                } else {
                    // 4. 多字节：拼音/首拼/全角/简繁（旧源 :13804）
                    const std::uint32_t 文码 = 解码UTF8(文本, 文位, 文长);
                    const 单字符命中 命中 =
                        匹配UTF8字符(文码, 文长, 模式, 模位, 模长, 掩码);
                    if (命中.命中) {
                        const std::size_t 起 = 文位;
                        模位 += 命中.表达式字节;
                        文位 += 文长;
                        缩写延续 = false;  // 进了拼音/全角/简繁这条道，英文连吃锚断开
                        匹配字数 += 1.0f;
                        记片段(起, 文位);
                        continue;
                    }
                }
            }
        }

    回溯中心:
        // 5. 统一回溯中心（旧源 :13820）
        if (缩写栈顶 > 0) {
            --缩写栈顶;
            if constexpr (记录片段) {
                片段输出->resize(缩写栈片数[缩写栈顶]);
                新段 = 缩写栈新段[缩写栈顶];
            }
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
            if constexpr (记录片段) {
                片段输出->resize(星号片数);
                新段 = true;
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

}  // namespace

bool 通配是否匹配EX(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码,
                    float* 匹配度) {
    return 通配核心<false>(文本, 模式, 掩码, 匹配度, nullptr);
}

bool 通配是否匹配(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码) {
    return 通配核心<false>(文本, 模式, 掩码, nullptr, nullptr);
}

float 通配匹配度(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码) {
    float 度 = 0.0f;
    if (!通配核心<false>(文本, 模式, 掩码, &度, nullptr)) {
        return 0.0f;
    }
    return 度;
}

通配结果 通配匹配(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码) {
    通配结果 结果;
    float 度 = 0.0f;
    if (!通配核心<true>(文本, 模式, 掩码, &度, &结果.片段)) {
        结果.片段.clear();
        return 结果;
    }
    结果.命中 = true;
    结果.匹配度 = 度;
    return 结果;
}

}  // namespace 迅捷搜::匹配
