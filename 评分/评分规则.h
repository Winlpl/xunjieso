// 评分/评分规则.h
// 平台评分方案（2026-12-01）：评分规则（扩展名 / 后缀 / 目录前缀 / 段 / 通配路径 / 路径关键词）
// 按平台各写一份，由 平台/<OS>/评分规则_<平台>.cpp 实现；本文件是全平台唯一契约。
//   Windows 口径 = 旧源 枚举_评分:220-505、:630-734（盘符、Program Files、开始菜单、回收站…）；
//   Linux / macOS 按本平台目录体系另写，禁止把 Windows 的盘符 / 开始菜单 / Program Files 规则
//   带进 POSIX 规则表（同理 Windows 也不使用 POSIX 规则）。
// 核心评分算法（文件名随机性 / 时间分 / 卸载判定 / 段随机性）全平台共用，见 文件评分器.cpp。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../平台/平台.h"

namespace 迅捷搜::评分 {

// 本平台原生分隔符：规则表按它拼写；Windows 形路径（盘符 / UNC）仍接受 `\` 与 `/`，
// 原生 POSIX 路径只认 `/`（'\' 是合法文件名字符，见 平台::是路径分隔符）。
constexpr char 路径分隔 = 迅捷搜::平台::路径分隔符();

// 盘符只属 Windows：盘符加分与「异盘规则整条出局」仅在 Windows 生效。
constexpr bool 平台有盘符 = 迅捷搜::平台::平台有盘符();

struct 前缀规则项 {
    std::string 前缀;            // 自带尾分隔符
    std::int32_t 内部分数 = 0;    // 落在该目录之内
    std::int32_t 本身分数 = 0;    // 路径正好是该目录本身
    bool 需为exe = false;         // 仅 Windows 用（POSIX 可执行文件不以 .exe 结尾）
};

// 旧源 枚举_评分:434-468 的「路径加分属性」：通配模式 + 命中路径本身分 / 命中子目录分。
struct 路径加分规则项 {
    std::string 模式;
    std::string 前缀;      // 首个 * / ? 之前的字面前缀（通配快筛）
    std::string 必含;      // 模式里最长的字面段（以 * 开头的模式用）
    std::int32_t 路径加分 = 0;
    std::int32_t 子目录分数 = 0;
};

// 一个平台完整的评分规则集：只装本平台规则，跨平台规则一条都不混进来。
struct 评分规则表 {
    std::vector<前缀规则项> 前缀规则;
    std::vector<std::pair<std::string, std::int32_t>> 段规则;
    std::vector<路径加分规则项> 路径扣分表;
    std::vector<路径加分规则项> 路径加分表;
    std::unordered_map<std::string, std::int32_t> 扩展名表;
    std::unordered_map<std::string, std::int32_t> 后缀加分表;
    std::unordered_set<std::string> 默认已关联后缀;
};

// 构造规则用的目录输入：各平台填本平台有意义的目录，空串 = 对应规则整条失效。
struct 评分目录 {
    std::string 系统目录;     // Win SystemRoot / Linux "/usr" / macOS "/System"
    std::string 程序目录;     // Win ProgramFiles / Linux "/opt" / macOS "/Applications"
    std::string 程序目录X86;  // 仅 Windows 有
    std::string 公共数据;     // Win ProgramData / Linux "/usr/share" / macOS "/Library"
    std::string 本地数据;     // Win LOCALAPPDATA / Linux ~/.local/share / macOS ~/Library
    std::string 用户目录;     // HOME
};

// ── 以下五个由平台实现，核心算法只调它们 ──
// 读本平台环境变量得到默认目录（Windows=SystemRoot/ProgramFiles…；Linux=HOME/XDG_*；
// macOS=HOME/~/Library）。环境缺失留空，对应规则整条失效。
评分目录 默认评分目录();

// 本平台的完整规则表（扩展名 / 后缀 / 前缀 / 段 / 通配路径），按本平台原生分隔符拼写。
评分规则表 构建评分规则(const 评分目录& 目录);

// 本平台的路径关键词初始词表（AC 自动机用；如 Windows 的 appdata/roaming 不进 POSIX 表）。
void 默认路径关键词(std::vector<std::pair<std::string, std::int32_t>>& 词表);

// 本平台「系统已关联」的后缀（不含点、小写）：Windows 读注册表；POSIX 用本平台内置表。
std::vector<std::string> 枚举平台已关联后缀();

// 盘符加分：Windows 按常用数据盘排序；POSIX 无盘符，恒 0。
std::int32_t 平台盘符加分(std::uint8_t 盘符) noexcept;

// 通配规则快筛用的字面片段（各平台构建规则表时共用同一口径）。
void 拆模式(std::string_view 模式, std::string& 前缀, std::string& 必含);

}  // namespace 迅捷搜::评分
