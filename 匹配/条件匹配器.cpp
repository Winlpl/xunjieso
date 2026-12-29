// 匹配/条件匹配器.cpp
// 旧源：匹配查找/匹配算法:27-1290 `文本条件匹配器` + :454-530 是否启用英文缩写搜索
// 只落 UTF-8 轨（数据库字段匹配口径）；UTF-16 轨（界面表达式/高亮）留高亮接线时按需补。
#include "条件匹配器.h"

#include "字符匹配.h"
#include "通配内核.h"
#include "../平台/平台.h"

#include <cstring>

namespace 迅捷搜::匹配 {

namespace {

// 旧源 文本特征常量64（文本操作:4070 类内的标记位）
inline constexpr std::uint64_t 特位_简繁 = 1ull << 58;
inline constexpr std::uint64_t 特位_全角 = 1ull << 59;
inline constexpr std::uint64_t 特位_中文 = 1ull << 60;
inline constexpr std::uint64_t 特位_英文 = 1ull << 61;
inline constexpr std::uint64_t 特位_大写 = 1ull << 62;
inline constexpr std::uint64_t 特位_通配 = 1ull << 63;

inline bool 特征含(std::uint64_t 特征, std::uint64_t 位) noexcept { return (特征 & 位) != 0; }
inline bool 特征空(std::uint64_t 特征) noexcept { return 特征 == 0; }

// 旧源 :454 是否启用英文缩写搜索（UTF-8 轨：末 4 字节小写折叠比对）
// 白名单：.lnk / .exe（程序类）、.rar / .zip（压缩包）、.7z（末尾 3 字节 [. 7 z]）
bool 是否启用英文缩写搜索_扩展名白名单(std::string_view 文本) noexcept {
    constexpr std::uint32_t 扩展名_lnk = 1802398766u;  // UTF8 [.lnk]
    constexpr std::uint32_t 扩展名_exe = 1702389038u;  // UTF8 [.exe]
    constexpr std::uint32_t 扩展名_rar = 1918988846u;  // UTF8 [.rar]
    constexpr std::uint32_t 扩展名_zip = 1885960750u;  // UTF8 [.zip]
    constexpr std::uint32_t 扩展名_7z = 0x007A372Eu;   // UTF8 末尾4字节右移8位后 [. 7 z]

    if (文本.size() > 5) {
        std::uint32_t 后缀 = 0;
        std::memcpy(&后缀, 文本.data() + 文本.size() - 4, 4);  // 小端机读出即旧源整数口径
        后缀 |= 0x20202020u;  // 位运算转为小写
        if (后缀 == 扩展名_lnk || 后缀 == 扩展名_exe) return true;   // 程序类
        if (后缀 == 扩展名_rar || 后缀 == 扩展名_zip) return true;   // 压缩包
        if ((后缀 >> 8) == 扩展名_7z) return true;
    }
    return false;
}

// 旧源 :416 选择区分大小写
bool 选择区分大小写(bool 是否区分, std::uint64_t 表达式特征, std::uint64_t 文本特征) noexcept {
    if (是否区分) return true;
    if (特征空(文本特征)) return 是否区分;
    // 全角字母不置 [英文]/[大写] 位：若任一侧含全角字符，不能按 ASCII 特征推断
    // “两侧都无大写所以直接区分大小写”，否则如 a.txt 会漏掉 Ａ.txt。
    if ((表达式特征 | 文本特征) & 特位_全角) return 是否区分;
    if (!特征含(文本特征, 特位_英文)) return true;
    if (!特征含(表达式特征, 特位_英文)) return true;

    if (特征含(表达式特征, 特位_大写)) {
        if (!特征含(文本特征, 特位_英文)) return true;
    } else if (!特征含(文本特征, 特位_大写)) {
        return true;
    }
    return 是否区分;
}

// 旧源 :1024 累加匹配度：贡献 = 得分 × 匹配长度 / 总长度
inline void 累加匹配度(bool 启用, float& 累加, float 得分, std::size_t 匹配长度,
                       std::size_t 总长度) noexcept {
    const float 总长 = static_cast<float>(总长度);
    const float 匹长 = static_cast<float>(匹配长度);
    if (启用 && 总长 != 0.0f && 匹长 > 0.0f) {
        累加 += (得分 * 匹长 / 总长);
    }
}

// 旧源 搜索查询:1322-1336 收到查找内容事件（挂在文本条件匹配器上,__加入 每段触发,
// 匹配算法:1174）：段无 '*'/'?' 且形态匹配 "?:\*"（w_文本_模糊匹配：?=任意一个字符、
// \ 字面、*=任意尾）→ 尾补 '*'，"C:\Windows" 变前缀匹配 "C:\Windows*"。
// 首字符不限 ASCII 字母（? 匹配任意字符），UTF-8 轨按首码点(1~4 字节)口径。
bool 目录词形态(std::string_view 内容) noexcept {
    return 迅捷搜::平台::文本含路径形态(内容);
}

// 全半角兼容里 `。`(U+3002) 与半角 `.` 互认、全角 `．`(U+FF0E) 与半角 `.` 互认，
// 但 `。` 与 `．` 同字节长不互认（与 匹配UTF8字符 原语义一致）；从文本创建 只给
// U+FF01..FF5E 的字符置 [全角]，`。` 不进该位，容错判定必须单独识别，否则会被当成严格字面。
inline constexpr std::string_view 全角句号字节("\xE3\x80\x82", 3);
bool 文本含全角句号(std::string_view 文本) noexcept {
    return 文本.find(全角句号字节) != std::string_view::npos;
}

// 特征里的 [中文] 只覆盖 U+4E00..U+9FA5（及简繁表扩展）；而匹配端 是否汉字 还认
// U+3400..U+4DBF / U+F900..U+FAFF / U+9FA6..U+9FFF。拼音路由要按真实 是否汉字 判，
// 避免这些边界汉字被漏判成“无中文可拼音”而误走字面预筛。
bool 文本含汉字字符(std::string_view 文本) noexcept {
    for (std::size_t 位 = 0; 位 < 文本.size();) {
        // 8 字节 ASCII 快跳：英文文件名整段无高位位，避免逐字节解码
        if (位 + 8 <= 文本.size()) {
            std::uint64_t 块 = 0;
            std::memcpy(&块, 文本.data() + 位, 8);
            if ((块 & 0x8080808080808080ull) == 0) {
                位 += 8;
                continue;
            }
        }
        const std::uint8_t 首 = static_cast<std::uint8_t>(文本[位]);
        if (首 < 0x80) {
            ++位;
            continue;
        }
        const std::size_t 长 = UTF8长度(首);
        if (长 == 0 || 位 + 长 > 文本.size()) return false;
        if (长 == 3 && 是否汉字(解码UTF8(文本, 位, 3))) return true;
        位 += 长;
    }
    return false;
}

// 字面快路径的单字符等价判定直接委托 匹配UTF8字符，避免在两处维护全半角/大小写规则。
// 字面掩码只允许 全半角/区分大小写 两位：调用点已确认拼音/同音/简繁/缩写/转义全部关闭，
// 或只把“字面命中”当正向短路（字面命中必然也是通配内核认可的命中路径）。
bool 字面段匹配(std::string_view 文本, std::size_t 文起, std::string_view 模式,
                std::uint32_t 字面掩码, std::size_t& 文止) noexcept {
    std::size_t 模位 = 0;
    std::size_t 文位 = 文起;
    while (模位 < 模式.size()) {
        if (文位 >= 文本.size()) return false;
        const std::uint8_t 文首 = static_cast<std::uint8_t>(文本[文位]);
        const std::size_t 文长 = UTF8长度(文首);
        const std::uint8_t 模首 = static_cast<std::uint8_t>(模式[模位]);
        const std::size_t 模长 = UTF8长度(模首);
        const std::uint32_t 文码 = 解码UTF8(文本, 文位, 文长);
        const 单字符命中 命中 = 匹配UTF8字符(文码, 文长, 模式, 模位, 模长, 字面掩码);
        if (!命中.命中) return false;
        模位 += 命中.表达式字节;
        文位 += 文长;
    }
    文止 = 文位;
    return true;
}

bool 字面包含(std::string_view 文本, std::string_view 模式, std::uint32_t 字面掩码) noexcept {
    if (模式.empty()) return true;
    const std::uint8_t 模首 = static_cast<std::uint8_t>(模式[0]);
    const bool 首字ASCII = 模首 < 0x80u;
    const bool 不区分 = (字面掩码 & 掩码_区分大小写) == 0;
    for (std::size_t 起 = 0; 起 < 文本.size();) {
        const std::uint8_t 文首 = static_cast<std::uint8_t>(文本[起]);
        // 首字符是 ASCII 且文本起点也是 ASCII 时，同长分支只可能同字节或大小写折叠命中；
        // 直接跳过绝大多数候选起点（非 ASCII 仍交 匹配UTF8字符 处理全半角等容错）。
        if (首字ASCII && 文首 < 0x80u) {
            const bool 首字命中 = 不区分
                ? ([](std::uint8_t 甲, std::uint8_t 乙) noexcept {
                      const auto 折 = [](std::uint8_t 字节) noexcept {
                          return static_cast<std::uint8_t>((字节 >= 'A' && 字节 <= 'Z') ? 字节 + 32u : 字节);
                      };
                      return 折(甲) == 折(乙);
                  }(文首, 模首))
                : (文首 == 模首);
            if (!首字命中) {
                ++起;
                continue;
            }
        }
        std::size_t 止 = 0;
        if (字面段匹配(文本, 起, 模式, 字面掩码, 止)) return true;
        起 += UTF8长度(文首);
    }
    return false;
}

bool 字面前缀(std::string_view 文本, std::string_view 模式, std::uint32_t 字面掩码) noexcept {
    if (模式.empty()) return true;
    if (文本.empty()) return false;
    std::size_t 止 = 0;
    return 字面段匹配(文本, 0, 模式, 字面掩码, 止);
}

bool 字面后缀(std::string_view 文本, std::string_view 模式, std::uint32_t 字面掩码) noexcept {
    if (模式.empty()) return true;
    if (文本.empty()) return false;
    // 后缀从尾部逐码点向前比对：只扫描模式长度，避免像包含那样逐起点试到结尾。
    // 畸形 UTF-8 回退原逐起点口径，正常 UTF-8 语义与 匹配UTF8字符 完全一致。
    std::size_t 模尾 = 模式.size();
    std::size_t 文尾 = 文本.size();
    bool 正常 = true;
    while (模尾 > 0) {
        if (文尾 == 0) return false;
        std::size_t 模起 = 模尾 - 1;
        while (模起 > 0 && (static_cast<std::uint8_t>(模式[模起]) & 0xC0u) == 0x80u) --模起;
        std::size_t 文起 = 文尾 - 1;
        while (文起 > 0 && (static_cast<std::uint8_t>(文本[文起]) & 0xC0u) == 0x80u) --文起;
        const std::size_t 模长 = 模尾 - 模起;
        const std::size_t 文长 = 文尾 - 文起;
        if (UTF8长度(static_cast<std::uint8_t>(模式[模起])) != 模长 ||
            UTF8长度(static_cast<std::uint8_t>(文本[文起])) != 文长) {
            正常 = false;
            break;
        }
        const std::uint32_t 文码 = 解码UTF8(文本, 文起, 文长);
        if (!匹配UTF8字符(文码, 文长, 模式, 模起, 模长, 字面掩码).命中) return false;
        模尾 = 模起;
        文尾 = 文起;
    }
    if (正常) return 模尾 == 0;
    for (std::size_t 起 = 0; 起 < 文本.size();) {
        std::size_t 止 = 0;
        if (字面段匹配(文本, 起, 模式, 字面掩码, 止) && 止 >= 文本.size()) return true;
        起 += UTF8长度(static_cast<std::uint8_t>(文本[起]));
    }
    return false;
}

bool 简单形态字面匹配(判断通配符类型 类型, std::string_view 文本,
                      std::string_view 去星, std::uint32_t 字面掩码) noexcept {
    switch (类型) {
        case 判断通配符类型::包含文本:
            return 字面包含(文本, 去星, 字面掩码);
        case 判断通配符类型::是否以文本开头:
            return 字面前缀(文本, 去星, 字面掩码);
        case 判断通配符类型::是否以文本结束:
            return 字面后缀(文本, 去星, 字面掩码);
        default:
            return false;
    }
}

// 仅含 `*` 与字面字符（无 `?`）的星号形态：字面级 glob 匹配。
// `*` 匹配任意个完整字符，字面字符经 匹配UTF8字符 做全半角/大小写等价；
// 回溯只保留最近一个 `*` 的锚点（没有 `?` 时贪心最早匹配成立）。
bool 星号通配字面匹配(std::string_view 文本, std::string_view 模式,
                      std::uint32_t 字面掩码) noexcept {
    constexpr std::size_t 无锚 = static_cast<std::size_t>(-1);
    std::size_t 模位 = 0;
    std::size_t 文位 = 0;
    std::size_t 星模 = 无锚;
    std::size_t 星文 = 0;
    while (true) {
        if (模位 >= 模式.size() && 文位 >= 文本.size()) return true;
        if (模位 < 模式.size() && 模式[模位] == '*') {
            while (模位 < 模式.size() && 模式[模位] == '*') ++模位;
            if (模位 >= 模式.size()) return true;  // 尾部星号吃尽剩余文本
            星模 = 模位;
            星文 = 文位;
            continue;
        }
        if (模位 < 模式.size() && 文位 < 文本.size()) {
            const std::uint8_t 文首 = static_cast<std::uint8_t>(文本[文位]);
            const std::size_t 文长 = UTF8长度(文首);
            const std::uint8_t 模首 = static_cast<std::uint8_t>(模式[模位]);
            const std::size_t 模长 = UTF8长度(模首);
            const std::uint32_t 文码 = 解码UTF8(文本, 文位, 文长);
            const 单字符命中 命中 = 匹配UTF8字符(文码, 文长, 模式, 模位, 模长, 字面掩码);
            if (命中.命中) {
                模位 += 命中.表达式字节;
                文位 += 文长;
                continue;
            }
        }
        if (星模 == 无锚 || 星文 >= 文本.size()) return false;
        星文 += UTF8长度(static_cast<std::uint8_t>(文本[星文]));
        文位 = 星文;
        模位 = 星模;
    }
}

// 旧源 :1070 __加入 的条目构建：去首尾空 → 星号压缩 → 收到查找内容事件补星 →
// 特征 → 加星形态 → 形态分类 → 建索引
void 构建条件项(条件项& 项, std::string 内容, bool 自动添加星号) {
    // 折叠前原文：关闭星号通配时 `*` 按字面匹配，连续 `*` 的个数必须保留
    // （如 `**?` 不能当成 `*?`）。星号开启的快路径仍用折叠形态，保持原口径。
    项.未折叠 = 内容;

    // 星号压缩：连续 `*` 折叠为一个（旧源 :1156-1172）
    std::string 折叠;
    折叠.reserve(内容.size());
    char 上一个 = 0;
    for (char 当前 : 内容) {
        if (当前 == '*' && 上一个 == '*') continue;
        折叠.push_back(当前);
        上一个 = 当前;
    }
    内容 = std::move(折叠);

    // G-14 / 旧源 :1174 解析过程_收到查找内容：每段独立判定（不是整词）——
    // "C:\Windows\|*.tmp" 的左段照样补星成 "C:\Windows\*"；"1:\x" 非字母开头也补星。
    if (内容.find('*') == std::string::npos && 内容.find('?') == std::string::npos &&
        目录词形态(内容)) {
        内容.push_back('*');
        项.未折叠.push_back('*');  // 同步补星：关闭星号时仍按同一字面形态匹配
    }

    项.特征 = 算法::从文本创建(内容);
    项.无通配符 = 内容;
    项.通配符 = 内容;
    项.含全角句号 = 文本含全角句号(内容);
    项.句点可互认 = 项.含全角句号 || 内容.find('.') != std::string::npos;

    // 自动加星：原文无 `*` `?` 时前后补 `*`（旧源 :1184-1196）。
    // P2-39：`通配符` 字段恒加星，自动添加星号 开关只影响匹配端选字段，不影响本字段形态。
    (void)自动添加星号;
    if (内容.find('*') == std::string::npos && 内容.find('?') == std::string::npos) {
        项.通配符.insert(项.通配符.begin(), '*');
        项.通配符.push_back('*');
    }

    // 通配符类型穷尽式判定（旧源 :1202-1247）：先无条件置为"通配符"，
    // 仅当形态能被快路径精确表达时才覆盖。含 '?' 恒保持"通配符"。
    项.类型 = 判断通配符类型::通配符;
    const std::size_t 星数 = [] (std::string_view s) {
        std::size_t n = 0;
        for (char c : s) n += (c == '*') ? 1 : 0;
        return n;
    }(内容);
    if (内容.find('*') != std::string::npos && 内容.find('?') == std::string::npos) {
        项.移除通配符 = 内容;
        项.移除通配符.erase(std::remove(项.移除通配符.begin(), 项.移除通配符.end(), '*'),
                            项.移除通配符.end());
        if (项.移除通配符.empty()) {
            项.类型 = 判断通配符类型::匹配全部;  // 纯"*"：命中一切，零比较短路
        } else if (星数 == 1) {
            if (!内容.empty() && 内容.front() == '*') {
                项.类型 = 判断通配符类型::是否以文本结束;  // "*abc"
            } else if (!内容.empty() && 内容.back() == '*') {
                项.类型 = 判断通配符类型::是否以文本开头;  // "abc*"
            }
            // 否则 "a*b" 中置星号 → 保持"通配符"
        } else if (星数 == 2) {
            if (!内容.empty() && 内容.front() == '*' && 内容.back() == '*') {
                项.类型 = 判断通配符类型::包含文本;  // "*abc*"
            }
        }
        // 星数 >= 3 → 保持"通配符"
    }

    // 字面快路径索引：包含文本形态建在去星词上（匹配端传 移除通配符 给 单次寻找，
    // 索引必须建在同一搜索词上，否则位表按 '*' 匹配而文件名不可能含 '*' → 恒不匹配）
    if (项.类型 == 判断通配符类型::包含文本) {
        项.索引.建立索引(项.移除通配符.data(), static_cast<int>(项.移除通配符.size()));
    } else {
        项.索引.建立索引(项.无通配符.data(), static_cast<int>(项.无通配符.size()));
    }

    // 复杂通配形态（中置星 / 多星 / 含 `?`）：把 '*' 与 '?' 之间的非空字面段
    // 各自建索引，匹配端在无容错路径上用它们做“按序出现 + 首尾锚定”的否定预筛。
    if (项.类型 == 判断通配符类型::通配符 &&
        (内容.find('*') != std::string::npos || 内容.find('?') != std::string::npos)) {
        const std::string_view 原文(内容);
        项.复杂字面段.reserve(4);
        std::size_t 起 = 0;
        while (起 < 原文.size()) {
            const std::size_t 隔 = 原文.find_first_of("*?", 起);
            const std::size_t 止 = (隔 == std::string_view::npos) ? 原文.size() : 隔;
            if (止 > 起) {
                通配字面段 段;
                段.文本.assign(原文.substr(起, 止 - 起));
                段.索引.建立索引(段.文本.data(), static_cast<int>(段.文本.size()));
                项.复杂字面段.push_back(std::move(段));
            }
            if (隔 == std::string_view::npos) break;
            起 = 隔 + 1;
        }
    }
}

// 复杂通配形态的字面段否定预筛（要求：星号通配启用、无容错、无转义）：
// 模式按 '*' 与 '?' 切出的字面段必须按序出现；模式不以 '*' / '?' 开头时首段锚定文本首，
// 不以 '*' / '?' 结尾时尾段锚定文本尾。`?` 只吃一个完整字符、不改变两侧顺序，
// 所以这些条件对含 `?` 的模式同样必要。返回 false 必定不命中（必要条件），
// 返回 true 仍交由 通配是否匹配 精判，保证语义一致。
bool 复杂通配字面段预筛(const 条件项& 项, std::string_view 文本, bool 区分大小写) noexcept {
    const std::vector<通配字面段>& 段表 = 项.复杂字面段;
    if (段表.empty()) return true;
    const std::size_t 文本长 = 文本.size();
    std::size_t 字面总长 = 0;  // 字面段总长（不含 '*' 与 '?' 占位）超出文本必不命中
    for (const 通配字面段& 段 : 段表) {
        字面总长 += 段.文本.size();
    }
    if (字面总长 > 文本长) return false;
    const std::string_view 模式(项.无通配符);
    const bool 首无锚 = !模式.empty() && (模式.front() == '*' || 模式.front() == '?');
    const bool 尾无锚 = !模式.empty() && (模式.back() == '*' || 模式.back() == '?');
    if (!首无锚 && !尾无锚 && 段表.size() == 1) {
        return 文本长 == 段表[0].文本.size();  // 防御：非通配形态不走这里
    }

    std::size_t 文位 = 0;
    std::size_t 起始段 = 0;
    std::size_t 尾界 = 文本长;
    if (!首无锚) {
        const 通配字面段& 首段 = 段表.front();
        if (首段.文本.size() > 文本长) return false;
        if (区分大小写) {
            if (std::memcmp(文本.data(), 首段.文本.data(), 首段.文本.size()) != 0) return false;
        } else {
            if (!通配内核_整串相同忽略大小写(文本.substr(0, 首段.文本.size()), 首段.文本)) {
                return false;
            }
        }
        文位 = 首段.文本.size();
        起始段 = 1;
    }
    std::size_t 结束段 = 段表.size();
    if (!尾无锚) {
        const 通配字面段& 尾段 = 段表.back();
        if (尾段.文本.size() > 文本长) return false;
        const std::size_t 尾始 = 文本长 - 尾段.文本.size();
        if (尾始 < 文位) return false;  // 首锚与尾锚重叠（字面段不能重叠吃字符）
        if (区分大小写) {
            if (std::memcmp(文本.data() + 尾始, 尾段.文本.data(), 尾段.文本.size()) != 0) {
                return false;
            }
        } else {
            if (!通配内核_整串相同忽略大小写(文本.substr(尾始), 尾段.文本)) return false;
        }
        尾界 = 尾始;
        结束段 = 段表.size() - 1;
    }

    for (std::size_t i = 起始段; i < 结束段; ++i) {
        const 通配字面段& 段 = 段表[i];
        if (段.文本.size() > 尾界 - 文位) return false;
        const char* 命中 = 段.索引.单次寻找(
            段.文本.data(), 文本.data(), static_cast<int>(文本长), 区分大小写,
            static_cast<int>(文位));
        if (命中 == nullptr) return false;
        const std::size_t 命中位 = static_cast<std::size_t>(命中 - 文本.data());
        if (命中位 + 段.文本.size() > 尾界) return false;
        文位 = 命中位 + 段.文本.size();
    }
    return true;
}

}  // namespace

// 对外复用（高亮端也要按本行文本收口缩写位，不能只在搜索端门控）
bool 是否启用英文缩写搜索(std::string_view 文本) noexcept {
    return 是否启用英文缩写搜索_扩展名白名单(文本);
}

std::size_t 条件匹配器::解析(std::string_view 表达式, char 或符号, char 且符号,
                             bool 删首尾空, bool 自动添加星号) {
    清空();
    m_自动添加星号 = 自动添加星号;
    m_且符号 = 且符号;

    std::string 当前内容;
    std::vector<条件项> 工作数组;
    bool 引号中 = false;

    auto 裁剪空白 = [&删首尾空](std::string& s) {
        if (!删首尾空) return;
        std::size_t 起 = 0;
        while (起 < s.size() && s[起] == ' ') ++起;
        std::size_t 止 = s.size();
        while (止 > 起 && s[止 - 1] == ' ') --止;
        s.erase(止);  // erase(止) 即删 [止, end)
        s.erase(0, 起);
    };

    auto 加入 = [&](bool 提升为组) {
        if (!当前内容.empty()) {
            裁剪空白(当前内容);
            if (!当前内容.empty()) {  // 纯空白条件段：裁剪后为空，直接忽略（旧源 :1138）
                条件项 项;
                构建条件项(项, 当前内容, m_自动添加星号);
                工作数组.push_back(std::move(项));
            }
            当前内容.clear();
        }
        if (提升为组 && !工作数组.empty()) {
            m_组.push_back(std::move(工作数组));
            工作数组.clear();
        }
    };

    for (char 当前 : 表达式) {
        if (当前 == '"') {  // 引号包裹切换：引号本身不进条件文本
            引号中 = !引号中;
            continue;
        }
        if (引号中) {  // 引号内：或/且运算符失效，一律字面量
            当前内容.push_back(当前);
            continue;
        }
        if (当前 == 或符号) {
            加入(true);  // 新或组
        } else if (当前 == 且符号) {
            加入(false);  // 同组新且项
        } else {
            当前内容.push_back(当前);
        }
    }
    加入(true);  // 末尾残留段

    return m_组.size();
}

void 条件匹配器::清空() {
    m_组.clear();
    m_自动添加星号 = false;
    m_且符号 = ' ';
}

int 条件匹配器::是否需要匹配(std::uint64_t 文本特征, std::uint32_t 掩码) const {
    if (特征空(文本特征)) return 0;
    // 旧源默认 96 = 恒开逃生门；把设置传进来时按 拼音首字母/拼音全拼 两位收放行率
    const bool 允许逃生 = (掩码 & (掩码_拼音首字母 | 掩码_拼音全拼)) != 0;
    for (std::size_t i = 0; i < m_组.size(); ++i) {
        bool 组全部通过 = true;
        for (const 条件项& 项 : m_组[i]) {
            if (!算法::是否需要匹配(项.特征, 文本特征, 允许逃生)) {
                组全部通过 = false;  // 该且项所需特征在文本特征中缺失 → 整组必败
                break;
            }
        }
        if (组全部通过) return static_cast<int>(i);
    }
    return -1;
}

bool 条件匹配器::条件数组_是否匹配(const std::vector<条件项>& 组, std::string_view 文本,
                                   std::uint64_t 文本特征, std::uint32_t 掩码,
                                   bool 自动添加星号, float* 匹配度) {
    const bool 启用匹配度 = (匹配度 != nullptr);
    float 累加 = 0;
    const std::size_t 文本长 = 文本.size();

    const bool 支持拼音 = (掩码 & (掩码_拼音首字母 | 掩码_拼音全拼)) != 0;
    const bool 星号通配启用 = (掩码 & 掩码_星号) != 0;
    std::uint32_t 模糊掩码 = 掩码;  // 问号/星号/完全匹配/全角/简繁/同音 不随子条件变化

    // 英文缩写只对白名单后缀开放：文本整趟不变，门控循环外算一次
    bool 英文缩写搜索 = (掩码 & 掩码_英文缩写) != 0;
    if (英文缩写搜索) {
        英文缩写搜索 = 是否启用英文缩写搜索_扩展名白名单(文本);
    }
    if (!英文缩写搜索) 模糊掩码 &= ~掩码_英文缩写;

    for (const 条件项& 项 : 组) {
        const std::uint64_t 表达式特征 = 项.特征;

        // 双侧非空才短路（空特征下子集判定行为不作保证，交由真实匹配兜底）
        if (!特征空(表达式特征) && !特征空(文本特征)) {
            if (!算法::是否需要匹配(表达式特征, 文本特征, 支持拼音)) {
                return false;  // 本且项所需特征在文本中缺失 → 且组整组失败
            }
        }

        // 容错路由标记
        bool 使用拼音匹配 = 支持拼音 && 特征含(表达式特征, 特位_英文);
        if (使用拼音匹配 && !特征空(文本特征)) {
            // 特征 [中文] 边界外仍有 是否汉字 范围内的汉字（见 文本含汉字字符）
            使用拼音匹配 = 特征含(文本特征, 特位_中文) || 文本含汉字字符(文本);
        }
        const bool 使用同音匹配 = (掩码 & 掩码_同音别字) != 0 && 特征含(表达式特征, 特位_中文) &&
                                  (特征空(文本特征) || 特征含(文本特征, 特位_中文));
        // 全半角：除两侧 [全角] 外，任一侧出现 `。` 也可能与 `.` 互认。
        // `。` 与 `．` 同长不互认，交给 匹配UTF8字符 精判。
        bool 使用全角匹配 = false;
        if ((掩码 & 掩码_全半角) != 0) {
            使用全角匹配 = 特征含(表达式特征, 特位_全角) || 项.含全角句号 ||
                          特征空(文本特征) || 特征含(文本特征, 特位_全角) ||
                          (项.句点可互认 && 文本含全角句号(文本));
        }
        const bool 使用繁简匹配 = (掩码 & 掩码_简繁) != 0 && 特征含(表达式特征, 特位_简繁) &&
                                  (特征空(文本特征) || 特征含(文本特征, 特位_简繁));
        const bool 使用缩写匹配 = 英文缩写搜索 && 特征含(表达式特征, 特位_英文) &&
                                  (特征空(文本特征) || 特征含(文本特征, 特位_英文));

        const bool 区分大小写 = 选择区分大小写((掩码 & 掩码_区分大小写) != 0, 表达式特征, 文本特征);
        模糊掩码 = (模糊掩码 & ~掩码_区分大小写) | (区分大小写 ? 掩码_区分大小写 : 0u);
        模糊掩码 = (模糊掩码 & ~(掩码_拼音首字母 | 掩码_拼音全拼)) |
                   (使用拼音匹配 ? (掩码 & (掩码_拼音首字母 | 掩码_拼音全拼)) : 0u);

        const bool 有通配位 = 特征含(表达式特征, 特位_通配);
        const char* 默认指针 = 项.无通配符.data();
        const std::size_t 默认长度 = 项.无通配符.size();

        // 字面快路径开关：拼音/同音/全角/简繁/缩写/反斜杠转义全关 → 字面比较可同时判真伪；
        // 仅打开全半角 → 仍可做字面比较（正确性由 匹配UTF8字符 单字符语义保证）；
        // 其它容错开启时，字面命中仍可作为正向短路（命中必然被通配内核认可），未命中才交内核。
        const bool 无边转义 = (模糊掩码 & 掩码_反斜杠转义) == 0;
        const bool 无容错 = 无边转义 && !使用拼音匹配 && !使用同音匹配 && !使用全角匹配 &&
                            !使用繁简匹配 && !使用缩写匹配;
        const bool 仅全角容错 = 无边转义 && 使用全角匹配 && !使用拼音匹配 && !使用同音匹配 &&
                                !使用繁简匹配 && !使用缩写匹配;
        const std::uint32_t 字面掩码 =
            (区分大小写 ? 掩码_区分大小写 : 0u) | (使用全角匹配 ? 掩码_全半角 : 0u);

        if (特征空(文本特征)) {  // A：没有特征（调用方没建特征，例如高亮提取）
            if (!有通配位) {     // 用户没有输入通配符
                if (!使用拼音匹配 && !使用同音匹配 && !使用全角匹配 && !使用繁简匹配 && !使用缩写匹配) {
                    if (默认长度 > 文本长) return false;
                    if (自动添加星号) {
                        if (项.索引.单次寻找(默认指针, 文本.data(), static_cast<int>(文本长),
                                             区分大小写, 0) == nullptr) {
                            return false;
                        }
                        累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                    } else {
                        if (默认长度 != 文本长) return false;
                        if (区分大小写) {
                            if (std::memcmp(文本.data(), 默认指针, 文本长) != 0) return false;
                        } else {
                            if (!通配内核_整串相同忽略大小写(文本, 项.无通配符)) return false;
                        }
                        累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                    }
                } else {
                    if (!通配是否匹配(文本, 项.通配符, 模糊掩码)) return false;
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                }
            } else {  // 用户输入了通配符
                // 关闭星号通配时 `*` 按字面匹配：走折叠前原文，保留连续 `*` 的个数。
                const std::string_view 内核模式 = 星号通配启用
                    ? std::string_view(项.通配符) : std::string_view(项.未折叠);
                if (!通配是否匹配(文本, 内核模式, 模糊掩码)) return false;
                累加匹配度(启用匹配度, 累加, 100.0f, 内核模式.size(), 文本长);
            }
            continue;
        }

        if (有通配位) {  // B：用户输入了通配符
            // 掩码关闭星号通配时 `*` 按字面匹配：形态分类建立在“`*` 是通配符”的前提上，
            // 必须退回通配内核按当前掩码精判（含 匹配全部/包含/开头/结尾 快路径）。
            if (星号通配启用 && 项.类型 == 判断通配符类型::匹配全部) {
                // 纯"*"：命中一切。零比较短路；不携带信息量，不累加匹配度
                continue;
            }
            if (星号通配启用 && 无边转义 && 项.类型 != 判断通配符类型::通配符) {
                const std::string_view 去星(项.移除通配符);
                if (无容错) {
                    if (去星.size() > 文本长) return false;
                    if (项.类型 == 判断通配符类型::包含文本) {
                        // 走预建索引（SBNDM/Two-Way）：构建条件项 已把索引建在去星词上，
                        // 与旧源 UTF16 分支 搜索.单次寻找(移除通配符, ...) 同口径。
                        if (项.索引.单次寻找(去星.data(), 文本.data(), static_cast<int>(文本长),
                                             区分大小写, 0) == nullptr) {
                            return false;
                        }
                        累加匹配度(启用匹配度, 累加, 100.0f, 去星.size(), 文本长);
                    } else if (项.类型 == 判断通配符类型::是否以文本开头) {
                        if (区分大小写) {
                            if (std::memcmp(文本.data(), 去星.data(), 去星.size()) != 0) return false;
                        } else {
                            if (!通配内核_前缀相同忽略大小写(文本, 去星)) return false;
                        }
                        累加匹配度(启用匹配度, 累加, 100.0f, 去星.size(), 文本长);
                    } else {  // 是否以文本结束
                        const std::string_view 尾 = 文本.substr(文本长 - 去星.size());
                        if (区分大小写) {
                            if (尾 != 去星) return false;
                        } else {
                            if (!通配内核_整串相同忽略大小写(尾, 去星)) return false;
                        }
                        累加匹配度(启用匹配度, 累加, 100.0f, 去星.size(), 文本长);
                    }
                } else if (使用全角匹配) {
                    const bool 字面命中 = 简单形态字面匹配(项.类型, 文本, 去星, 字面掩码);
                    if (字面命中) {
                        累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                    } else if (仅全角容错) {
                        return false;
                    } else if (!通配是否匹配(文本, 项.无通配符, 模糊掩码)) {
                        return false;
                    } else {
                        累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                    }
                } else if (!通配是否匹配(文本, 项.无通配符, 模糊掩码)) {
                    return false;
                } else {
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                }
            } else {  // 复杂形态或容错开启 → 字面快判优先，其余交 通配内核
                const bool 无问号形态 = 项.类型 == 判断通配符类型::通配符 &&
                                        项.无通配符.find('?') == std::string_view::npos;
                if (星号通配启用 && 无边转义 && 使用全角匹配 && 无问号形态) {
                    if (星号通配字面匹配(文本, 项.无通配符, 字面掩码)) {
                        累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                        continue;
                    }
                    if (仅全角容错) return false;
                }
                // 复杂通配形态（星号/问号）的无容错否定预筛：只提前拒绝缺少有序字面段/
                // 首尾锚不符的行，命中仍走 通配是否匹配 精判，保证与通配内核语义一致。
                const bool 预筛容错全关 = !使用拼音匹配 && !使用全角匹配 &&
                    (模糊掩码 & (掩码_同音别字 | 掩码_简繁 | 掩码_英文缩写 | 掩码_反斜杠转义)) == 0;
                if (星号通配启用 && 项.类型 == 判断通配符类型::通配符 && 预筛容错全关 &&
                    !项.复杂字面段.empty() &&
                    !复杂通配字面段预筛(项, 文本, 区分大小写)) {
                    return false;
                }
                // 星号开启走折叠形态；星号关闭时 `*` 按字面匹配，用折叠前原文保住 `**` 个数。
                const std::string_view 内核模式 = 星号通配启用
                    ? std::string_view(项.无通配符) : std::string_view(项.未折叠);
                if (!通配是否匹配(文本, 内核模式, 模糊掩码)) return false;
                累加匹配度(启用匹配度, 累加, 100.0f, 内核模式.size(), 文本长);
            }
        } else {  // C：用户没有输入通配符
            if (无容错) {
                if (自动添加星号) {
                    if (默认长度 > 文本长) return false;
                    if (项.索引.单次寻找(默认指针, 文本.data(), static_cast<int>(文本长),
                                         区分大小写, 0) == nullptr) {
                        return false;
                    }
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                } else if (默认长度 != 文本长) {
                    return false;
                } else {
                    if (区分大小写) {
                        if (std::memcmp(文本.data(), 默认指针, 文本长) != 0) return false;
                    } else {
                        if (!通配内核_整串相同忽略大小写(文本, 项.无通配符)) return false;
                    }
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                }
            } else if (仅全角容错) {
                // 通配内核在该分支吃自动加星形态（`文档` → `*文档*`），字面快路径按包含语义对齐。
                if (!字面包含(文本, 项.无通配符, 字面掩码)) return false;
                累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
            } else if (使用全角匹配) {
                // 全半角形态下字面命中必被通配内核认可；未命中仍交内核保留拼音/同音等语义。
                if (字面包含(文本, 项.无通配符, 字面掩码)) {
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                } else if (!通配是否匹配(文本, 项.通配符, 模糊掩码)) {
                    return false;
                } else {
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                }
            } else {
                if (!通配是否匹配(文本, 项.通配符, 模糊掩码)) return false;
                累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
            }
        }
    }

    if (匹配度 != nullptr) *匹配度 = 累加;
    return true;
}

int 条件匹配器::匹配单个(std::string_view 文本, std::uint64_t 文本特征, std::uint32_t 掩码,
                         float* 匹配度, std::size_t 起始组) const {
    if (起始组 >= m_组.size()) return -1;
    for (std::size_t i = 起始组; i < m_组.size(); ++i) {
        if (条件数组_是否匹配(m_组[i], 文本, 文本特征, 掩码, m_自动添加星号, 匹配度)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int 条件匹配器::匹配全部(std::vector<int>& 命中组, std::string_view 文本,
                         std::uint64_t 文本特征, std::uint32_t 掩码, float* 匹配度) const {
    if (m_组.empty()) return -1;
    for (std::size_t i = 0; i < m_组.size(); ++i) {
        if (条件数组_是否匹配(m_组[i], 文本, 文本特征, 掩码, m_自动添加星号, 匹配度)) {
            命中组.push_back(static_cast<int>(i));
        }
    }
    return static_cast<int>(命中组.size());
}

// P1-9：原版 `取索引表达式数组` —— 返回命中或组内每个且项的表达式（自动加星形态）。
std::vector<std::string> 条件匹配器::取组表达式(std::size_t 组) const {
    std::vector<std::string> 结果;
    if (组 >= m_组.size()) return 结果;
    结果.reserve(m_组[组].size());
    for (const 条件项& 项 : m_组[组]) {
        结果.push_back(项.通配符);
    }
    return 结果;
}

std::vector<std::string> 条件匹配器::取组原始表达式(std::size_t 组) const {
    std::vector<std::string> 结果;
    if (组 >= m_组.size()) return 结果;
    结果.reserve(m_组[组].size());
    for (const 条件项& 项 : m_组[组]) {
        结果.push_back(项.无通配符);
    }
    return 结果;
}

std::uint64_t 条件匹配器::取公共特征() const noexcept {
    if (m_组.empty()) return 0;
    std::uint64_t 公共 = 0;
    bool 首组 = true;
    for (const std::vector<条件项>& 组 : m_组) {
        if (组.empty()) continue;
        std::uint64_t 组特征 = 0;
        for (const 条件项& 项 : 组) {
            组特征 |= 项.特征;  // 且项：每个都要命中 → 文本必含全部字符 → 取并集
        }
        公共 = 首组 ? 组特征 : (公共 & 组特征);  // 或组：任一组命中即可 → 只留共同必需位
        首组 = false;
    }
    if (首组) return 0;
    // 只保留参与判断的字符区/中文位 + [英文] 标记位（拼音逃生门依据）。
    // 其余标记位（通配/大写/全角/简繁）不参与字符集判定，避免误导调用方以为有有效预筛。
    return 公共 & (算法::特征掩码_参与判定 | 算法::特征位_英文);
}

bool 条件匹配器::取唯一ASCII后缀(std::string_view &后缀) const noexcept {
    if (m_组.size() != 1 || m_组[0].size() != 1) return false;
    const 条件项 &项 = m_组[0][0];
    if (项.类型 != 判断通配符类型::是否以文本结束) return false;
    const std::string &文本 = 项.移除通配符;
    if (文本.empty()) return false;
    for (const char 字符 : 文本) {
        const unsigned char 字节 = static_cast<unsigned char>(字符);
        if (字节 == 0 || 字节 >= 0x80) return false;
    }
    后缀 = std::string_view(文本);
    return true;
}

}  // namespace 迅捷搜::匹配
