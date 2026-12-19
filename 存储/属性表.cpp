// 存储/属性表.cpp
#include "属性表.h"

#include <bit>
#include <cstring>
#include <utility>

namespace 迅捷搜::存储 {
namespace {

void 写1(std::vector<std::uint8_t>& 出, std::uint8_t 值) { 出.push_back(值); }

void 写2(std::vector<std::uint8_t>& 出, std::uint16_t 值) {
    出.push_back(static_cast<std::uint8_t>(值 & 0xFFu));
    出.push_back(static_cast<std::uint8_t>((值 >> 8) & 0xFFu));
}

void 写4(std::vector<std::uint8_t>& 出, std::uint32_t 值) {
    for (int i = 0; i < 4; ++i) {
        出.push_back(static_cast<std::uint8_t>((值 >> (8 * i)) & 0xFFu));
    }
}

void 写8(std::vector<std::uint8_t>& 出, std::uint64_t 值) {
    for (int i = 0; i < 8; ++i) {
        出.push_back(static_cast<std::uint8_t>((值 >> (8 * i)) & 0xFFu));
    }
}

void 写串(std::vector<std::uint8_t>& 出, std::string_view 串) {
    出.insert(出.end(), 串.begin(), 串.end());
}

class 读游标 {
public:
    读游标(std::span<const std::uint8_t> 数据) : m_数据(数据) {}

    bool 读1(std::uint8_t& 值) {
        if (m_位置 + 1 > m_数据.size()) {
            return false;
        }
        值 = m_数据[m_位置];
        m_位置 += 1;
        return true;
    }

    bool 读2(std::uint16_t& 值) {
        if (m_位置 + 2 > m_数据.size()) {
            return false;
        }
        值 = static_cast<std::uint16_t>(m_数据[m_位置]) |
             static_cast<std::uint16_t>(static_cast<std::uint16_t>(m_数据[m_位置 + 1]) << 8);
        m_位置 += 2;
        return true;
    }

    bool 读4(std::uint32_t& 值) {
        if (m_位置 + 4 > m_数据.size()) {
            return false;
        }
        std::uint32_t 结果 = 0;
        for (int i = 0; i < 4; ++i) {
            结果 |= static_cast<std::uint32_t>(m_数据[m_位置 + static_cast<std::size_t>(i)]) << (8 * i);
        }
        值 = 结果;
        m_位置 += 4;
        return true;
    }

    bool 读8(std::uint64_t& 值) {
        if (m_位置 + 8 > m_数据.size()) {
            return false;
        }
        std::uint64_t 结果 = 0;
        for (int i = 0; i < 8; ++i) {
            结果 |= static_cast<std::uint64_t>(m_数据[m_位置 + static_cast<std::size_t>(i)]) << (8 * i);
        }
        值 = 结果;
        m_位置 += 8;
        return true;
    }

    bool 读串(std::size_t 长, std::string& 结果) {
        if (m_位置 + 长 > m_数据.size()) {
            return false;
        }
        结果.assign(reinterpret_cast<const char*>(m_数据.data() + m_位置), 长);
        m_位置 += 长;
        return true;
    }

    bool 取子(std::size_t 长, std::span<const std::uint8_t>& 子) {
        if (m_位置 + 长 > m_数据.size()) {
            return false;
        }
        子 = m_数据.subspan(m_位置, 长);
        m_位置 += 长;
        return true;
    }

    std::size_t 位置() const { return m_位置; }

private:
    std::span<const std::uint8_t> m_数据;
    std::size_t m_位置 = 0;
};

bool 反序列化条目(读游标& 游标, 键值表& 目标, std::size_t& 消费);

bool 反序列化条目(读游标& 游标, 键值表& 目标, std::size_t& 消费) {
    std::uint8_t 类型字节 = 0;
    std::uint16_t 键长 = 0;
    std::string 键;
    if (!游标.读1(类型字节) || !游标.读2(键长) || !游标.读串(键长, 键)) {
        return false;
    }
    值 项;
    项.种类 = static_cast<值类型>(类型字节);
    switch (项.种类) {
        case 值类型::文本: {
            std::uint32_t 长 = 0;
            if (!游标.读4(长) || !游标.读串(长, 项.文本值)) {
                return false;
            }
            break;
        }
        case 值类型::整数: {
            std::uint64_t 位 = 0;
            if (!游标.读8(位)) {
                return false;
            }
            项.整数值 = static_cast<std::int64_t>(位);
            break;
        }
        case 值类型::小数: {
            std::uint64_t 位 = 0;
            if (!游标.读8(位)) {
                return false;
            }
            项.小数值 = std::bit_cast<double>(位);
            break;
        }
        case 值类型::子表: {
            std::uint32_t 长 = 0;
            if (!游标.读4(长)) {
                return false;
            }
            std::size_t 内部 = 0;
            std::span<const std::uint8_t> 子;
            if (!游标.取子(长, 子)) {
                return false;
            }
            读游标 子游标(子);
            if (!属性表::反序列化键值表(子, 内部, 项.子项) || 内部 != 长) {
                return false;
            }
            break;
        }
        case 值类型::子表数组: {
            std::uint32_t 个数 = 0;
            if (!游标.读4(个数)) {
                return false;
            }
            if (个数 > 4096u) {
                return false;  // 防御：属性表最多几十项
            }
            项.数组项.clear();
            项.数组项.reserve(个数);
            for (std::uint32_t i = 0; i < 个数; ++i) {
                std::uint32_t 长 = 0;
                if (!游标.读4(长)) {
                    return false;
                }
                std::size_t 内部 = 0;
                std::span<const std::uint8_t> 子;
                if (!游标.取子(长, 子)) {
                    return false;
                }
                键值表 子表;
                读游标 子游标(子);
                if (!属性表::反序列化键值表(子, 内部, 子表) || 内部 != 长) {
                    return false;
                }
                项.数组项.push_back(std::move(子表));
            }
            break;
        }
        default:
            return false;
    }
    目标[键] = std::move(项);
    消费 = 游标.位置();
    return true;
}

}  // namespace

void 属性表::置文本(std::string_view 键, std::string_view 文本) {
    值 项;
    项.种类 = 值类型::文本;
    项.文本值.assign(文本.data(), 文本.size());
    m_项[std::string(键)] = std::move(项);
}

void 属性表::置整数(std::string_view 键, std::int64_t 数值) {
    值 项;
    项.种类 = 值类型::整数;
    项.整数值 = 数值;
    m_项[std::string(键)] = std::move(项);
}

void 属性表::置小数(std::string_view 键, double 数值) {
    值 项;
    项.种类 = 值类型::小数;
    项.小数值 = 数值;
    m_项[std::string(键)] = std::move(项);
}

bool 属性表::置子表(std::string_view 键, 值 内容) {
    if (内容.种类 != 值类型::子表) {
        return false;
    }
    内容.种类 = 值类型::子表;
    m_项[std::string(键)] = std::move(内容);
    return true;
}

bool 属性表::置子表数组(std::string_view 键, std::vector<键值表> 数组) {
    值 项;
    项.种类 = 值类型::子表数组;
    项.数组项 = std::move(数组);
    m_项[std::string(键)] = std::move(项);
    return true;
}

const 值* 属性表::取(std::string_view 键) const {
    auto 迭代 = m_项.find(键);
    return 迭代 == m_项.end() ? nullptr : &迭代->second;
}

std::string 属性表::取文本(std::string_view 键, std::string_view 默认值) const {
    const 值* 项 = 取(键);
    if (项 != nullptr && 项->种类 == 值类型::文本) {
        return 项->文本值;
    }
    return std::string(默认值);
}

std::int64_t 属性表::取整数(std::string_view 键, std::int64_t 默认值) const {
    const 值* 项 = 取(键);
    if (项 != nullptr && 项->种类 == 值类型::整数) {
        return 项->整数值;
    }
    return 默认值;
}

double 属性表::取小数(std::string_view 键, double 默认值) const {
    const 值* 项 = 取(键);
    if (项 != nullptr && 项->种类 == 值类型::小数) {
        return 项->小数值;
    }
    return 默认值;
}

void 属性表::删除(std::string_view 键) { m_项.erase(std::string(键)); }

std::vector<std::uint8_t> 属性表::序列化() const {
    std::vector<std::uint8_t> 出;
    写4(出, 属性表魔数);
    写4(出, static_cast<std::uint32_t>(m_项.size()));
    for (const auto& [键, 项] : m_项) {
        写1(出, static_cast<std::uint8_t>(项.种类));
        写2(出, static_cast<std::uint16_t>(键.size()));
        写串(出, 键);
        switch (项.种类) {
            case 值类型::文本:
                写4(出, static_cast<std::uint32_t>(项.文本值.size()));
                写串(出, 项.文本值);
                break;
            case 值类型::整数:
                写8(出, static_cast<std::uint64_t>(项.整数值));
                break;
            case 值类型::小数:
                写8(出, std::bit_cast<std::uint64_t>(项.小数值));
                break;
            case 值类型::子表: {
                const std::vector<std::uint8_t> 子 = 序列化键值表(项.子项);
                写4(出, static_cast<std::uint32_t>(子.size()));
                出.insert(出.end(), 子.begin(), 子.end());
                break;
            }
            case 值类型::子表数组: {
                写4(出, static_cast<std::uint32_t>(项.数组项.size()));
                for (const 键值表& 子项表 : 项.数组项) {
                    const std::vector<std::uint8_t> 子 = 序列化键值表(子项表);
                    写4(出, static_cast<std::uint32_t>(子.size()));
                    出.insert(出.end(), 子.begin(), 子.end());
                }
                break;
            }
        }
    }
    return 出;
}

bool 属性表::反序列化(std::span<const std::uint8_t> 数据, std::size_t& 消费) {
    读游标 游标(数据);
    std::uint32_t 魔数 = 0;
    if (!游标.读4(魔数) || 魔数 != 属性表魔数) {
        return false;
    }
    std::size_t 内部 = 0;
    std::span<const std::uint8_t> 余下 = 数据.subspan(4);
    if (!反序列化键值表(余下, 内部, m_项)) {
        return false;
    }
    消费 = 4 + 内部;
    return true;
}

std::vector<std::uint8_t> 属性表::序列化键值表(const 键值表& 表) {
    std::vector<std::uint8_t> 出;
    写4(出, static_cast<std::uint32_t>(表.size()));
    for (const auto& [键, 项] : 表) {
        写1(出, static_cast<std::uint8_t>(项.种类));
        写2(出, static_cast<std::uint16_t>(键.size()));
        写串(出, 键);
        switch (项.种类) {
            case 值类型::文本:
                写4(出, static_cast<std::uint32_t>(项.文本值.size()));
                写串(出, 项.文本值);
                break;
            case 值类型::整数:
                写8(出, static_cast<std::uint64_t>(项.整数值));
                break;
            case 值类型::小数:
                写8(出, std::bit_cast<std::uint64_t>(项.小数值));
                break;
            case 值类型::子表: {
                const std::vector<std::uint8_t> 子 = 序列化键值表(项.子项);
                写4(出, static_cast<std::uint32_t>(子.size()));
                出.insert(出.end(), 子.begin(), 子.end());
                break;
            }
            case 值类型::子表数组: {
                写4(出, static_cast<std::uint32_t>(项.数组项.size()));
                for (const 键值表& 子项表 : 项.数组项) {
                    const std::vector<std::uint8_t> 子 = 序列化键值表(子项表);
                    写4(出, static_cast<std::uint32_t>(子.size()));
                    出.insert(出.end(), 子.begin(), 子.end());
                }
                break;
            }
        }
    }
    return 出;
}

bool 属性表::反序列化键值表(std::span<const std::uint8_t> 数据, std::size_t& 消费, 键值表& 目标) {
    读游标 游标(数据);
    std::uint32_t 条目数 = 0;
    if (!游标.读4(条目数) || 条目数 > 4096u) {
        return false;
    }
    目标.clear();
    for (std::uint32_t i = 0; i < 条目数; ++i) {
        if (!反序列化条目(游标, 目标, 消费)) {
            return false;
        }
    }
    消费 = 游标.位置();
    return true;
}

}  // namespace 迅捷搜::存储
