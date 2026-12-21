// 存储/自定义字段_二进制.cpp
// 自定义字段二进制段落：固定宽度小端、整段校验加载；不经过 JSON。
#include "自定义字段.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_set>

namespace 迅捷搜::存储 {

namespace {

constexpr std::uint8_t 段魔数[4] = {'X', 'J', 'S', 'F'};
// v2：bool 由 1B/槽 改为位图（稠密 存在位图+真值位图 各 1bit/槽；稀疏 1bit/条）。
constexpr std::uint32_t 段版本 = 2;

class 写缓冲 {
public:
    std::vector<std::uint8_t> 数据;

    void 写U8(std::uint8_t v) { 数据.push_back(v); }
    void 写U16(std::uint16_t v) {
        数据.push_back(static_cast<std::uint8_t>(v & 0xFF));
        数据.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    }
    void 写U32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) 数据.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void 写I32(std::int32_t v) { 写U32(static_cast<std::uint32_t>(v)); }
    void 写U64(std::uint64_t v) {
        for (int i = 0; i < 8; ++i) 数据.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void 写I64(std::int64_t v) { 写U64(static_cast<std::uint64_t>(v)); }
    void 写F32(float v) {
        std::uint32_t 位 = 0;
        std::memcpy(&位, &v, sizeof(位));
        写U32(位);
    }
    void 写F64(double v) {
        std::uint64_t 位 = 0;
        std::memcpy(&位, &v, sizeof(位));
        写U64(位);
    }
    void 写字节(const void* 指针, std::size_t 长度) {
        const auto* 字节 = static_cast<const std::uint8_t*>(指针);
        数据.insert(数据.end(), 字节, 字节 + 长度);
    }
};

class 读缓冲 {
public:
    const std::uint8_t* 数据 = nullptr;
    std::size_t 长度 = 0;
    std::size_t 位置 = 0;
    bool 失败 = false;

    bool 剩余(std::size_t n) const {
        return !失败 && 位置 <= 长度 && n <= 长度 - 位置;
    }
    std::uint8_t 读U8() {
        if (!剩余(1)) { 失败 = true; return 0; }
        return 数据[位置++];
    }
    std::uint16_t 读U16() {
        if (!剩余(2)) { 失败 = true; return 0; }
        const std::uint16_t v = static_cast<std::uint16_t>(数据[位置]) |
                                (static_cast<std::uint16_t>(数据[位置 + 1]) << 8);
        位置 += 2;
        return v;
    }
    std::uint32_t 读U32() {
        if (!剩余(4)) { 失败 = true; return 0; }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(数据[位置 + i]) << (8 * i);
        位置 += 4;
        return v;
    }
    std::int32_t 读I32() { return static_cast<std::int32_t>(读U32()); }
    std::uint64_t 读U64() {
        if (!剩余(8)) { 失败 = true; return 0; }
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(数据[位置 + i]) << (8 * i);
        位置 += 8;
        return v;
    }
    std::int64_t 读I64() { return static_cast<std::int64_t>(读U64()); }
    float 读F32() {
        const std::uint32_t 位 = 读U32();
        float v = 0.0f;
        std::memcpy(&v, &位, sizeof(v));
        return v;
    }
    double 读F64() {
        const std::uint64_t 位 = 读U64();
        double v = 0.0;
        std::memcpy(&v, &位, sizeof(v));
        return v;
    }
    bool 读字节(void* 输出, std::size_t n) {
        if (!剩余(n)) { 失败 = true; return false; }
        std::memcpy(输出, 数据 + 位置, n);
        位置 += n;
        return true;
    }
};

bool 值宽(std::int32_t 类型, std::size_t& 宽) {
    switch (类型) {
        case 字段类型_布尔: 宽 = 1; return true;
        case 字段类型_整数:
        case 字段类型_日期:
        case 字段类型_时间:
        case 字段类型_单精度:
        case 字段类型_字符串: 宽 = 4; return true;
        case 字段类型_长整数:
        case 字段类型_双精度:
        case 字段类型_日期时间: 宽 = 8; return true;
        default: return false;
    }
}

bool 读字符串(读缓冲& 读, std::string& 输出) {
    const std::uint16_t 长度 = 读.读U16();
    if (读.失败 || 长度 > 字符串值最大字节) return false;
    if (!读.剩余(长度)) { 读.失败 = true; return false; }
    输出.assign(reinterpret_cast<const char*>(读.数据 + 读.位置), 长度);
    读.位置 += 长度;
    if (!UTF8合法(输出) || 输出.find('\0') != std::string::npos) return false;
    return true;
}

bool 写位图(写缓冲& 写, const 算法::位图& 图, std::size_t 成员数) {
    const std::size_t 字数 = (成员数 + 63) / 64;
    if (图.成员数() < 成员数 || 图.字数() < 字数) return false;
    for (std::size_t i = 0; i < 字数; ++i) 写.写U64(图.取字(i));
    return true;
}

bool 读位图(读缓冲& 读, 算法::位图& 图, std::size_t 成员数) {
    const std::size_t 字数 = (成员数 + 63) / 64;
    if (!读.剩余(字数 * 8)) {
        读.失败 = true;
        return false;
    }
    图.重置(成员数, false, false);
    const std::size_t 尾位 = 成员数 & 63;
    for (std::size_t i = 0; i < 字数; ++i) {
        std::uint64_t 字 = 读.读U64();
        if (i + 1 == 字数 && 尾位 != 0) {
            const std::uint64_t 有效掩码 = (1ULL << 尾位) - 1ULL;
            if ((字 & ~有效掩码) != 0) return false;  // 尾部未用位必须为 0，拒绝畸形位图
            字 &= 有效掩码;
        }
        if (字 != 0) 图.或字(i, 字);
    }
    return !读.失败;
}

bool 校验稀疏值范围(std::int32_t 类型, const 自定义字段集::字段& 字段, std::size_t 下标) {
    switch (类型) {
        case 字段类型_布尔: return 下标 < 字段.布尔值位图.成员数();
        case 字段类型_整数: return true;
        case 字段类型_日期: return 日期天数合法(字段.值32[下标]);
        case 字段类型_时间: return 时间毫秒合法(字段.值32[下标]);
        case 字段类型_长整数: return true;
        case 字段类型_日期时间: return 日期时间毫秒合法(字段.值64[下标]);
        case 字段类型_单精度: return std::isfinite(字段.浮32[下标]);
        case 字段类型_双精度: return std::isfinite(字段.浮64[下标]);
        case 字段类型_字符串: return 字段.串编号[下标] != 0 && 字段.串编号[下标] < 字段.字典.size();
        default: return false;
    }
}

bool 校验稠密值范围(std::int32_t 类型, const 自定义字段集::字段& 字段, std::size_t 槽) {
    switch (类型) {
        case 字段类型_布尔: return 槽 < 字段.位图.成员数() && 槽 < 字段.布尔值位图.成员数();
        case 字段类型_整数: return true;
        case 字段类型_日期: return 日期天数合法(字段.值32[槽]);
        case 字段类型_时间: return 时间毫秒合法(字段.值32[槽]);
        case 字段类型_长整数: return true;
        case 字段类型_日期时间: return 日期时间毫秒合法(字段.值64[槽]);
        case 字段类型_单精度: return std::isfinite(字段.浮32[槽]);
        case 字段类型_双精度: return std::isfinite(字段.浮64[槽]);
        case 字段类型_字符串: return 字段.值32[槽] != 0 && static_cast<std::size_t>(字段.值32[槽]) < 字段.字典.size();
        default: return false;
    }
}

}  // namespace

bool 自定义字段集::序列化(std::vector<std::uint8_t>& 输出) const {
    写缓冲 写;
    写.写字节(段魔数, 4);
    写.写U32(段版本);
    写.写U32(static_cast<std::uint32_t>(下一个代号 > 0 ? 下一个代号 : 1));
    写.写U32(static_cast<std::uint32_t>(字段表.size()));
    for (const auto& 字段指针 : 字段表) {
        const 字段& 字段 = *字段指针;
        if (!字段类型有效(字段.类型)) return false;
        if (字段.名称.size() > 65535) return false;
        写.写I32(字段.代号);
        写.写U32(static_cast<std::uint32_t>(字段.类型));
        写.写U8(字段.稠密 ? 1 : 0);
        写.写U16(static_cast<std::uint16_t>(字段.名称.size()));
        写.写U32(static_cast<std::uint32_t>(字段.稠密 ? 字段.稠密槽数 : 0));
        写.写U32(static_cast<std::uint32_t>(字段.条目数()));
        写.写字节(字段.名称.data(), 字段.名称.size());

        const std::size_t 字典数 = 字段.字典.empty() ? 1 : 字段.字典.size();
        if (字段.类型 == 字段类型_字符串) {
            if (字典数 > std::numeric_limits<std::uint32_t>::max()) return false;
            写.写U32(static_cast<std::uint32_t>(字典数));
            for (std::size_t i = 1; i < 字典数; ++i) {
                const std::string& 文本 = 字段.字典[i].文本;
                if (文本.size() > 字符串值最大字节) return false;
                写.写U16(static_cast<std::uint16_t>(文本.size()));
                写.写字节(文本.data(), 文本.size());
            }
        }
        if (字段.稠密) {
            const std::size_t 槽数 = static_cast<std::size_t>(字段.稠密槽数);
            if (字段.类型 == 字段类型_布尔) {
                if (!写位图(写, 字段.位图, 槽数)) return false;
                if (!写位图(写, 字段.布尔值位图, 槽数)) return false;
            } else if (字段.类型 == 字段类型_字符串) {
                if (字段.值32.size() < 槽数) return false;
                for (std::size_t i = 0; i < 槽数; ++i) 写.写U32(字段.值32[i]);
            } else {
                if (!写位图(写, 字段.位图, 槽数)) return false;
                if (字段.类型 == 字段类型_整数 || 字段.类型 == 字段类型_日期 || 字段.类型 == 字段类型_时间) {
                    if (字段.值32.size() < 槽数) return false;
                    for (std::size_t i = 0; i < 槽数; ++i) 写.写I32(字段.值32[i]);
                } else if (字段.类型 == 字段类型_长整数 || 字段.类型 == 字段类型_日期时间) {
                    if (字段.值64.size() < 槽数) return false;
                    for (std::size_t i = 0; i < 槽数; ++i) 写.写I64(字段.值64[i]);
                } else if (字段.类型 == 字段类型_单精度) {
                    if (字段.浮32.size() < 槽数) return false;
                    for (std::size_t i = 0; i < 槽数; ++i) 写.写F32(字段.浮32[i]);
                } else if (字段.类型 == 字段类型_双精度) {
                    if (字段.浮64.size() < 槽数) return false;
                    for (std::size_t i = 0; i < 槽数; ++i) 写.写F64(字段.浮64[i]);
                }
            }
        } else {
            const std::size_t 数量 = 字段.稀疏ID.size();
            for (std::size_t i = 0; i < 数量; ++i) 写.写I32(字段.稀疏ID[i]);
            switch (字段.类型) {
                case 字段类型_布尔:
                    if (!写位图(写, 字段.布尔值位图, 数量)) return false;
                    break;
                case 字段类型_整数:
                case 字段类型_日期:
                case 字段类型_时间:
                    if (字段.值32.size() < 数量) return false;
                    for (std::size_t i = 0; i < 数量; ++i) 写.写I32(字段.值32[i]);
                    break;
                case 字段类型_长整数:
                case 字段类型_日期时间:
                    if (字段.值64.size() < 数量) return false;
                    for (std::size_t i = 0; i < 数量; ++i) 写.写I64(字段.值64[i]);
                    break;
                case 字段类型_单精度:
                    if (字段.浮32.size() < 数量) return false;
                    for (std::size_t i = 0; i < 数量; ++i) 写.写F32(字段.浮32[i]);
                    break;
                case 字段类型_双精度:
                    if (字段.浮64.size() < 数量) return false;
                    for (std::size_t i = 0; i < 数量; ++i) 写.写F64(字段.浮64[i]);
                    break;
                case 字段类型_字符串:
                    if (字段.串编号.size() < 数量) return false;
                    for (std::size_t i = 0; i < 数量; ++i) 写.写U32(字段.串编号[i]);
                    break;
                default: return false;
            }
        }
    }
    输出 = std::move(写.数据);
    return true;
}

bool 自定义字段集::反序列化(const std::uint8_t* 数据, std::size_t 长度) {
    if (数据 == nullptr || 长度 < 4 + 4 + 4 + 4) return false;
    读缓冲 读{数据, 长度, 0, false};
    std::uint8_t 魔数[4] = {};
    if (!读.读字节(魔数, 4) || std::memcmp(魔数, 段魔数, 4) != 0) return false;
    const std::uint32_t 版本 = 读.读U32();
    if (读.失败 || 版本 != 段版本) return false;
    const std::uint32_t 下一个 = 读.读U32();
    if (读.失败 || 下一个 == 0 ||
        下一个 > static_cast<std::uint32_t>(自定义字段最大代号) + 1u) {
        return false;
    }
    const std::uint32_t 字段数 = 读.读U32();
    if (读.失败 || 字段数 > static_cast<std::uint32_t>(自定义字段最大数量)) return false;

    自定义字段集 新集;
    新集.下一个代号 = static_cast<int>(下一个);
    std::unordered_set<std::string> 已见名;
    std::unordered_set<int> 已见代号;
    for (std::uint32_t 字段序号 = 0; 字段序号 < 字段数; ++字段序号) {
        const std::int32_t 代号 = 读.读I32();
        const std::uint32_t 类型原始 = 读.读U32();
        const std::uint8_t 标志 = 读.读U8();
        const std::uint16_t 名字长度 = 读.读U16();
        const std::uint32_t 槽数原始 = 读.读U32();
        const std::uint32_t 声明条数 = 读.读U32();
        if (读.失败 || 代号 <= 0 || 代号 >= 新集.下一个代号 ||
            代号 > 自定义字段最大代号) {
            return false;
        }
        if (类型原始 > 9 || !字段类型有效(static_cast<std::int32_t>(类型原始))) return false;
        if (标志 & ~1u) return false;
        if (名字长度 == 0 || 名字长度 > 自定义字段最大字节名) return false;
        if (!读.剩余(名字长度)) return false;
        std::string 名称(reinterpret_cast<const char*>(读.数据 + 读.位置), 名字长度);
        读.位置 += 名字长度;
        if (!字段名合法(名称) || 名称.find('\0') != std::string::npos) return false;
        const std::string 折叠 = 字段名折叠(名称);
        if (!已见名.insert(折叠).second || !已见代号.insert(代号).second) return false;
        if (槽数原始 > 80000000u) return false;
        // 单字段不设人工条目上限；这里只要求声明条数能放进 int32 条目计数。
        if (声明条数 > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())) return false;
        const bool 稠密 = (标志 & 1u) != 0;
        if (稠密 && 槽数原始 == 0 && 声明条数 != 0) return false;
        if (!稠密 && 槽数原始 != 0) return false;

        auto 新字段 = std::make_unique<字段>();
        新字段->代号 = 代号;
        新字段->名称 = 名称;
        新字段->类型 = static_cast<std::int32_t>(类型原始);
        新字段->稠密 = 稠密;
        新字段->稠密槽数 = 稠密 ? static_cast<int>(槽数原始) : 0;
        新字段->字典.emplace_back();

        if (新字段->类型 == 字段类型_字符串) {
            const std::uint32_t 字典数 = 读.读U32();
            // 字典条目数不绑定固定条目上限；要求剩余字节至少放得下每个字符串的 2 字节长度头，
            // 避免畸形计数先巨量分配。
            if (读.失败 || 字典数 == 0) return false;
            if (读.长度 - 读.位置 < static_cast<std::size_t>(字典数 - 1) * 2u) return false;
            新字段->字典.resize(字典数);
            for (std::uint32_t i = 1; i < 字典数; ++i) {
                if (!读字符串(读, 新字段->字典[i].文本)) return false;
                新字段->字典[i].引用数 = 0;
                新字段->字典[i].死亡 = true;
            }
        }

        std::size_t 宽 = 0;
        if (!值宽(新字段->类型, 宽)) return false;
        if (稠密) {
            const std::size_t 槽数 = 槽数原始;
            if (新字段->类型 == 字段类型_布尔) {
                if (!读位图(读, 新字段->位图, 槽数)) return false;
                if (!读位图(读, 新字段->布尔值位图, 槽数)) return false;
            } else if (新字段->类型 == 字段类型_字符串) {
                if (!读.剩余(槽数 * 4)) return false;
                新字段->值32.resize(槽数);
                for (std::size_t i = 0; i < 槽数; ++i) 新字段->值32[i] = 读.读U32();
            } else {
                if (!读位图(读, 新字段->位图, 槽数)) return false;
                if (!读.剩余(槽数 * 宽)) return false;
                if (新字段->类型 == 字段类型_整数 || 新字段->类型 == 字段类型_日期 || 新字段->类型 == 字段类型_时间) {
                    新字段->值32.resize(槽数);
                    for (std::size_t i = 0; i < 槽数; ++i) 新字段->值32[i] = 读.读I32();
                } else if (新字段->类型 == 字段类型_长整数 || 新字段->类型 == 字段类型_日期时间) {
                    新字段->值64.resize(槽数);
                    for (std::size_t i = 0; i < 槽数; ++i) 新字段->值64[i] = 读.读I64();
                } else if (新字段->类型 == 字段类型_单精度) {
                    新字段->浮32.resize(槽数);
                    for (std::size_t i = 0; i < 槽数; ++i) 新字段->浮32[i] = 读.读F32();
                } else if (新字段->类型 == 字段类型_双精度) {
                    新字段->浮64.resize(槽数);
                    for (std::size_t i = 0; i < 槽数; ++i) 新字段->浮64[i] = 读.读F64();
                }
            }
            if (读.失败) return false;
        } else {
            const std::size_t 数量 = 声明条数;
            const std::size_t 值字节 = (新字段->类型 == 字段类型_布尔) ? ((数量 + 63) / 64) * 8 : 数量 * 宽;
            if (!读.剩余(数量 * 4 + 值字节)) return false;
            新字段->稀疏ID.resize(数量);
            for (std::size_t i = 0; i < 数量; ++i) 新字段->稀疏ID[i] = 读.读I32();
            if (新字段->类型 == 字段类型_布尔) {
                if (!读位图(读, 新字段->布尔值位图, 数量)) return false;
            } else if (新字段->类型 == 字段类型_整数 || 新字段->类型 == 字段类型_日期 || 新字段->类型 == 字段类型_时间) {
                新字段->值32.resize(数量);
                for (std::size_t i = 0; i < 数量; ++i) 新字段->值32[i] = 读.读I32();
            } else if (新字段->类型 == 字段类型_长整数 || 新字段->类型 == 字段类型_日期时间) {
                新字段->值64.resize(数量);
                for (std::size_t i = 0; i < 数量; ++i) 新字段->值64[i] = 读.读I64();
            } else if (新字段->类型 == 字段类型_单精度) {
                新字段->浮32.resize(数量);
                for (std::size_t i = 0; i < 数量; ++i) 新字段->浮32[i] = 读.读F32();
            } else if (新字段->类型 == 字段类型_双精度) {
                新字段->浮64.resize(数量);
                for (std::size_t i = 0; i < 数量; ++i) 新字段->浮64[i] = 读.读F64();
            } else if (新字段->类型 == 字段类型_字符串) {
                新字段->串编号.resize(数量);
                for (std::size_t i = 0; i < 数量; ++i) 新字段->串编号[i] = 读.读U32();
            }
            if (读.失败) return false;
        }

        // 语义校验与条目数核对。
        std::int32_t 实际条数 = 0;
        if (!稠密) {
            for (std::size_t i = 0; i < 新字段->稀疏ID.size(); ++i) {
                if (新字段->稀疏ID[i] < 0) return false;
                if (i > 0 && 新字段->稀疏ID[i] <= 新字段->稀疏ID[i - 1]) return false;
                if (!校验稀疏值范围(新字段->类型, *新字段, i)) return false;
                ++实际条数;
            }
        } else if (新字段->类型 == 字段类型_布尔) {
            const std::size_t 槽数 = 槽数原始;
            if (新字段->位图.成员数() != 槽数 || 新字段->布尔值位图.成员数() != 槽数) return false;
            const std::size_t 字数 = (槽数 + 63) / 64;
            for (std::size_t i = 0; i < 字数; ++i) {
                // 真值位必须是存在位的子集，否则视为损坏。
                if ((新字段->布尔值位图.取字(i) & ~新字段->位图.取字(i)) != 0) return false;
            }
            实际条数 = static_cast<std::int32_t>(新字段->位图.统计置位());
        } else if (新字段->类型 == 字段类型_字符串) {
            for (std::size_t i = 0; i < 新字段->值32.size(); ++i) {
                if (新字段->值32[i] == 0) continue;
                if (static_cast<std::size_t>(新字段->值32[i]) >= 新字段->字典.size()) return false;
                ++实际条数;
            }
        } else {
            for (std::size_t 槽 = 0; 槽 < static_cast<std::size_t>(新字段->稠密槽数); ++槽) {
                const bool 存在 = 新字段->位图.取位(槽);
                if (!存在) continue;
                if (!校验稠密值范围(新字段->类型, *新字段, 槽)) return false;
                ++实际条数;
            }
        }
        if (实际条数 != static_cast<std::int32_t>(声明条数)) return false;
        新字段->有效条数 = 实际条数;
        if (新字段->类型 == 字段类型_字符串) {
            for (std::size_t i = 1; i < 新字段->字典.size(); ++i) {
                新字段->字典[i].引用数 = 0;
                新字段->字典[i].死亡 = true;
            }
            auto 计数 = [&](std::uint32_t 编号) {
                if (编号 == 0 || 编号 >= 新字段->字典.size()) return;
                ++新字段->字典[编号].引用数;
                新字段->字典[编号].死亡 = false;
            };
            if (!稠密) {
                for (std::uint32_t 编号 : 新字段->串编号) 计数(编号);
            } else {
                for (std::uint32_t 编号 : 新字段->值32) {
                    if (编号 != 0) 计数(编号);
                }
            }
        }
        const int 下标 = static_cast<int>(新集.字段表.size());
        新集.名称到下标[折叠] = 下标;
        新集.代号到下标[代号] = 下标;
        新集.字段表.push_back(std::move(新字段));
    }
    if (读.失败) return false;
    // 段尾可以允许以后扩展；当前版本严格消费完整段落。
    if (读.位置 != 读.长度) return false;
    新集.整理();
    *this = std::move(新集);
    return true;
}

}  // namespace 迅捷搜::存储