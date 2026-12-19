// 索引/MFT记录.h
// 旧源：MFT（MFT记录信息类，外部模块，仓库内只有使用方）、枚举文件:260-445（MFT遍历回调消费的字段）
//
// 本模块只承载「一条 $MFT 记录解析后的内存结构」与解析算法，不碰卷/句柄/平台 API：
//   - 时间一律保留原始 FILETIME（1601 起 100ns），转数据库口径由驱动层负责（工具/时间戳.h）
//   - 文件名一律转为 UTF-8（旧 MFT文件名到UTF8，枚举文件:558-571）
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace 迅捷搜::索引 {

// 一条 $FILE_NAME 属性（一条记录可有多个：Win32 长名 / DOS 8.3 短名 / 硬链接名）
struct MFT文件名项 {
    std::int64_t 父目录编号 = 0;  // 父目录完整 FILEID（高 16 位序列号 + 低 48 位记录号）
    std::int64_t 创建时间 = 0;    // FILETIME
    std::int64_t 修改时间 = 0;
    std::int64_t 访问时间 = 0;
    std::int32_t 文件属性 = 0;
    std::int8_t 命名空间 = 0;     // 0=POSIX 1=Win32 2=DOS 3=Win32&DOS
    std::string 文件名;           // UTF-8
};

// 匿名 $DATA 的一个运行段（非驻留）
struct MFT数据段 {
    std::int64_t 起始簇 = 0;  // LCN
    std::int64_t 簇数 = 0;
};

// 一条 MFT 记录（旧 MFT记录信息类）
struct MFT记录 {
    std::uint16_t flags = 0;       // 记录头 flags：bit0 使用中，bit1 目录
    bool 有效 = false;
    bool 目录 = false;
    bool 扩展记录 = false;         // 基记录引用 != 0（硬链接的额外文件名记录）
    bool 标准信息存在 = false;
    bool 大小已知 = false;          // 匿名 $DATA 是否存在（0 字节与「大小未知」必须区分）
    std::int64_t 文件编号 = 0;      // 完整 FILEID：高 16 位序列号 + 低 48 位 MFT 记录号
    std::int64_t 源文件编号 = 0;    // 基记录完整 FILEID（扩展记录用；普通记录为 0）
    std::int64_t 标准创建时间 = 0;
    std::int64_t 标准修改时间 = 0;
    std::int64_t 标准访问时间 = 0;
    std::int32_t 标准文件属性 = 0;
    std::int64_t 文件大小 = 0;      // 匿名 $DATA 真实大小
    std::vector<MFT数据段> 数据段;   // 匿名 $DATA 运行表（$MFT 自身定位用）
    std::vector<MFT文件名项> 属性;
};

// 命名空间取舍（旧源 MFT:272-313 / 枚举文件 的 $FILE_NAME 口径）：
// DOS 8.3 短名（namespace=2）只是同一文件的兼容别名，原版无条件丢弃；即使记录
// 只有短名也不单独建行，否则 C 盘会多出约 1.4 万条别名行（行数口径与用户原版不符）。
inline bool 文件名项需要入库(std::int8_t 命名空间, bool /*有非DOS名*/) noexcept {
    return 命名空间 != 2;
}

// 解析单条 MFT 记录（含 USA fixup 还原）；签名/长度/fixup 校验失败返回 false
bool 解析MFT记录(const std::uint8_t* 数据, std::size_t 长度, MFT记录& 输出);

// UTF-16LE → UTF-8（代理对完整处理；不依赖 PAL，供解析器内部与测试使用）
bool UTF16LE转UTF8(const std::uint8_t* 数据, std::size_t 字节数, std::string& 输出);

}  // namespace 迅捷搜::索引
