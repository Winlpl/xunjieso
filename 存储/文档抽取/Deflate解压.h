// 存储/文档抽取/Deflate解压.h
// 裸 deflate（RFC 1951）只读解压，无第三方依赖、无平台差异。
#pragma once

#include <cstddef>
#include <functional>
#include <string>

#include "UTF转换.h"

namespace 迅捷搜::存储::文档抽取 {

enum class 解压结果 {
    成功,
    流损坏,
    超出上限,
    已取消,
};

// 解压 数据[0..长度) 到 输出（应预先清空），最多输出 输出上限 字节；每 16384 个符号检查一次取消。
解压结果 解压裸Deflate(const unsigned char* 数据, std::size_t 长度, std::string& 输出, std::size_t 输出上限,
                        const 取消函数& 取消);

}  // namespace 迅捷搜::存储::文档抽取