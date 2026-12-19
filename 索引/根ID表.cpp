#include "根ID表.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "../工具/字节序.h"
#include "工具/变长整数.h"

namespace 迅捷搜::索引 {
namespace {

using 工具::字节序::追加4;
using 工具::字节序::追加8;
using 工具::字节序::读4;
using 工具::字节序::读4有符号;
using 工具::字节序::读8;

}  // namespace

void 根ID表::加入(std::int32_t ID) {
    // 根表是 ID 集合：重复加入只保留一份（重挂父/盘符修复路径可能对同一根重复调用）。
    if (含(ID)) {
        return;
    }
    m_数组.push_back(ID);
}

bool 根ID表::移除(std::int32_t ID) {
    const auto 位置 = std::find(m_数组.begin(), m_数组.end(), ID);
    if (位置 == m_数组.end()) {
        return false;
    }
    m_数组.erase(位置);
    return true;
}

bool 根ID表::含(std::int32_t ID) const {
    return std::find(m_数组.begin(), m_数组.end(), ID) != m_数组.end();
}

std::int32_t 根ID表::取成员(std::size_t 索引) const {
    return 索引 < m_数组.size() ? m_数组[索引] : -1;
}

void 根ID表::重建(const 存储::数据库内存& 内存) {
    m_数组.clear();
    const std::size_t 槽数 = 内存.槽数();
    for (std::size_t i = 0; i < 槽数; ++i) {
        const std::int32_t ID = static_cast<std::int32_t>(i);
        if (内存.取有效行地址(ID) == nullptr) {
            continue;
        }
        if (内存.取父索引(ID) == -1) {
            m_数组.push_back(ID);  // 盘符根；-2 待定/脏值不收
        }
    }
}

bool 根ID表::导出根ID表(std::vector<std::uint8_t>& 输出) const {
    输出.clear();
    输出.reserve(16 + m_数组.size() * 2);
    追加4(输出, 根ID表落盘魔数);
    追加4(输出, static_cast<std::uint32_t>(m_数组.size()));
    // v2.4：根 ID 逐项差分 zigzag + LEB128，首项相对 0；不写死 4B。
    std::vector<std::uint8_t> 负载;
    负载.reserve(m_数组.size() * 2);
    std::int64_t 参照 = 0;
    for (const std::int32_t ID : m_数组) {
        工具::追加差分变长整数(负载, static_cast<std::int64_t>(ID) - 参照);
        参照 = ID;
    }
    追加8(输出, static_cast<std::uint64_t>(负载.size()));
    输出.insert(输出.end(), 负载.begin(), 负载.end());
    return true;
}

std::ptrdiff_t 根ID表::导入根ID表(const std::uint8_t* 数据, std::size_t 可用长度,
                                  const 存储::数据库内存& 内存) {
    if (数据 == nullptr || 可用长度 < 16) {
        return -1;
    }
    if (读4(数据) != 根ID表落盘魔数) {
        return -1;
    }
    const std::int32_t 数量原 = 读4有符号(数据 + 4);
    if (数量原 < 0 || static_cast<std::size_t>(数量原) > 内存.槽数()) {
        return -1;
    }
    const std::uint64_t 负载长 = 读8(数据 + 8);
    if (16ull + 负载长 > 可用长度) {
        return -1;  // 64 位求长防回绕
    }
    const std::size_t 数量 = static_cast<std::size_t>(数量原);

    m_数组.clear();  // 先清后灌
    // 根 ID 必须唯一：畸形/旧段含重复项时拒载该段（返回负消费长），让加载端按行重建根表。
    std::vector<std::uint8_t> 见过;
    const bool 用位图 = 数量 > 32;
    if (用位图) {
        见过.assign((内存.槽数() + 7) / 8, 0);
    }
    std::size_t 负载已用 = 0;
    std::int64_t 参照 = 0;
    for (std::size_t i = 0; i < 数量; ++i) {
        std::int64_t 还原 = 0;
        std::size_t 消费 = 0;
        if (!工具::读取差分变长整数(数据 + 16 + 负载已用,
                                    static_cast<std::size_t>(负载长) - 负载已用,
                                    参照, 还原, 消费)) {
            m_数组.clear();
            return -static_cast<std::ptrdiff_t>(16 + 负载长);
        }
        负载已用 += 消费;
        if (还原 < 0 || 还原 > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
            m_数组.clear();
            return -static_cast<std::ptrdiff_t>(16 + 负载长);
        }
        const std::int32_t ID = static_cast<std::int32_t>(还原);
        if (ID < 0 || static_cast<std::size_t>(ID) >= 内存.槽数()) {
            break;
        }
        if (内存.取有效行地址(ID) == nullptr) {  // 越界/区块未分配/空行哨兵
            break;
        }
        if (内存.取父索引(ID) != -1) {  // 非根行 = 表项与行数据不符（损坏/半写）
            break;
        }
        if (用位图) {
            const std::size_t 位 = static_cast<std::size_t>(ID);
            const std::size_t 字节 = 位 >> 3;
            const std::uint8_t 掩码 = static_cast<std::uint8_t>(1u << (位 & 7u));
            if ((见过[字节] & 掩码) != 0) {
                m_数组.clear();
                return -static_cast<std::ptrdiff_t>(16 + 负载长);
            }
            见过[字节] |= 掩码;
        } else if (std::find(m_数组.begin(), m_数组.end(), ID) != m_数组.end()) {
            m_数组.clear();
            return -static_cast<std::ptrdiff_t>(16 + 负载长);
        }
        m_数组.push_back(ID);
        参照 = ID;
    }
    if (m_数组.size() != 数量 || 负载已用 != 负载长) {  // 未收满/多余字节 = 校验失败
        m_数组.clear();
        return -static_cast<std::ptrdiff_t>(16 + 负载长);
    }
    return static_cast<std::ptrdiff_t>(16 + 负载长);
}

}  // namespace 迅捷搜::索引
