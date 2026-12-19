// 索引/U盘枚举器.h
// 旧源：U盘枚举（U盘枚举器：自顶向下 FindFirstFile 遍历入库）
//
// 与 NTFS 路径的差别：
//   - 自顶向下遍历，插入时父 ID 已确定（不靠 MFT 父编号回填）
//   - 无 FRN 介质：根行与所有子项文件编号 = 数据库路径托管号（高 16 位恒 0、低 48 位从 1
//     单调递增不复用，不冒用 NTFS 根编号；目录改名/移动不重算子树；原路径 CRC64 口径见 D-460）
//   - 目录大小不做"重算"，沿用 完成盘符(true) 的沿父链累加（结果 = 子树总和）
//   - 重解析点（0x400）入库但不递归，防 junction 成环/越盘重复
#pragma once

#include "../评分/文件评分器.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../平台/平台.h"
#include "索引集合.h"
#include "盘符入库器.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

namespace 迅捷搜::索引 {

struct U盘枚举结果 {
    bool 成功 = false;
    bool 已停止 = false;
    bool 读盘失败 = false;
    std::size_t 入库数 = 0;
    std::size_t 跳过数 = 0;
    std::size_t 剪枝数 = 0;
};

class U盘枚举器 {
public:
    U盘枚举器(存储::数据库内存& 内存, 存储::名字池& 名字, 索引::索引集合& 索引,
             const 评分::文件评分器& 评分器, 平台::目录遍历器& 遍历器, 平台::路径语义& 路径,
             bool 复检可移动 = true, std::function<void(std::size_t)> 进度 = {});

    U盘枚举结果 枚举分区(char 盘符, const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                        std::string& 错误);

    std::int32_t 盘符ID() const noexcept { return m_盘符ID; }
    std::size_t 已遍历数() const noexcept { return m_已遍历数; }

private:
    // 返回控制码：-1=停止，0=跳过（查重/失败），1=入库，2=入库但不递归（重解析点）
    int 插入项(const 平台::目录项& 项, const std::string& 完整路径, std::int32_t 父ID,
              std::int32_t& 新ID);
    bool 递归(const std::string& 目录, std::int32_t 父ID, const std::function<bool()>& 是否停止,
             U盘枚举结果& 结果);

    存储::数据库内存& m_内存;
    存储::名字池& m_名字;
    索引::索引集合& m_索引;
    const 评分::文件评分器& m_评分器;
    平台::目录遍历器& m_遍历器;
    平台::路径语义& m_路径;

    盘符入库器 m_入库器;
    std::int32_t m_盘符ID = -1;
    std::size_t m_已遍历数 = 0;
    bool m_复检可移动 = true;
    std::function<void(std::size_t)> m_进度;
    std::unordered_map<std::string, std::int32_t> m_目录ID表;  // 完整路径 → ID（不含尾分隔符）
};

}  // namespace 迅捷搜::索引
