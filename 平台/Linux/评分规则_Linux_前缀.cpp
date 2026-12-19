// 平台/Linux/评分规则_Linux_前缀.cpp
// Linux 前缀规则与段规则；从 评分规则_Linux.cpp 拆出，表序即优先级。
#include "评分规则_Linux内部.h"
#include "../../评分/评分规则构建.h"

#include <fstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {
namespace {

// 读 Steam 的 libraryfolders.vdf，取其中 "path" 的值；只收 POSIX 绝对路径。
// 只做行级引号解析（Steam 的 VDF 每行一个 "path" "..."），不引入完整 VDF 解析器。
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

void 填Linux前缀规则(评分规则表& 表, const Linux评分上下文& 上下文) {
    const std::string& 家 = 上下文.家;
    const std::string& 数据 = 上下文.数据;
    const std::string& 缓存 = 上下文.缓存;
    const std::string& 配置 = 上下文.配置;
    const std::string& 状态 = 上下文.状态;
    const XDG用户目录& xdg = 上下文.xdg;

    // ── 前缀规则（表序 = 优先级）：遮蔽型重扣分在前，用户目录加分在后 ──
    // 回收站 / 临时 / 伪文件系统
    if (!数据.empty()) 加前缀(表, 数据, "Trash", -100, -100);
    if (!家.empty() && (数据.empty() || 数据 != 家 + "/.local/share")) {
        加前缀(表, 家, ".local/share/Trash", -100, -100);
    }
    if (!家.empty()) 加前缀(表, 家, ".Trash", -100, -100);
    加前缀(表, "/tmp", nullptr, -80, -50);
    加前缀(表, "/var/tmp", nullptr, -60, -40);
    加前缀(表, "/proc", nullptr, -100, -100);
    加前缀(表, "/sys", nullptr, -100, -100);
    加前缀(表, "/dev", nullptr, -100, -100);
    加前缀(表, "/lost+found", nullptr, -50, -30);
    加前缀(表, "/run/media", nullptr, 5, 5);  // 必须在 /run 之前：/run/media 是发行版挂载区
    加前缀(表, "/run", nullptr, -40, -20);

    // 缓存 / 日志 / 状态（系统级）
    加前缀(表, "/var/lib/docker", nullptr, -40, -30);
    加前缀(表, "/var/lib/snapd", nullptr, -30, -20);
    加前缀(表, "/var/lib/flatpak", nullptr, -20, -15);
    加前缀(表, "/var/lib/containers", nullptr, -30, -20);
    加前缀(表, "/var/lib/libvirt", nullptr, -25, -15);
    加前缀(表, "/var/lib/lxc", nullptr, -30, -20);
    加前缀(表, "/var/lib/lxd", nullptr, -30, -20);
    加前缀(表, "/var/lib/mysql", nullptr, -30, -20);
    加前缀(表, "/var/lib/postgresql", nullptr, -30, -20);
    加前缀(表, "/var/lib/mongodb", nullptr, -30, -20);
    加前缀(表, "/var/lib/redis", nullptr, -25, -15);
    加前缀(表, "/var/lib/vz", nullptr, -30, -20);
    加前缀(表, "/var/lib/systemd/coredump", nullptr, -40, -30);
    加前缀(表, "/var/crash", nullptr, -30, -20);
    加前缀(表, "/var/cache", nullptr, -30, -20);
    加前缀(表, "/var/log", nullptr, -25, -20);
    加前缀(表, "/var/lib", nullptr, -20, -15);
    加前缀(表, "/nix/store", nullptr, -100, -100);
    加前缀(表, "/nix", nullptr, -20, -10);
    加前缀(表, "/gnu/store", nullptr, -100, -100);
    加前缀(表, "/var/spool", nullptr, -20, -15);
    加前缀(表, "/var/backups", nullptr, -15, -10);
    加前缀(表, "/var/mail", nullptr, -10, -5);
    加前缀(表, "/var", nullptr, -10, -5);

    // 缓存 / 开发缓存（用户级）
    if (!缓存.empty()) 加前缀(表, 缓存, nullptr, -30, -20);
    if (!状态.empty()) 加前缀(表, 状态, nullptr, -20, -10);
    if (!配置.empty()) 加前缀(表, 配置, nullptr, -5, -5);
    if (!家.empty()) {
        加前缀(表, 家, ".thumbnails", -40, -20);
        加前缀(表, 家, ".npm/_cacache", -30, -20);
        加前缀(表, 家, ".npm", -20, -10);
        加前缀(表, 家, ".cargo/registry", -20, -15);
        加前缀(表, 家, ".cargo/git", -20, -15);
        加前缀(表, 家, ".gradle/caches", -30, -20);
        加前缀(表, 家, ".gradle", -20, -10);
        加前缀(表, 家, ".m2/repository", -20, -15);
        加前缀(表, 家, ".ivy2", -15, -10);
        加前缀(表, 家, ".conda", -15, -10);
        加前缀(表, 家, "miniconda3", -15, -10);
        加前缀(表, 家, "anaconda3", -15, -10);
        加前缀(表, 家, ".pyenv", -10, -5);
        加前缀(表, 家, ".rustup", -20, -10);
        加前缀(表, 家, ".node-gyp", -20, -10);
        加前缀(表, 家, ".local/share/flatpak", -15, -10);
        加前缀(表, 家, ".var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps",
                -20, -15);
        加前缀(表, 家, ".var/app/com.valvesoftware.Steam/.local/share/Steam", -15, -10);
        加前缀(表, 家, ".var/app", -10, -5);
        加前缀(表, 家, ".steam/steam/steamapps", -20, -15);
        加前缀(表, 家, ".steam/root/steamapps", -20, -15);
        加前缀(表, 家, ".steam", -15, -10);
        加前缀(表, 家, ".wine", -15, -10);
        加前缀(表, 家, "snap", -20, -10);
    }
    // 现代 Steam 默认库跟随 XDG_DATA_HOME，不能固定写成 ~/.local/share。
    if (!数据.empty()) {
        加前缀(表, 数据, "Steam/steamapps", -20, -15);
        加前缀(表, 数据, "Steam", -15, -10);
    }
    // 自定义 Steam 库：Steam 把库路径写在 libraryfolders.vdf，不能只覆盖默认安装目录。
    {
        std::vector<std::string> 清单;
        if (!数据.empty()) 清单.push_back(数据 + "/Steam/steamapps/libraryfolders.vdf");
        if (!家.empty()) {
            清单.push_back(家 + "/.steam/steam/steamapps/libraryfolders.vdf");
            清单.push_back(家 + "/.steam/root/steamapps/libraryfolders.vdf");
            清单.push_back(
                家 + "/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/"
                     "libraryfolders.vdf");
        }
        std::unordered_set<std::string> 已加;
        for (const std::string& 文件 : 清单) {
            for (const std::string& 库 : 读Steam库路径(文件)) {
                if (!已加.insert(库).second) {
                    continue;
                }
                加前缀(表, 库, "steamapps", -20, -15);
                加前缀(表, 库, nullptr, -10, -5);
                加路径规则(表, 库 + "/steamapps/*", -20, -15);
                加路径规则(表, 库 + "/*", -10, -5);
            }
        }
    }

    // 系统库 / 文档 / 帮助
    加前缀(表, "/usr/share/applications", nullptr, 10, 10);
    加前缀(表, "/usr/share/doc", nullptr, -10, -10);
    加前缀(表, "/usr/share/man", nullptr, -20, -20);
    加前缀(表, "/usr/share/info", nullptr, -15, -15);
    加前缀(表, "/usr/share/locale", nullptr, -15, -15);
    加前缀(表, "/usr/share/icons", nullptr, -10, -10);
    加前缀(表, "/usr/share/fonts", nullptr, -10, -10);
    加前缀(表, "/usr/share/themes", nullptr, -10, -10);
    加前缀(表, "/usr/share/bash-completion", nullptr, -10, -10);
    加前缀(表, "/usr/share/zsh", nullptr, -10, -10);
    加前缀(表, "/usr/share/vim", nullptr, -10, -10);
    加前缀(表, "/usr/share", nullptr, -5, -5);

    // /usr 本体：admin 安装的 /usr/local 加分，系统库扣分
    加前缀(表, "/usr/local/bin", nullptr, 5, 5);
    加前缀(表, "/usr/local/sbin", nullptr, -3, -3);
    加前缀(表, "/usr/local/etc", nullptr, -3, -3);
    加前缀(表, "/usr/local/games", nullptr, -5, -5);
    加前缀(表, "/usr/local/lib", nullptr, -5, -5);
    加前缀(表, "/usr/local/include", nullptr, -5, -5);
    加前缀(表, "/usr/local/share", nullptr, -5, -5);
    加前缀(表, "/usr/local", nullptr, 10, 5);
    加前缀(表, "/usr/lib", nullptr, -10, -10);
    加前缀(表, "/usr/lib64", nullptr, -10, -10);
    加前缀(表, "/usr/libexec", nullptr, -10, -10);
    加前缀(表, "/usr/include", nullptr, -10, -10);
    加前缀(表, "/usr/src", nullptr, -10, -10);
    加前缀(表, "/usr/bin", nullptr, 3, 3);
    加前缀(表, "/usr/sbin", nullptr, -5, -5);
    加前缀(表, "/usr/games", nullptr, -5, -5);
    加前缀(表, "/usr", nullptr, -5, -5);

    // 传统根目录（部分发行版未做 usr-merge，/bin、/sbin、/lib* 仍是真实目录）
    加前缀(表, "/bin", nullptr, 3, 3);
    加前缀(表, "/sbin", nullptr, -5, -5);
    加前缀(表, "/lib", nullptr, -10, -10);
    加前缀(表, "/lib64", nullptr, -10, -10);
    加前缀(表, "/lib32", nullptr, -10, -10);
    加前缀(表, "/libx32", nullptr, -10, -10);
    加前缀(表, "/var/opt", nullptr, -20, -15);

    // 其它系统目录
    // XDG user-dirs.dirs 自定义下载目录可能指向 home 外（/opt、/mnt、/media 等），
    // 必须排在通用系统目录之前，否则会被先命中的通用前缀吃掉。
    const std::string 默认下载 = 家.empty() ? std::string() : 家 + "/Downloads";
    const std::string 中文下载 = 家.empty() ? std::string() : 家 + "/下载";
    if (!xdg.下载.empty() && xdg.下载 != 默认下载 && xdg.下载 != 中文下载) {
        加前缀(表, xdg.下载, nullptr, 20, 30);
    }
    // 其它 XDG 目录也可能指向 /opt、/mnt、/media 或 home 外。这里用 0 分前缀先截住，
    // 不让父目录的 +10/-5 混进来；具体加分仍由后面的 /* 路径规则给。
    const auto 加自定义XDG前缀 = [&](const std::string& 目录, const char* 英文,
                                     const char* 中文) {
        if (目录.empty()) {
            return;
        }
        if (!家.empty() && (目录 == 家 + "/" + 英文 || 目录 == 家 + "/" + 中文)) {
            return;
        }
        加前缀(表, 目录, nullptr, 0, 0);
    };
    加自定义XDG前缀(xdg.桌面, "Desktop", "桌面");
    加自定义XDG前缀(xdg.文档, "Documents", "文档");
    加自定义XDG前缀(xdg.图片, "Pictures", "图片");
    加自定义XDG前缀(xdg.音乐, "Music", "音乐");
    加自定义XDG前缀(xdg.视频, "Videos", "视频");
    加自定义XDG前缀(xdg.公共, "Public", "公共");
    加自定义XDG前缀(xdg.模板, "Templates", "模板");
    加前缀(表, "/opt", nullptr, 10, 5);
    加前缀(表, "/snap", nullptr, -25, -10);
    加前缀(表, "/boot", nullptr, -20, -10);
    加前缀(表, "/srv", nullptr, -10, -5);
    加前缀(表, "/etc", nullptr, -3, -3);
    加前缀(表, "/root", nullptr, -5, -5);
    加前缀(表, "/mnt", nullptr, -5, -5);
    加前缀(表, "/media", nullptr, 5, 5);

    // 用户目录加分（必须在 /home 通用扣分之前）
    if (!家.empty()) {
        加前缀(表, 家, "Downloads", 20, 30);
        加前缀(表, 家, "下载", 20, 30);
        加前缀(表, 家, "Applications", 10, 5);
        加前缀(表, 家, ".local/bin", 5, 5);
        加前缀(表, 家, "bin", 3, 3);
        加前缀(表, 家, ".local/share/applications", 15, 15);
        加前缀(表, 家, ".local/share", 5, 5);
        加前缀(表, 家, "Public", 5, 5);
        加前缀(表, 家, "Templates", 5, 5);
        加前缀(表, 家, "公共", 5, 5);
        加前缀(表, 家, "模板", 5, 5);
    }
    加前缀(表, "/home", nullptr, -5, -5);

    // 段规则：按段名全等命中，覆盖任意深度（构建产物 / 版本库 / 缓存 / 微信文件）
    表.段规则 = {
        {"node_modules", -40},
        {"__pycache__", -15},
        {".pytest_cache", -20},
        {".mypy_cache", -20},
        {".ruff_cache", -20},
        {".git", -50},
        {".svn", -30},
        {".hg", -30},
        {".gradle", -20},
        {".cache", -20},
        {".venv", -15},
        {"venv", -15},
        {"target", -15},
        {"vendor", -10},
        {".idea", -10},
        {".vscode", -10},
        {"GPUCache", -20},
        {"xwechat_files", 25},
    };
}

}  // namespace 迅捷搜::评分
