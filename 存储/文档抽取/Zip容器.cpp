// 存储/文档抽取/Zip容器.cpp
#include "Zip容器.h"

#include "Deflate解压.h"
#include "字节读取.h"

namespace 迅捷搜::存储::文档抽取 {

bool 条目名相等(std::string_view 左, std::string_view 右) {
    if (左.size() != 右.size()) {
        return false;
    }
    for (std::size_t 索引 = 0; 索引 < 左.size(); ++索引) {
        char 甲 = 左[索引];
        char 乙 = 右[索引];
        if (甲 >= 'A' && 甲 <= 'Z') {
            甲 = static_cast<char>(甲 - 'A' + 'a');
        }
        if (乙 >= 'A' && 乙 <= 'Z') {
            乙 = static_cast<char>(乙 - 'A' + 'a');
        }
        if (甲 != 乙) {
            return false;
        }
    }
    return true;
}

bool Zip归档::打开(std::string_view 原始字节) {
    m_条目.clear();
    m_已打开 = false;
    m_原始 = 原始字节;
    if (原始字节.size() < 22) {
        return false;
    }
    const std::size_t 最大回看 = 65535 + 22;
    const std::size_t 起始下界 = 原始字节.size() > 最大回看 ? 原始字节.size() - 最大回看 : 0;
    std::size_t 目录尾 = std::string_view::npos;
    for (std::size_t 位置 = 原始字节.size() - 22 + 1; 位置-- > 起始下界;) {
        if (原始字节[位置] == 'P' && 原始字节[位置 + 1] == 'K' && 原始字节[位置 + 2] == 0x05 &&
            原始字节[位置 + 3] == 0x06) {
            目录尾 = 位置;
            break;
        }
    }
    if (目录尾 == std::string_view::npos) {
        return false;
    }
    const unsigned char* 尾 = reinterpret_cast<const unsigned char*>(原始字节.data() + 目录尾);
    const std::uint16_t 本盘号 = 读小端16(尾 + 4);
    const std::uint16_t 目录盘号 = 读小端16(尾 + 6);
    const std::uint16_t 本盘条目数 = 读小端16(尾 + 8);
    const std::uint16_t 总条目数 = 读小端16(尾 + 10);
    const std::uint32_t 目录大小 = 读小端32(尾 + 12);
    const std::uint32_t 目录偏移 = 读小端32(尾 + 16);
    if (本盘号 != 0 || 目录盘号 != 0 || 本盘条目数 != 总条目数 || 总条目数 == 0xFFFF || 目录偏移 == 0xFFFFFFFF ||
        目录大小 == 0xFFFFFFFF) {
        return false;  // 分卷或 ZIP64
    }
    if (总条目数 > 100000) {
        return false;
    }
    if (目录偏移 > 原始字节.size() || 目录大小 > 原始字节.size() - 目录偏移 ||
        目录尾 > 原始字节.size() || 目录偏移 > 目录尾) {
        return false;
    }
    m_条目.reserve(总条目数);
    std::size_t 位置 = 目录偏移;
    const std::size_t 目录结束 = 目录偏移 + 目录大小;
    for (std::uint32_t 索引 = 0; 索引 < 总条目数; ++索引) {
        if (位置 + 46 > 目录结束) {
            m_条目.clear();
            return false;
        }
        const unsigned char* 记录 = reinterpret_cast<const unsigned char*>(原始字节.data() + 位置);
        if (记录[0] != 'P' || 记录[1] != 'K' || 记录[2] != 0x01 || 记录[3] != 0x02) {
            m_条目.clear();
            return false;
        }
        Zip条目 条目;
        条目.压缩方法 = 读小端16(记录 + 10);
        const std::uint32_t 压缩大小 = 读小端32(记录 + 20);
        const std::uint32_t 原始大小 = 读小端32(记录 + 24);
        const std::uint16_t 名长 = 读小端16(记录 + 28);
        const std::uint16_t 扩展长 = 读小端16(记录 + 30);
        const std::uint16_t 注释长 = 读小端16(记录 + 32);
        const std::uint32_t 局部偏移 = 读小端32(记录 + 42);
        if (压缩大小 == 0xFFFFFFFF || 原始大小 == 0xFFFFFFFF || 局部偏移 == 0xFFFFFFFF) {
            m_条目.clear();
            return false;  // ZIP64 条目
        }
        const std::size_t 变长总长 = static_cast<std::size_t>(名长) + 扩展长 + 注释长;
        if (位置 + 46 + 变长总长 > 目录结束) {
            m_条目.clear();
            return false;
        }
        条目.名.assign(原始字节.substr(位置 + 46, 名长));
        条目.压缩大小 = 压缩大小;
        条目.原始大小 = 原始大小;
        条目.局部头偏移 = 局部偏移;
        m_条目.push_back(std::move(条目));
        位置 += 46 + 变长总长;
    }
    m_已打开 = true;
    return true;
}

const Zip条目* Zip归档::查找(std::string_view 名) const noexcept {
    for (const auto& 条目 : m_条目) {
        if (条目名相等(条目.名, 名)) {
            return &条目;
        }
    }
    return nullptr;
}

bool Zip归档::读取条目(const Zip条目& 条目, std::string& 输出, std::size_t 上限, const 取消函数& 取消) const {
    输出.clear();
    if (!m_已打开) {
        return false;
    }
    if (条目.压缩方法 != 0 && 条目.压缩方法 != 8) {
        return false;
    }
    if (条目.局部头偏移 > m_原始.size() || m_原始.size() - 条目.局部头偏移 < 30) {
        return false;
    }
    const unsigned char* 局部头 = reinterpret_cast<const unsigned char*>(m_原始.data() + 条目.局部头偏移);
    if (局部头[0] != 'P' || 局部头[1] != 'K' || 局部头[2] != 0x03 || 局部头[3] != 0x04) {
        return false;
    }
    const std::size_t 数据偏移 =
        static_cast<std::size_t>(条目.局部头偏移) + 30 + 读小端16(局部头 + 26) + 读小端16(局部头 + 28);
    if (数据偏移 > m_原始.size() || 条目.压缩大小 > m_原始.size() - 数据偏移) {
        return false;
    }
    if (条目.原始大小 > 上限) {
        return false;
    }
    if (条目.压缩方法 == 0 && 条目.压缩大小 > 上限) {
        return false;
    }
    if (已请求取消(取消)) {
        return false;
    }
    const unsigned char* 压缩数据 = reinterpret_cast<const unsigned char*>(m_原始.data() + 数据偏移);
    if (条目.压缩方法 == 0) {
        if (条目.压缩大小 != 条目.原始大小) {
            return false;
        }
        输出.assign(reinterpret_cast<const char*>(压缩数据), static_cast<std::size_t>(条目.压缩大小));
        return true;
    }
    const 解压结果 结果 =
        解压裸Deflate(压缩数据, static_cast<std::size_t>(条目.压缩大小), 输出, 上限, 取消);
    return 结果 == 解压结果::成功;
}

bool Zip归档::读取条目(std::string_view 名, std::string& 输出, std::size_t 上限, const 取消函数& 取消) const {
    const Zip条目* 条目 = 查找(名);
    if (条目 == nullptr) {
        输出.clear();
        return false;
    }
    return 读取条目(*条目, 输出, 上限, 取消);
}

}  // namespace 迅捷搜::存储::文档抽取