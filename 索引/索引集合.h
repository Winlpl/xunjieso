// 索引/索引集合.h
// 旧源：数据库:4776-4815（数据库_加载文件编号索引：三段链式解析）、2197-2239（文件编号_排序 全量重建）
//
// 段序（v2.1 文件编号索引段 = 三个子段）：
//   [目录编号索引 'XJPX'][父目录子链 'XJSL'][根 ID 表 'XJGR']
// 三段成套有效：任一失败则清空已灌入的半套，交调用方兜底 重建()。
#pragma once

#include "父目录子链.h"
#include "根ID表.h"
#include "目录编号索引.h"

#include "../存储/数据库内存.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace 迅捷搜::索引 {

class 索引集合 {
public:
    explicit 索引集合(const 存储::数据库内存& 内存);

    索引集合(const 索引集合&) = delete;
    索引集合& operator=(const 索引集合&) = delete;

    // 文件编号_排序：目录编号索引重建 + 子链/根表全量重建
    bool 重建();
    // 目录索引已可用（导入/重建成功）时，只补根表与父目录子链；O(槽数) 一趟行扫描。
    // 加载直恢复发现段内 XJGR/XJSL 为空但库非空时调用，避免路径/SQL 路径窄化无入口。
    void 重建根表与子链();
    void 清空();

    目录编号索引& 目录索引() noexcept { return m_目录索引; }
    const 目录编号索引& 目录索引() const noexcept { return m_目录索引; }
    父目录子链索引& 子链() noexcept { return m_子链; }
     const 父目录子链索引& 子链() const noexcept { return m_子链; }
    根ID表& 根表() noexcept { return m_根表; }
    const 根ID表& 根表() const noexcept { return m_根表; }

    bool 导出(std::vector<std::uint8_t>& 输出) const;
    // 返回三段合计消费字节；-1 = 段缺失/魔数不匹配（偏移不可前移）；负数 = 段已对齐但校验失败（绝对值 = 应前移字节数）
    std::ptrdiff_t 导入(const std::uint8_t* 数据, std::size_t 可用长度);

    // 粗算常驻内存（只读诊断用，D-238 内存明细）：目录索引 + 父目录子链 + 根 ID 表。
    std::size_t 内存占用字节() const noexcept;
    // 空闲收缩：把扩容高水位还给分配器（目录索引/子链/根表）。调用方须持引擎写锁。
    bool 空闲收缩容量();

private:
    const 存储::数据库内存& m_数据库;
    目录编号索引 m_目录索引;
    父目录子链索引 m_子链;
    根ID表 m_根表;
};

}  // namespace 迅捷搜::索引
