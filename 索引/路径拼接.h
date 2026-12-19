// 索引/路径拼接.h
// 旧源：数据库（数据库_拷贝完整路径 / 数据库_取文件路径）；枚举文件:1201（刷新评分消费完整路径）
//
// 沿父索引回溯拼 UTF-8 完整路径（根行名即盘符 "C:"，其后以 '\' 连接）。
// 只读：不改数据库、不挂链、不依赖索引集合。
#pragma once

#include "../存储/数据库内存.h"
#include "../存储/名字池.h"

#include <cstdint>
#include <cstddef>
#include <string>

namespace 迅捷搜::索引 {

// 已有输出尾部是否已经是本平台路径分隔符。POSIX 下 '\' 是合法文件名字符，
// 目录名以它结尾时仍必须补 '/'；只有 Windows 才把 '/' 和 '\' 都算分隔符。
bool 尾部是路径分隔符(const char* 输出, std::size_t 长度);

// 成功 true；ID 无效 / 父链断在 -2 / 成环（步数 > 32768）返回 false
bool 取完整路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
               std::string& 输出);

// 零拷贝直写：把完整路径直接写入调用方缓冲（旧源 API:2874-2879 写入线程槽0）。
// 容量不足 / 空名 / 断链 / 成环返回 false，且不写越界；成功时 长度 为不含结尾 '\0' 的字节数。
bool 写完整路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
               char* 输出, std::size_t 容量, std::size_t& 长度, bool 允许根自指);

// 零拷贝直写父目录路径（旧源 API:2824-2828 拷贝目录，跳过目标行自身名）。
// 根行无父 → 成功且 长度 = 0；容量不足/断链/成环返回 false。
bool 写父目录路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
                 char* 输出, std::size_t 容量, std::size_t& 长度);

// 只取末段文件名；失败语义同上
bool 取文件名(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
             std::string& 输出);

}  // namespace 迅捷搜::索引
