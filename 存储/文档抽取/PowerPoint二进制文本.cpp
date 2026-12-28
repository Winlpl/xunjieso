// 存储/文档抽取/PowerPoint二进制文本.cpp
#include "PowerPoint二进制文本.h"

#include <cstdint>

#include "字节读取.h"

namespace 迅捷搜::存储::文档抽取 {
namespace {

constexpr std::uint16_t 记录TextCharsAtom = 0x0FA0;
constexpr std::uint16_t 记录TextBytesAtom = 0x0FA8;
constexpr int 最大嵌套深度 = 32;
constexpr std::uint64_t 最大记录数 = 1000000;

class Ppt遍历器 {
public:
    Ppt遍历器(const unsigned char* 数据, std::size_t 长度, 文本输出& 输出, const 取消函数& 取消)
        : m_数据(数据), m_长度(长度), m_输出(输出), m_取消(取消) {}

    void 扫描范围(std::size_t 起点, std::size_t 终点, int 深度) {
        if (深度 > 最大嵌套深度) {
            return;
        }
        std::size_t 位置 = 起点;
        while (位置 + 8 <= 终点 && !m_输出.已满()) {
            if ((++m_记录计数 & 0x3FFu) == 0 && 已请求取消(m_取消)) {
                m_已取消 = true;
                return;
            }
            if (m_记录计数 > 最大记录数) {
                return;
            }
            const unsigned char* 头 = m_数据 + 位置;
            const std::uint16_t 版本字段 = 读小端16(头);
            const std::uint16_t 类型 = 读小端16(头 + 2);
            const std::uint32_t 负载长 = 读小端32(头 + 4);
            const std::size_t 负载起点 = 位置 + 8;
            if (负载长 > 终点 - 负载起点) {
                return;  // 记录越界，停止当前层扫描
            }
            const std::size_t 负载终点 = 负载起点 + 负载长;
            const unsigned int 版本 = 版本字段 & 0x000Fu;
            if (版本 == 0x0Fu) {
                扫描范围(负载起点, 负载终点, 深度 + 1);
                if (m_已取消) {
                    return;
                }
            } else if (类型 == 记录TextCharsAtom && 负载长 >= 2) {
                追加文本(负载起点, 负载长, true);
            } else if (类型 == 记录TextBytesAtom && 负载长 >= 1) {
                追加文本(负载起点, 负载长, false);
            }
            位置 = 负载终点;
        }
    }

    bool 已取消() const noexcept { return m_已取消; }

private:
    void 追加文本(std::size_t 起点, std::size_t 长度, bool 双字节) {
        if (双字节) {
            m_输出.追加UTF16LE(m_数据 + 起点, 长度);
        } else {
            m_输出.追加CP1252(m_数据 + 起点, 长度);
        }
        m_输出.追加码点('\n');
    }

    const unsigned char* m_数据 = nullptr;
    std::size_t m_长度 = 0;
    文本输出& m_输出;
    const 取消函数& m_取消;
    std::uint64_t m_记录计数 = 0;
    bool m_已取消 = false;
};

}  // namespace

bool 抽取PowerPoint二进制文本(const 复合文档& 文档, 文本输出& 输出, const 取消函数& 取消) {
    const 复合文档目录项* 项 = 文档.查找流("PowerPoint Document");
    if (项 == nullptr) {
        return false;
    }
    std::string 流;
    if (!文档.读取流(*项, 流) || 流.size() < 8) {
        return false;
    }
    Ppt遍历器 遍历器(reinterpret_cast<const unsigned char*>(流.data()), 流.size(), 输出, 取消);
    遍历器.扫描范围(0, 流.size(), 0);
    if (遍历器.已取消()) {
        return false;
    }
    return true;
}

}  // namespace 迅捷搜::存储::文档抽取