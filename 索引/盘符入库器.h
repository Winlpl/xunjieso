// 索引/盘符入库器.h
// 旧源：枚举文件:68-608（盘符枚举器：开始盘符/添加遍历文件）、610-812（遍历完成后处理）
//
// 流程：
//   开始盘符 → 写盘符根部行（文件名 "X:"、父 -1、目录、大小 0、评分 32767、属性 0x10；NTFS 根编号 (5<<48)|5，无 MFT 根（根用路径托管号=true）领路径托管号）
//   添加项   → 文件名池查重复用 → 非目录同父同名查重 → 行插入（父 -2 待定）→ 父编号登记 → 映射表维护
//   完成盘符 → 阶段1 父编号回填（找不到父 = 断层）→ 阶段2 上溯揪级联孤儿/累加目录大小 → 阶段3 集中删除孤儿
//   回滚盘符 → 删除 [盘符ID, 槽数) 全部行（枚举失败/用户中止）
#pragma once

#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "索引集合.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::索引 {

// 仅 NTFS/MFT 根行固定使用的完整 FILEID：序列号 5 << 48 | 根目录记录号 5
// = 0x0005000000000005 = 1407374883553285。无 MFT 遍历（U盘/POSIX/路径来源）禁止写入此值，
// 否则有被误判为 NTFS 磁盘的潜在风险（D-461/D-462/D-463）。
inline constexpr std::int64_t 盘符根文件编号 = (std::int64_t{5} << 48) | 5;
static_assert(存储::路径托管号上限 < static_cast<std::uint64_t>(盘符根文件编号),
              "路径托管号空间不得触及 NTFS 根文件编号");

// 一条枚举结果（MFT 回调 / 目录遍历归一化后的最小集）
struct 枚举项 {
    std::int64_t 文件编号 = 0;
    // 扩展记录归并到基记录号；普通记录与文件编号相同，0 表示未提供。
    std::int64_t 归并编号 = 0;
    std::int64_t 父目录编号 = 0;
    std::string 文件名;         // UTF-8，空名跳过
    bool 目录 = false;
    std::int64_t 文件大小 = 0;
    std::int64_t 创建时间 = 0;  // 数据库时间口径（OLE 时间）
    std::int64_t 修改时间 = 0;
    std::int64_t 访问时间 = 0;
    std::int32_t 文件属性 = 0;
    std::int16_t 评分 = 0;      // 枚举期一律 0，后处理 刷新评分 统一算
    std::int32_t 文件类型 = 1;  // 非目录的文件类型（目录固定 255）
    bool 硬链接 = false;        // 扩展记录：编号取主记录，大小/时间从主记录读回
};

class 盘符入库器 {
public:
    盘符入库器(存储::数据库内存& 内存, 存储::名字池& 名字, 索引::索引集合& 索引);

    // 写盘符根部行，返回其 ID；失败 -1。
    // 根用路径托管号=false：NTFS 根行固定 (5<<48)|5（供 MFT 父引用回填命中）；
    // true：无 MFT 介质（U盘/POSIX/非 NTFS 卷）根行也领路径托管号，不冒用 NTFS 根 FILEID。
    // 不设默认值：调用方必须显式声明根编号来源，避免新增无 MFT 枚举器漏传导致复发（D-462）。
    std::int32_t 开始盘符(std::string_view 盘符字母, bool 根用路径托管号);
    // 处理一条枚举结果：返回新行 ID；同父同名重复 / 失败返回 -1
    std::int32_t 添加项(const 枚举项& 项);
    // 两阶段父回填 + 孤儿清理；返回 false 表示无盘符在进行
    bool 完成盘符(bool 同步上级目录大小 = false);
    // 回滚：删除 [盘符ID, 槽数) 全部行
    void 回滚盘符();

    std::int32_t 盘符ID() const noexcept { return m_盘符ID; }
    std::int64_t 根编号() const noexcept { return m_根编号; }
    std::size_t 起始索引() const noexcept { return m_起始索引; }
    std::size_t 断层数() const noexcept { return m_断层数; }
    std::size_t 删除数() const noexcept { return m_删除数; }
    std::size_t 目录映射数() const noexcept { return m_目录编号到ID.size(); }
    // 扩展记录（硬链接）回读主记录的入口（旧源 基文件ID = 文件编号_ID[编号]）
    std::int32_t 按文件编号取ID(std::int64_t 编号) const noexcept {
        const auto 它 = m_文件编号到ID.find(编号);
        return 它 == m_文件编号到ID.end() ? -1 : 它->second;
    }

    // 目录扩展记录先查基目录是否已有行；已有则跳过，避免重复目录行。
    std::int32_t 按目录编号取ID(std::int64_t 编号) const noexcept {
        const auto 它 = m_目录编号到ID.find(编号);
        return 它 == m_目录编号到ID.end() ? -1 : 它->second;
    }

    // 扩展记录的顺序归并：先记下同一基记录的最大大小，完成盘符时统一补齐所有硬链接行。
    // 只对扩展记录调用，普通记录仍走 添加项 / 阶段 1。
    void 记录扩展大小(std::int64_t 编号, std::int64_t 大小) const noexcept {
        if (编号 == 0 || 大小 <= 0) return;
        auto& 上限 = m_扩展大小上限[编号];
        if (大小 > 上限) 上限 = 大小;
    }

private:
    // 父索引唯一写入咽喉：旧父摘链 + 新父头插 + 根表先移后加
    bool 置父目录ID(std::int32_t ID, std::int32_t 新父);
    void 删除行(std::int32_t ID);

    存储::数据库内存& m_内存;
    存储::名字池& m_名字;
    索引集合& m_索引;

    std::int32_t m_盘符ID = -1;
    std::int64_t m_根编号 = 0;
    bool m_根用路径托管号 = false;  // 非 MFT 遍历标记：禁止写 NTFS 根 FILEID（D-463）
    std::size_t m_起始索引 = 0;
    std::unordered_map<std::int64_t, std::int32_t> m_目录编号到ID;
    std::unordered_map<std::int64_t, std::int32_t> m_文件编号到ID;
    mutable std::unordered_map<std::int64_t, std::int64_t> m_扩展大小上限;
    mutable std::unordered_map<std::int64_t, std::vector<std::int32_t>> m_扩展行;
    std::unordered_set<std::uint64_t> m_合集表;  // 同父同名 64 位混合键（完整父编号 + 文件名索引；D-464）
    std::vector<std::int64_t> m_父编号数组;      // 下标 = ID - 起始索引
    std::size_t m_断层数 = 0;
    std::size_t m_删除数 = 0;
    // 建库热路径字段描述：构造时按名称取一次，逐行按偏移/长度直写，避免 8 次/行名称哈希。
    const 存储::字段* m_字段_父索引 = nullptr;
    const 存储::字段* m_字段_文件编号 = nullptr;
    const 存储::字段* m_字段_文件类型 = nullptr;
    const 存储::字段* m_字段_文件大小 = nullptr;
    const 存储::字段* m_字段_创建时间 = nullptr;
    const 存储::字段* m_字段_修改时间 = nullptr;
    const 存储::字段* m_字段_访问时间 = nullptr;
    const 存储::字段* m_字段_文件属性 = nullptr;
    const 存储::字段* m_字段_文件评分 = nullptr;
};

}  // namespace 迅捷搜::索引
