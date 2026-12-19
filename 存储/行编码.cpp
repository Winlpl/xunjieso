// 存储/行编码.cpp
#include "行编码.h"

#include <algorithm>
#include <cstring>

namespace 迅捷搜::存储 {
namespace {

constexpr std::uint32_t 无索引 = 0xFFFFFFFFu;

std::uint32_t 找索引(const 字段表& 表, std::string_view 名称) {
    const std::vector<字段>& 列表 = 表.字段列表();
    for (std::size_t i = 0; i < 列表.size(); ++i) {
        if (列表[i].名称 == 名称) {
            return static_cast<std::uint32_t>(i);
        }
    }
    return 无索引;
}

std::uint32_t 找偏移(const 字段表& 表, std::string_view 名称) {
    const 字段* 项 = 表.取(名称);
    return 项 == nullptr ? 0 : 项->偏移;
}

// 可选字段位：字段表索引 i(>=4) → bit (i-4)。
// 上限由 字段表.h 的 最大可选字段数 唯一给出（7 位，bit7 留给 NULL 行哨兵）；
// 字段表侧已按 最大字段数 硬拒超限列，这里再 static_assert 一次防止两处口径再次漂移。
inline std::uint8_t 可选位(std::uint32_t 字段索引) {
    static_assert(最大可选字段数 == 7, "可选位掩码是 7 位（bit7 = NULL 行哨兵），改这里必须同步 字段表.h");
    return static_cast<std::uint8_t>(1u << (字段索引 - 必建字段数));
}

}  // namespace

// 时间字段专用：1/2/4/8 字节沿用有符号直读，5 字节按原版口径零扩展
//（数据库:8079-8095「零初始化 int64 再 内存复制 5 字节」——盘符根 -1 哨兵原版
// 即读回 2^40-1；此前补符号是与原版不符的读侧口径）。
std::int64_t 读时间字段(const std::uint8_t* 行, std::uint32_t 偏移, std::uint32_t 长度) noexcept {
    if (行 == nullptr || 长度 == 0) {
        return 0;
    }
    switch (长度) {
    case 1:
        return static_cast<std::int64_t>(static_cast<std::int8_t>(行[偏移]));
    case 2: {
        std::int16_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return static_cast<std::int64_t>(值);
    }
    case 4: {
        std::int32_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return static_cast<std::int64_t>(值);
    }
    case 8: {
        std::int64_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return 值;
    }
    default:
        break;
    }
    const std::uint32_t 有效 = 长度 > 8 ? 8 : 长度;
    std::uint64_t 位 = 0;
    for (std::uint32_t i = 0; i < 有效; ++i) {
        位 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
    }
    return static_cast<std::int64_t>(位);
}

std::int64_t 读行字段(const std::uint8_t* 行, std::uint32_t 偏移, std::uint32_t 长度) noexcept {
    if (行 == nullptr || 长度 == 0) {
        return 0;
    }
    // 热路径按旧源行内定长字段直读：1/2/4/8 字节走对齐无关的单次 memcpy，
    // 避免每次 4B 字段都跑通用位移循环（D-136 的偏移直读若仍走循环会被存取器反超）。
    switch (长度) {
    case 1:
        return static_cast<std::int64_t>(static_cast<std::int8_t>(行[偏移]));
    case 2: {
        std::int16_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return static_cast<std::int64_t>(值);
    }
    case 4: {
        std::int32_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return static_cast<std::int64_t>(值);
    }
    case 8: {
        std::int64_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return 值;
    }
    default:
        break;
    }
    const std::uint32_t 有效 = 长度 > 8 ? 8 : 长度;
    std::uint64_t 位 = 0;
    for (std::uint32_t i = 0; i < 有效; ++i) {
        位 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
    }
    // P0-7：旧源 数据库:7426-7440 是「零初始化 int64 再 内存复制 字段长度」→ 零扩展。
    // 6 字节 文件大小/5 字节旧时间 一律按无符号还原；此前的补符号会把 ≥2^47 的大小读成负数。
    return static_cast<std::int64_t>(位);
}

void 写行字段(std::uint8_t* 行, std::uint32_t 偏移, std::uint32_t 长度, std::int64_t 值) noexcept {
    if (行 == nullptr || 长度 == 0) {
        return;
    }
    switch (长度) {
    case 1: {
        const std::int8_t 窄 = static_cast<std::int8_t>(值);
        std::memcpy(行 + 偏移, &窄, sizeof(窄));
        return;
    }
    case 2: {
        const std::int16_t 窄 = static_cast<std::int16_t>(值);
        std::memcpy(行 + 偏移, &窄, sizeof(窄));
        return;
    }
    case 4: {
        const std::int32_t 窄 = static_cast<std::int32_t>(值);
        std::memcpy(行 + 偏移, &窄, sizeof(窄));
        return;
    }
    case 8: {
        const std::int64_t 宽 = 值;
        std::memcpy(行 + 偏移, &宽, sizeof(宽));
        return;
    }
    default:
        break;
    }
    const std::uint32_t 有效 = 长度 > 8 ? 8 : 长度;
    const std::uint64_t 位 = static_cast<std::uint64_t>(值);
    for (std::uint32_t i = 0; i < 有效; ++i) {
        行[偏移 + i] = static_cast<std::uint8_t>((位 >> (8 * i)) & 0xFFu);
    }
}

行编码器::行编码器(const 字段表& 表) : m_表(表) {
    const std::uint32_t 文件名 = 找索引(表, 字段_文件名索引);
    const std::uint32_t 父 = 找索引(表, 字段_父索引);
    const std::uint32_t 编号 = 找索引(表, 字段_文件编号);
    const std::uint32_t 类型 = 找索引(表, 字段_文件类型);
    m_有效 = 文件名 != 无索引 && 父 != 无索引 && 编号 != 无索引 && 类型 != 无索引 &&
              表.校验核心字段(nullptr);
    m_文件名偏移 = 找偏移(表, 字段_文件名索引);
    m_父偏移 = 找偏移(表, 字段_父索引);
    m_编号偏移 = 找偏移(表, 字段_文件编号);
    m_修改偏移 = 找偏移(表, 字段_修改时间);
    m_创建偏移 = 找偏移(表, 字段_创建时间);
    m_访问偏移 = 找偏移(表, 字段_访问时间);
    m_大小字段索引 = 找索引(表, 字段_文件大小);
    m_有大小 = m_大小字段索引 != 无索引;
    m_大小偏移 = 找偏移(表, 字段_文件大小);
    if (const 字段* 评分项 = 表.取(字段_文件评分); 评分项 != nullptr) {
        m_评分偏移 = 评分项->偏移;
        m_评分长度 = 评分项->长度;
    }
}

void 行编码器::设置评分字典(const std::vector<std::uint16_t>& 字典) {
    m_评分码.fill(0);
    m_有评分字典 = m_评分长度 == 2 && !字典.empty() && 字典.size() <= 255;
    if (!m_有评分字典) {
        return;
    }
    for (std::size_t i = 0; i < 字典.size(); ++i) {
        m_评分码[字典[i]] = static_cast<std::uint8_t>(i + 1);
    }
}

void 行编码器::重置() {
    m_参照文件名 = 0;
    m_参照父 = 0;
    m_参照编号 = 0;
    m_参照修改 = 0;
    m_参照创建 = 0;
    m_参照访问 = 0;
}

bool 行编码器::写时间差分(std::vector<std::uint8_t>& 出, std::int64_t 当前, std::int64_t& 参照) {
    const std::int64_t 差分 = 当前 - 参照;
    参照 = 当前;
    const bool 负 = 差分 < 0;
    const std::uint64_t 绝对值 = 负 ? static_cast<std::uint64_t>(-(差分 + 1)) + 1ULL
                                  : static_cast<std::uint64_t>(差分);
    std::uint8_t 字节数 = 1;
    while (字节数 < 5 && 绝对值 >= (1ULL << (8 * 字节数))) {
        ++字节数;
    }
    if (绝对值 >= (1ULL << 40)) {
        return false;  // 5 字节装不下
    }
    出.push_back(static_cast<std::uint8_t>(字节数) | (负 ? 0x80u : 0x00u));
    for (std::uint8_t i = 0; i < 字节数; ++i) {
        出.push_back(static_cast<std::uint8_t>((绝对值 >> (8 * i)) & 0xFFu));
    }
    return true;
}

bool 行编码器::写大小(std::vector<std::uint8_t>& 出, const std::uint8_t* 行, std::uint32_t 偏移) {
    const 字段* 项 = m_表.取(字段_文件大小);
    if (项 == nullptr) {
        return false;
    }
    const std::int64_t 值 = 读行字段(行, 偏移, 项->长度);
    // P0-7：旧源 数据库:11517-11525 对 6 字节大小只按「值的高位是否非零」定 1..6 字节，
    // 不拒负值；写侧照写照读即可（负值取低 48 位，读回为无符号大值）。
    // D-239 的目录负大小钳 0 仍在保存镜像里先行修正，正常库不会走到这条分支。
    const std::uint64_t 无符号值 = static_cast<std::uint64_t>(值) & 0x0000FFFFFFFFFFFFULL;
    std::uint8_t 字节数 = 1;
    while (字节数 < 6 && 无符号值 >= (1ULL << (8 * 字节数))) {
        ++字节数;
    }
    出.push_back(字节数);
    for (std::uint8_t i = 0; i < 字节数; ++i) {
        出.push_back(static_cast<std::uint8_t>((无符号值 >> (8 * i)) & 0xFFu));
    }
    return true;
}

bool 行编码器::写行(std::vector<std::uint8_t>& 出, const std::uint8_t* 行, std::uint8_t 可选在位掩码, bool 空行) {
    if (!m_有效) {
        return false;
    }
    if (空行) {
        出.push_back(0x80);  // bit7 = NULL 行哨兵，仅 1 字节；参照不更新
        return true;
    }
    出.push_back(static_cast<std::uint8_t>(可选在位掩码 & 可选位掩码全));
    return 写行载荷(出, 行, 可选在位掩码, false);
}

bool 行编码器::写行载荷(std::vector<std::uint8_t>& 出, const std::uint8_t* 行, std::uint8_t 可选在位掩码, bool 空行) {
    if (!m_有效) {
        return false;
    }
    if (空行) {
        return true;  // v2.4 掩码列：空行由掩码流标记，载荷 0 字节
    }
    if (行 == nullptr) {
        return false;
    }
    const std::uint8_t 掩码 = static_cast<std::uint8_t>(可选在位掩码 & 可选位掩码全);
    if (m_有大小 && m_大小字段索引 >= 必建字段数 && (掩码 & 可选位(m_大小字段索引)) != 0) {
        if (!写大小(出, 行, m_大小偏移)) {
            return false;
        }
    }
    const std::vector<字段>& 列表 = m_表.字段列表();
    for (std::size_t i = 0; i < 列表.size(); ++i) {
        const 字段& 项 = 列表[i];
        if (i >= static_cast<std::size_t>(必建字段数) && (掩码 & 可选位(static_cast<std::uint32_t>(i))) == 0) {
            continue;
        }
        if (项.名称 == 字段_文件名索引) {
            const std::int64_t 值 = 读行字段(行, 项.偏移, 项.长度);
            const std::int64_t 差分 = 值 - m_参照文件名;
            m_参照文件名 = 值;
            工具::追加差分变长整数(出, 差分);
        } else if (项.名称 == 字段_父索引) {
            const std::int64_t 值 = 读行字段(行, 项.偏移, 项.长度);
            const std::int64_t 差分 = 值 - m_参照父;
            m_参照父 = 值;
            工具::追加差分变长整数(出, 差分);
        } else if (项.名称 == 字段_文件编号) {
            const std::int64_t 值 = 读行字段(行, 项.偏移, 项.长度);
            const std::int64_t 差分 = 值 - m_参照编号;
            m_参照编号 = 值;
            工具::追加差分变长整数(出, 差分);
        } else if (项.名称 == 字段_文件大小) {
            continue;  // 已在掩码头之后写出
        } else if (项.名称 == 字段_修改时间) {
            if (!写时间差分(出, 读时间字段(行, 项.偏移, 项.长度), m_参照修改)) {
                return false;
            }
        } else if (项.名称 == 字段_创建时间) {
            if (!写时间差分(出, 读时间字段(行, 项.偏移, 项.长度), m_参照创建)) {
                return false;
            }
        } else if (项.名称 == 字段_访问时间) {
            if (!写时间差分(出, 读时间字段(行, 项.偏移, 项.长度), m_参照访问)) {
                return false;
            }
        } else if (项.名称 == 字段_文件评分 && m_有评分字典) {
            const std::uint16_t 值 = static_cast<std::uint16_t>(读行字段(行, 项.偏移, 项.长度));
            const std::uint8_t 码 = m_评分码[值];
            if (码 != 0) {
                出.push_back(码);
            } else {
                出.push_back(0);  // 0 = 转义，后跟原始 2B
                出.push_back(行[项.偏移]);
                出.push_back(行[项.偏移 + 1]);
            }
        } else {
            const std::uint32_t 有效长 = 项.长度 > 8 ? 8 : 项.长度;
            for (std::uint32_t b = 0; b < 有效长; ++b) {
                出.push_back(行[项.偏移 + b]);
            }
        }
    }
    return true;
}

行解码器::行解码器(const 字段表& 表) {
    const std::uint32_t 文件名 = 找索引(表, 字段_文件名索引);
    const std::uint32_t 父 = 找索引(表, 字段_父索引);
    const std::uint32_t 编号 = 找索引(表, 字段_文件编号);
    const std::uint32_t 类型 = 找索引(表, 字段_文件类型);
    m_有效 = 文件名 != 无索引 && 父 != 无索引 && 编号 != 无索引 && 类型 != 无索引 &&
              表.校验核心字段(nullptr);
    m_行宽 = 表.行宽();
    m_大小字段索引 = 找索引(表, 字段_文件大小);
    m_有大小 = m_大小字段索引 != 无索引;
    const 字段* 大小项 = m_有大小 ? 表.取(字段_文件大小) : nullptr;
    if (大小项 != nullptr) {
        m_大小偏移 = 大小项->偏移;
        m_大小长度 = 大小项->长度;
    }

    // 热路径唯一一次字段名解析：之后每行只按 类型/偏移/宽度 解码。
    const std::vector<字段>& 列表 = 表.字段列表();
    m_解码项.reserve(列表.size());
    for (std::size_t i = 0; i < 列表.size(); ++i) {
        解码项 项;
        项.偏移 = 列表[i].偏移;
        项.长度 = 列表[i].长度;
        if (i >= static_cast<std::size_t>(必建字段数)) {
            项.掩码位 = 可选位(static_cast<std::uint32_t>(i));
        }
        if (列表[i].名称 == 字段_文件名索引) {
            项.类型 = 解码类型::文件名差分;
        } else if (列表[i].名称 == 字段_父索引) {
            项.类型 = 解码类型::父索引差分;
        } else if (列表[i].名称 == 字段_文件编号) {
            项.类型 = 解码类型::文件编号差分;
        } else if (列表[i].名称 == 字段_修改时间) {
            项.类型 = 解码类型::修改时间差分;
        } else if (列表[i].名称 == 字段_创建时间) {
            项.类型 = 解码类型::创建时间差分;
        } else if (列表[i].名称 == 字段_访问时间) {
            项.类型 = 解码类型::访问时间差分;
        } else if (列表[i].名称 == 字段_文件大小) {
            项.类型 = 解码类型::文件大小;
        } else if (列表[i].名称 == 字段_文件评分) {
            项.类型 = 解码类型::文件评分字典;
        } else {
            项.类型 = 解码类型::原样;
        }
        m_解码项.push_back(项);
    }
}

void 行解码器::设置评分字典(const std::vector<std::uint16_t>& 字典) {
    const bool 宽度2 = std::any_of(m_解码项.begin(), m_解码项.end(), [](const 解码项& 项) {
        return 项.类型 == 解码类型::文件评分字典 && 项.长度 == 2;
    });
    m_评分字典 = 字典;
    m_有评分字典 = 宽度2 && !m_评分字典.empty() && m_评分字典.size() <= 255;
}

void 行解码器::重置() {
    m_参照文件名 = 0;
    m_参照父 = 0;
    m_参照编号 = 0;
    m_参照修改 = 0;
    m_参照创建 = 0;
    m_参照访问 = 0;
}

bool 行解码器::读时间差分(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::int64_t& 参照,
                           std::int64_t& 还原) {
    if (可用 < 1) {
        return false;
    }
    const std::uint8_t 标记 = 数据[0];
    const std::uint8_t 字节数 = static_cast<std::uint8_t>(标记 & 0x7Fu);
    if (字节数 == 0 || 字节数 > 5 || 可用 < static_cast<std::size_t>(1 + 字节数)) {
        return false;
    }
    std::uint64_t 值 = 0;
    for (std::uint8_t i = 0; i < 字节数; ++i) {
        值 |= static_cast<std::uint64_t>(数据[1 + i]) << (8 * i);
    }
    const std::int64_t 差分 =
        (标记 & 0x80u) != 0 ? -static_cast<std::int64_t>(值) : static_cast<std::int64_t>(值);
    还原 = 参照 + 差分;
    参照 = 还原;
    消费 = 1 + 字节数;
    return true;
}

bool 行解码器::读大小(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::uint8_t* 行) {
    if (可用 < 1) {
        return false;
    }
    const std::uint8_t 字节数 = 数据[0];
    if (字节数 == 0 || 字节数 > 6 || 可用 < static_cast<std::size_t>(1 + 字节数)) {
        return false;
    }
    std::uint64_t 值 = 0;
    for (std::uint8_t i = 0; i < 字节数; ++i) {
        值 |= static_cast<std::uint64_t>(数据[1 + i]) << (8 * i);
    }
    if (m_大小长度 == 0) {
        return false;
    }
    写行字段(行, m_大小偏移, m_大小长度, static_cast<std::int64_t>(值));
    消费 = 1 + 字节数;
    return true;
}

std::int64_t& 行解码器::取差分参照(解码类型 类型) noexcept {
    switch (类型) {
    case 解码类型::文件名差分:
        return m_参照文件名;
    case 解码类型::父索引差分:
        return m_参照父;
    case 解码类型::文件编号差分:
        return m_参照编号;
    case 解码类型::修改时间差分:
        return m_参照修改;
    case 解码类型::创建时间差分:
        return m_参照创建;
    case 解码类型::访问时间差分:
        return m_参照访问;
    default:
        return m_参照文件名;
    }
}

bool 行解码器::读行(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::uint8_t* 行,
                    std::uint8_t& 可选在位掩码, bool& 空行) {
    消费 = 0;
    空行 = false;
    可选在位掩码 = 0;
    if (!m_有效 || 数据 == nullptr || 可用 < 1) {
        return false;
    }
    if ((数据[0] & 0x80u) != 0) {
        空行 = true;
        std::memset(行, 0, m_行宽);
        消费 = 1;
        return true;
    }
    可选在位掩码 = 数据[0];
    std::size_t 载荷消费 = 0;
    if (!读行载荷(数据 + 1, 可用 - 1, 载荷消费, 行, 可选在位掩码, false)) {
        return false;
    }
    消费 = 载荷消费 + 1;
    return true;
}

bool 行解码器::读行载荷(const std::uint8_t* 数据, std::size_t 可用, std::size_t& 消费, std::uint8_t* 行,
                       std::uint8_t 可选在位掩码, bool 空行) {
    消费 = 0;
    if (!m_有效) {
        return false;
    }
    if (空行) {
        if (行 != nullptr) std::memset(行, 0, m_行宽);
        return true;  // v2.4 掩码列：空行载荷 0 字节
    }
    if (行 == nullptr) {
        return false;
    }
    const std::uint8_t 掩码 = 可选在位掩码;
    if ((掩码 & 0x80u) != 0 || 数据 == nullptr) {
        return false;
    }
    std::memset(行, 0, m_行宽);
    std::size_t 位置 = 0;
    if (m_有大小 && m_大小字段索引 >= 必建字段数 &&
        (掩码 & 可选位(m_大小字段索引)) != 0) {
        std::size_t 子消费 = 0;
        if (!读大小(数据 + 位置, 可用 - 位置, 子消费, 行)) {
            return false;
        }
        位置 += 子消费;
    }
    for (const 解码项& 项 : m_解码项) {
        if (项.掩码位 != 0 && (掩码 & 项.掩码位) == 0) {
            continue;
        }
        switch (项.类型) {
        case 解码类型::文件名差分:
        case 解码类型::父索引差分:
        case 解码类型::文件编号差分: {
            std::int64_t& 参照 = 取差分参照(项.类型);
            std::int64_t 还原 = 0;
            std::size_t 子消费 = 0;
            if (!工具::读取差分变长整数(数据 + 位置, 可用 - 位置, 参照, 还原, 子消费)) {
                return false;
            }
            // P0-8：旧源 加载端对还原值做范围校验（文件名索引 0..INT_MAX，父索引 -1..INT_MAX），
            // 越界视为文件损坏整库拒载；此前直接截断写回 int32 行字段，脏索引会被静默带进库。
            if (项.类型 == 解码类型::文件名差分) {
                if (还原 < 0 || 还原 > 0x7FFFFFFFLL) {
                    return false;
                }
            } else if (项.类型 == 解码类型::父索引差分) {
                if (还原 < -1 || 还原 > 0x7FFFFFFFLL) {
                    return false;
                }
            }
            参照 = 还原;
            写行字段(行, 项.偏移, 项.长度, 还原);
            位置 += 子消费;
            break;
        }
        case 解码类型::修改时间差分:
        case 解码类型::创建时间差分:
        case 解码类型::访问时间差分: {
            std::int64_t& 参照 = 取差分参照(项.类型);
            std::int64_t 还原 = 0;
            std::size_t 子消费 = 0;
            if (!读时间差分(数据 + 位置, 可用 - 位置, 子消费, 参照, 还原)) {
                return false;
            }
            写行字段(行, 项.偏移, 项.长度, 还原);
            位置 += 子消费;
            break;
        }
        case 解码类型::原样: {
            // 原样字段按字段表宽度读写；规范宽度已由字段表校验锁定，不存在收窄迁移。
            const std::uint32_t 读长 = 项.长度 > 8 ? 8 : 项.长度;
            if (可用 - 位置 < 读长) {
                return false;
            }
            std::memcpy(行 + 项.偏移, 数据 + 位置, 读长);
            位置 += 读长;
            break;
        }
        case 解码类型::文件大小:
            break;  // 已在掩码头之后单独读取
        case 解码类型::文件评分字典: {
            if (项.长度 != 2) {
                return false;
            }
            if (!m_有评分字典) {
                if (可用 - 位置 < 2) {
                    return false;
                }
                std::memcpy(行 + 项.偏移, 数据 + 位置, 2);
                位置 += 2;
                break;
            }
            if (可用 - 位置 < 1) {
                return false;
            }
            const std::uint8_t 码 = 数据[位置++];
            if (码 == 0) {
                if (可用 - 位置 < 2) {
                    return false;
                }
                std::memcpy(行 + 项.偏移, 数据 + 位置, 2);
                位置 += 2;
            } else {
                if (码 > m_评分字典.size()) {
                    return false;
                }
                const std::uint16_t 值 = m_评分字典[码 - 1];
                行[项.偏移] = static_cast<std::uint8_t>(值 & 0xFFu);
                行[项.偏移 + 1] = static_cast<std::uint8_t>((值 >> 8) & 0xFFu);
            }
            break;
        }
        }
    }
    消费 = 位置;
    return true;
}

}  // namespace 迅捷搜::存储
