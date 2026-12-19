// 平台/Linux/评分规则_Linux_路径.cpp
// Linux 通配路径规则：用户目录、外接卷、回收站与 /home/* 其它用户。
#include "评分规则_Linux内部.h"
#include "../../评分/评分规则构建.h"

#include <string>

namespace 迅捷搜::评分 {

void 填Linux路径规则(评分规则表& 表, const Linux评分上下文& 上下文) {
    const 评分目录& 目录 = 上下文.目录;
    const XDG用户目录& xdg = 上下文.xdg;
    const std::string& 家 = 上下文.家;
    const std::string& 数据 = 上下文.数据;
    const std::string& 缓存 = 上下文.缓存;
    const std::string& 状态 = 上下文.状态;

    // 通配路径规则：负分表先查（命中即定分），再查加分表。
    // 桌面/文档/图片等用户目录加分与 Windows 桌面 19 / 文档 17 同一量级。
    const std::string 桌面 = 家.empty() ? std::string() : 家 + "/Desktop";
    const std::string 中文桌面 = 家.empty() ? std::string() : 家 + "/桌面";
    const std::string 文档 = 家.empty() ? std::string() : 家 + "/Documents";
    const std::string 中文文档 = 家.empty() ? std::string() : 家 + "/文档";
    const std::string 图片 = 家.empty() ? std::string() : 家 + "/Pictures";
    const std::string 中文图片 = 家.empty() ? std::string() : 家 + "/图片";
    const std::string 音乐 = 家.empty() ? std::string() : 家 + "/Music";
    const std::string 中文音乐 = 家.empty() ? std::string() : 家 + "/音乐";
    const std::string 视频 = 家.empty() ? std::string() : 家 + "/Videos";
    const std::string 中文视频 = 家.empty() ? std::string() : 家 + "/视频";
    const std::string 公共 = 家.empty() ? std::string() : 家 + "/Public";
    const std::string 中文公共 = 家.empty() ? std::string() : 家 + "/公共";
    const std::string 模板 = 家.empty() ? std::string() : 家 + "/Templates";
    const std::string 中文模板 = 家.empty() ? std::string() : 家 + "/模板";
    const std::string 回收站 = 数据.empty() ? std::string() : 数据 + "/Trash";
    const std::string 用户回收站 = 家.empty() ? std::string() : 家 + "/.Trash";
    const std::string 本地回收站 =
        家.empty() ? std::string() : 家 + "/.local/share/Trash";

    // 负分：伪文件系统 / 临时 / 回收站 / 缓存 / 日志
    加路径规则(表, "/proc/*", -100, -100);
    加路径规则(表, "/sys/*", -100, -100);
    加路径规则(表, "/dev/*", -100, -100);
    加路径规则(表, "/lost+found", -50, -30);
    加路径规则(表, "/lost+found/*", -50, -30);
    加路径规则(表, "/media/*/lost+found", -50, -30);
    加路径规则(表, "/media/*/lost+found/*", -50, -30);
    加路径规则(表, "/run/media/*/lost+found", -50, -30);
    加路径规则(表, "/run/media/*/lost+found/*", -50, -30);
    加路径规则(表, "/mnt/*/lost+found", -50, -30);
    加路径规则(表, "/mnt/*/lost+found/*", -50, -30);
    // 外接卷可能是 Windows 格式（NTFS/exFAT 移动硬盘），里面会带 Windows 系统目录、
    // 回收站和用户 AppData。这里按“外接卷里的 Windows 路径”扣分，不是把 Windows
    // 盘符/开始菜单规则搬进 Linux；Linux 原生目录仍走上表。
    const auto 加外接Windows负分 = [&](const char* 根) {
        const std::string 基(根);
        加路径规则(表, 基 + "/$RECYCLE.BIN", -100, -100);
        加路径规则(表, 基 + "/$RECYCLE.BIN/*", -100, -100);
        加路径规则(表, 基 + "/System Volume Information", -100, -100);
        加路径规则(表, 基 + "/System Volume Information/*", -100, -100);
        加路径规则(表, 基 + "/Windows/WinSxS", -50, -40);
        加路径规则(表, 基 + "/Windows/WinSxS/*", -50, -40);
        加路径规则(表, 基 + "/Windows/System32", -30, -20);
        加路径规则(表, 基 + "/Windows/System32/*", -30, -20);
        加路径规则(表, 基 + "/Windows/SysWOW64", -30, -20);
        加路径规则(表, 基 + "/Windows/SysWOW64/*", -30, -20);
        加路径规则(表, 基 + "/Windows/Installer", -30, -20);
        加路径规则(表, 基 + "/Windows/Installer/*", -30, -20);
        加路径规则(表, 基 + "/Windows/Prefetch", -40, -30);
        加路径规则(表, 基 + "/Windows/Prefetch/*", -40, -30);
        加路径规则(表, 基 + "/Windows/Temp", -30, -20);
        加路径规则(表, 基 + "/Windows/Temp/*", -30, -20);
        加路径规则(表, 基 + "/Windows/Logs", -20, -15);
        加路径规则(表, 基 + "/Windows/Logs/*", -20, -15);
        加路径规则(表, 基 + "/Windows/Minidump", -30, -20);
        加路径规则(表, 基 + "/Windows/Minidump/*", -30, -20);
        加路径规则(表, 基 + "/Windows/SoftwareDistribution", -30, -20);
        加路径规则(表, 基 + "/Windows/SoftwareDistribution/*", -30, -20);
        // 通用 Windows 规则必须排在其细分规则之后，否则 WinSxS/System32/Prefetch 会先被 -10 截胡。
        加路径规则(表, 基 + "/Windows", -20, -10);
        加路径规则(表, 基 + "/Windows/*", -20, -10);
        加路径规则(表, 基 + "/Windows.old", -50, -40);
        加路径规则(表, 基 + "/Windows.old/*", -50, -40);
        加路径规则(表, 基 + "/$WinREAgent", -50, -40);
        加路径规则(表, 基 + "/$WinREAgent/*", -50, -40);
        加路径规则(表, 基 + "/Recovery", -30, -20);
        加路径规则(表, 基 + "/Recovery/*", -30, -20);
        加路径规则(表, 基 + "/Boot", -20, -10);
        加路径规则(表, 基 + "/Boot/*", -20, -10);
        加路径规则(表, 基 + "/EFI", -20, -10);
        加路径规则(表, 基 + "/EFI/*", -20, -10);
        加路径规则(表, 基 + "/Program Files/WindowsApps", -50, -40);
        加路径规则(表, 基 + "/Program Files/WindowsApps/*", -50, -40);
        // 同样：通用 Program Files 必须排在 WindowsApps 之后。
        加路径规则(表, 基 + "/Program Files", -20, -15);
        加路径规则(表, 基 + "/Program Files/*", -20, -15);
        加路径规则(表, 基 + "/Program Files (x86)/WindowsApps", -50, -40);
        加路径规则(表, 基 + "/Program Files (x86)/WindowsApps/*", -50, -40);
        加路径规则(表, 基 + "/Program Files (x86)", -20, -15);
        加路径规则(表, 基 + "/Program Files (x86)/*", -20, -15);
        加路径规则(表, 基 + "/ProgramData/Package Cache", -30, -30);
        加路径规则(表, 基 + "/ProgramData/Package Cache/*", -30, -30);
        加路径规则(表, 基 + "/ProgramData", -15, -10);
        加路径规则(表, 基 + "/ProgramData/*", -15, -10);
        加路径规则(表, 基 + "/Users/*/AppData/Local/Temp", -50, -30);
        加路径规则(表, 基 + "/Users/*/AppData/Local/Temp/*", -50, -30);
        加路径规则(表, 基 + "/Users/*/AppData/Local/Packages", -30, -20);
        加路径规则(表, 基 + "/Users/*/AppData/Local/Packages/*", -30, -20);
        加路径规则(表, 基 + "/Users/*/AppData/Local", -10, -5);
        加路径规则(表, 基 + "/Users/*/AppData/Local/*", -10, -5);
        加路径规则(表, 基 + "/Users/*/AppData", -10, -5);
        加路径规则(表, 基 + "/Users/*/AppData/*", -10, -5);
    };
    加外接Windows负分("/media/*");
    加外接Windows负分("/run/media/*");
    加外接Windows负分("/mnt/*");
    if (!回收站.empty()) 加路径规则(表, 回收站 + "/*", -100, -100);
    if (!用户回收站.empty()) 加路径规则(表, 用户回收站 + "/*", -100, -100);
    if (!本地回收站.empty()) 加路径规则(表, 本地回收站 + "/*", -100, -100);
    加路径规则(表, "/tmp/*", -80, -50);
    加路径规则(表, "/var/tmp/*", -60, -40);
    // /run/media 是 Fedora/Arch 等的可移动挂载区，不能被 /run 的运行时负分吃掉；
    // 其余 /run 子目录逐个点名，保留运行时负分。
    加路径规则(表, "/run/user/*", -50, -30);
    加路径规则(表, "/run/lock/*", -50, -30);
    加路径规则(表, "/run/udev/*", -50, -30);
    加路径规则(表, "/run/systemd/*", -50, -30);
    加路径规则(表, "/run/log/*", -50, -30);
    加路径规则(表, "/run/NetworkManager/*", -50, -30);
    加路径规则(表, "/run/credentials/*", -50, -30);
    加路径规则(表, "/run/initramfs/*", -50, -30);
    加路径规则(表, "/run/faillock/*", -50, -30);
    加路径规则(表, "/var/crash/*", -30, -20);
    加路径规则(表, "/var/lib/systemd/coredump/*", -40, -30);
    if (!缓存.empty()) 加路径规则(表, 缓存 + "/*", -30, -20);
    if (!状态.empty()) 加路径规则(表, 状态 + "/*", -20, -10);
    加路径规则(表, "/var/cache/*", -30, -20);
    加路径规则(表, "/var/log/*", -25, -20);
    加路径规则(表, "/var/lib/docker/*", -40, -30);
    加路径规则(表, "/var/lib/snapd/*", -30, -20);
    加路径规则(表, "/var/lib/flatpak/*", -20, -15);
    加路径规则(表, "/var/lib/containers/*", -30, -20);
    加路径规则(表, "/var/lib/libvirt/*", -25, -15);
    加路径规则(表, "/var/lib/*", -20, -15);
    加路径规则(表, "/var/spool/*", -20, -15);
    加路径规则(表, "/var/backups/*", -15, -10);
    加路径规则(表, "/snap/*", -25, -10);
    加路径规则(表, "/boot/*", -20, -10);
    加路径规则(表, "/usr/share/doc/*", -10, -10);
    加路径规则(表, "/usr/share/man/*", -20, -20);
    加路径规则(表, "/usr/share/locale/*", -15, -15);
    加路径规则(表, "/usr/lib/*", -10, -10);
    加路径规则(表, "/usr/lib64/*", -10, -10);
    加路径规则(表, "/usr/libexec/*", -10, -10);
    加路径规则(表, "/usr/include/*", -10, -10);
    加路径规则(表, "/usr/src/*", -10, -10);
    加路径规则(表, "/lib/*", -10, -10);
    加路径规则(表, "/lib64/*", -10, -10);
    加路径规则(表, "/lib32/*", -10, -10);
    加路径规则(表, "/libx32/*", -10, -10);
    加路径规则(表, "/var/opt/*", -20, -15);
    if (!家.empty()) {
        加路径规则(表, 家 + "/.thumbnails/*", -40, -20);
        加路径规则(表, 家 + "/.npm/_cacache/*", -30, -20);
        加路径规则(表, 家 + "/.npm/*", -20, -10);
        加路径规则(表, 家 + "/.cargo/registry/*", -20, -15);
        加路径规则(表, 家 + "/.cargo/git/*", -20, -15);
        加路径规则(表, 家 + "/.gradle/caches/*", -30, -20);
        加路径规则(表, 家 + "/.m2/repository/*", -20, -15);
        加路径规则(表, 家 + "/.conda/*", -15, -10);
        加路径规则(表, 家 + "/miniconda3/*", -15, -10);
        加路径规则(表, 家 + "/anaconda3/*", -15, -10);
        if (!数据.empty()) {
            加路径规则(表, 数据 + "/Steam/steamapps/*", -20, -15);
            加路径规则(表, 数据 + "/Steam/*", -15, -10);
        }
    }

    // 加分：桌面应用入口 / 常用用户目录 / 挂载盘
    if (!桌面.empty()) 加路径规则(表, 桌面 + "/*.desktop", 90, 70);
    if (!中文桌面.empty()) 加路径规则(表, 中文桌面 + "/*.desktop", 90, 70);
    if (!数据.empty()) 加路径规则(表, 数据 + "/applications/*.desktop", 70, 50);
    if (!目录.公共数据.empty()) {
        加路径规则(表, 目录.公共数据 + "/applications/*.desktop", 60, 40);
    }
    if (!桌面.empty()) 加路径规则(表, 桌面 + "/*", 19, 1);
    if (!中文桌面.empty()) 加路径规则(表, 中文桌面 + "/*", 19, 1);
    if (!文档.empty()) 加路径规则(表, 文档 + "/*", 17, 1);
    if (!中文文档.empty()) 加路径规则(表, 中文文档 + "/*", 17, 1);
    if (!图片.empty()) 加路径规则(表, 图片 + "/*", 12, 1);
    if (!中文图片.empty()) 加路径规则(表, 中文图片 + "/*", 12, 1);
    if (!音乐.empty()) 加路径规则(表, 音乐 + "/*", 10, 1);
    if (!中文音乐.empty()) 加路径规则(表, 中文音乐 + "/*", 10, 1);
    if (!视频.empty()) 加路径规则(表, 视频 + "/*", 10, 1);
    if (!中文视频.empty()) 加路径规则(表, 中文视频 + "/*", 10, 1);
    if (!公共.empty()) 加路径规则(表, 公共 + "/*", 5, 1);
    if (!模板.empty()) 加路径规则(表, 模板 + "/*", 5, 1);
    // XDG user-dirs.dirs 自定义目录（可指向 home 外）；与默认英文/中文目录同分。
    if (!xdg.桌面.empty() && xdg.桌面 != 桌面 && xdg.桌面 != 中文桌面) {
        加路径规则(表, xdg.桌面 + "/*.desktop", 90, 70);
        加路径规则(表, xdg.桌面 + "/*", 19, 1);
    }
    if (!xdg.文档.empty() && xdg.文档 != 文档 && xdg.文档 != 中文文档) {
        加路径规则(表, xdg.文档 + "/*", 17, 1);
    }
    if (!xdg.图片.empty() && xdg.图片 != 图片 && xdg.图片 != 中文图片) {
        加路径规则(表, xdg.图片 + "/*", 12, 1);
    }
    if (!xdg.音乐.empty() && xdg.音乐 != 音乐 && xdg.音乐 != 中文音乐) {
        加路径规则(表, xdg.音乐 + "/*", 10, 1);
    }
    if (!xdg.视频.empty() && xdg.视频 != 视频 && xdg.视频 != 中文视频) {
        加路径规则(表, xdg.视频 + "/*", 10, 1);
    }
    if (!xdg.公共.empty() && xdg.公共 != 公共 && xdg.公共 != 中文公共) {
        加路径规则(表, xdg.公共 + "/*", 5, 1);
    }
    if (!xdg.模板.empty() && xdg.模板 != 模板 && xdg.模板 != 中文模板) {
        加路径规则(表, xdg.模板 + "/*", 5, 1);
    }
    // 外接 Windows 卷里的用户目录：Downloads/Documents/Desktop 仍按用户数据加分。
    // 必须排在 /media/*、/run/media/*、/mnt/* 通用卷根规则之前；路径规则首条命中即定分。
    const auto 加外接Windows正分 = [&](const char* 根) {
        const std::string 基(根);
        加路径规则(表, 基 + "/Users/*/Downloads", 20, 30);
        加路径规则(表, 基 + "/Users/*/Downloads/*", 20, 30);
        加路径规则(表, 基 + "/Users/*/Documents", 10, 15);
        加路径规则(表, 基 + "/Users/*/Documents/*", 10, 15);
        加路径规则(表, 基 + "/Users/*/Desktop", 10, 15);
        加路径规则(表, 基 + "/Users/*/Desktop/*", 10, 15);
        加路径规则(表, 基 + "/Users/*/Pictures", 10, 10);
        加路径规则(表, 基 + "/Users/*/Pictures/*", 10, 10);
        加路径规则(表, 基 + "/Users/*/Music", 5, 5);
        加路径规则(表, 基 + "/Users/*/Music/*", 5, 5);
        加路径规则(表, 基 + "/Users/*/Videos", 5, 5);
        加路径规则(表, 基 + "/Users/*/Videos/*", 5, 5);
        加路径规则(表, 基 + "/Users/*", 5, 5);
    };
    加外接Windows正分("/media/*");
    加外接Windows正分("/run/media/*");
    加外接Windows正分("/mnt/*");
    加路径规则(表, "/run/media/*", 5, 1);
    加路径规则(表, "/media/*", 5, 1);
    加路径规则(表, "/mnt/*", 3, 1);

    // 外接卷回收站（XDG Trash 规范）：.Trash 或 .Trash-<UID> 都在卷根，
    // 不能因为卷根是 /media、/run/media、/mnt 就当成普通可移动盘内容加分。
    加路径规则(表, "/media/*/.Trash", -100, -100);
    加路径规则(表, "/media/*/.Trash/*", -100, -100);
    加路径规则(表, "/media/*/.Trash-*", -100, -100);
    加路径规则(表, "/run/media/*/.Trash", -100, -100);
    加路径规则(表, "/run/media/*/.Trash/*", -100, -100);
    加路径规则(表, "/run/media/*/.Trash-*", -100, -100);
    加路径规则(表, "/mnt/*/.Trash", -100, -100);
    加路径规则(表, "/mnt/*/.Trash/*", -100, -100);
    加路径规则(表, "/mnt/*/.Trash-*", -100, -100);

    // 同机其它用户：整盘索引会扫到 /home/*，本机当前 $HOME 的规则不能只覆盖自己。
    // 规则值与当前用户同类目录对齐；目录本身与子项都写，specific 先于父目录。
    {
        struct 用户规则 {
            const char* 相对;
            int 本身;
            int 子目录;
        };
        static constexpr 用户规则 k规则[] = {
            {"Downloads", 30, 20}, {"下载", 30, 20},
            {"Desktop", 19, 1}, {"桌面", 19, 1},
            {"Documents", 17, 1}, {"文档", 17, 1},
            {"Pictures", 12, 1}, {"图片", 12, 1},
            {"Music", 10, 1}, {"音乐", 10, 1},
            {"Videos", 10, 1}, {"视频", 10, 1},
            {"Public", 5, 1}, {"公共", 5, 1},
            {"Templates", 5, 1}, {"模板", 5, 1},
            {"Applications", 10, 5},
            {".local/bin", 5, 5}, {"bin", 3, 3},
            {".cache", -30, -20},
            {".thumbnails", -40, -20},
            {".local/state", -20, -10},
            {".local/share/Trash", -100, -100},
            {".local/share/applications", 15, 15},
            {".npm/_cacache", -30, -20}, {".npm", -20, -10},
            {".cargo/registry", -20, -15}, {".cargo/git", -20, -15},
            {".gradle/caches", -30, -20}, {".gradle", -20, -10},
            {".m2/repository", -20, -15}, {".conda", -15, -10},
            {".rustup", -20, -10},
            {".local/share/flatpak", -15, -10},
            {".var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps", -20, -15},
            {".var/app/com.valvesoftware.Steam/.local/share/Steam", -15, -10},
            {".var/app", -10, -5},
            {".steam/steam/steamapps", -20, -15},
            {".steam/root/steamapps", -20, -15},
            {".steam", -15, -10},
            {".local/share", 5, 5},
            {".wine", -15, -10}, {"snap", -20, -10},
        };
        for (const 用户规则& 规 : k规则) {
            const std::string 基 = "/home/*/" + std::string(规.相对);
            加路径规则(表, 基, 规.本身, 规.子目录);
            加路径规则(表, 基 + "/*", 规.本身, 规.子目录);
        }
    }
}

}  // namespace 迅捷搜::评分
