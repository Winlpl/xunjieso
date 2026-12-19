// 评分/文件评分器.h
// 旧源：枚举_评分:206-943（文件评分类）
//   :556-756  取文件评分（路径扣分表→加分表→后缀→文件名/路径算法→层数/盘符/时间→综合路径评分→int16 夹取）
//   :888-924  取修改时间评分；:926-942 取盘符加分（Windows 口径）
//   :470-505  初始化评分规则表（Windows 口径，已移入 平台/Windows/评分规则_Windows.cpp）
//   :630-734  内置扩展名表（Windows 口径，同上）
//
// 2026-12-01 平台评分方案：规则表（扩展名/后缀/前缀/段/通配路径/路径关键词）按平台各写一份
// （平台/Windows|Linux|macOS/评分规则_<平台>.cpp，契约见 评分规则.h），本类只保留平台无关的
// 评分算法；Linux/macOS 不再借用 Windows 的盘符、Program Files、开始菜单等规则。
//
// D-037：旧 文件评分EX(CFileScorer) 是外部头文件实现，仓库不可得；本模块按旧源码里的
//        静态初始化表 + 可见调用点重建语义（扩展名表 / 路径关键词表 / 路径+文件名组合分）。
#pragma once

#include "评分规则.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::评分 {

// D-236：卸载程序判定（就地折小写实现）暴露给实测核查工具做新旧吞吐对照
bool 判卸载程序(std::string_view 文件名);

// 整条评分链唯一一次全路径扫描的产物（旧 路径段特征，枚举_评分:28-152）
struct 路径段特征 {
    std::uint8_t 盘符 = 0;        // 大写字节；POSIX 无盘符概念，恒 0
    std::size_t 层数 = 0;          // 目录层数扣分直接用（`\` 与 `/` 都算一级）
    std::uint64_t 位图 = 0;        // 每段两位探针，段规则粗筛

    void 构建(std::string_view 路径);
    // 位图通过后再逐段全等（ASCII 折叠大小写）
    bool 段命中(std::string_view 路径, std::string_view 段名) const;
};

// 段名 → 两个探针位（构建与规则共用同一口径）
std::uint64_t 段掩码(std::string_view 段名);

class 文件评分器 {
public:
    文件评分器();

    // 注入 6 个本平台目录（Windows 侧读 SystemRoot 等；POSIX 侧读 HOME/XDG；测试可给固定值）。
    // 空串对应的规则整条失效（旧实现同口径：空前缀会让长度门恒真而白送分）
    void 置环境(std::string 系统目录, std::string 程序目录, std::string 程序目录X86,
                std::string 公共数据, std::string 本地数据, std::string 用户目录);
    // 旧源 m_系统已关联后缀数组EX：注册表里存在打开命令的后缀（不含点、小写）。
    // 未注入时用本平台内置关联表兜底（Windows 侧置环境后以注册表枚举结果覆盖）。
    void 置已关联后缀(std::vector<std::string> 后缀);
    bool 后缀是否已关联(std::string_view 后缀) const;

    // 修改时间 / 当前时间均为「1601 起 UTC 秒」（工具/时间戳.h 口径）
    std::int16_t 取文件评分(std::string_view 文件名, std::string_view 完整路径, bool 是否目录,
                            std::int64_t 修改时间, std::int64_t 当前时间) const;

    std::int32_t 取修改时间评分(std::int64_t 修改时间, std::int64_t 当前时间) const;
    std::int32_t 综合路径评分(std::string_view 文件名, std::string_view 完整路径, bool 是否目录,
                              const 路径段特征& 特征) const;

    // Windows：C=0/D=3/E=2/F=1；POSIX：无盘符，恒 0（见 评分规则.h 的平台实现）
    static std::int32_t 取盘符加分(std::uint8_t 盘符) noexcept;
    static std::string 取后缀(std::string_view 文件名);

    std::size_t 前缀规则数() const noexcept { return m_规则.前缀规则.size(); }
    std::size_t 段规则数() const noexcept { return m_规则.段规则.size(); }
    std::size_t 扩展名规则数() const noexcept { return m_规则.扩展名表.size(); }
    std::size_t 路径加分规则数() const noexcept {
        return m_规则.路径扣分表.size() + m_规则.路径加分表.size();
    }

private:
    std::int32_t 路径规则命中分(const 路径加分规则项& 规则, std::string_view 完整路径) const;

    // 本平台规则表：构造时取 构建评分规则(默认评分目录())，置环境时按注入目录重建。
    评分规则表 m_规则;
};

}  // namespace 迅捷搜::评分
