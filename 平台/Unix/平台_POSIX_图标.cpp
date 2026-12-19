// 平台/Unix/平台_POSIX_图标.cpp
// POSIX 图标提供器：图标包 + Freedesktop 主题；macOS 另支持 .icns/.app 原生图标与 CoreTypes 兜底。
// 从 平台_POSIX.cpp 拆出；读桌面入口 / 读 Finder / 读应用包显示名 供用户活动与别名来源共用。
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreServices/CoreServices.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"
#include "平台_POSIX_图标内部.h"

namespace 迅捷搜::平台 {

// ============================================================================
// 11. 图标提供器（图标包 + Freedesktop 主题；macOS 另有 .icns/.app）
// ============================================================================
namespace {

#if defined(__APPLE__)
std::string CFString转UTF8(CFStringRef 值);
#endif

#if defined(__linux__)
// .desktop 的 Name/Name[lang] 是启动器显示名，等价于 Windows .lnk 的文件名别名来源。
// 只解析 [Desktop Entry]，不做键值文件语法全集；Name 里的 \s \n \t \\ 按规范解码。
std::string 桌面去空白(std::string_view 文本) {
    std::size_t 左 = 0;
    std::size_t 右 = 文本.size();
    while (左 < 右 && (文本[左] == ' ' || 文本[左] == '\t' || 文本[左] == '\r')) ++左;
    while (右 > 左 && (文本[右 - 1] == ' ' || 文本[右 - 1] == '\t' || 文本[右 - 1] == '\r')) --右;
    return std::string(文本.substr(左, 右 - 左));
}

std::string 桌面语言键() {
    const char* 候选[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    std::string 值;
    for (const char* 变量 : 候选) {
        const char* 原始 = std::getenv(变量);
        if (原始 != nullptr && *原始 != '\0') {
            值 = 原始;
            break;
        }
    }
    if (值.empty() || 值 == "C" || 值 == "POSIX") return {};
    const std::size_t 点 = 值.find('.');
    if (点 != std::string::npos) 值.erase(点);
    const std::size_t 修饰 = 值.find('@');
    if (修饰 != std::string::npos) 值.erase(修饰);
    return 值;
}

std::string 解码桌面值(std::string_view 原始) {
    std::string 结果;
    结果.reserve(原始.size());
    for (std::size_t i = 0; i < 原始.size(); ++i) {
        if (原始[i] != '\\' || i + 1 >= 原始.size()) {
            结果.push_back(原始[i]);
            continue;
        }
        const char 下一个 = 原始[++i];
        if (下一个 == 's' || 下一个 == 'n' || 下一个 == 't') {
            结果.push_back(' ');
        } else {
            结果.push_back(下一个);
        }
    }
    return 结果;
}

}  // namespace

std::string 读桌面入口显示名(const std::string& 文件, std::string* 图标) {
    std::ifstream 流(文件, std::ios::binary);
    if (!流) return {};
    const std::string 语言 = 桌面语言键();
    std::string 基础语言 = 语言;
    const std::size_t 下划线 = 基础语言.find('_');
    if (下划线 != std::string::npos) 基础语言.erase(下划线);
    const std::string 语言键 = 语言.empty() ? std::string() : "Name[" + 语言 + "]";
    const std::string 基础键 = 基础语言.empty() ? std::string() : "Name[" + 基础语言 + "]";
    std::string 通用名;
    std::string 语言名;
    std::string 基础名;
    std::string 行;
    bool 在桌面项 = false;
    std::size_t 已读 = 0;
    while (std::getline(流, 行)) {
        已读 += 行.size() + 1;
        if (已读 > 256 * 1024 || 行.size() > 16 * 1024) break;
        if (!行.empty() && 行.back() == '\r') 行.pop_back();
        const std::string 修剪 = 桌面去空白(行);
        if (修剪.empty()) continue;
        if (修剪.front() == '[') {
            if (修剪 == "[Desktop Entry]") {
                在桌面项 = true;
                continue;
            }
            if (在桌面项) break;  // 后续 [Desktop Action ...] 不参与显示名
            continue;
        }
        if (!在桌面项) continue;
        const std::size_t 等号 = 修剪.find('=');
        if (等号 == std::string::npos) continue;
        const std::string 键 = 桌面去空白(std::string_view(修剪).substr(0, 等号));
        const std::string 值 = 解码桌面值(桌面去空白(std::string_view(修剪).substr(等号 + 1)));
        if (值.empty()) continue;
        if (键 == "Icon") {
            if (图标 != nullptr) *图标 = 值;
            continue;
        }
        if (键 == "Name") {
            通用名 = 值;
        } else if (!语言键.empty() && 键 == 语言键) {
            语言名 = 值;
        } else if (!基础键.empty() && 键 == 基础键) {
            基础名 = 值;
        }
    }
    if (!语言名.empty()) return 语言名;
    if (!基础名.empty()) return 基础名;
    return 通用名;
}

namespace {
#endif


#if defined(__APPLE__)
std::uint32_t 大端32(const unsigned char* 数据) {
    return (static_cast<std::uint32_t>(数据[0]) << 24) |
           (static_cast<std::uint32_t>(数据[1]) << 16) |
           (static_cast<std::uint32_t>(数据[2]) << 8) |
           static_cast<std::uint32_t>(数据[3]);
}

std::uint32_t ICNS类型边长(const unsigned char 类型[4]) {
    if (std::memcmp(类型, "icp4", 4) == 0) return 16;
    if (std::memcmp(类型, "icp5", 4) == 0) return 32;
    if (std::memcmp(类型, "icp6", 4) == 0) return 64;
    if (std::memcmp(类型, "ic04", 4) == 0) return 16;
    if (std::memcmp(类型, "ic05", 4) == 0) return 32;
    if (std::memcmp(类型, "ic06", 4) == 0) return 64;
    if (std::memcmp(类型, "ic07", 4) == 0) return 128;
    if (std::memcmp(类型, "ic08", 4) == 0) return 256;
    if (std::memcmp(类型, "ic09", 4) == 0) return 512;
    if (std::memcmp(类型, "ic10", 4) == 0) return 1024;
    if (std::memcmp(类型, "ic11", 4) == 0) return 32;
    if (std::memcmp(类型, "ic12", 4) == 0) return 64;
    if (std::memcmp(类型, "ic13", 4) == 0) return 256;
    if (std::memcmp(类型, "ic14", 4) == 0) return 512;
    return 0;
}

// .icns 是 Apple 图标容器：元素头 4 字节类型 + 4 字节大端长度（含头）。
// 只取 PNG 承载的元素（is32/il32 等旧 RLE、JPEG2000 元素跳过），按请求边长选最近的一档。
bool 读ICNS图标(const std::string& 路径, int 期望边长, std::vector<unsigned char>& PNG) {
    std::ifstream 流(路径, std::ios::binary);
    if (!流) {
        return false;
    }
    unsigned char 头[8] = {};
    if (!流.read(reinterpret_cast<char*>(头), sizeof(头)) || std::memcmp(头, "icns", 4) != 0) {
        return false;
    }
    const std::uint32_t 总长 = 大端32(头 + 4);
    if (总长 < 8 || 总长 > (64u * 1024u * 1024u)) {
        return false;
    }
    std::vector<unsigned char> 数据(总长);
    流.clear();
    流.seekg(0);
    if (!流.read(reinterpret_cast<char*>(数据.data()), static_cast<std::streamsize>(总长) ) ||
        流.gcount() != static_cast<std::streamsize>(总长)) {
        return false;
    }
    struct 候选 {
        std::uint32_t 边长 = 0;
        std::size_t 偏移 = 0;
        std::size_t 长度 = 0;
    };
    std::vector<候选> 候选表;
    std::size_t 偏移 = 8;
    while (偏移 + 8 <= 数据.size()) {
        const unsigned char* 元素 = 数据.data() + 偏移;
        const std::uint32_t 元素长 = 大端32(元素 + 4);
        if (元素长 < 8 || 元素长 > 数据.size() - 偏移) {
            break;
        }
        const std::size_t 载荷偏移 = 偏移 + 8;
        const std::size_t 载荷长 = 元素长 - 8;
        if (载荷长 >= 8 && std::memcmp(数据.data() + 载荷偏移, "\x89PNG\r\n\x1a\n", 8) == 0) {
            候选 项;
            项.边长 = ICNS类型边长(元素);
            项.偏移 = 载荷偏移;
            项.长度 = 载荷长;
            候选表.push_back(项);
        }
        偏移 += 元素长;
    }
    if (候选表.empty()) {
        return false;
    }
    const std::uint32_t 期望 = 期望边长 > 0 ? static_cast<std::uint32_t>(期望边长) : 48u;
    const 候选* 最佳 = nullptr;
    for (const auto& 项 : 候选表) {
        if (项.边长 == 0) continue;
        if (项.边长 >= 期望) {
            if (最佳 == nullptr || 项.边长 < 最佳->边长) 最佳 = &项;
        }
    }
    if (最佳 == nullptr) {
        for (const auto& 项 : 候选表) {
            if (项.边长 != 0 && (最佳 == nullptr || 项.边长 > 最佳->边长)) 最佳 = &项;
        }
    }
    if (最佳 == nullptr) 最佳 = &候选表.front();  // 全是不认识的老类型时至少给第一枚 PNG
    PNG.assign(数据.begin() + static_cast<std::ptrdiff_t>(最佳->偏移),
               数据.begin() + static_cast<std::ptrdiff_t>(最佳->偏移 + 最佳->长度));
    return true;
}

// .app 包没有独立图标文件时，图标就在 Contents/Resources/*.icns；按常见名优先。
bool 读应用包信息图标(const std::string& 包路径, int 期望边长, std::vector<unsigned char>& PNG);

bool 读应用包图标(const std::string& 包路径, int 期望边长, std::vector<unsigned char>& PNG) {
    const std::string 资源目录 = 包路径 + "/Contents/Resources";
    if (读应用包信息图标(包路径, 期望边长, PNG)) {
        return true;
    }
    DIR* 目录 = ::opendir(资源目录.c_str());
    if (目录 == nullptr) {
        return false;
    }
    std::vector<std::string> 图标名;
    while (const dirent* 项 = ::readdir(目录)) {
        if (项->d_name[0] == '.') continue;
        if (小写后缀(项->d_name) != "icns") continue;
        图标名.push_back(项->d_name);
    }
    ::closedir(目录);
    if (图标名.empty()) {
        return false;
    }
    const auto 名次 = [](const std::string& 名) {
        const std::string 小写 = [&] {
            std::string 值(名);
            for (char& 字符 : 值) 字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
            return 值;
        }();
        if (小写 == "appicon.icns") return 0;
        if (小写 == "app.icns") return 1;
        if (小写 == "icon.icns") return 2;
        return 3;
    };
    std::sort(图标名.begin(), 图标名.end(), [&](const std::string& 甲, const std::string& 乙) {
        const int 甲名次 = 名次(甲);
        const int 乙名次 = 名次(乙);
        return 甲名次 != 乙名次 ? 甲名次 < 乙名次 : 甲 < 乙;
    });
    for (const auto& 名 : 图标名) {
        if (读ICNS图标(资源目录 + "/" + 名, 期望边长, PNG)) {
            return true;
        }
    }
    return false;
}

// Info.plist 的 CFBundleIconFile 可以不是 AppIcon.icns；先按它取，再回退扫描 Resources。
bool 读应用包信息图标(const std::string& 包路径, int 期望边长, std::vector<unsigned char>& PNG) {
    CFURLRef 地址 = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(包路径.data()),
        static_cast<CFIndex>(包路径.size()), true);
    if (地址 == nullptr) {
        return false;
    }
    CFBundleRef 包 = CFBundleCreate(kCFAllocatorDefault, 地址);
    CFRelease(地址);
    if (包 == nullptr) {
        return false;
    }
    CFTypeRef 值 = CFBundleGetValueForInfoDictionaryKey(包, CFSTR("CFBundleIconFile"));
    std::string 名;
    if (值 != nullptr && CFGetTypeID(值) == CFStringGetTypeID()) {
        名 = CFString转UTF8(static_cast<CFStringRef>(值));
    }
    CFRelease(包);
    if (名.empty()) {
        return false;
    }
    const std::size_t 斜杠 = 名.find_last_of('/');
    if (斜杠 != std::string::npos) {
        名 = 名.substr(斜杠 + 1);
    }
    if (名.empty()) {
        return false;
    }
    if (小写后缀(名) != "icns") {
        名 += ".icns";
    }
    return 读ICNS图标(包路径 + "/Contents/Resources/" + 名, 期望边长, PNG);
}

// .app 的显示名常与目录名不同，Info.plist 的 CFBundleDisplayName/CFBundleName 才是
// Finder/启动台看到的名字；InfoPlist.strings 有本地化时优先本地化值。
std::string CFString转UTF8(CFStringRef 值) {
    if (值 == nullptr) {
        return {};
    }
    const CFIndex 长度 = CFStringGetLength(值);
    const CFIndex 容量 = CFStringGetMaximumSizeForEncoding(长度, kCFStringEncodingUTF8);
    if (容量 <= 0) {
        return {};
    }
    std::string 缓冲(static_cast<std::size_t>(容量) + 1, '\0');
    if (!CFStringGetCString(值, 缓冲.data(), static_cast<CFIndex>(缓冲.size()),
                            kCFStringEncodingUTF8)) {
        return {};
    }
    缓冲.resize(std::strlen(缓冲.c_str()));
    return 缓冲;
}

// Finder/启动台对普通文件、目录、别名也有一层显示名（扩展名隐藏、.localized 等）。
// LSCopyDisplayNameForURL 是 LaunchServices 的 C 接口，不依赖 NSWorkspace/Objective-C。
}  // namespace

std::string 读Finder显示名(const std::string& 路径) {
    if (路径.empty()) {
        return {};
    }
    struct stat 信息 {};
    const bool 是目录 = ::stat(路径.c_str(), &信息) == 0 && S_ISDIR(信息.st_mode);
    CFURLRef 地址 = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(路径.data()),
        static_cast<CFIndex>(路径.size()), 是目录);
    if (地址 == nullptr) {
        return {};
    }
    CFStringRef 显示名 = nullptr;
    const OSStatus 状态 = LSCopyDisplayNameForURL(地址, &显示名);
    CFRelease(地址);
    if (状态 != noErr || 显示名 == nullptr) {
        if (显示名 != nullptr) {
            CFRelease(显示名);
        }
        return {};
    }
    const std::string 结果 = CFString转UTF8(显示名);
    CFRelease(显示名);
    return 结果;
}

namespace {

// 读 .app 内某个本地化 InfoPlist.strings 的键值。InfoPlist.strings 可能是二进制 plist，
// 交给 CFPropertyList 解析；手写文本解析会在二进制档上直接失效。
std::string 读应用包本地化串(const std::string& 资源目录, const std::string& 本地化,
                             CFStringRef 键) {
    if (本地化.empty()) {
        return {};
    }
    const std::string 文件路径 = 资源目录 + "/" + 本地化 + ".lproj/InfoPlist.strings";
    std::string 结果;
    /* CFReadStream 在宿主进程里实测打不开 Desktop 下的 InfoPlist.strings（探针进程却正常），
       改为自己读字节再交 CFPropertyListCreateWithData：不依赖流状态，二进制/XML 都能解。 */
    std::ifstream 输入(文件路径, std::ios::binary);
    if (输入) {
        std::string 字节((std::istreambuf_iterator<char>(输入)), std::istreambuf_iterator<char>());
        if (!字节.empty()) {
            CFDataRef 数据 = CFDataCreate(kCFAllocatorDefault,
                reinterpret_cast<const UInt8*>(字节.data()), static_cast<CFIndex>(字节.size()));
            if (数据 != nullptr) {
                CFPropertyListRef 表 = CFPropertyListCreateWithData(
                    kCFAllocatorDefault, 数据, kCFPropertyListImmutable, nullptr, nullptr);
                if (表 != nullptr) {
                    if (CFGetTypeID(表) == CFDictionaryGetTypeID()) {
                        CFTypeRef 值 = CFDictionaryGetValue(static_cast<CFDictionaryRef>(表), 键);
                        if (值 != nullptr && CFGetTypeID(值) == CFStringGetTypeID()) {
                            结果 = CFString转UTF8(static_cast<CFStringRef>(值));
                        }
                    }
                    CFRelease(表);
                }
                CFRelease(数据);
            }
        }
    }
    return 结果;
}

// Spotlight 的 kMDItemDisplayName 是 Finder 实际显示名：系统应用（Automator、Books）
// 的本地化名不在包内 InfoPlist.strings，只有这里能拿到“自动操作”“图书”。
std::string 读Spotlight显示名(const std::string& 路径) {
    if (路径.empty()) {
        return {};
    }
    CFURLRef 地址 = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(路径.data()),
        static_cast<CFIndex>(路径.size()), true);
    if (地址 == nullptr) {
        return {};
    }
    std::string 结果;
    MDItemRef 项 = MDItemCreateWithURL(kCFAllocatorDefault, 地址);
    CFRelease(地址);
    if (项 != nullptr) {
        CFTypeRef 值 = MDItemCopyAttribute(项, kMDItemDisplayName);
        if (值 != nullptr) {
            if (CFGetTypeID(值) == CFStringGetTypeID()) {
                结果 = CFString转UTF8(static_cast<CFStringRef>(值));
            }
            CFRelease(值);
        }
        CFRelease(项);
    }
    return 结果;
}

}  // namespace

std::string 读应用包显示名(const std::string& 包路径, bool* 显示名命中) {
    if (显示名命中 != nullptr) {
        *显示名命中 = false;
    }
    if (小写后缀(包路径) != "app") {
        return {};
    }
    CFURLRef 地址 = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(包路径.data()),
        static_cast<CFIndex>(包路径.size()), true);
    if (地址 == nullptr) {
        return {};
    }
    CFBundleRef 包 = CFBundleCreate(kCFAllocatorDefault, 地址);
    CFRelease(地址);
    if (包 == nullptr) {
        return {};
    }
    CFTypeRef 信息值 = CFBundleGetValueForInfoDictionaryKey(包, CFSTR("CFBundleDisplayName"));
    std::string 回退;
    if (信息值 != nullptr && CFGetTypeID(信息值) == CFStringGetTypeID()) {
        回退 = CFString转UTF8(static_cast<CFStringRef>(信息值));
    }
    if (回退.empty()) {
        信息值 = CFBundleGetValueForInfoDictionaryKey(包, CFSTR("CFBundleName"));
        if (信息值 != nullptr && CFGetTypeID(信息值) == CFStringGetTypeID()) {
            回退 = CFString转UTF8(static_cast<CFStringRef>(信息值));
        }
    }
    /* 系统当前语言下的 InfoPlist.strings 才是 Finder/启动台显示的名字。CFBundle 的
       CopyLocalizedString 在这个场景会落回 Base.lproj（Safari → “Safari”），必须自己按
       AppleLanguages 排序后逐档读（zh_CN → “Safari浏览器”）。 */
    std::string 结果;
    CFArrayRef 全部本地化 = CFBundleCopyBundleLocalizations(包);
    CFArrayRef 偏好 = static_cast<CFArrayRef>(
        CFPreferencesCopyAppValue(CFSTR("AppleLanguages"), kCFPreferencesAnyApplication));
    CFArrayRef 候选 = nullptr;
    if (全部本地化 != nullptr) {
        候选 = CFBundleCopyLocalizationsForPreferences(全部本地化, 偏好);
    }
    if (候选 != nullptr) {
        const std::string 资源目录 = 包路径 + "/Contents/Resources";
        const CFIndex 数量 = CFArrayGetCount(候选);
        for (CFIndex i = 0; i < 数量 && 结果.empty(); ++i) {
            CFStringRef 项 = static_cast<CFStringRef>(CFArrayGetValueAtIndex(候选, i));
            if (项 == nullptr || CFGetTypeID(项) != CFStringGetTypeID()) {
                continue;
            }
            const std::string 本地化 = CFString转UTF8(项);
            结果 = 读应用包本地化串(资源目录, 本地化, CFSTR("CFBundleDisplayName"));
            if (结果.empty()) {
                结果 = 读应用包本地化串(资源目录, 本地化, CFSTR("CFBundleName"));
            }
        }
    }
    if (候选 != nullptr) {
        CFRelease(候选);
    }
    if (偏好 != nullptr) {
        CFRelease(偏好);
    }
    if (全部本地化 != nullptr) {
        CFRelease(全部本地化);
    }
    if (!结果.empty() && 显示名命中 != nullptr) {
        *显示名命中 = true;
    }
    if (结果.empty()) {
        结果 = 读Spotlight显示名(包路径);
        if (!结果.empty() && 显示名命中 != nullptr) {
            *显示名命中 = true;
        }
    }
    if (结果.empty()) {
        结果 = 回退;
    }
    CFRelease(包);
    return 结果;
}

namespace {

// macOS 的 Finder 本地化目录名写在目录内的 .localized：一行语言标记、下一行显示名。
// 语言顺序取 AppleLanguages，取不到再退 LANG/LC_ALL/LC_MESSAGES；都没有时用 en，再没有用第一条。
std::string 规范化语言标记(std::string_view 文本) {
    std::string 结果;
    结果.reserve(文本.size());
    for (char 字符 : 文本) {
        if (字符 == '_') {
            结果.push_back('-');
        } else if (字符 >= 'A' && 字符 <= 'Z') {
            结果.push_back(static_cast<char>(字符 - 'A' + 'a'));
        } else {
            结果.push_back(字符);
        }
    }
    return 结果;
}

std::vector<std::string> 取语言偏好() {
    std::vector<std::string> 结果;
    CFArrayRef 数组 = static_cast<CFArrayRef>(
        CFPreferencesCopyAppValue(CFSTR("AppleLanguages"), kCFPreferencesAnyApplication));
    if (数组 != nullptr && CFGetTypeID(数组) == CFArrayGetTypeID()) {
        const CFIndex 数 = CFArrayGetCount(数组);
        for (CFIndex i = 0; i < 数; ++i) {
            CFStringRef 项 = static_cast<CFStringRef>(CFArrayGetValueAtIndex(数组, i));
            if (项 != nullptr && CFGetTypeID(项) == CFStringGetTypeID()) {
                结果.push_back(规范化语言标记(CFString转UTF8(项)));
            }
        }
    }
    if (数组 != nullptr) {
        CFRelease(数组);
    }
    for (const char* 变量 : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* 值 = std::getenv(变量);
        if (值 == nullptr || *值 == '\0') {
            continue;
        }
        std::string 语言 = 规范化语言标记(值);
        const std::size_t 点 = 语言.find('.');
        if (点 != std::string::npos) {
            语言.erase(点);
        }
        const std::size_t 修饰 = 语言.find('@');
        if (修饰 != std::string::npos) {
            语言.erase(修饰);
        }
        if (!语言.empty() && 语言 != "c" && 语言 != "posix") {
            结果.push_back(std::move(语言));
        }
    }
    return 结果;
}

std::string 本地化去空白(std::string_view 文本) {
    std::size_t 左 = 0;
    std::size_t 右 = 文本.size();
    while (左 < 右 && (文本[左] == ' ' || 文本[左] == '\t' || 文本[左] == '\r')) {
        ++左;
    }
    while (右 > 左 && (文本[右 - 1] == ' ' || 文本[右 - 1] == '\t' || 文本[右 - 1] == '\r')) {
        --右;
    }
    return std::string(文本.substr(左, 右 - 左));
}

}  // namespace

std::string 读本地化目录名(const std::string& 目录) {
    std::ifstream 流(目录 + "/.localized", std::ios::binary);
    if (!流) {
        return {};
    }
    std::vector<std::string> 行;
    std::string 文本;
    bool 第一行 = true;
    while (std::getline(流, 文本)) {
        if (第一行) {
            第一行 = false;
            if (文本.size() >= 3 && static_cast<unsigned char>(文本[0]) == 0xEF &&
                static_cast<unsigned char>(文本[1]) == 0xBB &&
                static_cast<unsigned char>(文本[2]) == 0xBF) {
                文本.erase(0, 3);
            }
        }
        文本 = 本地化去空白(文本);
        if (!文本.empty()) {
            行.push_back(std::move(文本));
        }
    }
    if (行.size() < 2) {
        return {};
    }
    const std::vector<std::string> 偏好 = 取语言偏好();
    std::string 首选;
    std::string 英文;
    std::string 第一个;
    for (std::size_t i = 0; i + 1 < 行.size(); i += 2) {
        const std::string 语言 = 规范化语言标记(行[i]);
        const std::string 名 = 行[i + 1];
        if (第一个.empty()) {
            第一个 = 名;
        }
        if (语言 == "en" && 英文.empty()) {
            英文 = 名;
        }
        if (首选.empty()) {
            for (const auto& 希望 : 偏好) {
                if (希望 == 语言) {
                    首选 = 名;
                    break;
                }
                const std::size_t 下划线 = 希望.find('-');
                const std::size_t 分割 = 语言.find('-');
                const std::string 希望基 = 下划线 == std::string::npos ? 希望 : 希望.substr(0, 下划线);
                const std::string 语言基 = 分割 == std::string::npos ? 语言 : 语言.substr(0, 分割);
                if (希望基 == 语言基) {
                    首选 = 名;
                    break;
                }
            }
        }
    }
    if (!首选.empty()) {
        return 首选;
    }
    return !英文.empty() ? 英文 : 第一个;
}

namespace {

// NSWorkspace 的逐类型图标还没接；先用 CoreTypes 的通用图标兜底，至少不再空列。
// 这只是“文件/文件夹/应用”三档，不等于 Finder 按 UTI 返回的类型图标。
bool 读系统通用图标(bool 是目录, const std::string& 后缀, int 期望边长,
                     std::vector<unsigned char>& PNG) {
    const char* 名 = 是目录 ? "GenericFolderIcon.icns"
                            : (后缀 == "app" ? "GenericApplicationIcon.icns"
                                             : "GenericDocumentIcon.icns");
    return 读ICNS图标("/System/Library/CoreServices/CoreTypes.bundle/Contents/Resources/" +
                           std::string(名),
                       期望边长, PNG);
}
#endif

}  // namespace

// 主题查找是"按候选路径逐个 stat"，一次未命中要试 8 主题 × 4 根 × 10 尺寸 × 候选
// ≈ 640 次 stat（实测 540ms/新后缀）。这里把"目录里有哪些文件"按目录缓存：
// 同一目录只 opendir 一次，之后按名字查表（一次查找 O(1)），不存在的组合不再 stat。
class POSIX图标提供器 final : public 图标提供器 {
public:
    bool 取图标(std::string_view 路径, int 边长, std::vector<unsigned char>& PNG) override {
        PNG.clear();
        if (路径.empty()) {
            return false;
        }
        const std::string 完整路径(路径);
        const int 期望 = 边长 > 0 ? 边长 : 48;
        // 图标包优先：让从另一平台迁来的同一批文件拿到同一枚图标（见 查图标包）。
        if (查图标包(完整路径, 期望, PNG)) {
            return true;
        }
        struct stat 信息 {};
        const bool 存在 = ::stat(完整路径.c_str(), &信息) == 0;
        const bool 是目录 = 存在 && S_ISDIR(信息.st_mode);
        const std::string 后缀 = 小写后缀(完整路径);
        bool 是程序 = false;
        if (存在 && !是目录) {
            是程序 = (信息.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0;
        }
#if defined(__APPLE__)
        // Mac 原生图标：.icns 文件直接解析；.app 包从 Contents/Resources/*.icns 取。
        // 这两条优先于 Freedesktop 主题，避免主题里没有对应图标时 App 只剩通用图。
        if (后缀 == "icns" && 读ICNS图标(完整路径, 期望, PNG)) {
            return true;
        }
        if (是目录 && 后缀 == "app" && 读应用包图标(完整路径, 期望, PNG)) {
            return true;
        }
#endif
        std::vector<std::string> 候选;
        std::string 类别 = "mimetypes";
        if (是目录) {
            候选 = {"folder"};
            类别 = "places";
        } else {
            if (后缀 == "pdf") {
                候选 = {"application-pdf", "x-office-document", "text-x-generic"};
            } else if (后缀 == "doc" || 后缀 == "docx" || 后缀 == "odt" ||
                       后缀 == "rtf") {
                候选 = {"x-office-document", "application-msword", "text-x-generic"};
            } else if (后缀 == "xls" || 后缀 == "xlsx" || 后缀 == "ods" ||
                       后缀 == "csv" || 后缀 == "tsv") {
                候选 = {"x-office-spreadsheet", "text-x-generic"};
            } else if (后缀 == "ppt" || 后缀 == "pptx" || 后缀 == "odp") {
                候选 = {"x-office-presentation", "text-x-generic"};
            } else if (后缀 == "jpg" || 后缀 == "jpeg" || 后缀 == "png" ||
                       后缀 == "gif" || 后缀 == "bmp" || 后缀 == "webp" ||
                       后缀 == "svg" || 后缀 == "ico") {
                候选 = {"image-x-generic"};
            } else if (后缀 == "mp3" || 后缀 == "wav" || 后缀 == "flac" ||
                       后缀 == "ogg" || 后缀 == "m4a" || 后缀 == "aac") {
                候选 = {"audio-x-generic"};
            } else if (后缀 == "mp4" || 后缀 == "mkv" || 后缀 == "avi" ||
                       后缀 == "mov" || 后缀 == "webm" || 后缀 == "wmv") {
                候选 = {"video-x-generic"};
            } else if (后缀 == "zip" || 后缀 == "rar" || 后缀 == "7z" ||
                       后缀 == "tar" || 后缀 == "gz" || 后缀 == "bz2" ||
                       后缀 == "xz") {
                候选 = {"package-x-generic", "application-x-archive"};
            } else if (后缀 == "exe" || 后缀 == "msi" || 后缀 == "app" ||
                       后缀 == "appimage" || 是程序) {
                候选 = {"application-x-executable", "text-x-generic"};
            } else {
                候选 = {"text-x-generic", "text-plain"};
            }
        }
        // 通用文件图标兜底：Adwaita 等主题把每类图标的 16px PNG 省略，只留
        // application-x-generic.png（text-x-generic 只有 scalable SVG）。
        // 不加这一档，文本/图片/压缩等行在 Linux 上图标恒为空。
        if (!是目录 && !候选.empty() &&
            std::find(候选.begin(), 候选.end(), "application-x-generic") == 候选.end()) {
            候选.push_back("application-x-generic");
        }
#if defined(__linux__)
        // .desktop 的 Icon= 指向启动器图标：绝对路径直接读，图标名走 apps 主题目录。
        // 找不到时继续走通用文件图标，不把整行图标留空。
        if (!是目录 && 后缀 == "desktop") {
            std::string 图标;
            读桌面入口显示名(完整路径, &图标);
            if (!图标.empty()) {
                if (图标.front() == '/') {
                    if (读PNG文件(图标, PNG)) {
                        return true;
                    }
                    PNG.clear();
                } else if (图标.find('/') == std::string::npos) {
                    const std::string 应用键 = "apps:" + 图标 + ":" + std::to_string(期望);
                    {
                        std::lock_guard<std::mutex> 锁(缓存().锁);
                        const auto 命中 = 缓存().命中.find(应用键);
                        if (命中 != 缓存().命中.end()) {
                            PNG = 命中->second;
                            return !PNG.empty();
                        }
                        if (缓存().未命中.find(应用键) != 缓存().未命中.end()) {
                            图标.clear();
                        }
                    }
                    if (!图标.empty() && 查找Freedesktop图标({图标}, "apps", 期望, PNG)) {
                        std::lock_guard<std::mutex> 锁(缓存().锁);
                        if (缓存().命中.size() < 256) {
                            缓存().命中[应用键] = PNG;
                        }
                        return true;
                    }
                    if (!图标.empty()) {
                        std::lock_guard<std::mutex> 锁(缓存().锁);
                        if (缓存().未命中.size() < 256) {
                            缓存().未命中.insert(应用键);
                        }
                    }
                    PNG.clear();
                }
            }
        }
#endif
        const std::string 缓存键 = 类别 + ":" + 候选.front() + ":" + std::to_string(期望);
        {
            std::lock_guard<std::mutex> 锁(缓存().锁);
            const auto 命中 = 缓存().命中.find(缓存键);
            if (命中 != 缓存().命中.end()) {
                PNG = 命中->second;
                return !PNG.empty();
            }
            if (缓存().未命中.find(缓存键) != 缓存().未命中.end()) {
                return false;
            }
        }
        const auto 成功返回 = [&]() {
            std::lock_guard<std::mutex> 锁(缓存().锁);
            if (缓存().命中.size() < 256) {
                缓存().命中[缓存键] = PNG;
            }
            return true;
        };
        const auto 失败返回 = [&]() {
            std::lock_guard<std::mutex> 锁(缓存().锁);
            if (缓存().未命中.size() < 256) {
                缓存().未命中.insert(缓存键);
            }
            return false;
        };
        if (查找Freedesktop图标(候选, 类别, 期望, PNG)) {
            return 成功返回();
        }
#if defined(__APPLE__)
        if (读系统通用图标(是目录, 后缀, 期望, PNG)) {
            return 成功返回();
        }
#endif
        return 失败返回();
    }

private:
    // 与 Windows 提供器同构：缓存必须是进程级 static（跨实例共享）。
    // 曾是成员 → 结果层每个图标任务都新建一个提供器实例，缓存永远为空，
    // 每个未命中行都重扫"8 主题 × 4 根目录 × 10 尺寸 × 候选"（实测 540ms/行）。
    struct 缓存集合 {
        std::mutex 锁;
        std::unordered_map<std::string, std::vector<unsigned char>> 命中;
        std::unordered_set<std::string> 未命中;
    };
    static 缓存集合& 缓存() {
        static 缓存集合 实例;
        return 实例;
    }

public:
    std::size_t 取缓存内存() const {
        std::lock_guard<std::mutex> 锁(缓存().锁);
        std::size_t 字节 = 0;
        for (const auto& 项 : 缓存().命中) 字节 += 项.second.size() + 项.first.size();
        for (const auto& 项 : 缓存().未命中) 字节 += 项.size() + 32;
        return 字节;
    }
};

std::unique_ptr<图标提供器> 创建图标提供器() { return std::make_unique<POSIX图标提供器>(); }
std::size_t 取图标提供器缓存内存() { return POSIX图标提供器().取缓存内存(); }

}  // namespace 迅捷搜::平台
