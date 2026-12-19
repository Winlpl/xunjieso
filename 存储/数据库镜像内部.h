// 存储/数据库镜像内部.h
// 数据库镜像加载的跨 TU 内部契约：掩码流、总槽数校验、行区之后的尾段加载。
#pragma once

#include "数据库镜像.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace 迅捷搜::存储::数据库镜像内部 {

inline constexpr std::uint8_t 空行掩码 = 0x80;
inline constexpr std::uint32_t 段魔数XJPX = 1481656920;  // 'XJPX' 目录编号索引
inline constexpr std::uint32_t 段魔数XJSL = 1280526936;  // 'XJSL' 父目录子链
inline constexpr std::uint32_t 段魔数XJGR = 1514621856;  // 0x5A474BA0 根 ID 表
inline constexpr std::uint32_t 段魔数XJSF = 0x46534A58u;  // 'XJSF' 自定义字段段（必选末段）

// 解出恰好 总槽数 个掩码；任何块越界、尾随垃圾或非法掩码都返回假。
bool 解析掩码流(const std::uint8_t* 数据, std::size_t 长度, std::size_t 总槽数,
                std::vector<std::uint8_t>& 行掩码, std::vector<std::uint8_t>& 行空,
                std::string* 原因);

// 坏库/伪造库的硬上界：总槽数不得超过行区可用字节与 32 位 ID 上限。
bool 校验总槽数(std::uint32_t 总槽数, std::size_t 行区起点, std::size_t 文件字节,
                std::string* 原因);

// 行区之后的尾段：[7] 默认查询 → [8] 索引三段 → [9] 别名。
// 整段加载与流式加载共用，保证两条路径的损坏兜底/别名校验语义完全一致。
加载状态 加载尾段(std::span<const std::uint8_t> 字节, 数据库镜像& 镜像, 数据库内存* 直接库,
                   std::uint32_t 总槽数, std::string* 原因);

}  // namespace 迅捷搜::存储::数据库镜像内部
