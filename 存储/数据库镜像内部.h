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
// 调用方必须先过 预检掩码流（不分配按槽数规模的东西），这里会按 总槽数 预留两个向量。
bool 解析掩码流(const std::uint8_t* 数据, std::size_t 长度, std::size_t 总槽数,
                std::vector<std::uint8_t>& 行掩码, std::vector<std::uint8_t>& 行空,
                std::string* 原因);

// 掩码流预检：不分配任何按槽数规模的内存，只走一遍 RLE 块，确认掩码流恰好描述
// 总槽数 个槽，并顺带数出非空行数（空行载荷 0 字节，非空行每行至少 1 字节）。
// 加载端「先校验再分配」的入口：坏库/伪造库在这一步就被拒，不会先去建行区。
bool 预检掩码流(const std::uint8_t* 数据, std::size_t 长度, std::size_t 总槽数,
                std::size_t* 非空行数, std::string* 原因);

// 库头总槽数的硬上界：只保留与格式真正相关、且对稀疏库同样成立的两条
// （32 位 ID 上限、行区起点不越过文件尾）。槽数与文件字节之间没有可用的上界关系：
// 空行载荷 0 字节、掩码流按 RLE 压缩，删除大量行后的合法稀疏库 槽数 可以远大于
// 剩余字节——拿两者比大小会把好库误判成损坏。槽数是否可信由 预检掩码流 判定。
bool 校验总槽数(std::uint32_t 总槽数, std::size_t 行区起点, std::size_t 文件字节,
                std::string* 原因);

// 行区之后的尾段：[7] 默认查询 → [8] 索引三段 → [9] 别名。
// 整段加载与流式加载共用，保证两条路径的损坏兜底/别名校验语义完全一致。
加载状态 加载尾段(std::span<const std::uint8_t> 字节, 数据库镜像& 镜像, 数据库内存* 直接库,
                   std::uint32_t 总槽数, std::string* 原因);

}  // namespace 迅捷搜::存储::数据库镜像内部
