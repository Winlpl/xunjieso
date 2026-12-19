// 匹配/条件匹配器.cpp
// 旧源：匹配查找/匹配算法:27-1290 `文本条件匹配器` + :454-530 是否启用英文缩写搜索
// 只落 UTF-8 轨（数据库字段匹配口径）；UTF-16 轨（界面表达式/高亮）留高亮接线时按需补。
#include "条件匹配器.h"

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

// 旧源 :1070 __加入 的条目构建：去首尾空 → 星号压缩 → 收到查找内容事件补星 →
// 特征 → 加星形态 → 形态分类 → 建索引
void 构建条件项(条件项& 项, std::string 内容, bool 自动添加星号) {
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
    }

    项.特征 = 算法::从文本创建(内容);
    项.无通配符 = 内容;
    项.通配符 = 内容;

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
            使用拼音匹配 = 特征含(文本特征, 特位_中文);
        }
        const bool 使用同音匹配 = (掩码 & 掩码_同音别字) != 0 && 特征含(表达式特征, 特位_中文) &&
                                  (特征空(文本特征) || 特征含(文本特征, 特位_中文));
        const bool 使用全角匹配 = (掩码 & 掩码_全半角) != 0 &&
                                  (特征含(表达式特征, 特位_全角) || 特征空(文本特征) ||
                                   特征含(文本特征, 特位_全角));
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
                if (!通配是否匹配(文本, 项.通配符, 模糊掩码)) return false;
                累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
            }
            continue;
        }

        if (有通配位) {  // B：用户输入了通配符
            if (项.类型 == 判断通配符类型::匹配全部) {
                // 纯"*"：命中一切。零比较短路；不携带信息量，不累加匹配度
                continue;
            }
            const bool 无容错 = (使用拼音匹配 == false || !特征含(文本特征, 特位_中文)) &&
                                !使用同音匹配 && !使用全角匹配 && !使用繁简匹配 && !使用缩写匹配;
            if (项.类型 != 判断通配符类型::通配符 && 无容错) {
                const std::string_view 去星(项.移除通配符);
                if (去星.size() > 文本长) return false;
                if (项.类型 == 判断通配符类型::包含文本) {
                    if (区分大小写) {
                        if (文本.find(去星) == std::string_view::npos) return false;
                    } else {
                        if (!通配内核_包含忽略大小写(文本, 去星)) return false;
                    }
                    累加匹配度(启用匹配度, 累加, 100.0f, 去星.size(), 文本长);
                } else if (项.类型 == 判断通配符类型::是否以文本开头) {
                    if (去星.size() > 文本长) return false;
                    if (区分大小写) {
                        if (std::memcmp(文本.data(), 去星.data(), 去星.size()) != 0) return false;
                    } else {
                        if (!通配内核_前缀相同忽略大小写(文本, 去星)) return false;
                    }
                    累加匹配度(启用匹配度, 累加, 100.0f, 去星.size(), 文本长);
                } else if (项.类型 == 判断通配符类型::是否以文本结束) {
                    if (去星.size() > 文本长) return false;
                    const std::string_view 尾 = 文本.substr(文本长 - 去星.size());
                    if (区分大小写) {
                        if (尾 != 去星) return false;
                    } else {
                        if (!通配内核_整串相同忽略大小写(尾, 去星)) return false;
                    }
                    累加匹配度(启用匹配度, 累加, 100.0f, 去星.size(), 文本长);
                } else {
                    if (!通配是否匹配(文本, 项.无通配符, 模糊掩码)) return false;
                    累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
                }
            } else {  // 复杂形态或容错开启 → 通配内核（原文形态，通配位都在）
                if (!通配是否匹配(文本, 项.无通配符, 模糊掩码)) return false;
                累加匹配度(启用匹配度, 累加, 100.0f, 默认长度, 文本长);
            }
        } else {  // C：用户没有输入通配符
            const bool 无容错 = (使用拼音匹配 == false || !特征含(文本特征, 特位_中文)) &&
                                !使用同音匹配 && !使用全角匹配 && !使用繁简匹配 && !使用缩写匹配;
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
            } else {  // 容错开启 → 通配内核（自动加星形态：`文档` → `*文档*`）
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

}  // namespace 迅捷搜::匹配
