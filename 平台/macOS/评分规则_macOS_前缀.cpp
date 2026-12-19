// 平台/macOS/评分规则_macOS_前缀.cpp
// macOS 评分规则表的目录前缀规则与跨目录段规则。
#include "../../评分/评分规则.h"
#include "../../评分/评分规则构建.h"
#include "评分规则_macOS内部.h"

#include <fstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {
namespace {

// 读 Steam 的 libraryfolders.vdf，取 "path" 的 POSIX 绝对路径；只做行级引号解析。
std::vector<std::string> 读Steam库路径(const std::string& 清单) {
    std::vector<std::string> 路径表;
    std::ifstream 文件(清单);
    if (!文件) {
    return 路径表;
    }
    std::string 行;
    while (std::getline(文件, 行)) {
    const std::size_t 键 = 行.find("\"path\"");
    if (键 == std::string::npos) {
        continue;
    }
    const std::size_t 引号 = 行.find('"', 键 + 6);
    if (引号 == std::string::npos) {
        continue;
    }
    const std::size_t 尾 = 行.find('"', 引号 + 1);
    if (尾 == std::string::npos) {
        continue;
    }
    std::string 值 = 行.substr(引号 + 1, 尾 - 引号 - 1);
    std::string 解码;
    解码.reserve(值.size());
    for (std::size_t i = 0; i < 值.size(); ++i) {
        if (值[i] == '\\' && i + 1 < 值.size()) {
            const char 下一个 = 值[i + 1];
            if (下一个 == '\\' || 下一个 == '"') {
                解码 += 下一个;
                ++i;
                continue;
            }
        }
        解码 += 值[i];
    }
    while (解码.size() > 1 && 解码.back() == '/') {
        解码.pop_back();
    }
    if (解码.empty() || 解码.front() != '/') {
        continue;
    }
    路径表.push_back(std::move(解码));
    }
    return 路径表;
}


}  // namespace

void 填macOS前缀规则(评分规则表& 表, const macOS评分上下文& 上下文) {
    const std::string& 家 = 上下文.家;
    const std::string& 本地 = 上下文.本地;
    // ── 前缀规则（表序 = 优先级）：系统内部 / 缓存 / 废纸篓重扣分在前，用户目录与 /Applications 加分在后 ──
    if (!家.empty()) 加前缀(表, 家, ".Trash", -100, -100);
    加前缀(表, "/private/tmp", nullptr, -80, -50);
    加前缀(表, "/tmp", nullptr, -80, -50);
    加前缀(表, "/private/var/tmp", nullptr, -60, -40);
    加前缀(表, "/var/tmp", nullptr, -60, -40);
    加前缀(表, "/private/var/folders", nullptr, -30, -20);
    加前缀(表, "/var/folders", nullptr, -30, -20);
    加前缀(表, "/private/var/vm", nullptr, -30, -20);
    加前缀(表, "/var/vm", nullptr, -30, -20);
    加前缀(表, "/private/var/db", nullptr, -25, -20);
    加前缀(表, "/var/db", nullptr, -25, -20);
    加前缀(表, "/private/var/spool", nullptr, -20, -15);
    加前缀(表, "/var/spool", nullptr, -20, -15);
    加前缀(表, "/private/var/backups", nullptr, -20, -15);
    加前缀(表, "/var/backups", nullptr, -20, -15);
    加前缀(表, "/private/var/log", nullptr, -25, -20);
    加前缀(表, "/var/log", nullptr, -25, -20);
    加前缀(表, "/private/var/root", nullptr, -60, -40);
    加前缀(表, "/var/root", nullptr, -60, -40);
    加前缀(表, "/cores", nullptr, -50, -50);
    加前缀(表, "/dev", nullptr, -100, -100);
    加前缀(表, "/var", nullptr, -10, -5);

    // 系统库 / 公共库（/System、/Library）
    加前缀(表, "/System/Library/Caches", nullptr, -30, -20);
    加前缀(表, "/System/Library/Extensions", nullptr, -20, -15);
    加前缀(表, "/System/Library/Frameworks", nullptr, -15, -10);
    加前缀(表, "/System/Library/PrivateFrameworks", nullptr, -20, -15);
    加前缀(表, "/System/Developer", nullptr, -15, -10);
    加前缀(表, "/System/Library", nullptr, -20, -15);
    加前缀(表, "/System/Applications", nullptr, 10, 5);
    加前缀(表, "/System", nullptr, -10, -10);

    加前缀(表, "/Library/Developer/CoreSimulator", nullptr, -30, -20);
    加前缀(表, "/Library/Developer", nullptr, -15, -10);
    加前缀(表, "/Library/Caches", nullptr, -30, -20);
    加前缀(表, "/Library/Logs", nullptr, -25, -20);
    加前缀(表, "/Library/Updates", nullptr, -25, -20);
    加前缀(表, "/Library/Receipts", nullptr, -20, -15);
    加前缀(表, "/Library/PrivilegedHelperTools", nullptr, -20, -15);
    加前缀(表, "/Library/Extensions", nullptr, -20, -15);
    加前缀(表, "/Library/Frameworks", nullptr, -10, -10);
    加前缀(表, "/Library/Preferences", nullptr, -15, -10);
    加前缀(表, "/Library/Application Support", nullptr, -5, -5);
    加前缀(表, "/Library/Audio", nullptr, -5, -5);
    加前缀(表, "/Library/Fonts", nullptr, -5, -5);
    加前缀(表, "/Library/LaunchDaemons", nullptr, -10, -10);
    加前缀(表, "/Library/LaunchAgents", nullptr, -10, -10);
    加前缀(表, "/Library", nullptr, -5, -5);

    // 用户库（~/Library）：Xcode / 缓存 / 日志 / 容器 / 偏好 / iCloud
    if (!本地.empty()) {
        加前缀(表, 本地, "Developer/Xcode/DerivedData", -40, -30);
        加前缀(表, 本地, "Developer/Xcode/iOS DeviceSupport", -30, -20);
        加前缀(表, 本地, "Developer/Xcode/Archives", -20, -15);
        加前缀(表, 本地, "Developer/CoreSimulator", -30, -20);
        加前缀(表, 本地, "Developer", -10, -5);
        加前缀(表, 本地, "Application Support/MobileSync/Backup", -35, -30);
        加前缀(表, 本地, "Application Support/iPhone Simulator", -30, -20);
        加前缀(表, 本地, "Application Support/Steam/steamapps", -20, -15);
        加前缀(表, 本地, "Application Support/Steam", -10, -5);
        {
            const std::string 清单 =
                本地 + "/Application Support/Steam/steamapps/libraryfolders.vdf";
            std::unordered_set<std::string> 已加;
            for (const std::string& 库 : 读Steam库路径(清单)) {
                if (!已加.insert(库).second) {
                    continue;
                }
                加前缀(表, 库, "steamapps", -20, -15);
                加前缀(表, 库, nullptr, -10, -5);
                加路径规则(表, 库 + "/steamapps/*", -20, -15);
                加路径规则(表, 库 + "/*", -10, -5);
            }
        }
        加前缀(表, 本地, "Caches", -30, -20);
        加前缀(表, 本地, "Logs", -25, -20);
        加前缀(表, 本地, "Containers", -20, -15);
        加前缀(表, 本地, "Group Containers", -10, -5);
        加前缀(表, 本地, "Saved Application State", -20, -15);
        加前缀(表, 本地, "Metadata/CoreSpotlight", -25, -20);
        加前缀(表, 本地, "Preferences", -15, -10);
        加前缀(表, 本地, "Cookies", -20, -15);
        加前缀(表, 本地, "WebKit", -20, -15);
        加前缀(表, 本地, "HTTPStorages", -20, -15);
        加前缀(表, 本地, "Safari", -10, -5);
        加前缀(表, 本地, "Mail", -5, -5);
        加前缀(表, 本地, "Messages", -10, -5);
        加前缀(表, 本地, "Photos", -5, -5);
        加前缀(表, 本地, "Application Support", -5, -5);
        加前缀(表, 本地, "Fonts", -5, -5);
        加前缀(表, 本地, "ColorSync", -10, -5);
        加前缀(表, 本地, "LaunchAgents", -10, -10);
        加前缀(表, 本地, "Printers", -10, -5);
        加前缀(表, 本地, "Mobile Documents", 10, 5);
        加前缀(表, 本地, "CloudStorage", 8, 5);
        加前缀(表, 本地, nullptr, -5, -5);
    }

    // 应用 / Homebrew / MacPorts
    加前缀(表, "/Applications", nullptr, 20, 0);
    加前缀(表, "/usr/local/bin", nullptr, 5, 5);
    加前缀(表, "/usr/local/sbin", nullptr, 3, 3);
    加前缀(表, "/usr/local/etc", nullptr, -3, -3);
    加前缀(表, "/usr/local/Cellar", nullptr, -15, -10);
    加前缀(表, "/usr/local/Caskroom", nullptr, -15, -10);
    加前缀(表, "/usr/local/var", nullptr, -20, -15);
    加前缀(表, "/usr/local/lib", nullptr, -10, -10);
    加前缀(表, "/usr/local/include", nullptr, -10, -10);
    加前缀(表, "/usr/local/share", nullptr, -5, -5);
    加前缀(表, "/usr/local", nullptr, 10, 5);
    加前缀(表, "/opt/homebrew/Cellar", nullptr, -15, -10);
    加前缀(表, "/opt/homebrew/sbin", nullptr, 3, 3);
    加前缀(表, "/opt/homebrew/etc", nullptr, -3, -3);
    加前缀(表, "/opt/homebrew/Caskroom", nullptr, -15, -10);
    加前缀(表, "/opt/homebrew/var", nullptr, -20, -15);
    加前缀(表, "/opt/homebrew/lib", nullptr, -10, -10);
    加前缀(表, "/opt/homebrew/include", nullptr, -10, -10);
    加前缀(表, "/opt/homebrew/share", nullptr, -5, -5);
    加前缀(表, "/opt/homebrew/bin", nullptr, 5, 5);
    加前缀(表, "/opt/homebrew", nullptr, 15, 5);
    加前缀(表, "/opt/local/var", nullptr, -20, -15);
    加前缀(表, "/opt/local/sbin", nullptr, 3, 3);
    加前缀(表, "/opt/local/etc", nullptr, -3, -3);
    加前缀(表, "/opt/local", nullptr, 8, 5);
    加前缀(表, "/opt", nullptr, 10, 5);

    // 系统只读区 / 命令行工具
    加前缀(表, "/usr/share/doc", nullptr, -10, -10);
    加前缀(表, "/usr/share/man", nullptr, -20, -20);
    加前缀(表, "/usr/share/locale", nullptr, -15, -15);
    加前缀(表, "/usr/lib", nullptr, -10, -10);
    加前缀(表, "/usr/libexec", nullptr, -10, -10);
    加前缀(表, "/usr/include", nullptr, -10, -10);
    加前缀(表, "/usr/share", nullptr, -5, -5);
    加前缀(表, "/usr/bin", nullptr, 3, 3);
    加前缀(表, "/usr/sbin", nullptr, -5, -5);
    加前缀(表, "/usr", nullptr, -10, -10);

    加前缀(表, "/etc", nullptr, -3, -3);
    加前缀(表, "/private/etc", nullptr, -3, -3);
    加前缀(表, "/Volumes", nullptr, 5, 5);
    加前缀(表, "/Network", nullptr, -10, -5);
    加前缀(表, "/srv", nullptr, -10, -5);
    加前缀(表, "/home", nullptr, -10, -5);

    // 用户目录加分（必须在 /Users 通用扣分之前）
    if (!家.empty()) {
        加前缀(表, 家, "Downloads", 20, 30);
        加前缀(表, 家, "下载", 20, 30);
        加前缀(表, 家, "Applications", 15, 10);
        加前缀(表, 家, "Public", 5, 5);
        加前缀(表, 家, "Sites", 5, 5);
        加前缀(表, 家, "公共", 5, 5);
    }
    加前缀(表, "/Users/Shared", nullptr, 5, 5);
    加前缀(表, "/Users", nullptr, -5, -5);

    // 段规则：跨目录出现的构建产物 / 版本库 / 缓存
    表.段规则 = {
        {"node_modules", -40},
        {"DerivedData", -25},
        {"GPUCache", -20},
        {"xwechat_files", 25},
        {".git", -50},
        {".svn", -30},
        {".hg", -30},
        {"__pycache__", -15},
        {".pytest_cache", -20},
        {".mypy_cache", -20},
        {".gradle", -20},
        {".build", -20},
        {".swiftpm", -10},
        {"Pods", -15},
        {"Carthage", -15},
        {".venv", -15},
        {"venv", -15},
        {"target", -15},
        {"vendor", -10},
        {".idea", -10},
        {".vscode", -10},
        {".cache", -20},
        {".Trash", -100},
    };
}
}  // namespace 迅捷搜::评分
