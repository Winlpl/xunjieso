// 索引/盘符枚举器.h
// 旧源：枚举文件:121-258（盘符枚举器.枚举分区）、:260-445（MFT遍历回调函数）、:447-556（添加遍历文件）
//
// 把「MFT 记录流 → 枚举项 → 入库 → 父回填 → 评分回填」整条链装配起来：
//   归一化  = 旧 MFT遍历回调函数 的过滤/父子编号/时间/大小/属性口径
//   枚举分区 = 开始盘符 → 逐记录添加项 → 被停止/读盘失败则整段回滚 → 完成盘符 → 回填评分
//
// 平台无关：记录源由调用方注入（Windows 侧是 平台/Windows/卷MFT_Windows.h 的 MFT卷::枚举），
// 因此本模块不出现任何 OS 调用，可在 Linux 下单测。
#pragma once

#include "../评分/文件评分器.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "MFT记录.h"
#include "索引集合.h"
#include "盘符入库器.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace 迅捷搜::索引 {

struct 盘符枚举结果 {
    bool 成功 = false;
    bool 已停止 = false;    // 用户中止 / 退出（旧源 允许刷新=假 的分支）
    bool 读盘失败 = false;  // 记录源返回 false 且非用户停止
    std::size_t 记录数 = 0;
    std::size_t 入库数 = 0;
    std::size_t 跳过数 = 0;
};

// 记录源驱动器：签名对齐 平台/Windows/卷MFT_Windows.h 的 MFT卷::枚举
//   内部对每条记录调用 回调（回调返回 false 立即停止）；整体返回 true = 跑完（含被停止），false = 读盘失败
using MFT记录驱动 =
    std::function<bool(const std::function<bool(const MFT记录&, std::size_t, std::size_t)>&)>;

class 盘符枚举器 {
public:
    盘符枚举器(存储::数据库内存& 内存, 存储::名字池& 名字, 索引::索引集合& 索引,
               const 评分::文件评分器& 评分器);

    // 一条记录 → 0..N 个枚举项（每个 $FILE_NAME 一项）；返回项数
    std::size_t 归一化(const MFT记录& 记录, std::vector<枚举项>& 输出) const;

    // 当前时间 = 1601 起 UTC 秒（评分时间分用）
    // 进度：每条 MFT 记录回调前触发（索引 0 基、总数 = MFT 记录容量），供 ENUM_PROGRESS 采样；
    // 空函数对象时零开销。
    using 枚举进度 = std::function<void(std::size_t 已枚举, std::size_t 总数)>;
    盘符枚举结果 枚举分区(std::string_view 盘符字母, const MFT记录驱动& 遍历,
                          const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                          const 枚举进度& 进度 = {});

    std::size_t 入库数() const noexcept { return m_入库数; }
    std::size_t 跳过数() const noexcept { return m_跳过数; }
    const 盘符入库器& 入库器() const noexcept { return m_入库器; }
    // 本次枚举根行实际写入的编号（NTFS 固定根 / POSIX 路径托管号）；POSIX 枚举驱动用它作 DFS 根。
    std::int64_t 根编号() const noexcept { return m_入库器.根编号(); }

private:
    void 回填评分(std::size_t 起始索引, std::int64_t 当前时间);

    存储::数据库内存& m_内存;
    存储::名字池& m_名字;
    索引::索引集合& m_索引;
    const 评分::文件评分器& m_评分器;
    盘符入库器 m_入库器;
    std::size_t m_入库数 = 0;
    std::size_t m_跳过数 = 0;
};

}  // namespace 迅捷搜::索引
