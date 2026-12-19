// 平台/macOS/评分规则_macOS_路径.cpp
// macOS 评分规则表的通配路径规则：负分表先查，再查加分表。
#include "../../评分/评分规则.h"
#include "../../评分/评分规则构建.h"
#include "评分规则_macOS内部.h"

#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {

void 填macOS路径规则(评分规则表& 表, const macOS评分上下文& 上下文) {
    const std::string& 家 = 上下文.家;
    const std::string& 本地 = 上下文.本地;
    // 通配路径规则：负分表先查（命中即定分），再查加分表
    const std::string 应用 = 上下文.应用;  // /Applications
    const std::string 用户应用 = 家.empty() ? std::string() : 家 + "/Applications";
    const std::string 系统应用 =
        上下文.系统目录.empty() ? std::string() : 上下文.系统目录 + "/Applications";
    const std::string 桌面 = 家.empty() ? std::string() : 家 + "/Desktop";
    const std::string 中文桌面 = 家.empty() ? std::string() : 家 + "/桌面";
    const std::string 文档 = 家.empty() ? std::string() : 家 + "/Documents";
    const std::string 中文文档 = 家.empty() ? std::string() : 家 + "/文档";
    const std::string 中文文稿 = 家.empty() ? std::string() : 家 + "/文稿";
    const std::string 图片 = 家.empty() ? std::string() : 家 + "/Pictures";
    const std::string 中文图片 = 家.empty() ? std::string() : 家 + "/图片";
    const std::string 音乐 = 家.empty() ? std::string() : 家 + "/Music";
    const std::string 中文音乐 = 家.empty() ? std::string() : 家 + "/音乐";
    const std::string 影片 = 家.empty() ? std::string() : 家 + "/Movies";
    const std::string 中文影片 = 家.empty() ? std::string() : 家 + "/影片";
    const std::string 中文视频 = 家.empty() ? std::string() : 家 + "/视频";
    const std::string 公共 = 家.empty() ? std::string() : 家 + "/Public";
    const std::string 站点 = 家.empty() ? std::string() : 家 + "/Sites";
    const std::string 废纸篓 = 家.empty() ? std::string() : 家 + "/.Trash";
    const std::string 缓存 = 本地.empty() ? std::string() : 本地 + "/Caches";
    const std::string 派生数据 =
        本地.empty() ? std::string() : 本地 + "/Developer/Xcode/DerivedData";
    const std::string 设备支持 =
        本地.empty() ? std::string() : 本地 + "/Developer/Xcode/iOS DeviceSupport";
    const std::string 归档 = 本地.empty() ? std::string() : 本地 + "/Developer/Xcode/Archives";
    const std::string 模拟器 =
        本地.empty() ? std::string() : 本地 + "/Developer/CoreSimulator";
    const std::string 容器 = 本地.empty() ? std::string() : 本地 + "/Containers";
    const std::string 偏好 = 本地.empty() ? std::string() : 本地 + "/Preferences";
    const std::string 云盘 = 本地.empty() ? std::string() : 本地 + "/Mobile Documents";
    const std::string 云存储 = 本地.empty() ? std::string() : 本地 + "/CloudStorage";
    const std::string 公共缓存 = 上下文.公共数据.empty() ? std::string() : 上下文.公共数据 + "/Caches";
    const std::string 公共日志 = 上下文.公共数据.empty() ? std::string() : 上下文.公共数据 + "/Logs";
    const std::string 公共更新 = 上下文.公共数据.empty() ? std::string() : 上下文.公共数据 + "/Updates";
    const std::string 公共扩展 =
        上下文.公共数据.empty() ? std::string() : 上下文.公共数据 + "/Extensions";
    const std::string 公共框架 =
        上下文.公共数据.empty() ? std::string() : 上下文.公共数据 + "/Frameworks";

    // 负分：废纸篓 / 临时 / 缓存 / 日志 / Xcode 中间产物 / 系统内部
    if (!废纸篓.empty()) {
        加路径规则(表, 废纸篓, -100, -100);
        加路径规则(表, 废纸篓 + "/*", -100, -100);
    }

    填macOS路径规则_外接卷(表);

    加路径规则(表, "/private/tmp/*", -80, -50);
    加路径规则(表, "/tmp/*", -80, -50);
    加路径规则(表, "/private/var/tmp/*", -60, -40);
    加路径规则(表, "/var/tmp/*", -60, -40);
    加路径规则(表, "/private/var/folders/*", -30, -20);
    加路径规则(表, "/var/folders/*", -30, -20);
    加路径规则(表, "/private/var/vm/*", -30, -20);
    加路径规则(表, "/var/vm/*", -30, -20);
    加路径规则(表, "/private/var/db/*", -25, -20);
    加路径规则(表, "/var/db/*", -25, -20);
    加路径规则(表, "/private/var/spool/*", -20, -15);
    加路径规则(表, "/var/spool/*", -20, -15);
    加路径规则(表, "/private/var/backups/*", -20, -15);
    加路径规则(表, "/var/backups/*", -20, -15);
    加路径规则(表, "/cores/*", -50, -50);
    if (!缓存.empty()) 加路径规则(表, 缓存 + "/*", -30, -20);
    if (!公共缓存.empty()) 加路径规则(表, 公共缓存 + "/*", -30, -20);
    if (!公共日志.empty()) 加路径规则(表, 公共日志 + "/*", -25, -20);
    if (!公共更新.empty()) 加路径规则(表, 公共更新 + "/*", -25, -20);
    if (!公共扩展.empty()) 加路径规则(表, 公共扩展 + "/*", -20, -15);
    if (!公共框架.empty()) 加路径规则(表, 公共框架 + "/*", -10, -10);
    if (!派生数据.empty()) 加路径规则(表, 派生数据 + "/*", -40, -30);
    if (!设备支持.empty()) 加路径规则(表, 设备支持 + "/*", -30, -20);
    if (!归档.empty()) 加路径规则(表, 归档 + "/*", -20, -15);
    if (!模拟器.empty()) 加路径规则(表, 模拟器 + "/*", -30, -20);
    if (!容器.empty()) 加路径规则(表, 容器 + "/*", -20, -15);
    if (!偏好.empty()) 加路径规则(表, 偏好 + "/*", -15, -10);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Logs/*", -25, -20);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Saved Application State/*", -20, -15);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Application Support/MobileSync/Backup/*", -35, -30);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Application Support/iPhone Simulator/*", -30, -20);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Application Support/Steam/steamapps/*", -20, -15);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Application Support/Steam/*", -10, -5);
    if (!本地.empty()) 加路径规则(表, 本地 + "/Metadata/CoreSpotlight/*", -25, -20);
    加路径规则(表, "/var/log/*", -25, -20);
    加路径规则(表, "/private/var/log/*", -25, -20);
    加路径规则(表, "/System/Library/*", -20, -15);
    加路径规则(表, "/System/Developer/*", -15, -10);
    加路径规则(表, "/usr/lib/*", -10, -10);
    加路径规则(表, "/usr/libexec/*", -10, -10);
    加路径规则(表, "/usr/include/*", -10, -10);
    加路径规则(表, "/usr/share/doc/*", -10, -10);
    加路径规则(表, "/usr/share/man/*", -20, -20);
    加路径规则(表, "/usr/share/locale/*", -15, -15);
    加路径规则(表, "/opt/homebrew/Cellar/*", -15, -10);
    加路径规则(表, "/opt/homebrew/Caskroom/*", -15, -10);
    加路径规则(表, "/opt/homebrew/var/*", -20, -15);
    加路径规则(表, "/usr/local/Cellar/*", -15, -10);
    加路径规则(表, "/usr/local/Caskroom/*", -15, -10);
    加路径规则(表, "/usr/local/var/*", -20, -15);
    加路径规则(表, "/opt/local/var/*", -20, -15);
    加路径规则(表, "/Network/*", -10, -5);

    // 加分：应用包 / 常用用户目录 / iCloud / 外接卷
    if (!应用.empty()) 加路径规则(表, 应用 + "/*.app", 90, 70);
    if (!用户应用.empty()) 加路径规则(表, 用户应用 + "/*.app", 85, 65);
    if (!系统应用.empty()) 加路径规则(表, 系统应用 + "/*.app", 80, 60);
    if (!上下文.系统目录.empty()) {
        加路径规则(表, 上下文.系统目录 + "/Library/CoreServices/*.app", 40, 30);
    }
    if (!桌面.empty()) 加路径规则(表, 桌面 + "/*", 19, 1);
    if (!中文桌面.empty()) 加路径规则(表, 中文桌面 + "/*", 19, 1);
    if (!文档.empty()) 加路径规则(表, 文档 + "/*", 17, 1);
    if (!中文文档.empty()) 加路径规则(表, 中文文档 + "/*", 17, 1);
    if (!中文文稿.empty()) 加路径规则(表, 中文文稿 + "/*", 17, 1);
    if (!图片.empty()) 加路径规则(表, 图片 + "/*", 12, 1);
    if (!中文图片.empty()) 加路径规则(表, 中文图片 + "/*", 12, 1);
    if (!音乐.empty()) 加路径规则(表, 音乐 + "/*", 12, 1);
    if (!中文音乐.empty()) 加路径规则(表, 中文音乐 + "/*", 12, 1);
    if (!影片.empty()) 加路径规则(表, 影片 + "/*", 12, 1);
    if (!中文影片.empty()) 加路径规则(表, 中文影片 + "/*", 12, 1);
    if (!中文视频.empty()) 加路径规则(表, 中文视频 + "/*", 12, 1);
    if (!公共.empty()) 加路径规则(表, 公共 + "/*", 5, 1);
    if (!站点.empty()) 加路径规则(表, 站点 + "/*", 5, 1);
    加路径规则(表, "/Users/Shared/*", 5, 1);
    if (!云盘.empty()) 加路径规则(表, 云盘 + "/*", 15, 1);
    if (!云存储.empty()) 加路径规则(表, 云存储 + "/*", 12, 1);

    // 同机其它用户：/Users/* 不是只有当前 $HOME；整盘索引会扫到其它账号。
    // 负分规则按 Library 子目录从细到粗排，最后才是 Library 本身。
    {
        struct 用户规则 {
            const char* 相对;
            int 本身;
            int 子目录;
        };
        static constexpr 用户规则 k规则[] = {
            {"Downloads", 30, 20}, {"下载", 30, 20},
            {"Desktop", 19, 1}, {"桌面", 19, 1},
            {"Documents", 17, 1}, {"文稿", 17, 1},
            {"Pictures", 12, 1}, {"图片", 12, 1},
            {"Music", 12, 1}, {"音乐", 12, 1},
            {"Movies", 12, 1}, {"影片", 12, 1},
            {"Public", 5, 1}, {"公共", 5, 1}, {"Sites", 5, 1},
            {"Applications", 10, 10},
            {".Trash", -100, -100},
            {"Library/Caches", -30, -20},
            {"Library/Logs", -25, -20},
            {"Library/Containers", -20, -15},
            {"Library/Saved Application State", -20, -15},
            {"Library/Preferences", -15, -10},
            {"Library/WebKit", -20, -15},
            {"Library/HTTPStorages", -20, -15},
            {"Library/Cookies", -20, -15},
            {"Library/Safari", -10, -5},
            {"Library/Metadata/CoreSpotlight", -25, -20},
            {"Library/Developer/Xcode/DerivedData", -40, -30},
            {"Library/Developer/Xcode/iOS DeviceSupport", -30, -20},
            {"Library/Developer/Xcode/Archives", -20, -15},
            {"Library/Developer/CoreSimulator", -30, -20},
            {"Library/Application Support/MobileSync/Backup", -35, -30},
            {"Library/Application Support/iPhone Simulator", -30, -20},
            {"Library/Application Support/Steam/steamapps", -20, -15},
            {"Library/Application Support/Steam", -10, -5},
            {"Library/Application Support", -5, -5},
            {"Library/Group Containers", -10, -5},
            {"Library/Fonts", -5, -5},
            {"Library/ColorSync", -10, -5},
            {"Library/LaunchAgents", -10, -10},
            {"Library/Printers", -10, -5},
            {"Library/Mail", -5, -5},
            {"Library/Messages", -10, -5},
            {"Library/Photos", -5, -5},
            {"Library/Developer", -10, -5},
            {"Library/Mobile Documents", 10, 5},
            {"Library/CloudStorage", 8, 5},
            {"Library", -5, -5},
        };
        for (const 用户规则& 规 : k规则) {
            const std::string 基 = "/Users/*/" + std::string(规.相对);
            加路径规则(表, 基, 规.本身, 规.子目录);
            加路径规则(表, 基 + "/*", 规.本身, 规.子目录);
        }
    }
}

}  // namespace 迅捷搜::评分
