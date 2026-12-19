// 平台/Linux/评分规则_Linux.cpp
// Linux 平台的评分方案：按 FHS / XDG 目录体系自己一份，**不使用** Windows 本机的盘符、
// Program Files、开始菜单等规则；也不使用 macOS 的 Library/.app 规则。外接 Windows 格式卷
// （NTFS/exFAT 移动硬盘）只识别卷内自带的 Windows 系统目录/回收站/用户 AppData，不算把 Windows 表搬进来。
// 只有 Linux 构建编入本文件（契约见 评分/评分规则.h）。
//
// 覆盖面与 Windows 表对齐：系统目录（/usr、/usr/share 各子目录、/usr/local、/opt、/etc、/boot、/srv）、
// 运行时目录（/proc、/sys、/dev、/run）、临时/缓存/日志（/tmp、/var/tmp、~/.cache、/var/cache、
// /var/log、~/.local/state）、回收站（~/.local/share/Trash、~/.Trash）、开发缓存（~/.npm、~/.cargo、
// ~/.gradle、~/.m2、~/.conda、~/.rustup）、Flatpak/Snap/Steam/Wine、用户目录（桌面/文档/图片/
// 音乐/视频/下载/公共/模板，含中文名）、应用入口（.desktop / AppImage / Flatpak）、以及构建产物段
// （node_modules、.git、__pycache__、target、dist、build 等）。
#include "../../评分/评分规则.h"
#include "../../评分/评分规则构建.h"
#include "评分规则_Linux内部.h"

#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {
namespace {

std::string 读环境(const char* 名) {
    const char* 值 = std::getenv(名);
    return 值 != nullptr ? std::string(值) : std::string();
}
std::string 去首尾空白(std::string 文本) {
    const char* 空白 = " \t\r\n";
    const std::size_t 起 = 文本.find_first_not_of(空白);
    if (起 == std::string::npos) {
        return std::string();
    }
    const std::size_t 止 = 文本.find_last_not_of(空白);
    return 文本.substr(起, 止 - 起 + 1);
}
// 读 $XDG_CONFIG_HOME/user-dirs.dirs；值可能是 "$HOME/下载" 或绝对路径。
// 这些目录可以指向 home 外（例如 /data/Downloads），不能只按 ~/Downloads 打分。
XDG用户目录 读XDG用户目录() {
    XDG用户目录 目录;
    const std::string 家 = 读环境("HOME");
    std::string 配置 = 读环境("XDG_CONFIG_HOME");
    if (配置.empty()) {
        if (家.empty()) {
            return 目录;
        }
        配置 = 家 + "/.config";
    }
    std::ifstream 文件(配置 + "/user-dirs.dirs");
    if (!文件) {
        return 目录;
    }
    std::string 行;
    while (std::getline(文件, 行)) {
        行 = 去首尾空白(std::move(行));
        if (行.empty() || 行[0] == '#') {
            continue;
        }
        const std::size_t 等号 = 行.find('=');
        if (等号 == std::string::npos) {
            continue;
        }
        const std::string 键 = 去首尾空白(行.substr(0, 等号));
        std::string 值 = 去首尾空白(行.substr(等号 + 1));
        if (值.size() >= 2 && 值.front() == '"' && 值.back() == '"') {
            值 = 值.substr(1, 值.size() - 2);
        }
        if (!家.empty() && 值.rfind("$HOME", 0) == 0 &&
            (值.size() == 5 || 值[5] == '/')) {
            值 = 家 + 值.substr(5);
        }
        if (!家.empty() && 值.rfind("${HOME}", 0) == 0 &&
            (值.size() == 7 || 值[7] == '/')) {
            值 = 家 + 值.substr(7);
        }
        while (值.size() > 1 && 值.back() == '/') {
            值.pop_back();
        }
        if (值.empty() || 值 == "/" || (!家.empty() && 值 == 家)) {
            continue;
        }
        if (键 == "XDG_DESKTOP_DIR") {
            目录.桌面 = 值;
        } else if (键 == "XDG_DOCUMENTS_DIR") {
            目录.文档 = 值;
        } else if (键 == "XDG_PICTURES_DIR") {
            目录.图片 = 值;
        } else if (键 == "XDG_MUSIC_DIR") {
            目录.音乐 = 值;
        } else if (键 == "XDG_VIDEOS_DIR") {
            目录.视频 = 值;
        } else if (键 == "XDG_DOWNLOAD_DIR") {
            目录.下载 = 值;
        } else if (键 == "XDG_PUBLICSHARE_DIR") {
            目录.公共 = 值;
        } else if (键 == "XDG_TEMPLATES_DIR") {
            目录.模板 = 值;
        }
    }
    return 目录;
}
}  // namespace

评分目录 默认评分目录() {
    const std::string 家 = 读环境("HOME");
    const std::string 数据 = 读环境("XDG_DATA_HOME");
    评分目录 目录;
    目录.系统目录 = "/usr";
    目录.程序目录 = "/opt";
    目录.程序目录X86 = "";  // Linux 无 32/64 位分装目录
    目录.公共数据 = "/usr/share";
    目录.用户目录 = 家;
    目录.本地数据 = !数据.empty()
                        ? 数据
                        : (家.empty() ? std::string() : 家 + "/.local/share");
    return 目录;
}

评分规则表 构建评分规则(const 评分目录& 目录) {
    评分规则表 表;
    填Linux扩展名表(表);

    const std::string& 家 = 目录.用户目录;
    const std::string& 数据 = 目录.本地数据;
    const XDG用户目录 xdg = 读XDG用户目录();
    std::string 缓存 = 读环境("XDG_CACHE_HOME");
    if (缓存.empty() && !家.empty()) {
        缓存 = 家 + "/.cache";
    }
    std::string 配置 = 读环境("XDG_CONFIG_HOME");
    if (配置.empty() && !家.empty()) {
        配置 = 家 + "/.config";
    }
    std::string 状态 = 读环境("XDG_STATE_HOME");
    if (状态.empty() && !家.empty()) {
        状态 = 家 + "/.local/state";
    }

    const Linux评分上下文 上下文{目录, xdg, 家, 数据, 缓存, 配置, 状态};
    填Linux前缀规则(表, 上下文);
    填Linux路径规则(表, 上下文);

    return 表;
}
void 默认路径关键词(std::vector<std::pair<std::string, std::int32_t>>& 词表) {
    // 与 Windows 表同构：通用弱词负分、下载类归零交给目录规则、构建/备份/测试负分；
    // Windows 专有词（appdata/roaming/programdata/prefetch/.nuget）不进 Linux 表，
    // 换成 Linux 常见位置词（trash / __pycache__ / .git / docker / flatpak / snap…）。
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
        {"docker", -20}, {"containers", -15}, {"overlay", -20},
        {"snap", -10}, {"flatpak", -10}, {"steam", -10}, {"wine", -10},
    };
}

std::vector<std::string> 枚举平台已关联后缀() {
    // POSIX 没有 Windows 注册表那样的全局关联表：本平台内置表就是事实源，
    // 与 构建评分规则 共用 本平台已关联后缀()，不会出现两份清单漂移。
    const auto& 表 = 本平台已关联后缀();
    return std::vector<std::string>(表.begin(), 表.end());
}

std::int32_t 平台盘符加分(std::uint8_t) noexcept {
    return 0;  // Linux 无盘符概念
}

}  // namespace 迅捷搜::评分
