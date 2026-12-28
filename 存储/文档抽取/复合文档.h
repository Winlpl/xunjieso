// 存储/文档抽取/复合文档.h
// OLE2 / CFB（Compound File Binary）只读容器：解析 DIFAT/FAT/目录/MiniFAT/迷你流，提供流读取。
// 只做字节解析，不依赖平台 API；损坏输入一律返回 false。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::存储::文档抽取 {

struct 复合文档目录项 {
    std::string 名;          // UTF-8
    std::uint8_t 类型 = 0;   // 1=storage 2=stream 5=root
    std::uint32_t 起始扇区 = 0;
    std::uint64_t 大小 = 0;
};

class 复合文档 {
public:
    static constexpr std::uint32_t 链结束 = 0xFFFFFFFEu;
    static constexpr std::uint32_t 空闲扇区 = 0xFFFFFFFFu;
    static constexpr std::uint32_t 专用FAT = 0xFFFFFFFDu;
    static constexpr std::uint32_t 专用DIFAT = 0xFFFFFFFCu;

    bool 打开(std::string_view 原始字节);
    bool 已打开() const noexcept { return m_已打开; }

    const std::vector<复合文档目录项>& 目录项列表() const noexcept { return m_目录项; }
    const 复合文档目录项* 查找流(std::string_view 名) const noexcept;
    bool 读取流(const 复合文档目录项& 项, std::string& 输出, std::size_t 上限 = 64u * 1024u * 1024u) const;
    bool 读取流(std::string_view 名, std::string& 输出, std::size_t 上限 = 64u * 1024u * 1024u) const;

private:
    bool 取扇区(std::uint32_t 扇区号, const unsigned char** 数据, std::size_t* 可用长度) const;
    bool 读取FAT链(std::uint32_t 起始扇区, std::uint64_t 期望字节数, std::string& 输出) const;
    bool 组装FAT();

    std::string_view m_原始;
    std::uint32_t m_扇区大小 = 512;
    std::uint32_t m_迷你扇区大小 = 64;
    std::uint32_t m_迷你截止 = 4096;
    std::vector<std::uint32_t> m_FAT;
    std::vector<std::uint32_t> m_迷你FAT;
    std::string m_迷你流;
    std::vector<复合文档目录项> m_目录项;
    bool m_已打开 = false;
};

}  // namespace 迅捷搜::存储::文档抽取