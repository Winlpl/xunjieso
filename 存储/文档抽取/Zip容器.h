// 存储/文档抽取/Zip容器.h
// 只读 ZIP 容器：EOCD + 中央目录，仅支持 stored(0) 与 deflate(8)，拒绝 ZIP64；无平台依赖。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "UTF转换.h"

namespace 迅捷搜::存储::文档抽取 {

struct Zip条目 {
    std::string 名;
    std::uint16_t 压缩方法 = 0;
    std::uint64_t 压缩大小 = 0;
    std::uint64_t 原始大小 = 0;
    std::uint64_t 局部头偏移 = 0;
};

class Zip归档 {
public:
    bool 打开(std::string_view 原始字节);
    bool 已打开() const noexcept { return m_已打开; }

    const std::vector<Zip条目>& 条目列表() const noexcept { return m_条目; }
    const Zip条目* 查找(std::string_view 名) const noexcept;
    bool 读取条目(std::string_view 名, std::string& 输出, std::size_t 上限, const 取消函数& 取消) const;
    bool 读取条目(const Zip条目& 条目, std::string& 输出, std::size_t 上限, const 取消函数& 取消) const;

private:
    std::string_view m_原始;
    std::vector<Zip条目> m_条目;
    bool m_已打开 = false;
};

// ZIP 条目名比较：Office 包内部名都是 ASCII，忽略大小写更宽容。
bool 条目名相等(std::string_view 左, std::string_view 右);

}  // namespace 迅捷搜::存储::文档抽取