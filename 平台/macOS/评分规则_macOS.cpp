// 平台/macOS/评分规则_macOS.cpp
// macOS 平台的评分方案：按 /Applications、/System、/Library、~/Library、~/.Trash、.app 包等
// 本平台目录体系自己一份，**不使用** Windows 本机的盘符 / Program Files / 开始菜单等规则，
// 也不使用 Linux 的 /tmp、~/.cache、~/.local/share/Trash、.desktop 规则；外接 Windows 格式卷
// 只识别卷内自带的 Windows 系统目录/回收站/用户 AppData，不算把 Windows 评分表搬进来。
// 只有 macOS 构建编入本文件（契约见 评分/评分规则.h）。
//
// 规则表拆成三段填充，入口在本文件；各段内容见 评分规则_macOS_扩展名.cpp /
// 评分规则_macOS_前缀.cpp / 评分规则_macOS_路径.cpp。表序仍是“扩展名 → 前缀 → 段 → 路径”。
#include "../../评分/评分规则.h"
#include "../../评分/评分规则构建.h"
#include "评分规则_macOS内部.h"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {
namespace {

std::string 读环境(const char* 名) {
    const char* 值 = std::getenv(名);
    return 值 != nullptr ? std::string(值) : std::string();
}

}  // namespace

评分目录 默认评分目录() {
    const std::string 家 = 读环境("HOME");
    评分目录 目录;
    目录.系统目录 = "/System";
    目录.程序目录 = "/Applications";
    目录.程序目录X86 = "";  // macOS 无 32/64 位分装目录
    目录.公共数据 = "/Library";
    目录.用户目录 = 家;
    目录.本地数据 = 家.empty() ? std::string() : 家 + "/Library";
    return 目录;
}

评分规则表 构建评分规则(const 评分目录& 目录) {
    评分规则表 表;
    填macOS扩展名表(表);

    const std::string& 家 = 目录.用户目录;
    const std::string& 本地 = 目录.本地数据;  // HOME/Library
    const macOS评分上下文 上下文{家, 本地, 目录.程序目录, 目录.系统目录, 目录.公共数据};
    填macOS前缀规则(表, 上下文);
    填macOS路径规则(表, 上下文);
    return 表;
}

void 默认路径关键词(std::vector<std::pair<std::string, std::int32_t>>& 词表) {
    // 与 Windows 表同构：通用弱词负分、下载类归零交给目录规则、构建/备份/测试负分；
    // Windows 专有词（appdata/roaming/programdata/prefetch/.nuget）不进 macOS 表，
    // 换成 macOS 常见位置词（deriveddata / coresimulator / xcode / library / containers / homebrew…）。
    词表 = {
        {"temp", -15}, {"tmp", -15}, {"cache", -15}, {"caches", -15},
        {"node_modules", 0}, {"downloads", 0}, {"下载", 12},
        {"backup", -15}, {"bak", -15}, {"restore", -15}, {"old", -15},
        {"备份", -15}, {"还原", -15}, {"旧版", -15},
        {"test", -15}, {"tests", -15}, {"configs", -15}, {"config", -15},
        {"docs", -15}, {"doc", -15}, {"samples", -15}, {"examples", -15},
        {"build", -15}, {"dist", -15}, {"debug", -15}, {"release", -15},
        {"logs", -15}, {"log", -15}, {"trash", -20},
        {"__pycache__", 0}, {".git", 0}, {".svn", 0}, {".hg", 0},
        {"deriveddata", -20}, {"coresimulator", -20}, {"xcode", -10},
        {"archives", -15}, {"device support", -20}, {"library", -10},
        {"containers", -15}, {"homebrew", -10}, {"cellar", -15}, {"macports", -15},
    };
}

std::vector<std::string> 枚举平台已关联后缀() {
    // POSIX 没有 Windows 注册表那样的全局关联表：本平台内置表就是事实源，
    // 与 构建评分规则 共用 本平台已关联后缀()，不会出现两份清单漂移。
    const auto& 表 = 本平台已关联后缀();
    return std::vector<std::string>(表.begin(), 表.end());
}

std::int32_t 平台盘符加分(std::uint8_t) noexcept {
    return 0;  // macOS 无盘符概念
}

}  // namespace 迅捷搜::评分
