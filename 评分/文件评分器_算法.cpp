// 评分/文件评分器_算法.cpp
// 文件名随机性/目录段随机性启发式，以及旧 CFileScorer 的文件名与路径算法评分。
#include "文件评分器内部.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include "../平台/平台.h"

namespace 迅捷搜::评分 {
namespace {

// ── 旧 文件评分.hpp 的 CFileScorer 算法（原版仓库里唯一可得的外部头实现）──
// 说明：旧 枚举_评分 的 取文件评分 在最后调用 评分.取文件路径评分(完整路径)，
// 该方法即 CFileScorer::CalculatePathScore：文件名随机性 + 路径长度 + 路径关键词 AC + 目录段随机性；
// 另有 后缀加分表（JSON 表）与 已关联后缀 两层后缀判定，均在此一并复刻。

bool 是ASCII元音(std::uint8_t 字符) noexcept {
    const std::uint8_t 小写 = static_cast<std::uint8_t>(字符 | 0x20);
    return 小写 == 'a' || 小写 == 'e' || 小写 == 'i' || 小写 == 'o' || 小写 == 'u';
}

// hash / GUID 形态：去掉分隔符后全为十六进制且总数 16~128，至少 2 个十六进制字母
bool 是哈希形态(std::string_view 文本) noexcept {
    int 十六进制 = 0;
    int 十六进制字母 = 0;
    int 其他 = 0;
    for (const char 字符 : 文本) {
        const std::uint8_t 值 = static_cast<std::uint8_t>(字符);
        if ((值 >= '0' && 值 <= '9') || (值 >= 'a' && 值 <= 'f') || (值 >= 'A' && 值 <= 'F')) {
            ++十六进制;
            if (值 > '9') ++十六进制字母;
        } else if ((值 >= 'a' && 值 <= 'z') || (值 >= 'A' && 值 <= 'Z')) {
            ++其他;
        }
    }
    const int 总数 = 十六进制 + 其他;
    return 其他 == 0 && 十六进制字母 >= 2 && 总数 >= 16 && 总数 <= 128;
}

// 伪词 token：纯 ASCII 字母段，辅音连击 >=5 / 元音率 <0.15 / 长度 >=8 且无元音
bool 是伪词(std::string_view 片段) noexcept {
    const std::size_t 长度 = 片段.size();
    if (长度 < 4) {
        return false;
    }
    int 元音 = 0;
    int 连击 = 0;
    int 最长连击 = 0;
    for (const char 字符 : 片段) {
        const std::uint8_t 值 = static_cast<std::uint8_t>(字符);
        const bool 字母 = (值 >= 'a' && 值 <= 'z') || (值 >= 'A' && 值 <= 'Z');
        if (!字母) {
            return false;
        }
        if (是ASCII元音(值)) {
            ++元音;
            连击 = 0;
        } else if (++连击 > 最长连击) {
            最长连击 = 连击;
        }
    }
    if (最长连击 >= 5) {
        return true;
    }
    if (static_cast<double>(元音) / static_cast<double>(长度) < 0.15) {
        return true;
    }
    return 长度 >= 8 && 元音 == 0;
}

// 按 '_' '-' '.' ' ' 切 token，统计伪词占比
void 分析片段(std::string_view 文本, int& 总数, int& 伪词数) noexcept {
    总数 = 0;
    伪词数 = 0;
    std::size_t 起点 = 0;
    while (起点 <= 文本.size()) {
        const std::size_t 位置 = 文本.find_first_of("_-. ", 起点);
        const std::size_t 终点 = (位置 == std::string_view::npos) ? 文本.size() : 位置;
        if (终点 > 起点) {
            const auto 片段 = 文本.substr(起点, 终点 - 起点);
            if (片段.size() >= 4) {
                ++总数;
                if (是伪词(片段)) ++伪词数;
            }
        }
        if (位置 == std::string_view::npos) break;
        起点 = 位置 + 1;
    }
}

int 最长辅音连击(std::string_view 文本) noexcept {
    int 连击 = 0;
    int 最长 = 0;
    for (const char 字符 : 文本) {
        const std::uint8_t 值 = static_cast<std::uint8_t>(字符);
        const bool 字母 = (值 >= 'a' && 值 <= 'z') || (值 >= 'A' && 值 <= 'Z');
        if (字母 && !是ASCII元音(值)) {
            if (++连击 > 最长) 最长 = 连击;
        } else {
            连击 = 0;
        }
    }
    return 最长;
}

double 交替率(std::string_view 文本) noexcept {
    if (文本.empty()) {
        return 0.0;
    }
    int 交替 = 0;
    char 上次 = 0;
    for (const char 字符 : 文本) {
        const std::uint8_t 值 = static_cast<std::uint8_t>(字符);
        char 类型;
        if (值 >= 0x80) {
            类型 = 3;
        } else if ((值 >= 'a' && 值 <= 'z') || (值 >= 'A' && 值 <= 'Z')) {
            类型 = 1;
        } else if (值 >= '0' && 值 <= '9') {
            类型 = 2;
        } else {
            类型 = 0;
        }
        if (类型 != 上次) {
            ++交替;
            上次 = 类型;
        }
    }
    return static_cast<double>(交替) / static_cast<double>(文本.size());
}

// 周期重复（周期 2~6，>=2 对相邻整块相同）
bool 是周期重复(std::string_view 文本) noexcept {
    const int 长度 = static_cast<int>(文本.size());
    for (int 周期 = 2; 周期 <= 6 && 周期 * 2 <= 长度; ++周期) {
        int 重复 = 0;
        const int 上限 = 长度 - 2 * 周期;
        for (int i = 0; i <= 上限; i += 周期) {
            bool 相同 = true;
            for (int k = 0; k < 周期; ++k) {
                if (文本[static_cast<std::size_t>(i + k)] !=
                    文本[static_cast<std::size_t>(i + 周期 + k)]) {
                    相同 = false;
                    break;
                }
            }
            if (相同) ++重复;
        }
        if (重复 >= 2) {
            return true;
        }
    }
    return false;
}

double 香农熵(std::string_view 文本) noexcept {
    if (文本.empty()) {
        return 0.0;
    }
    int 频次[256] = {};
    for (const char 字符 : 文本) {
        ++频次[static_cast<std::uint8_t>(字符)];
    }
    double 熵 = 0.0;
    const double 总数 = static_cast<double>(文本.size());
    for (int i = 0; i < 256; ++i) {
        if (频次[i] == 0) continue;
        const double 概率 = static_cast<double>(频次[i]) / 总数;
        熵 -= 概率 * std::log2(概率);
    }
    return 熵;
}

// 文件名主体随机性扣分（全额力度）
int 文件名随机性扣分(std::string_view 主体) noexcept {
    if (主体.size() < 5) {
        return 0;
    }
    if (是哈希形态(主体)) {
        return -45;
    }
    int 扣分 = 0;
    if (是周期重复(主体)) {
        扣分 -= 10;
    }
    int 总数 = 0;
    int 伪词数 = 0;
    分析片段(主体, 总数, 伪词数);
    if (总数 > 0) {
        const double 比例 = static_cast<double>(伪词数) / static_cast<double>(总数);
        if (比例 >= 0.5) {
            扣分 -= 14;
        } else if (比例 > 0.0) {
            扣分 -= 8;
        }
    }
    const int 连击 = 最长辅音连击(主体);
    if (连击 >= 5) {
        扣分 -= 10;
    } else if (连击 >= 4) {
        扣分 -= 4;
    }
    // 尾部十六进制段（纯数字后缀=日期/版本号，豁免）
    const std::size_t 分隔 = 主体.find_last_of("_-. ");
    if (分隔 != std::string_view::npos && 分隔 + 1 < 主体.size()) {
        const auto 尾段 = 主体.substr(分隔 + 1);
        if (尾段.size() >= 8) {
            int 十六进制 = 0;
            int 十六进制字母 = 0;
            for (const char 字符 : 尾段) {
                const std::uint8_t 值 = static_cast<std::uint8_t>(字符);
                if ((值 >= '0' && 值 <= '9') || (值 >= 'a' && 值 <= 'f') ||
                    (值 >= 'A' && 值 <= 'F')) {
                    ++十六进制;
                    if (值 > '9') ++十六进制字母;
                }
            }
            if (十六进制字母 >= 2 &&
                static_cast<double>(十六进制) / static_cast<double>(尾段.size()) > 0.85) {
                扣分 -= 10;
            }
        }
    }
    return 扣分;
}

// 目录段随机性扣分（段级力度）
int 目录段随机性扣分(std::string_view 段) noexcept {
    if (段.size() < 5) {
        return 0;
    }
    if (是哈希形态(段)) {
        return -18;
    }
    int 命中 = 0;
    if (是伪词(段)) ++命中;
    if (最长辅音连击(段) >= 5) ++命中;
    if (交替率(段) > 0.6) ++命中;
    if (是周期重复(段)) ++命中;
    if (命中 == 0) {
        return 0;
    }
    return -std::min(8 + (命中 - 1) * 4, 18);
}

// 旧 CFileScorer::CalculateFilenameScore
std::int32_t 文件名算法评分(std::string_view 文件名,
                          const 扩展名分表& 扩展名表) {
    const std::size_t 长度 = 文件名.size();
    if (长度 == 0) {
        return -100;
    }
    std::int32_t 分数 = 0;
    if (长度 < 3) {
        分数 -= 5;
    } else if (长度 >= 60) {
        分数 -= 20;
    } else if (长度 >= 30) {
        分数 -= 10;
    }

    const std::size_t 点 = 文件名.find_last_of('.');
    const std::string_view 主体 =
        (点 == std::string_view::npos || 点 == 0) ? 文件名 : 文件名.substr(0, 点);

    if (是哈希形态(主体)) {
        分数 -= 45;
    } else {
        int 连续数字 = 0;
        int 连续十六进制 = 0;
        int 连击内十六进制字母 = 0;
        int 交替 = 0;
        int 汉字数 = 0;
        char 上次类型 = 0;
        bool 十六进制已扣 = false;
        for (std::size_t i = 0; i < 长度; ++i) {
            const std::uint8_t 值 = static_cast<std::uint8_t>(文件名[i]);
            if (值 >= 0x80) {
                if (上次类型 != 3) {
                    ++交替;
                    上次类型 = 3;
                }
                if (值 >= 0xE0 && 值 <= 0xEF) ++汉字数;
                连续数字 = 0;
                连续十六进制 = 0;
                连击内十六进制字母 = 0;
                continue;
            }
            if (值 < 32 || 值 == '#' || 值 == '$' || 值 == '%' || 值 == '^' || 值 == '&' ||
                值 == '~' || 值 == '`' || 值 == '@') {
                分数 -= 3;
                上次类型 = 0;
                连续十六进制 = 0;
                连击内十六进制字母 = 0;
                continue;
            }
            const bool 字母 = (值 >= 'a' && 值 <= 'z') || (值 >= 'A' && 值 <= 'Z');
            const bool 数字 = 值 >= '0' && 值 <= '9';
            const bool 十六进制字母 = (值 >= 'a' && 值 <= 'f') || (值 >= 'A' && 值 <= 'F');
            const bool 是十六进制 = 数字 || 十六进制字母;

            if (是十六进制 && !十六进制已扣) {
                ++连续十六进制;
                if (十六进制字母) ++连击内十六进制字母;
                if (连续十六进制 >= 8 && 连击内十六进制字母 >= 2) {
                    分数 -= 12;
                    十六进制已扣 = true;
                }
            } else if (!是十六进制) {
                连续十六进制 = 0;
                连击内十六进制字母 = 0;
            }

            if (字母) {
                if (上次类型 != 1) {
                    ++交替;
                    上次类型 = 1;
                }
                连续数字 = 0;
            } else if (数字) {
                if (上次类型 != 2) {
                    ++交替;
                    上次类型 = 2;
                }
                if (++连续数字 >= 6) {
                    分数 -= 4;
                    连续数字 = 0;
                }
            } else {
                上次类型 = 0;
                连续数字 = 0;
            }
        }
        if (汉字数 >= 2) 分数 += 5;
        if (长度 > 10 && (static_cast<double>(交替) / static_cast<double>(长度)) > 0.5) {
            分数 -= 15;
        }
        if (主体.size() >= 16 && 香农熵(主体) > 4.5) {
            分数 -= 12;
        }
        分数 += 文件名随机性扣分(主体);
    }

    分数 += 文件名关键词得分(文件名);

    if (点 != std::string_view::npos && 点 + 1 < 长度) {
        const std::string 后缀键 = 到小写(文件名.substr(点));
        const auto 命中 = 扩展名表.find(后缀键);
        if (命中 != 扩展名表.end()) {
            分数 += 命中->second;
        }
    }
    return 分数;
}
}  // namespace

// 旧 CFileScorer::CalculatePathScore（不含 层级深度扣分：旧 取文件评分 已单独扣）
std::int32_t 路径算法评分(std::string_view 路径, const 扩展名分表& 扩展名表) {
    const std::size_t 长度 = 路径.size();
    if (长度 == 0) {
        return -150;
    }
    std::int32_t 分数 = 0;

    // 1. 取尾段文件名（尾分隔符不产生空文件名误罚）
    {
        const char* 分隔符集 = 平台::路径分隔符字符集(路径);
        const std::size_t 尾 = 路径.find_last_not_of(分隔符集);
        if (尾 != std::string_view::npos) {
            const std::string_view 有效 = 路径.substr(0, 尾 + 1);
            const std::size_t 斜杠 = 有效.find_last_of(分隔符集);
            const std::string_view 文件名 =
                (斜杠 == std::string_view::npos) ? 有效 : 有效.substr(斜杠 + 1);
            if (!文件名.empty() && 文件名.back() != ':') {
                分数 += 文件名算法评分(文件名, 扩展名表);
            }
        }
    }

    // 2. 长度梯度
    if (长度 > 220) {
        分数 -= 25;
    } else if (长度 > 120) {
        分数 -= 10;
    }

    // 3. 路径关键词
    分数 += 路径关键词得分(路径);

    // 4. 目录段随机性（盘符 / UNC 头只属 Windows 形路径）
    const char* 分隔符集 = 平台::路径分隔符字符集(路径);
    std::size_t 起点 = 0;
    if (平台::是Windows形路径(路径)) {
        if (长度 > 2 && 路径[1] == ':') {
            起点 = 2;
        } else if (长度 > 1 && (路径[0] == '\\' || 路径[0] == '/') &&
                   (路径[1] == '\\' || 路径[1] == '/')) {
            const std::size_t 网络尾 = 路径.find_first_of(分隔符集, 2);
            起点 = (网络尾 == std::string_view::npos) ? 长度 : 网络尾;
        }
    }
    while (起点 < 长度) {
        while (起点 < 长度 && 平台::是路径分隔符(路径, 路径[起点])) ++起点;
        if (起点 >= 长度) break;
        const std::size_t 尾 = 路径.find_first_of(分隔符集, 起点);
        const std::size_t 段尾 = (尾 == std::string_view::npos) ? 长度 : 尾;
        分数 += 目录段随机性扣分(路径.substr(起点, 段尾 - 起点));
        if (尾 == std::string_view::npos) break;
        起点 = 尾 + 1;
    }
    return 分数;
}

}  // namespace 迅捷搜::评分
