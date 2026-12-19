// 平台/macOS/评分规则_macOS_路径_外接卷.cpp
// macOS 评分规则表里 /Volumes/* 外接卷的整段通配路径规则。
// 卷内规则有严格的先后顺序（细分规则必须排在通用规则之前），因此整段原序保留。
#include "../../评分/评分规则.h"
#include "../../评分/评分规则构建.h"
#include "评分规则_macOS内部.h"

#include <string>

namespace 迅捷搜::评分 {

void 填macOS路径规则_外接卷(评分规则表& 表) {
    // 外接卷根上的系统目录（含废纸篓）不是用户数据；/Volumes/* 是挂载根，规则只到卷内第一层。
    加路径规则(表, "/Volumes/*/.Trashes", -100, -100);
    加路径规则(表, "/Volumes/*/.Trash", -100, -100);
    加路径规则(表, "/Volumes/*/.Trashes/*", -100, -100);
    加路径规则(表, "/Volumes/*/.Trash/*", -100, -100);
    加路径规则(表, "/Volumes/*/.Spotlight-V100", -40, -30);
    加路径规则(表, "/Volumes/*/.Spotlight-V100/*", -40, -30);
    加路径规则(表, "/Volumes/*/.fseventsd", -30, -20);
    加路径规则(表, "/Volumes/*/.fseventsd/*", -30, -20);
    加路径规则(表, "/Volumes/*/.DocumentRevisions-V100", -40, -30);
    加路径规则(表, "/Volumes/*/.DocumentRevisions-V100/*", -40, -30);
    加路径规则(表, "/Volumes/*/.TemporaryItems", -30, -20);
    加路径规则(表, "/Volumes/*/.TemporaryItems/*", -30, -20);
    加路径规则(表, "/Volumes/*/.vol", -30, -20);
    加路径规则(表, "/Volumes/*/.vol/*", -30, -20);
    加路径规则(表, "/Volumes/*/.com.apple.timemachine.donotpresent", -30, -20);
    // 外接卷里如果直接放着另一台 Mac 的用户目录，也要按用户目录/系统缓存口径评，而不是只按 /Volumes 的 +5。
    加路径规则(表, "/Volumes/*/Users/*/.Trash", -100, -100);
    加路径规则(表, "/Volumes/*/Users/*/.Trash/*", -100, -100);
    // 外接卷可能是 Windows 格式（NTFS/exFAT 移动硬盘），卷根会带 Windows 系统目录、
    // 回收站和用户 AppData；按“外接卷里的 Windows 路径”扣分，不是把 Windows 评分表搬进 macOS。
    加路径规则(表, "/Volumes/*/$RECYCLE.BIN", -100, -100);
    加路径规则(表, "/Volumes/*/$RECYCLE.BIN/*", -100, -100);
    加路径规则(表, "/Volumes/*/System Volume Information", -100, -100);
    加路径规则(表, "/Volumes/*/System Volume Information/*", -100, -100);
    加路径规则(表, "/Volumes/*/Windows/WinSxS", -50, -40);
    加路径规则(表, "/Volumes/*/Windows/WinSxS/*", -50, -40);
    加路径规则(表, "/Volumes/*/Windows/System32", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/System32/*", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/SysWOW64", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/SysWOW64/*", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/Installer", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/Installer/*", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/Prefetch", -40, -30);
    加路径规则(表, "/Volumes/*/Windows/Prefetch/*", -40, -30);
    加路径规则(表, "/Volumes/*/Windows/Temp", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/Temp/*", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/Logs", -20, -15);
    加路径规则(表, "/Volumes/*/Windows/Logs/*", -20, -15);
    加路径规则(表, "/Volumes/*/Windows/Minidump", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/Minidump/*", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/SoftwareDistribution", -30, -20);
    加路径规则(表, "/Volumes/*/Windows/SoftwareDistribution/*", -30, -20);
    // 通用 Windows 规则必须排在其细分规则之后，否则 WinSxS/System32/Prefetch 会先被 -10 截胡。
    加路径规则(表, "/Volumes/*/Windows", -20, -10);
    加路径规则(表, "/Volumes/*/Windows/*", -20, -10);
    加路径规则(表, "/Volumes/*/Windows.old", -50, -40);
    加路径规则(表, "/Volumes/*/Windows.old/*", -50, -40);
    加路径规则(表, "/Volumes/*/$WinREAgent", -50, -40);
    加路径规则(表, "/Volumes/*/$WinREAgent/*", -50, -40);
    加路径规则(表, "/Volumes/*/Recovery", -30, -20);
    加路径规则(表, "/Volumes/*/Recovery/*", -30, -20);
    加路径规则(表, "/Volumes/*/Boot", -20, -10);
    加路径规则(表, "/Volumes/*/Boot/*", -20, -10);
    加路径规则(表, "/Volumes/*/EFI", -20, -10);
    加路径规则(表, "/Volumes/*/EFI/*", -20, -10);
    加路径规则(表, "/Volumes/*/Program Files/WindowsApps", -50, -40);
    加路径规则(表, "/Volumes/*/Program Files/WindowsApps/*", -50, -40);
    // 同样：通用 Program Files 必须排在 WindowsApps 之后。
    加路径规则(表, "/Volumes/*/Program Files", -20, -15);
    加路径规则(表, "/Volumes/*/Program Files/*", -20, -15);
    加路径规则(表, "/Volumes/*/Program Files (x86)/WindowsApps", -50, -40);
    加路径规则(表, "/Volumes/*/Program Files (x86)/WindowsApps/*", -50, -40);
    加路径规则(表, "/Volumes/*/Program Files (x86)", -20, -15);
    加路径规则(表, "/Volumes/*/Program Files (x86)/*", -20, -15);
    加路径规则(表, "/Volumes/*/ProgramData/Package Cache", -30, -30);
    加路径规则(表, "/Volumes/*/ProgramData/Package Cache/*", -30, -30);
    加路径规则(表, "/Volumes/*/ProgramData", -15, -10);
    加路径规则(表, "/Volumes/*/ProgramData/*", -15, -10);
    加路径规则(表, "/Volumes/*/Users/*/AppData/Local/Temp", -50, -30);
    加路径规则(表, "/Volumes/*/Users/*/AppData/Local/Temp/*", -50, -30);
    加路径规则(表, "/Volumes/*/Users/*/AppData/Local/Packages", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/AppData/Local/Packages/*", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/AppData/Local", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/AppData/Local/*", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/AppData", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/AppData/*", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Caches", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Logs", -25, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Containers", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Saved Application State", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Preferences", -15, -10);
    加路径规则(表, "/Volumes/*/Users/*/Library/WebKit", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/HTTPStorages", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Cookies", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Group Containers", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Fonts", -5, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/ColorSync", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/LaunchAgents", -10, -10);
    加路径规则(表, "/Volumes/*/Users/*/Library/Printers", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Mail", -5, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Messages", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Photos", -5, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Safari", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Metadata/CoreSpotlight", -25, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/Xcode/DerivedData", -40, -30);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/Xcode/iOS DeviceSupport", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/Xcode/Archives", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/CoreSimulator", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/MobileSync/Backup", -35, -30);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/iPhone Simulator", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/Steam/steamapps", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/Steam", -10, -5);
    // Application Support 通用规则必须排在 MobileSync/iPhone Simulator/Steam 等细分之后。
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support", -5, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Mobile Documents", 10, 5);
    加路径规则(表, "/Volumes/*/Users/*/Library/CloudStorage", 8, 5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/*", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Mobile Documents/*", 10, 5);
    加路径规则(表, "/Volumes/*/Users/*/Library/CloudStorage/*", 8, 5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Caches/*", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Logs/*", -25, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Containers/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Saved Application State/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Preferences/*", -15, -10);
    加路径规则(表, "/Volumes/*/Users/*/Library/WebKit/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/HTTPStorages/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Cookies/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Safari/*", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/Metadata/CoreSpotlight/*", -25, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/Xcode/DerivedData/*", -40, -30);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/Xcode/iOS DeviceSupport/*", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/Xcode/Archives/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Developer/CoreSimulator/*", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/MobileSync/Backup/*", -35, -30);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/iPhone Simulator/*", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/Steam/steamapps/*", -20, -15);
    加路径规则(表, "/Volumes/*/Users/*/Library/Application Support/Steam/*", -10, -5);
    // 通用 Library 规则必须排在其所有细分规则之后：路径规则命中即定分，提前一条就会把 Caches/DerivedData 截成 -5。
    加路径规则(表, "/Volumes/*/Users/*/Library", -5, -5);
    加路径规则(表, "/Volumes/*/Users/*/Library/*", -5, -5);
    加路径规则(表, "/Volumes/*/Backups.backupdb", -60, -40);
    加路径规则(表, "/Volumes/*/Backups.backupdb/*", -60, -40);
    加路径规则(表, "/Volumes/*/*.backupbundle", -50, -40);
    加路径规则(表, "/Volumes/*/*.backupbundle/*", -50, -40);
    加路径规则(表, "/Volumes/*/*.sparsebundle", -30, -20);
    加路径规则(表, "/Volumes/*/*.sparsebundle/*", -30, -20);
    加路径规则(表, "/Volumes/*/Users/*/Downloads", 20, 30);
    加路径规则(表, "/Volumes/*/Users/*/Downloads/*", 20, 30);
    加路径规则(表, "/Volumes/*/Users/*/下载", 20, 30);
    加路径规则(表, "/Volumes/*/Users/*/下载/*", 20, 30);
    加路径规则(表, "/Volumes/*/Users/*/Documents", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Documents/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/文稿", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/文稿/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Desktop", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Desktop/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/桌面", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/桌面/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Pictures", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Pictures/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/图片", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/图片/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Movies", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Movies/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/影片", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/影片/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Music", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/Music/*", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/音乐", 10, 15);
    加路径规则(表, "/Volumes/*/Users/*/音乐/*", 10, 15);
    加路径规则(表, "/Volumes/*/Applications/*.app", 85, 65);
    加路径规则(表, "/Volumes/*/Users/*/Applications/*.app", 85, 65);
    加路径规则(表, "/Volumes/*/Applications", 15, 10);
    加路径规则(表, "/Volumes/*/Applications/*", 15, 10);
    加路径规则(表, "/Volumes/*/Users/*/Applications", 10, 10);
    加路径规则(表, "/Volumes/*/Users/*/Applications/*", 10, 10);
    // Steam 外置库常见目录名 SteamLibrary；steamapps 比父目录先查，避免只拿到父目录的轻扣分。
    加路径规则(表, "/Volumes/*/SteamLibrary/steamapps", -20, -15);
    加路径规则(表, "/Volumes/*/SteamLibrary/steamapps/*", -20, -15);
    加路径规则(表, "/Volumes/*/SteamLibrary", -10, -5);
    加路径规则(表, "/Volumes/*/SteamLibrary/*", -10, -5);
    加路径规则(表, "/Volumes/*/Users/*/Public", 5, 5);
    加路径规则(表, "/Volumes/*/Users/*/Public/*", 5, 1);
    加路径规则(表, "/Volumes/*/Users/*/Sites", 5, 5);
    加路径规则(表, "/Volumes/*/Users/*/Sites/*", 5, 1);
    加路径规则(表, "/Volumes/*/Users/*/公共", 5, 5);
    加路径规则(表, "/Volumes/*/Users/*/公共/*", 5, 1);
    // 外接卷是另一台 Mac 的整盘克隆时，卷根还会有 System/Library、Library 与 private/var；
    // 这些不是用户资料，按本机系统目录口径扣分（仍排在 Users/* 的细分规则之后）。
    加路径规则(表, "/Volumes/*/System/Applications/*.app", 80, 60);
    加路径规则(表, "/Volumes/*/System/Applications", 10, 5);
    加路径规则(表, "/Volumes/*/System/Applications/*", 10, 5);
    加路径规则(表, "/Volumes/*/System/Library", -20, -15);
    加路径规则(表, "/Volumes/*/System/Library/*", -20, -15);
    加路径规则(表, "/Volumes/*/System", -10, -10);
    加路径规则(表, "/Volumes/*/Library/Caches", -30, -20);
    加路径规则(表, "/Volumes/*/Library/Caches/*", -30, -20);
    加路径规则(表, "/Volumes/*/Library/Logs", -25, -20);
    加路径规则(表, "/Volumes/*/Library/Logs/*", -25, -20);
    加路径规则(表, "/Volumes/*/Library/Developer/CoreSimulator", -30, -20);
    加路径规则(表, "/Volumes/*/Library/Developer/CoreSimulator/*", -30, -20);
    加路径规则(表, "/Volumes/*/Library/Developer", -15, -10);
    加路径规则(表, "/Volumes/*/Library/Developer/*", -15, -10);
    加路径规则(表, "/Volumes/*/Library/Updates", -25, -20);
    加路径规则(表, "/Volumes/*/Library/Updates/*", -25, -20);
    加路径规则(表, "/Volumes/*/Library/Receipts", -20, -15);
    加路径规则(表, "/Volumes/*/Library/Receipts/*", -20, -15);
    加路径规则(表, "/Volumes/*/Library/PrivilegedHelperTools", -20, -15);
    加路径规则(表, "/Volumes/*/Library/PrivilegedHelperTools/*", -20, -15);
    加路径规则(表, "/Volumes/*/Library/Extensions", -20, -15);
    加路径规则(表, "/Volumes/*/Library/Extensions/*", -20, -15);
    加路径规则(表, "/Volumes/*/Library/Frameworks", -10, -10);
    加路径规则(表, "/Volumes/*/Library/Frameworks/*", -10, -10);
    加路径规则(表, "/Volumes/*/Library/Preferences", -15, -10);
    加路径规则(表, "/Volumes/*/Library/Preferences/*", -15, -10);
    加路径规则(表, "/Volumes/*/Library/Application Support", -5, -5);
    加路径规则(表, "/Volumes/*/Library/Application Support/*", -5, -5);
    加路径规则(表, "/Volumes/*/Library/Audio", -5, -5);
    加路径规则(表, "/Volumes/*/Library/Audio/*", -5, -5);
    加路径规则(表, "/Volumes/*/Library/Fonts", -5, -5);
    加路径规则(表, "/Volumes/*/Library/Fonts/*", -5, -5);
    加路径规则(表, "/Volumes/*/Library/LaunchDaemons", -10, -10);
    加路径规则(表, "/Volumes/*/Library/LaunchDaemons/*", -10, -10);
    加路径规则(表, "/Volumes/*/Library/LaunchAgents", -10, -10);
    加路径规则(表, "/Volumes/*/Library/LaunchAgents/*", -10, -10);
    // 通用 /Library 必须排在其细分规则之后，否则 Caches/Logs/Developer 会先被 -5 截胡。
    加路径规则(表, "/Volumes/*/Library", -5, -5);
    加路径规则(表, "/Volumes/*/Library/*", -5, -5);
    加路径规则(表, "/Volumes/*/private/var/tmp", -60, -40);
    加路径规则(表, "/Volumes/*/private/var/tmp/*", -60, -40);
    加路径规则(表, "/Volumes/*/private/var/folders", -30, -20);
    加路径规则(表, "/Volumes/*/private/var/folders/*", -30, -20);
    加路径规则(表, "/Volumes/*/private/var/vm", -30, -20);
    加路径规则(表, "/Volumes/*/private/var/vm/*", -30, -20);
    加路径规则(表, "/Volumes/*/private/var/db", -25, -20);
    加路径规则(表, "/Volumes/*/private/var/db/*", -25, -20);
    加路径规则(表, "/Volumes/*/private/var/spool", -20, -15);
    加路径规则(表, "/Volumes/*/private/var/spool/*", -20, -15);
    加路径规则(表, "/Volumes/*/private/var/backups", -20, -15);
    加路径规则(表, "/Volumes/*/private/var/backups/*", -20, -15);
    加路径规则(表, "/Volumes/*/private/var/log", -25, -20);
    加路径规则(表, "/Volumes/*/private/var/log/*", -25, -20);
    加路径规则(表, "/Volumes/*/private/var", -10, -5);
    加路径规则(表, "/Volumes/*/private/var/*", -10, -5);
    加路径规则(表, "/Volumes/*/private/etc", -3, -3);
    加路径规则(表, "/Volumes/*/private/etc/*", -3, -3);
    // 外接卷根上的常用目录（非另一台 Mac 的完整 Users 结构）：下载最高，文稿/桌面/图片/影音次之。
    加路径规则(表, "/Volumes/*/Downloads", 20, 30);
    加路径规则(表, "/Volumes/*/Downloads/*", 20, 30);
    加路径规则(表, "/Volumes/*/下载", 20, 30);
    加路径规则(表, "/Volumes/*/下载/*", 20, 30);
    加路径规则(表, "/Volumes/*/Documents", 10, 15);
    加路径规则(表, "/Volumes/*/Documents/*", 10, 15);
    加路径规则(表, "/Volumes/*/文稿", 10, 15);
    加路径规则(表, "/Volumes/*/文稿/*", 10, 15);
    加路径规则(表, "/Volumes/*/Desktop", 10, 15);
    加路径规则(表, "/Volumes/*/Desktop/*", 10, 15);
    加路径规则(表, "/Volumes/*/桌面", 10, 15);
    加路径规则(表, "/Volumes/*/桌面/*", 10, 15);
    加路径规则(表, "/Volumes/*/Pictures", 10, 15);
    加路径规则(表, "/Volumes/*/Pictures/*", 10, 15);
    加路径规则(表, "/Volumes/*/图片", 10, 15);
    加路径规则(表, "/Volumes/*/图片/*", 10, 15);
    加路径规则(表, "/Volumes/*/Music", 10, 15);
    加路径规则(表, "/Volumes/*/Music/*", 10, 15);
    加路径规则(表, "/Volumes/*/音乐", 10, 15);
    加路径规则(表, "/Volumes/*/音乐/*", 10, 15);
    加路径规则(表, "/Volumes/*/Movies", 10, 15);
    加路径规则(表, "/Volumes/*/Movies/*", 10, 15);
    加路径规则(表, "/Volumes/*/影片", 10, 15);
    加路径规则(表, "/Volumes/*/影片/*", 10, 15);
    加路径规则(表, "/Volumes/*/Public", 5, 5);
    加路径规则(表, "/Volumes/*/Public/*", 5, 1);
    加路径规则(表, "/Volumes/*/公共", 5, 5);
    加路径规则(表, "/Volumes/*/公共/*", 5, 1);
}

}  // namespace 迅捷搜::评分
