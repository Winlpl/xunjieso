// 工具/字节序.h
// 存储/索引落盘共用的显式小端读写。
//
// 背景：名字池、别名表、数据库镜像、父目录子链、根ID表、目录编号索引各自复制过一套
// 追加/读取小端的循环（字节序一改就要改六处）。这里收成唯一实现：全部 inline，
// 不会多一次函数调用、不会多一次分配，性能和内存与原来的文件内静态函数一致。
//
// 命名保留两套（都是同一实现）：
//   描述名：追加小端 / 读小端 / 追加小端8 / 读小端8 / 读小端4有符号
//   短名：  追加4 / 读4 / 追加8 / 读8 / 读4有符号（历史上按字节数命名，调用点最多）
// 新代码优先用描述名；短名只为不改动已稳定的落盘代码。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace 迅捷搜::工具::字节序 {

// 追加低 `字节数` 位（1..4）的小端表示。
inline void 追加小端(std::vector<std::uint8_t>& 输出, std::uint32_t 值, std::size_t 字节数) {
    for (std::size_t i = 0; i < 字节数; ++i) {
        输出.push_back(static_cast<std::uint8_t>((值 >> (8 * i)) & 0xFFu));
    }
}

// 读取 `字节数`（1..4）的小端无符号整数。
inline std::uint32_t 读小端(const std::uint8_t* 数据, std::size_t 字节数) {
    std::uint32_t 值 = 0;
    for (std::size_t i = 0; i < 字节数; ++i) {
        值 |= static_cast<std::uint32_t>(数据[i]) << (8 * i);
    }
    return 值;
}

// 追加/读取 8 字节小端无符号整数。
inline void 追加小端8(std::vector<std::uint8_t>& 输出, std::uint64_t 值) {
    for (std::size_t i = 0; i < 8; ++i) {
        输出.push_back(static_cast<std::uint8_t>((值 >> (8 * i)) & 0xFFu));
    }
}

inline std::uint64_t 读小端8(const std::uint8_t* 数据) {
    std::uint64_t 值 = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        值 |= static_cast<std::uint64_t>(数据[i]) << (8 * i);
    }
    return 值;
}

inline std::int32_t 读小端4有符号(const std::uint8_t* 数据) {
    return static_cast<std::int32_t>(读小端(数据, 4));
}

// ---- 历史短名（同一实现；落盘代码沿用）----
inline void 追加4(std::vector<std::uint8_t>& 输出, std::uint32_t 值) {
    追加小端(输出, 值, 4);
}
inline void 追加8(std::vector<std::uint8_t>& 输出, std::uint64_t 值) {
    追加小端8(输出, 值);
}
inline std::uint32_t 读4(const std::uint8_t* 数据) { return 读小端(数据, 4); }
inline std::uint64_t 读8(const std::uint8_t* 数据) { return 读小端8(数据); }
inline std::int32_t 读4有符号(const std::uint8_t* 数据) { return 读小端4有符号(数据); }

}  // namespace 迅捷搜::工具::字节序
