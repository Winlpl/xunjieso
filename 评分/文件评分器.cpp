// 评分/文件评分器.cpp
// 平台无关的评分入口：规则表构建、后缀判定、时间/路径分与最终 int16 夹取。
#include "文件评分器.h"
#include "文件评分器内部.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "../匹配/匹配掩码.h"
#include "../匹配/通配内核.h"
#include "../平台/平台.h"

namespace 迅捷搜::评分 {
namespace {

constexpr std::uint32_t 路径规则掩码 =
    匹配::掩码_问号 | 匹配::掩码_星号 | 匹配::掩码_区分大小写;  // P1-30：原版区分大小写位=真
constexpr std::int32_t 后缀扣分 = 50;
constexpr std::size_t 最大后缀长 = 10;

bool 是字母数字(std::uint8_t 值) noexcept {
    return (值 >= '0' && 值 <= '9') || (值 >= 'A' && 值 <= 'Z') || (值 >= 'a' && 值 <= 'z');
}

// 卸载程序判定：unins + 至少 1 个 [0-9a-zA-Z] + .exe/.lnk（旧 综合路径评分 的就地字节判定）
bool 是卸载程序(std::string_view 文件名) {
    if (文件名.size() < 10) {
        return false;
    }
    // D-236：就地折小写判定，免整名小写拷贝（评分热路径每文件一次）
    static constexpr std::string_view 前缀 = "unins";
    for (std::size_t i = 0; i < 前缀.size(); ++i) {
        if (到小写字符(文件名[i]) != 前缀[i]) {
            return false;
        }
    }
    const std::size_t 尾 = 文件名.size();
    const bool exe = 到小写字符(文件名[尾 - 4]) == '.' &&
                     到小写字符(文件名[尾 - 3]) == 'e' &&
                     到小写字符(文件名[尾 - 2]) == 'x' &&
                     到小写字符(文件名[尾 - 1]) == 'e';
    const bool lnk = 到小写字符(文件名[尾 - 4]) == '.' &&
                     到小写字符(文件名[尾 - 3]) == 'l' &&
                     到小写字符(文件名[尾 - 2]) == 'n' &&
                     到小写字符(文件名[尾 - 1]) == 'k';
    if (!(exe || lnk)) {
        return false;
    }
    for (std::size_t i = 5; i < 尾 - 4; ++i) {
        if (!是字母数字(static_cast<std::uint8_t>(到小写字符(文件名[i])))) {
            return false;
        }
    }
    return true;
}
}  // namespace

// 通配规则快筛用的字面片段（旧 文件评分.hpp 规则表构建时的同一口径，见 评分规则.h）
void 拆模式(std::string_view 模式, std::string& 前缀, std::string& 必含) {
    前缀.clear();
    必含.clear();
    std::size_t 首通配 = 模式.find_first_of("*?");
    if (首通配 == std::string_view::npos) {
        前缀.assign(模式);
        return;
    }
    前缀.assign(模式.substr(0, 首通配));
    // 最长字面段：按通配符切开取最长
    std::size_t 起点 = 0;
    while (起点 < 模式.size()) {
        const std::size_t 位置 = 模式.find_first_of("*?", 起点);
        const std::size_t 终点 = (位置 == std::string_view::npos) ? 模式.size() : 位置;
        if (终点 > 起点 && 终点 - 起点 > 必含.size()) {
            必含.assign(模式.substr(起点, 终点 - 起点));
        }
        if (位置 == std::string_view::npos) break;
        起点 = 位置 + 1;
    }
}

// D-236：实测核查用包装（匿名空间内 是卸载程序 的外链出口）
bool 判卸载程序(std::string_view 文件名) {
    return 是卸载程序(文件名);
}

std::uint64_t 段掩码(std::string_view 段名) {
    std::uint32_t 散列 = 2166136261u;  // FNV-1a
    for (const char 字符 : 段名) {
        // 折大小写后再哈希：段命中 按 到大写 全等比较，粗筛位图必须是其超集。
        // 否则路径段 "NODE_MODULES" 与规则 "node_modules" 哈希位不同被粗筛误拒，漏段扣分。
        散列 ^= static_cast<std::uint8_t>(到大写(字符));
        散列 *= 16777619u;
    }
    const std::uint64_t 位一 = 散列 & 63u;
    std::uint64_t 位二 = (散列 >> 6) & 63u;
    if (位二 == 位一) {
        位二 = (散列 >> 12) & 63u;
    }
    return (1ull << 位一) | (1ull << 位二);
}

void 路径段特征::构建(std::string_view 路径) {
    盘符 = 0;
    层数 = 0;
    位图 = 0;
    if (路径.empty()) {
        return;
    }
    if constexpr (平台有盘符) {
        if (路径.size() >= 2 && 路径[1] == ':') {
            盘符 = static_cast<std::uint8_t>(到大写(路径[0]));
        }
    }
    std::size_t 段起 = 0;
    for (std::size_t i = 0; i <= 路径.size(); ++i) {
        const bool 边界 = i == 路径.size() || 平台::是路径分隔符(路径, 路径[i]);
        if (边界) {
            const std::string_view 段 = 路径.substr(段起, i - 段起);
            if (!段.empty()) {
                位图 |= 段掩码(段);
            }
            段起 = i + 1;
        }
    }
    // 目录层数扣分：按路径形态数分隔符。POSIX 原生路径的 '\' 是文件名字符，不算层级。
    for (std::size_t i = 0; i < 路径.size(); ++i) {
        if (平台::是路径分隔符(路径, 路径[i])) {
            ++层数;
        }
    }
}

bool 路径段特征::段命中(std::string_view 路径, std::string_view 段名) const {
    if (段名.empty()) {
        return false;
    }
    std::size_t 段起 = 0;
    for (std::size_t i = 0; i <= 路径.size(); ++i) {
        const bool 边界 = i == 路径.size() || 平台::是路径分隔符(路径, 路径[i]);
        if (!边界) {
            continue;
        }
        const std::string_view 段 = 路径.substr(段起, i - 段起);
        段起 = i + 1;
        if (段.size() != 段名.size()) {
            continue;
        }
        bool 全等 = true;
        for (std::size_t j = 0; j < 段.size(); ++j) {
            if (到大写(段[j]) != 到大写(段名[j])) {
                全等 = false;
                break;
            }
        }
        if (全等) {
            return true;
        }
    }
    return false;
}

std::string 文件评分器::取后缀(std::string_view 文件名) {
    const std::size_t 点 = 文件名.rfind('.');
    if (点 == std::string_view::npos || 点 + 1 >= 文件名.size()) {
        return {};
    }
    if (文件名.size() - 点 - 1 > 最大后缀长) {
        return {};
    }
    return 到小写(文件名.substr(点));
}

文件评分器::文件评分器() {
    // 平台评分方案（2026-12-01）：扩展名/后缀/默认已关联/前缀/段/通配路径全部来自本平台实现
    // （平台/Windows|Linux|macOS/评分规则_<平台>.cpp），这里不再写死 Windows 表。
    m_规则 = 构建评分规则(默认评分目录());
}

void 文件评分器::置已关联后缀(std::vector<std::string> 后缀) {
    m_规则.默认已关联后缀.clear();
    m_规则.默认已关联后缀.reserve(后缀.size());
    for (auto& 项 : 后缀) {
        if (!项.empty() && 项.front() == '.') {
            项.erase(项.begin());
        }
        m_规则.默认已关联后缀.insert(到小写(项));
    }
}

bool 文件评分器::后缀是否已关联(std::string_view 后缀) const {
    return m_规则.默认已关联后缀.find(到小写(后缀)) !=
           m_规则.默认已关联后缀.end();  // D-236：去双重拷贝
}

void 文件评分器::置环境(std::string 系统目录, std::string 程序目录, std::string 程序目录X86,
                        std::string 公共数据, std::string 本地数据, std::string 用户目录) {
    /* 目录先归一到本平台分隔符（Windows 认 `\`、POSIX 认 `/`），规则表按原生分隔符拼写；
       评分入口不再对完整路径做 `/`→`\` 的整串拷贝（旧做法每个文件一次堆分配）。 */
    const auto 归一 = [](std::string& 目录) {
        for (char& 字符 : 目录) {
            if (字符 != 路径分隔 && 平台::是路径分隔符(目录, 字符)) {
                字符 = 路径分隔;
            }
        }
    };
    归一(系统目录);
    归一(程序目录);
    归一(程序目录X86);
    归一(公共数据);
    归一(本地数据);
    归一(用户目录);

    // 规则表由本平台实现重建（Windows 表 = 旧源口径；POSIX 表 = 本平台目录体系）
    m_规则 = 构建评分规则(评分目录{系统目录, 程序目录, 程序目录X86, 公共数据, 本地数据,
                                   用户目录});
}

std::int32_t 文件评分器::取盘符加分(std::uint8_t 盘符) noexcept {
    return 平台盘符加分(盘符);  // Windows=旧源 C0/D3/E2/F1 口径；POSIX 恒 0
}

std::int32_t 文件评分器::取修改时间评分(std::int64_t 修改时间, std::int64_t 当前时间) const {
    const std::int64_t 差秒 = 当前时间 - 修改时间;
    const std::int64_t 天数 = 差秒 < 0 ? 0 : 差秒 / 86400;
    if (天数 <= 5) {
        return 5;
    }
    if (天数 <= 15) {
        return 4;
    }
    if (天数 <= 30) {
        return 3;
    }
    if (天数 <= 90) {
        return 2;
    }
    if (天数 <= 180) {
        return 1;
    }
    if (天数 <= 365) {
        return -1;
    }
    if (天数 <= 2 * 365) {
        return -2;
    }
    return -5;
}

std::int32_t 文件评分器::路径规则命中分(const 路径加分规则项& 规则,
                                     std::string_view 完整路径) const {
    // 快筛：字面前缀 / 最长字面段（区分大小写按原版“字面匹配”，但盘符与目录通常同写法）
    if (!规则.前缀.empty()) {
        if (完整路径.size() < 规则.前缀.size()) {
            return 0;
        }
        if (!匹配::通配内核_整串相同忽略大小写(完整路径.substr(0, 规则.前缀.size()), 规则.前缀)) {
            return 0;
        }
    }
    if (!规则.必含.empty() &&
        !匹配::通配内核_包含忽略大小写(完整路径, 规则.必含)) {
        return 0;
    }
    if (!匹配::通配是否匹配(完整路径, 规则.模式, 路径规则掩码)) {
        return 0;
    }
    // 旧 规则命中分：路径比模式长 → 落在子目录内
    return (完整路径.size() > 规则.模式.size()) ? 规则.子目录分数 : 规则.路径加分;
}

std::int32_t 文件评分器::综合路径评分(std::string_view 文件名, std::string_view 完整路径, bool 是否目录,
                                    const 路径段特征& 特征) const {
    std::int32_t 分数 = 0;
    const std::string 后缀 = 取后缀(文件名);
    if (!是否目录 && 是卸载程序(文件名)) {
        分数 -= 50;
    }
    for (const 前缀规则项& 规则 : m_规则.前缀规则) {
        if (规则.前缀.empty()) {
            continue;
        }
        // ① 盘符门（仅 Windows）：异盘整条出局；POSIX 无盘符概念，规则表也没有盘符前缀
        if constexpr (平台有盘符) {
            if (特征.盘符 != 0 && 规则.前缀[0] != static_cast<char>(特征.盘符)) {
                continue;
            }
        }
        // ② 需为 exe 门
        if (规则.需为exe && 后缀 != ".exe") {
            continue;
        }
        const std::size_t 前缀长 = 规则.前缀.size();
        if (完整路径.size() >= 前缀长 && 完整路径.substr(0, 前缀长) == 规则.前缀) {
            分数 += 规则.内部分数;
            break;
        }
        if (完整路径.size() + 1 == 前缀长 && 完整路径 == 规则.前缀.substr(0, 前缀长 - 1)) {
            分数 += 规则.本身分数;
            break;
        }
    }
    for (const auto& [段名, 分] : m_规则.段规则) {
        const std::uint64_t 掩码 = 段掩码(段名);
        if ((特征.位图 & 掩码) != 掩码) {
            continue;  // 位图粗筛：两位没全落就绝不可能命中
        }
        if (特征.段命中(完整路径, 段名)) {
            分数 += 分;
        }
    }
    return 分数;
}

std::int16_t 文件评分器::取文件评分(std::string_view 文件名, std::string_view 完整路径, bool 是否目录,
                                  std::int64_t 修改时间, std::int64_t 当前时间) const {
    /* 规则表按本平台原生分隔符拼写（Windows `\`、POSIX `/`），这里直接评完整路径：
       不再做 `/`→`\` 的整串归一（旧做法每个文件一次堆分配）；扫描仍同时认 `\` 与 `/`，
       跨平台库里的另一种写法也能正确数层数/切段。 */
    std::int64_t 分数 = 0;
    路径段特征 特征;
    特征.构建(完整路径);

    // ① 旧 取文件评分:597 路径扣分表优先，整表落空才查加分表，命中即定分
    std::int32_t 规则分 = 0;
    for (const 路径加分规则项& 规则 : m_规则.路径扣分表) {
        规则分 = 路径规则命中分(规则, 完整路径);
        if (规则分 != 0) break;
    }
    if (规则分 == 0) {
        for (const 路径加分规则项& 规则 : m_规则.路径加分表) {
            规则分 = 路径规则命中分(规则, 完整路径);
            if (规则分 != 0) break;
        }
    }
    分数 = 规则分;

    // ② 旧 :601-625 两层后缀判定：后缀加分表命中 → 加分；否则看系统是否已关联
    if (!是否目录) {
        std::string 裸后缀;
        const std::size_t 点 = 文件名.rfind('.');
        if (点 != std::string_view::npos && 点 + 1 < 文件名.size()) {
            // P1-31 旧源 枚举_评分:612-619：后缀原样查表（键全小写、比较大小写敏感），
            // 不得先折小写，否则 IMG.JPG 会错误命中 jpg 的 +50。
            裸后缀.assign(文件名.substr(点 + 1));
        }
        if (!裸后缀.empty()) {
            const auto 命中 = m_规则.后缀加分表.find(裸后缀);
            if (命中 != m_规则.后缀加分表.end()) {
                分数 += 命中->second;
            } else if (!后缀是否已关联(裸后缀)) {
                分数 -= 后缀扣分;
            }
        } else {
            分数 -= 后缀扣分;  // 没有后缀，直接扣分
        }
    }

    // ③ 旧 :738 评分.取文件路径评分（CFileScorer::CalculatePathScore）
    分数 += 路径算法评分(完整路径, m_规则.扩展名表);

    // ④ 旧 :740-744 层数 / 盘符 / 时间 / 综合路径
    分数 -= static_cast<std::int64_t>(特征.层数);
    分数 += 取盘符加分(特征.盘符);
    分数 += 取修改时间评分(修改时间, 当前时间);
    分数 += 综合路径评分(文件名, 完整路径, 是否目录, 特征);

    if (分数 <= -32768) {
        return static_cast<std::int16_t>(-32768);
    }
    if (分数 >= 32767) {
        return static_cast<std::int16_t>(32767);
    }
    return static_cast<std::int16_t>(分数);
}

}  // namespace 迅捷搜::评分
