#include "索引集合.h"

namespace 迅捷搜::索引 {

索引集合::索引集合(const 存储::数据库内存& 内存) : m_数据库(内存), m_目录索引(内存) {}

void 索引集合::清空() {
    m_目录索引.清空();
    m_子链.清空();
    m_根表.清空();
}

std::size_t 索引集合::内存占用字节() const noexcept {
    return sizeof(*this) + m_目录索引.内存占用字节() + m_子链.内存占用大小() + m_根表.内存占用字节();
}

bool 索引集合::空闲收缩容量() {
    bool 变化 = false;
    变化 = m_目录索引.空闲收缩容量() || 变化;
    变化 = m_子链.空闲收缩容量() || 变化;
    return 变化;
}

bool 索引集合::重建() {
    if (!m_目录索引.重建()) {
        return false;  // 扩容失败：目录反查索引已清空不可用，响亮失败上抛
    }
    重建根表与子链();
    return true;
}

void 索引集合::重建根表与子链() {
    m_子链.清空();
    m_根表.清空();
    const std::size_t 槽数 = m_数据库.槽数();
    m_子链.确保_容量(static_cast<std::int32_t>(槽数));
    for (std::size_t i = 0; i < 槽数; ++i) {
        const std::int32_t ID = static_cast<std::int32_t>(i);
        if (m_数据库.取有效行地址(ID) == nullptr) {
            continue;
        }
        const std::int32_t 父目录ID = m_数据库.取父索引(ID);
        // P2-6 / 数据库:2224-2236：父>=0 一律挂子链（含父==自身的历史自指行，
        // 由子链遍历上限防死循环）；只有父==-1 才进根表，不再把自指行改判为根。
        if (父目录ID >= 0) {
            m_子链.添加子ID(父目录ID, ID);
        } else if (父目录ID == -1) {
            m_根表.加入(ID);  // 盘符根；-2 待定/脏值不收
        }
    }
}

bool 索引集合::导出(std::vector<std::uint8_t>& 输出) const {
    输出.clear();
    std::vector<std::uint8_t> 临时;
    if (!m_目录索引.导出目录索引(临时)) {
        return false;
    }
    输出.insert(输出.end(), 临时.begin(), 临时.end());
    if (!m_子链.导出子链(临时)) {
        return false;
    }
    输出.insert(输出.end(), 临时.begin(), 临时.end());
    if (!m_根表.导出根ID表(临时)) {
        return false;
    }
    输出.insert(输出.end(), 临时.begin(), 临时.end());
    return true;
}

std::ptrdiff_t 索引集合::导入(const std::uint8_t* 数据, std::size_t 可用长度) {
    if (数据 == nullptr) {
        return -1;
    }
    const std::ptrdiff_t 目录消费 = m_目录索引.导入目录索引(数据, 可用长度);
    if (目录消费 < 0) {
        return 目录消费;  // -1（段缺失/魔数不匹配）或负值（段已对齐但校验失败）直接上抛
    }
    const std::size_t 目录消费长 = static_cast<std::size_t>(目录消费);
    if (目录消费长 > 可用长度) {
        return -1;
    }
    const std::ptrdiff_t 子链消费 = m_子链.导入子链(数据 + 目录消费长, 可用长度 - 目录消费长);
    if (子链消费 < 0) {
        m_目录索引.清空();
        m_子链.清空();
        if (子链消费 == -1) {
            return -1;  // 子链段未对齐（缺失/魔数不匹配）
        }
        return 子链消费 - 目录消费;  // 绝对值 = 目录索引消费 + 子链消费长
    }
    const std::size_t 子链消费长 = static_cast<std::size_t>(子链消费);
    if (目录消费长 + 子链消费长 > 可用长度) {
        清空();
        return -1;
    }
    const std::ptrdiff_t 根表消费 =
        m_根表.导入根ID表(数据 + 目录消费长 + 子链消费长, 可用长度 - 目录消费长 - 子链消费长, m_数据库);
    if (根表消费 < 0) {
        清空();
        if (根表消费 == -1) {
            return -1;  // 根表段未对齐
        }
        return 根表消费 - 目录消费 - 子链消费;
    }
    return 目录消费 + 子链消费 + 根表消费;
}

}  // namespace 迅捷搜::索引
