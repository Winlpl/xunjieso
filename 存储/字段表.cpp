// 存储/字段表.cpp
#include "字段表.h"

#include <algorithm>

namespace 迅捷搜::存储 {
namespace {

// B6（2026-12-07）：上限改用 字段表.h 的 最大字段数（= 4 必建 + 7 可选），
// 与行编码的 7 位可选掩码同源；不再用 64 放任「掩码表示不了的列」被静默写丢。
constexpr std::uint32_t 最大单项长度 = 4096;  // 单字段长度上限，防坏流撑爆行宽

struct 宽度项 {
    std::string_view 名称;
    std::uint32_t 宽度;
};

// 已知字段的规范宽度是版本契约：加载端只接受精确宽度，不再为历史窄库扩宽。
// 旧库一律重建；未知可选字段仍允许 >=1B 的自定义宽度。
constexpr 宽度项 规范宽度表[] = {
    {字段_文件名索引, 4},
    {字段_文件类型, 1},
    {字段_父索引, 父索引宽度},
    {字段_文件编号, 8},
    {字段_文件大小, 6},
    {字段_修改时间, 5},
    {字段_创建时间, 5},
    {字段_访问时间, 5},
    {字段_文件评分, 2},
    {字段_文件属性, 2},
};

bool 取规范宽度(std::string_view 名称, std::uint32_t& 宽度) {
    for (const 宽度项& 项 : 规范宽度表) {
        if (项.名称 == 名称) {
            宽度 = 项.宽度;
            return true;
        }
    }
    return false;
}

void 写4(std::vector<std::uint8_t>& 出, std::uint32_t 值) {
    for (int i = 0; i < 4; ++i) {
        出.push_back(static_cast<std::uint8_t>((值 >> (8 * i)) & 0xFFu));
    }
}

void 写2(std::vector<std::uint8_t>& 出, std::uint16_t 值) {
    出.push_back(static_cast<std::uint8_t>(值 & 0xFFu));
    出.push_back(static_cast<std::uint8_t>((值 >> 8) & 0xFFu));
}

}  // namespace

bool 字段表::添加(std::string 名称, 字段数据类型 类型, std::uint32_t 长度) {
    if (名称.empty() || 长度 == 0 || 长度 > 最大单项长度 || m_字段.size() >= 最大字段数) {
        return false;
    }
    if (m_名称到下标.find(名称) != m_名称到下标.end()) {
        return false;  // 同名重复 = 调用方错误
    }
    std::uint32_t 规范宽度 = 0;
    if (取规范宽度(名称, 规范宽度) && 长度 != 规范宽度) {
        return false;  // 已知字段只接受规范宽度，旧窄库在反序列化入口即拒
    }
    字段 项;
    项.名称 = std::move(名称);
    项.类型 = 类型;
    项.长度 = 长度;
    项.偏移 = 行宽();
    m_字段.push_back(std::move(项));
    m_名称到下标.emplace(m_字段.back().名称, m_字段.size() - 1);
    return true;
}

std::uint32_t 字段表::行宽() const {
    std::uint32_t 合计 = 0;
    for (const 字段& 项 : m_字段) {
        合计 += 项.长度;
    }
    return 合计;
}

const 字段* 字段表::取(std::string_view 名称) const {
    const auto 命中 = m_名称到下标.find(名称);
    if (命中 == m_名称到下标.end()) {
        return nullptr;
    }
    return &m_字段[命中->second];
}

std::uint32_t 字段表::取偏移(std::string_view 名称) const {
    const 字段* 项 = 取(名称);
    return 项 == nullptr ? 0 : 项->偏移;
}

bool 字段表::校验核心字段(std::string* 原因) const {
    // 必建 4 字段：文件名索引 / 文件类型 / 父索引 / 文件编号
    const std::string_view 必建[] = {字段_文件名索引, 字段_文件类型, 字段_父索引, 字段_文件编号};
    for (const std::string_view 名称 : 必建) {
        const 字段* 项 = 取(名称);
        if (项 == nullptr) {
            if (原因 != nullptr) {
                *原因 = "字段表缺少必建字段: " + std::string(名称);
            }
            return false;
        }
        std::uint32_t 规范宽度 = 0;
        if (取规范宽度(名称, 规范宽度) && 项->长度 != 规范宽度) {
            if (原因 != nullptr) {
                *原因 = "字段表宽度非法: " + std::string(名称) + " 实际 " + std::to_string(项->长度) +
                        "，要求 " + std::to_string(规范宽度);
            }
            return false;
        }
    }
    // 已知可选字段同样只接受规范宽度；未知自定义列仍按 >=1B 处理。
    for (const 字段& 项 : m_字段) {
        std::uint32_t 规范宽度 = 0;
        if (取规范宽度(项.名称, 规范宽度) && 项.长度 != 规范宽度) {
            if (原因 != nullptr) {
                *原因 = "字段表宽度非法: " + 项.名称 + " 实际 " + std::to_string(项.长度) +
                        "，要求 " + std::to_string(规范宽度);
            }
            return false;
        }
    }
    return true;
}

bool 字段表::校验字段数(std::string* 原因) const {
    if (m_字段.size() > 最大字段数) {
        if (原因 != nullptr) {
            *原因 = "字段表列数超出上限: " + std::to_string(m_字段.size()) + " > " +
                    std::to_string(最大字段数) + "（可选字段掩码仅 " +
                    std::to_string(最大可选字段数) + " 位，多出的列写行会被静默丢弃）";
        }
        return false;
    }
    return true;
}

void 字段表::重算偏移() {
    std::uint32_t 累计 = 0;
    for (字段& 项 : m_字段) {
        项.偏移 = 累计;
        累计 += 项.长度;
    }
}

std::vector<std::uint8_t> 字段表::序列化() const {
    std::vector<std::uint8_t> 出;
    写4(出, static_cast<std::uint32_t>(m_字段.size()));
    for (const 字段& 项 : m_字段) {
        出.push_back(static_cast<std::uint8_t>(项.类型));
        写2(出, static_cast<std::uint16_t>(项.名称.size()));
        出.insert(出.end(), 项.名称.begin(), 项.名称.end());
        写4(出, 项.长度);
    }
    return 出;
}

bool 字段表::反序列化(std::span<const std::uint8_t> 字节, std::size_t& 消费, std::string* 原因) {
    std::size_t 位置 = 0;
    auto 读4 = [&](std::uint32_t& 值) -> bool {
        if (位置 + 4 > 字节.size()) {
            return false;
        }
        值 = static_cast<std::uint32_t>(字节[位置]) | (static_cast<std::uint32_t>(字节[位置 + 1]) << 8) |
             (static_cast<std::uint32_t>(字节[位置 + 2]) << 16) | (static_cast<std::uint32_t>(字节[位置 + 3]) << 24);
        位置 += 4;
        return true;
    };
    auto 读2 = [&](std::uint16_t& 值) -> bool {
        if (位置 + 2 > 字节.size()) {
            return false;
        }
        值 = static_cast<std::uint16_t>(字节[位置]) | static_cast<std::uint16_t>(字节[位置 + 1] << 8);
        位置 += 2;
        return true;
    };

    std::uint32_t 数量 = 0;
    if (!读4(数量) || 数量 == 0 || 数量 > 最大字段数) {
        if (原因 != nullptr) {
            *原因 = "字段表条目数非法: " + std::to_string(数量) + "（上限 " +
                    std::to_string(最大字段数) + " = " + std::to_string(必建字段数) + " 必建 + " +
                    std::to_string(最大可选字段数) + " 可选；可选掩码只有 " +
                    std::to_string(最大可选字段数) + " 位，超出的列写行会被静默丢弃）";
        }
        return false;
    }
    std::vector<字段> 新表;
    新表.reserve(数量);
    for (std::uint32_t i = 0; i < 数量; ++i) {
        std::uint8_t 类型 = 0;
        std::uint16_t 名称长 = 0;
        if (位置 + 1 > 字节.size()) {
            if (原因 != nullptr) {
                *原因 = "字段表越界";
            }
            return false;
        }
        类型 = 字节[位置];
        位置 += 1;
        if (类型 > static_cast<std::uint8_t>(字段数据类型::小数)) {
            if (原因 != nullptr) {
                *原因 = "字段类型非法: " + std::to_string(类型);
            }
            return false;
        }
        if (!读2(名称长) || 名称长 == 0 || 位置 + 名称长 > 字节.size()) {
            if (原因 != nullptr) {
                *原因 = "字段名称长度非法";
            }
            return false;
        }
        std::string 名称(reinterpret_cast<const char*>(字节.data() + 位置), 名称长);
        位置 += 名称长;
        // 正常库字段名唯一；重名会让访问器取首个、行宽却累加全部，必须拒载。
        if (std::any_of(新表.begin(), 新表.end(),
                        [&](const 字段& 已有) { return 已有.名称 == 名称; })) {
            if (原因 != nullptr) {
                *原因 = "字段表重名: " + 名称;
            }
            return false;
        }
        std::uint32_t 长度 = 0;
        if (!读4(长度) || 长度 == 0 || 长度 > 最大单项长度) {
            if (原因 != nullptr) {
                *原因 = "字段长度非法: " + std::to_string(长度);
            }
            return false;
        }
        字段 项;
        项.名称 = std::move(名称);
        项.类型 = static_cast<字段数据类型>(类型);
        项.长度 = 长度;
        新表.push_back(std::move(项));
    }
    m_字段 = std::move(新表);
    m_名称到下标.clear();
    m_名称到下标.reserve(m_字段.size());
    for (std::size_t i = 0; i < m_字段.size(); ++i) {
        m_名称到下标.emplace(m_字段[i].名称, i);
    }
    重算偏移();
    消费 = 位置;
    return true;
}

}  // namespace 迅捷搜::存储
