// 存储/数据库内存.h
// 旧源：数据库:8446-8451（m_区块数组/m_槽数/m_空ID）、8658-8676（取有效行地址）、
//        8678-8710（_确保区块）、8711-8745（_预建区块）、9750-9781（添加ID）、10170-10175（删除行）
//
// 区块方案：ID → 块号(ID>>17) + 块内偏移(ID&0x1FFFF)，行地址 = 块基址 + 块内偏移 * 行宽。
// 行首 int32 = 文件名索引，-2 为空行哨兵（新块全 0 会被误判有效，故分配/删除都必须写哨兵）。
#pragma once

#include "字段表.h"
#include "区块表.h"
#include "../平台/平台.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string_view>
#include <vector>

namespace 迅捷搜::存储 {

#if defined(_MSC_VER)
#define XJS_FORCEINLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define XJS_FORCEINLINE inline __attribute__((always_inline))
#else
#define XJS_FORCEINLINE inline
#endif

// 空行哨兵：行首文件名索引 = -2（数据库:9773-9778）
inline constexpr std::int32_t 空行哨兵 = -2;
// 目录行文件类型 = 255
inline constexpr std::int32_t 文件类型_目录 = 255;

// 路径托管号（D-460）：API/路径来源行使用的不可变逻辑身份。高 16 位恒 0、低 48 位从 1
// 单调递增，分配后不复用；目录改名/移动不动编号，也不需要重算子树。USN/MFT 盘仍使用
// 真实 FILEID（高 16 位为序列号，通常非 0），两套编号空间互不重叠。
inline constexpr std::uint64_t 路径托管号上限 = 0x0000FFFFFFFFFFFFULL;
inline constexpr std::string_view 路径托管号下一个键 = "路径托管号下一个";

inline bool 是路径托管号(std::int64_t 编号) noexcept {
    return 编号 > 0 && (static_cast<std::uint64_t>(编号) >> 48) == 0;
}

// 行内字段读写：核心字段按规范宽度布局，读取按字段长度进行，不跨入下一字段。
XJS_FORCEINLINE std::int64_t 读有符号字段值(const std::uint8_t* 行, std::uint32_t 偏移,
                                            std::uint32_t 长度) noexcept {
    if (行 == nullptr || 长度 == 0) return 0;
    switch (长度) {
    case 1:
        return static_cast<std::int64_t>(static_cast<std::int8_t>(行[偏移]));
    case 2: {
        std::int16_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return 值;
    }
    case 3: {
        std::uint32_t 值 = static_cast<std::uint32_t>(行[偏移]) |
                           (static_cast<std::uint32_t>(行[偏移 + 1]) << 8) |
                           (static_cast<std::uint32_t>(行[偏移 + 2]) << 16);
        if ((值 & 0x00800000u) != 0) 值 |= 0xFF000000u;  // 24 位补符号（历史 3B 文件名索引的空行 -2）
        return static_cast<std::int32_t>(值);
    }
    case 4: {
        std::int32_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return 值;
    }
    case 5: {
        // D10：原版 数据库:8079-8095 =「零初始化 int64 再 内存复制 5 字节」→ 零扩展
        //（5 字节时间没有补符号；盘符根 -1 哨兵原版读回 2^40-1，与原版显示一致）。
        std::uint64_t 值 = 0;
        for (std::uint32_t i = 0; i < 5; ++i) 值 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
        return static_cast<std::int64_t>(值);
    }
    case 6: {
        // P0-7 / 原版 数据库:7426-7440：6 字节大小零扩展（同上，无补符号）
        std::uint64_t 值 = 0;
        for (std::uint32_t i = 0; i < 6; ++i) 值 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
        return static_cast<std::int64_t>(值);
    }
    case 8: {
        std::int64_t 值 = 0;
        std::memcpy(&值, 行 + 偏移, sizeof(值));
        return 值;
    }
    default: {
        const std::uint32_t 有效 = 长度 > 8 ? 8 : 长度;
        std::uint64_t 值 = 0;
        for (std::uint32_t i = 0; i < 有效; ++i) 值 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
        if (有效 < 8 && (值 & (1ULL << (有效 * 8 - 1))) != 0) {
            值 |= (~0ULL) << (有效 * 8);
        }
        return static_cast<std::int64_t>(值);
    }
    }
}

XJS_FORCEINLINE std::int64_t 读无符号字段值(const std::uint8_t* 行, std::uint32_t 偏移,
                                            std::uint32_t 长度) noexcept {
    if (行 == nullptr || 长度 == 0) return 0;
    const std::uint32_t 有效 = 长度 > 8 ? 8 : 长度;
    std::uint64_t 值 = 0;
    for (std::uint32_t i = 0; i < 有效; ++i) 值 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
    return static_cast<std::int64_t>(值);
}

XJS_FORCEINLINE void 写窄字段值(std::uint8_t* 行, std::uint32_t 偏移, std::uint32_t 长度,
                                std::int64_t 值) noexcept {
    if (行 == nullptr || 长度 == 0) return;
    const std::uint32_t 有效 = 长度 > 8 ? 8 : 长度;
    const std::uint64_t 位 = static_cast<std::uint64_t>(值);
    for (std::uint32_t i = 0; i < 有效; ++i) 行[偏移 + i] = static_cast<std::uint8_t>((位 >> (8 * i)) & 0xFFu);
}

// 数据库行内存（区块数组 + 槽数 + 空 ID 复用队列）
class 数据库内存 {
public:
    // 行区按 PAL 大页分配器（普通提交）整块申请；不再提供文件映射后备模式。
    数据库内存(const 字段表& 表);
    ~数据库内存();

    数据库内存(const 数据库内存&) = delete;
    数据库内存& operator=(const 数据库内存&) = delete;

    // 按总槽数一次性补齐全部区块（加载前调用）；成功后 槽数 = 总槽数
    // 写哨兵=false 供“整库逐行解码”的加载路径使用：调用方保证每行随后被完整写满/释放，
    // 省掉 470 万行 × 4B 的哨兵预写与整库页触碰（旧源 _预建区块 也不写哨兵）。
    bool 预建区块(std::size_t 总槽数, bool 写哨兵 = true);
    void 释放全部区块();

    std::size_t 槽数() const noexcept { return m_槽数; }
    std::size_t 记录数量() const noexcept { return m_槽数 - m_空ID.size(); }
    // 加载后重建空ID复用队列：库里的已删除行只有"空行哨兵"，队列本身不落盘。
    // 不重建 → 后续新增一律尾插，槽数永久膨胀（实测 528 万有效行被撑到 755 万槽）。
    void 重建空ID队列();
    // 实际区块容量（含整块尾块，诊断/基准用）。
    // 粗算常驻内存（区块容量 + 空ID队列 + 字段表副本），诊断用。
    std::size_t 内存占用字节() const noexcept;
    // 旧源 数据库:8199-8203 数据表占用口径：槽数×行宽 + 空ID队列×4；
    // 不含整块尾块的“剩余”部分。xjs_db_GetMemorySize 用此口径与原版对账。
    std::size_t 行数据占用字节() const noexcept {
        return m_槽数 * m_行宽 + m_空ID.size() * sizeof(std::int32_t);
    }
    std::size_t 空闲ID数() const noexcept { return m_空ID.size(); }
    std::uint32_t 行宽() const noexcept { return m_行宽; }
    std::size_t 区块数() const noexcept { return m_块.size(); }
    // 区块总容量（含整块尾块）：块数 × 区块行数 × 行宽。诊断"剩余"口径用（不受页归还影响）。
    std::size_t 区块容量字节() const noexcept {
        return m_块.size() * static_cast<std::size_t>(区块行数) * m_行宽;
    }

    // 空页归还（无损）：把"整页都是空行"的 4KB 页 MEM_DECOMMIT 还给系统。
    // 页内行仍在 ID 空间里（取行地址/取有效行地址返回空 → 一律按空行），
    // 分配/写字段落到该页时按需重新提交并重建页内哨兵；保存镜像按空行编码，字节不变。
    // 只能在"没有其他线程写库"的窗口调用（本实现只放在加载收口、持引擎写锁）。
    // 幂等：已归还页在扫描时按空行计，重复调用不会重复归还。
    struct 空页归还结果 {
        std::size_t 扫描页 = 0;
        std::size_t 归还页 = 0;
        std::size_t 归还字节 = 0;
        std::size_t 失败页 = 0;   // 系统拒绝（大页块等）：保持已提交
    };
    空页归还结果 归还全空页();
    std::size_t 已归还页数() const noexcept { return m_已归还页数; }
    std::size_t 已归还字节() const noexcept { return m_已归还页数 * 内存页字节; }
    std::size_t 每块页数() const noexcept { return m_每块页数; }
    std::size_t 页状态字节() const noexcept { return m_页状态.capacity() * sizeof(std::uint8_t); }

    // 0 = ID 越界 / 区块未分配 / 行所在页已归还
    // 热路径内联：搜索/同步每行都要过这层，跨 TU 函数调用会把直寻优势吃掉。
    XJS_FORCEINLINE std::uint8_t* 取行地址(std::int32_t ID) noexcept {
        if (static_cast<std::uint32_t>(ID) >= static_cast<std::uint32_t>(m_槽数)) {
            return nullptr;
        }
        const std::size_t 块号 = static_cast<std::size_t>(ID) >> 17;
        // 不变量：m_块.size() == ceil(m_槽数/块行数)，槽数内 ID 的块号必然存在。
        if (m_块[块号].数据 == nullptr) {
            return nullptr;
        }
        const std::size_t 偏移 = (static_cast<std::size_t>(ID) & 块内掩码) * m_行宽;
        // 已归还页里的行必然全是空行（归还条件见 归还全空页），直接按空行返回。
        // 零归还页（加载期/无空洞库）只多一次计数比较，不查页表 —— 整库解码路径不加成本。
        if (m_已归还页数 != 0 && 页已归还(块号, 偏移)) {
            return nullptr;
        }
        return m_块[块号].数据 + 偏移;
    }
    XJS_FORCEINLINE const std::uint8_t* 取行地址(std::int32_t ID) const noexcept {
        return const_cast<数据库内存*>(this)->取行地址(ID);
    }
    // 写路径专用：行所在页已归还时先重新提交（零填）并重建页内哨兵，再返回可写地址。
    // 读路径一律走 取行地址（已归还页按空行），避免"读一下就把页拉回来"。
    XJS_FORCEINLINE std::uint8_t* 取可写行地址(std::int32_t ID) noexcept {
        std::uint8_t* 行 = 取行地址(ID);
        if (行 != nullptr) {
            return 行;
        }
        if (static_cast<std::uint32_t>(ID) >= static_cast<std::uint32_t>(m_槽数) ||
            m_已归还页数 == 0) {
            return nullptr;  // 越界 / 无已归还页（也就没有可提交的页）/ 区块未分配
        }
        const std::size_t 块号 = static_cast<std::size_t>(ID) >> 17;
        if (m_块[块号].数据 == nullptr) {
            return nullptr;
        }
        const std::size_t 偏移 = (static_cast<std::size_t>(ID) & 块内掩码) * m_行宽;
        const std::size_t 页基 = 块号 * m_每块页数;
        const std::size_t 起页内 = 偏移 >> 12;
        if (!确保页提交(页基 + 起页内)) {
            return nullptr;
        }
        const std::size_t 末页内 = (偏移 + m_行宽 - 1) >> 12;
        if (末页内 != 起页内 && !确保页提交(页基 + 末页内)) {
            return nullptr;
        }
        return m_块[块号].数据 + 偏移;
    }
    // 0 = 越界 / 区块未分配 / 空行哨兵
    XJS_FORCEINLINE std::uint8_t* 取有效行地址(std::int32_t ID) noexcept {
        std::uint8_t* 行 = 取行地址(ID);
        if (行 == nullptr) return nullptr;
        // 文件名索引固定 4 字节，按字段长度读取并保留 -2 空行哨兵。
        const std::int64_t 文件名 = 读有符号字段值(行, m_文件名偏移, m_文件名长度);
        return 文件名 == 空行哨兵 ? nullptr : 行;
    }
    XJS_FORCEINLINE const std::uint8_t* 取有效行地址(std::int32_t ID) const noexcept {
        return const_cast<数据库内存*>(this)->取有效行地址(ID);
    }

    // 空闲队列优先复用（FIFO），否则尾插；两条路径都写空行哨兵；失败 -1
    std::int32_t 分配ID(bool 允许复用 = true);
    // 整行清零 + 写空行哨兵 + 压入空闲队列
    bool 释放ID(std::int32_t ID);

    // 路径托管号：每次返回一个新号（低 48 位单调递增，不复用）；48 位耗尽属于内部不变量破坏。
    std::int64_t 分配路径托管号() noexcept {
        if (m_下一个路径托管号 > 路径托管号上限) std::abort();
        return static_cast<std::int64_t>(m_下一个路径托管号++);
    }
    // 加载旧库（无持久化计数器）时观察已有编号，保证后续分配严格大于现存托管号。
    void 观察已有路径托管号(std::int64_t 编号) noexcept {
        if (!是路径托管号(编号)) return;
        const std::uint64_t 值 = static_cast<std::uint64_t>(编号);
        if (值 >= m_下一个路径托管号) {
            m_下一个路径托管号 = (值 >= 路径托管号上限) ? 路径托管号上限 + 1 : 值 + 1;
        }
    }
    void 设置路径托管号下一个(std::uint64_t 下一个) noexcept {
        m_下一个路径托管号 = 下一个 < 1 ? 1 : 下一个;
    }
    std::uint64_t 路径托管号下一个() const noexcept { return m_下一个路径托管号; }

    // 字段读写（按字段名；字段不存在返回 0 / 不写）
    std::int64_t 读字段(std::int32_t ID, std::string_view 名称) const noexcept;
    void 写字段(std::int32_t ID, std::string_view 名称, std::int64_t 值) noexcept;
    // 建库热路径：一次取字段描述（偏移/长度），后续逐行按描述直写，避免每次写字段做名称哈希。
    const 字段* 取字段项(std::string_view 名称) const noexcept;
    void 写字段(std::int32_t ID, const 字段* 项, std::int64_t 值) noexcept;

    XJS_FORCEINLINE std::int32_t 取文件名索引(std::int32_t ID) const noexcept {
        const std::uint8_t* 行 = 取行地址(ID);
        if (行 == nullptr) return 空行哨兵;
        return static_cast<std::int32_t>(读有符号字段值(行, m_文件名偏移, m_文件名长度));
    }
    // 整块顺序扫行热路径：调用方按块取基址 + 行宽自行定位，免掉每行一次 ID→块寻址；
    // 仅在 已归还页数()==0 时可直接读行字节（归还页已解除提交，不能解引用）。
    XJS_FORCEINLINE const std::uint8_t* 取区块基址(std::size_t 块号) const noexcept {
        return 块号 < m_块.size() ? m_块[块号].数据 : nullptr;
    }
    XJS_FORCEINLINE std::int32_t 取行文件名索引(const std::uint8_t* 行) const noexcept {
        return 行 == nullptr
                   ? 空行哨兵
                   : static_cast<std::int32_t>(读有符号字段值(行, m_文件名偏移, m_文件名长度));
    }
    // 整块行内存是否全部处于已提交状态（无已归还页）；整块直读前先判一次，
    // 含归还页的块必须逐行走 取有效行地址/取行地址，不能解引用未提交页。
    [[nodiscard]] bool 区块含归还页(std::size_t 块号) const noexcept {
        if (m_已归还页数 == 0) {
            return false;
        }
        if (m_每块页数 == 0) {
            return true;
        }
        const std::size_t 页基 = 块号 * m_每块页数;
        for (std::size_t 页内 = 0; 页内 < m_每块页数; ++页内) {
            const std::size_t 页 = 页基 + 页内;
            if (页 >= m_页状态.size() || m_页状态[页] != 0) {
                return true;
            }
        }
        return false;
    }
    XJS_FORCEINLINE void 置文件名索引(std::int32_t ID, std::int32_t 值) noexcept {
        std::uint8_t* 行 = 取可写行地址(ID);
        if (行 == nullptr) return;
        写窄字段值(行, m_文件名偏移, m_文件名长度, 值);
    }
    XJS_FORCEINLINE std::int32_t 取文件类型(std::int32_t ID) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return 0;
        return static_cast<std::int32_t>(行[m_文件类型偏移]);
    }
    // 热路径直读：调用方已拿到有效行（取有效行地址 非空）时直接读类型字节，
    // 免掉 取文件类型(ID) 内部的第二次行定位（空词类型筛选 620 万行每行省一次行寻址）。
    XJS_FORCEINLINE std::uint8_t 取行文件类型(const std::uint8_t* 行) const noexcept {
        return 行[m_文件类型偏移];
    }
    // 父索引固定 4B（字段表 校验核心字段 强制），4B 有符号直读，-1 根哨兵自然成立。
    XJS_FORCEINLINE std::int32_t 取父索引(std::int32_t ID) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return 0;
        return static_cast<std::int32_t>(读有符号字段值(行, m_父偏移, m_父长度));
    }
    // 有效性 + 字段一次读齐的导出热路径：导出层无法直接读私有偏移，借这两个方法
    // 把「无效 ID 哨兵」和「缓存偏移直读」合并成单次行寻址（原先 行有效 + 读字段(名)）。
    XJS_FORCEINLINE bool 取父索引有效(std::int32_t ID, std::int32_t &值) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return false;
        值 = static_cast<std::int32_t>(读有符号字段值(行, m_父偏移, m_父长度));
        return true;
    }
    // 目录树遍历热路径：一次取有效行地址，同时返回父索引与是否目录（原先三处访问
    // 各自取地址+查空行哨兵，2M 节点子树白做两遍相同的行定位与哨兵判定）。无效行返回 false。
    XJS_FORCEINLINE bool 取遍历行信息(std::int32_t ID, std::int32_t &父索引, bool &是目录) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return false;
        父索引 = static_cast<std::int32_t>(读有符号字段值(行, m_父偏移, m_父长度));
        是目录 = (static_cast<std::int32_t>(行[m_文件类型偏移]) == 文件类型_目录);
        return true;
    }
    // 默认序批量取键热路径：一次行定位取齐 目录位 / 文件名槽 / 评分（原先 3 次行定位）。
    // 行无效返回 false；未建评分字段时评分为 0（与 取文件评分 口径一致）。
    XJS_FORCEINLINE bool 取默认序行信息(std::int32_t ID, bool &是目录, std::int32_t &文件名槽,
                                           std::int32_t &评分) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return false;
        是目录 = (static_cast<std::int32_t>(行[m_文件类型偏移]) == 文件类型_目录);
        文件名槽 = static_cast<std::int32_t>(读有符号字段值(行, m_文件名偏移, m_文件名长度));
        评分 = m_有文件评分
                   ? static_cast<std::int32_t>(读有符号字段值(行, m_文件评分偏移, m_文件评分长度))
                   : 0;
        return true;
    }
    XJS_FORCEINLINE std::int64_t 取文件编号(std::int32_t ID) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return 0;
        return 读无符号字段值(行, m_编号偏移, m_编号长度);
    }
    // 核心字段按构造期缓存偏移直读（旧源 行内偏移读取；避免热路径按字段名查表）。
    // 字段未建时返回 0。
    [[nodiscard]] bool 有文件评分字段() const noexcept { return m_有文件评分; }
    [[nodiscard]] bool 有文件大小字段() const noexcept { return m_有文件大小; }
    XJS_FORCEINLINE std::int64_t 取文件评分(std::int32_t ID) const noexcept {
        if (!m_有文件评分) return 0;
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return 0;
        return 读有符号字段值(行, m_文件评分偏移, m_文件评分长度);
    }
    XJS_FORCEINLINE void 置文件评分(std::int32_t ID, std::int64_t 值) noexcept {
        if (!m_有文件评分) return;
        std::uint8_t* 行 = 取可写行地址(ID);
        if (行 == nullptr) return;
        写窄字段值(行, m_文件评分偏移, m_文件评分长度, 值);
    }
    std::int64_t 取文件大小(std::int32_t ID) const noexcept;
    XJS_FORCEINLINE bool 取文件大小有效(std::int32_t ID, std::int64_t &值) const noexcept {
        const std::uint8_t* 行 = 取有效行地址(ID);
        if (行 == nullptr) return false;
        值 = m_有文件大小 ? 读有符号字段值(行, m_文件大小偏移, m_文件大小长度) : 0;
        return true;
    }
    void 置文件大小(std::int32_t ID, std::int64_t 值) noexcept;
    std::int64_t 取修改时间(std::int32_t ID) const noexcept;
    std::int64_t 取创建时间(std::int32_t ID) const noexcept;
    std::int64_t 取访问时间(std::int32_t ID) const noexcept;
    std::int64_t 取文件属性(std::int32_t ID) const noexcept;
    bool 是否目录(std::int32_t ID) const noexcept;

private:
    bool 确保区块(std::int32_t ID);

    // 页状态判读：行 [偏移, 偏移+行宽) 只要碰到任何已归还页，就按空行处理。
    // 归还条件保证"碰到已归还页的行必然是全空行"（跨页活行会把两页都算成有活行）。
    XJS_FORCEINLINE bool 页已归还(std::size_t 块号, std::size_t 偏移) const noexcept {
        const std::size_t 页基 = 块号 * m_每块页数;
        const std::size_t 起页内 = 偏移 >> 12;
        if (m_页状态[页基 + 起页内] != 0) {
            return true;
        }
        const std::size_t 末页内 = (偏移 + m_行宽 - 1) >> 12;
        return 末页内 != 起页内 && m_页状态[页基 + 末页内] != 0;
    }
    // 把已归还页重新提交（零填页）并为"行首落在该页"的空行重建哨兵。
    bool 确保页提交(std::size_t 页号);
    void 补页内哨兵(std::size_t 块号, std::size_t 页内);

    // 值拷贝：按名读写走这里（冷路径）；热路径一律用构造期缓存的 m_*偏移。
    // 曾是引用 —— 传临时表即悬垂，写字段/读字段静默失效（本轮测试抓到，D-089）。
    字段表 m_表;
    std::uint32_t m_行宽 = 0;
    std::uint32_t m_文件名偏移 = 0;
    std::uint32_t m_文件类型偏移 = 0;
    std::uint32_t m_父偏移 = 0;
    std::uint32_t m_编号偏移 = 0;
    std::uint32_t m_文件名长度 = 4;
    std::uint32_t m_父长度 = 4;
    std::uint32_t m_编号长度 = 8;
    std::uint32_t m_文件评分长度 = 2;
    std::uint32_t m_文件大小长度 = 6;
    // 可选核心字段：存在标志避免字段缺失时误读偏移 0（文件名索引）。
    bool m_有文件评分 = false;
    bool m_有文件大小 = false;
    bool m_有修改时间 = false;
    bool m_有创建时间 = false;
    bool m_有访问时间 = false;
    bool m_有文件属性 = false;
    std::uint32_t m_文件评分偏移 = 0;
    std::uint32_t m_文件大小偏移 = 0;
    std::uint32_t m_修改时间偏移 = 0;
    std::uint32_t m_创建时间偏移 = 0;
    std::uint32_t m_访问时间偏移 = 0;
    std::uint32_t m_修改时间长度 = 5;
    std::uint32_t m_创建时间长度 = 5;
    std::uint32_t m_访问时间长度 = 5;
    std::uint32_t m_文件属性偏移 = 0;
    std::size_t m_槽数 = 0;
    // 每块 = 区块行数 × 行宽，按 PAL 内存分配器整块申请（旧源 数据库:8688-8696
    // `_确保区块` + `内存大页_申请内存(..., 假)`；8700 明确“不能升级大页，不然会有太多额外内存浪费”）；
    // 块内仍是连续定长行，没有逐行指针/内存池。
    struct 行区块 {
        std::uint8_t* 数据 = nullptr;
    };
    std::unique_ptr<迅捷搜::平台::大页分配器> m_分配器;
    std::vector<行区块> m_块;
    std::deque<std::int32_t> m_空ID;

    // B 空页归还：1 字节/页（0=已提交，1=已归还）。
    // 页数 = 块数 × 32×行宽；5,334,992 槽 / 30B 行 = 39,360 页 ≈ 38KB，
    // 相对回收的 14.87MB 可忽略；比 1 bit/页 省不下多少却要多做移位掩码，按 1B 取简单。
    std::size_t m_每块页数 = 0;
    std::vector<std::uint8_t> m_页状态;
    std::size_t m_已归还页数 = 0;
    // 路径托管号分配游标：只随库存续，不随释放全部区块回退；加载/保存时经附加数据持久化。
    std::uint64_t m_下一个路径托管号 = 1;
};

}  // namespace 迅捷搜::存储
