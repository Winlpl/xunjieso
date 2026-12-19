// 同步/USN记录.h
// 旧源：MFT:7（USN信息类 = USN_RECORD*）、文件同步/同步队列:194-205（添加USN队列事件）
//
// 只做「USN 记录字节 → 结构化字段」的跨平台解析：不依赖 winioctl，
// V2（8 字节文件引用号，头 60 字节）与 V3（16 字节引用号，头 76 字节）都支持；
// V3 的 128 位引用号取低 64 位（与索引层「文件编号」口径一致：低 48 位为记录号）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "同步类型.h"

namespace 迅捷搜::同步 {

// 旧源 USN 原因位（winioctl.h 权威值，与 Windows SDK 10.0.26100 winioctl.h:12103-12126、
// 微软文档 USN_RECORD_V2 逐位核对；旧源 USN变化原因 常量即 @USN_REASON_* 原样引用）
// DOM-1：0x4000 及以上整段曾按「位序错位一格」排版（压缩变更误持 BASIC_INFO 的 0x8000、
// 真硬链接 0x10000 落进修改掩码、真压缩 0x20000 误当硬链接等），且加密 0x40000 缺失——
// 现已按权威表对齐。
namespace USN原因 {
inline constexpr std::uint32_t 数据覆盖 = 0x00000001;        // DATA_OVERWRITE
inline constexpr std::uint32_t 数据扩展 = 0x00000002;        // DATA_EXTEND
inline constexpr std::uint32_t 数据截断 = 0x00000004;        // DATA_TRUNCATION
inline constexpr std::uint32_t 命名数据覆盖 = 0x00000010;    // NAMED_DATA_OVERWRITE
inline constexpr std::uint32_t 命名数据扩展 = 0x00000020;    // NAMED_DATA_EXTEND
inline constexpr std::uint32_t 命名数据截断 = 0x00000040;    // NAMED_DATA_TRUNCATION
inline constexpr std::uint32_t 文件创建 = 0x00000100;        // FILE_CREATE
inline constexpr std::uint32_t 文件删除 = 0x00000200;        // FILE_DELETE
inline constexpr std::uint32_t 扩展属性变更 = 0x00000400;    // EA_CHANGE
inline constexpr std::uint32_t 安全变更 = 0x00000800;        // SECURITY_CHANGE
inline constexpr std::uint32_t 重命名旧名 = 0x00001000;      // RENAME_OLD_NAME
inline constexpr std::uint32_t 重命名新名 = 0x00002000;      // RENAME_NEW_NAME
inline constexpr std::uint32_t 索引属性变更 = 0x00004000;    // INDEXABLE_CHANGE
inline constexpr std::uint32_t 基本信息技术变更 = 0x00008000;  // BASIC_INFO_CHANGE
inline constexpr std::uint32_t 硬链接变更 = 0x00010000;      // HARD_LINK_CHANGE
inline constexpr std::uint32_t 压缩变更 = 0x00020000;        // COMPRESSION_CHANGE
inline constexpr std::uint32_t 加密状态变更 = 0x00040000;    // ENCRYPTION_CHANGE
inline constexpr std::uint32_t 对象ID变更 = 0x00080000;      // OBJECT_ID_CHANGE
inline constexpr std::uint32_t 重解析点变更 = 0x00100000;    // REPARSE_POINT_CHANGE
inline constexpr std::uint32_t 流变更 = 0x00200000;          // STREAM_CHANGE
inline constexpr std::uint32_t 关闭 = 0x80000000;            // CLOSE
}  // namespace USN原因

struct USN记录 {
    std::int64_t USN编号 = 0;
    std::int64_t 文件编号 = 0;
    std::int64_t 父目录编号 = 0;
    std::uint32_t 原因 = 0;
    std::int64_t 时间戳 = 0;   // 100ns，1601 起
    std::uint32_t 文件属性 = 0;
    std::uint16_t 主版本 = 0;
    std::uint32_t 安全ID = 0;
    std::uint32_t 来源信息 = 0;
    std::string 文件名;        // UTF-8
};

// 旧源 添加USN队列事件 的映射顺序：重命名新名 > 创建 > 删除 > 旧名 > 修改。
// 「修改」掩码与原版 是否为修改内容||是否为修改属性 同口径（USN:416-441）：
// 覆盖/扩展/截断数据 + 基本信息；EA/安全/索引属性/压缩/加密/对象ID/重解析/命名流
// 在原版 触发事件 里不产生任何事件（仅推进 USN），这里同样返回未知。
inline 文件变化类型 原因转变化类型(std::uint32_t 原因) noexcept {
    if ((原因 & USN原因::重命名新名) != 0) {
        return 文件变化类型::重命名;
    }
    if ((原因 & USN原因::文件创建) != 0) {
        return 文件变化类型::新建;
    }
    if ((原因 & USN原因::文件删除) != 0) {
        return 文件变化类型::删除;
    }
    if ((原因 & USN原因::重命名旧名) != 0) {
        return 文件变化类型::重命名;
    }
    if ((原因 & (USN原因::数据覆盖 | USN原因::数据扩展 | USN原因::数据截断 |
                 USN原因::基本信息技术变更)) != 0) {
        return 文件变化类型::修改;
    }
    return 文件变化类型::未知;
}

namespace 细节 {
inline std::uint16_t 读16(const std::uint8_t* 数据) noexcept {
    return static_cast<std::uint16_t>(数据[0]) | static_cast<std::uint16_t>(数据[1] << 8);
}
inline std::uint32_t 读32(const std::uint8_t* 数据) noexcept {
    return static_cast<std::uint32_t>(数据[0]) | (static_cast<std::uint32_t>(数据[1]) << 8) |
           (static_cast<std::uint32_t>(数据[2]) << 16) | (static_cast<std::uint32_t>(数据[3]) << 24);
}
inline std::uint64_t 读64(const std::uint8_t* 数据) noexcept {
    return static_cast<std::uint64_t>(读32(数据)) | (static_cast<std::uint64_t>(读32(数据 + 4)) << 32);
}

// UTF-16LE → UTF-8（BMP + 代理对），USN 文件名只在记录尾部一段，不涉及编码转换器。
// 原地追加到调用方的缓冲（调用前已 clear）：journal 回放/实时读数逐条复用同一个
// USN记录 时，名字容量跨记录复用，正常名字不再逐条分配；旧实现每条 reserve(3×码元)
// + 返回临时串 + 赋值再拷一次（三条记录三次堆操作）。
inline void 宽串转UTF8追加(const std::uint8_t* 数据, std::size_t 字节数, std::string& 输出) {
    const std::size_t 码元数 = 字节数 / 2;
    // 按码元数预留（ASCII 恰好精确；CJK 后续最多再长 1.5 倍一次，容量随即跨记录保留）。
    // 不能退回“3 倍码元数”的旧口径：ASCII 名会白占 3 倍容量，队列名字池是常驻内存。
    if (输出.capacity() < 码元数) {
        输出.reserve(码元数);
    }
    for (std::size_t 位置 = 0; 位置 + 1 < 字节数; 位置 += 2) {
        std::uint32_t 码元 = 读16(数据 + 位置);
        if (码元 >= 0xD800 && 码元 <= 0xDBFF && 位置 + 3 < 字节数) {
            const std::uint32_t 低 = 读16(数据 + 位置 + 2);
            if (低 >= 0xDC00 && 低 <= 0xDFFF) {
                码元 = 0x10000 + ((码元 - 0xD800) << 10) + (低 - 0xDC00);
                位置 += 2;
            }
        }
        if (码元 < 0x80) {
            输出.push_back(static_cast<char>(码元));
        } else if (码元 < 0x800) {
            输出.push_back(static_cast<char>(0xC0 | (码元 >> 6)));
            输出.push_back(static_cast<char>(0x80 | (码元 & 0x3F)));
        } else if (码元 < 0x10000) {
            输出.push_back(static_cast<char>(0xE0 | (码元 >> 12)));
            输出.push_back(static_cast<char>(0x80 | ((码元 >> 6) & 0x3F)));
            输出.push_back(static_cast<char>(0x80 | (码元 & 0x3F)));
        } else {
            输出.push_back(static_cast<char>(0xF0 | (码元 >> 18)));
            输出.push_back(static_cast<char>(0x80 | ((码元 >> 12) & 0x3F)));
            输出.push_back(static_cast<char>(0x80 | ((码元 >> 6) & 0x3F)));
            输出.push_back(static_cast<char>(0x80 | (码元 & 0x3F)));
        }
    }
}

}  // namespace 细节

// 解析单条 USN 记录；成功时 消耗 = 记录长度，失败时不改 消耗
inline bool 解析USN记录(const std::uint8_t* 数据, std::size_t 剩余, USN记录& 输出, std::size_t& 消耗) {
    if (数据 == nullptr || 剩余 < 8) {
        return false;
    }
    const std::uint32_t 记录长 = 细节::读32(数据);
    const std::uint16_t 主版本 = 细节::读16(数据 + 4);
    const std::size_t 头长 = (主版本 >= 3) ? 76 : 60;
    if (记录长 < 头长 || 记录长 > 剩余) {
        return false;
    }
    const std::uint16_t 名字长 = 细节::读16(数据 + (主版本 >= 3 ? 72 : 56));
    const std::uint16_t 名字偏移 = 细节::读16(数据 + (主版本 >= 3 ? 74 : 58));
    if (static_cast<std::size_t>(名字偏移) + 名字长 > 记录长) {
        return false;
    }

    输出.主版本 = 主版本;
    // V3 结构（winioctl.h）：0 长/4 主/6 次/8 引用号/24 父/40 USN/48 时间戳/
    // 56 原因/60 来源/64 安全ID/68 属性/72 名长/74 名偏移。旧实现把 USN 读在 32 是错的。
    输出.USN编号 = static_cast<std::int64_t>(细节::读64(数据 + (主版本 >= 3 ? 40 : 24)));
    输出.文件编号 = static_cast<std::int64_t>(细节::读64(数据 + 8));  // V2/V3 均取低 64 位
    输出.父目录编号 = static_cast<std::int64_t>(细节::读64(数据 + (主版本 >= 3 ? 24 : 16)));
    输出.原因 = 细节::读32(数据 + (主版本 >= 3 ? 56 : 40));
    输出.时间戳 = static_cast<std::int64_t>(细节::读64(数据 + (主版本 >= 3 ? 48 : 32)));
    输出.安全ID = 细节::读32(数据 + (主版本 >= 3 ? 64 : 48));
    输出.来源信息 = 细节::读32(数据 + (主版本 >= 3 ? 60 : 44));
    输出.文件属性 = 细节::读32(数据 + (主版本 >= 3 ? 68 : 52));
    // 只在解析成功后动名字缓冲（失败时保持调用方原值；容量跨记录复用）
    输出.文件名.clear();
    细节::宽串转UTF8追加(数据 + 名字偏移, 名字长, 输出.文件名);
    消耗 = 记录长;
    return true;
}

// USN 记录 → 队列事件（旧源 添加USN队列事件 的字段映射）。
// 记录保持 const 语义、名字按拷贝进事件：调用方可以安全地重复使用同一记录对象
// （同文件多次压入的合并判定依赖记录内容不变）。名字的一次拷贝不可避免，但解析端
// 已原地复用缓冲（本条的名字不再付一次临时串分配），净省一条分配/记录。
inline 同步事件 转同步事件(const USN记录& 记录, std::string_view 盘符, 文件变化类型 类型) {
    同步事件 事件;
    事件.监听类型 = 分区监听类型::USN;
    事件.变化类型 = 类型;
    事件.文件属性 = static_cast<std::int32_t>(记录.文件属性);
    事件.当前盘符.assign(盘符);
    事件.文件编号 = 记录.文件编号;
    事件.父目录编号 = 记录.父目录编号;
    事件.文件名 = 记录.文件名;
    // DOM-11：变化时间保持 100ns 全精度（1601 起）。原版 取变化时间 = FILETIME→本地
    // OLE 日期（小数，USN:243-249），亚秒参与 同步队列 弹出去抖窗口比较
    // （同步队列:529-545 取时间间隔毫秒口径）；整秒截断会让 100ms 去抖窗口失真。
    // 需要整秒的地方（落库时间兜底等）由使用方 /10000000 换算。
    事件.变化时间 = 记录.时间戳;  // 100ns（1601 起）
    return 事件;
}

}  // namespace 迅捷搜::同步
