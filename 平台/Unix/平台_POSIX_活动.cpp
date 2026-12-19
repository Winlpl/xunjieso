// 平台/Unix/平台_POSIX_活动.cpp
// POSIX 用户活动评分器：Linux recently-used.xbel；macOS sharedfilelist 最近文档/应用/文件夹。
#include <dirent.h>
#include <sys/stat.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"


namespace 迅捷搜::平台 {
namespace {

std::string URL解码(std::string_view 文本) {
    std::string 输出;
    输出.reserve(文本.size());
    for (std::size_t 位置 = 0; 位置 < 文本.size(); ++位置) {
        if (文本[位置] == '%' && 位置 + 2 < 文本.size()) {
            const auto 十六进制 = [](char 字符) -> int {
                if (字符 >= '0' && 字符 <= '9') return 字符 - '0';
                if (字符 >= 'a' && 字符 <= 'f') return 字符 - 'a' + 10;
                if (字符 >= 'A' && 字符 <= 'F') return 字符 - 'A' + 10;
                return -1;
            };
            const int 高 = 十六进制(文本[位置 + 1]);
            const int 低 = 十六进制(文本[位置 + 2]);
            if (高 >= 0 && 低 >= 0) {
                输出.push_back(static_cast<char>((高 << 4) | 低));
                位置 += 2;
                continue;
            }
        }
        输出.push_back(文本[位置]);
    }
    return 输出;
}

#if defined(__APPLE__)
// com.apple.sharedfilelist 的 .sfl3 是二进制 plist（NSKeyedArchiver 包装），
// 这里不猜对象结构，只递归收集其中所有 file:// 字符串和绝对路径字符串。
// 书签二进制（NSBookmark）不解析；找不到 URL 字符串时该源为空，不影响其它来源。
void 收集活动字符串(CFTypeRef 值, int 深度, std::unordered_set<std::string>& 路径) {
    if (值 == nullptr || 深度 > 8) {
        return;
    }
    const CFTypeID 类型 = CFGetTypeID(值);
    if (类型 == CFStringGetTypeID()) {
        const CFStringRef 串 = static_cast<CFStringRef>(值);
        const CFIndex 长度 = CFStringGetLength(串);
        if (长度 <= 0) {
            return;
        }
        std::string 文本(static_cast<std::size_t>(长度) * 4 + 1, '\0');
        if (!CFStringGetCString(串, 文本.data(), static_cast<CFIndex>(文本.size()),
                                kCFStringEncodingUTF8)) {
            return;
        }
        std::size_t 实际 = std::strlen(文本.c_str());
        std::string 地址 = URL解码(std::string_view(文本).substr(0, 实际));
        if (地址.rfind("file://", 0) == 0) {
            地址.erase(0, 7);
            if (地址.rfind("localhost/", 0) == 0) {
                地址.erase(0, 9);
            }
        }
        if (!地址.empty() && 地址.front() == '/') {
            路径.insert(std::move(地址));
        }
        return;
    }
    if (类型 == CFArrayGetTypeID()) {
        const CFArrayRef 数组 = static_cast<CFArrayRef>(值);
        const CFIndex 数 = CFArrayGetCount(数组);
        for (CFIndex i = 0; i < 数; ++i) {
            收集活动字符串(CFArrayGetValueAtIndex(数组, i), 深度 + 1, 路径);
        }
        return;
    }
    if (类型 == CFDictionaryGetTypeID()) {
        const CFDictionaryRef 字典 = static_cast<CFDictionaryRef>(值);
        const CFIndex 数 = CFDictionaryGetCount(字典);
        std::vector<CFTypeRef> 值列表(static_cast<std::size_t>(数));
        CFDictionaryGetKeysAndValues(字典, nullptr, 值列表.data());
        for (const auto 项 : 值列表) {
            收集活动字符串(项, 深度 + 1, 路径);
        }
    }
}

void 读共享文件列表(const std::string& 文件, std::unordered_set<std::string>& 路径) {
    std::ifstream 流(文件, std::ios::binary);
    if (!流) {
        return;
    }
    std::vector<unsigned char> 字节((std::istreambuf_iterator<char>(流)),
                                   std::istreambuf_iterator<char>());
    if (字节.empty()) {
        return;
    }
    CFDataRef 数据 = CFDataCreate(kCFAllocatorDefault, 字节.data(),
                                 static_cast<CFIndex>(字节.size()));
    if (数据 == nullptr) {
        return;
    }
    CFPropertyListRef 根 = CFPropertyListCreateWithData(kCFAllocatorDefault, 数据,
                                                       kCFPropertyListImmutable, nullptr, nullptr);
    if (根 != nullptr) {
        收集活动字符串(根, 0, 路径);
        CFRelease(根);
    }
    CFRelease(数据);
}

// 各应用自己的最近文档在 ApplicationRecentDocuments/<bundle_id>.sfl2；
// 这些文件同样是 NSKeyedArchiver plist，逐个读，收集到的路径并入同一个集合。
void 读应用最近文档(const std::string& 共享根, std::unordered_set<std::string>& 路径) {
    const std::string 目录 = 共享根 + "/com.apple.LSSharedFileList.ApplicationRecentDocuments";
    DIR* 流 = ::opendir(目录.c_str());
    if (流 == nullptr) {
        return;
    }
    while (const dirent* 项 = ::readdir(流)) {
        if (std::strcmp(项->d_name, ".") == 0 || std::strcmp(项->d_name, "..") == 0) {
            continue;
        }
        const std::string 名(项->d_name);
        const std::size_t 点 = 名.find_last_of('.');
        if (点 == std::string::npos) {
            continue;
        }
        const std::string 后缀 = 名.substr(点);
        if (后缀 != ".sfl" && 后缀 != ".sfl2" && 后缀 != ".sfl3") {
            continue;
        }
        读共享文件列表(目录 + "/" + 名, 路径);
    }
    ::closedir(流);
}

// 最近启动的应用在共享根下的 com.apple.LSSharedFileList.RecentApplications.sfl3；
// 和最近文档一样只收字符串路径，bookmark 二进制不解析。
void 读最近应用(const std::string& 共享根, std::unordered_set<std::string>& 路径) {
    for (const std::string& 后缀 : {".sfl3", ".sfl2"}) {
        读共享文件列表(共享根 + "/com.apple.LSSharedFileList.RecentApplications" + 后缀, 路径);
    }
}

// Finder 的最近文件夹在 ~/Library/Preferences/com.apple.finder.plist 的 FXRecentFolders。
// 值里既有 bookmark 二进制，也可能有 file:/// 字符串；只收能还原成绝对路径的字符串。
void 读Finder最近文件夹(const std::string& 家, std::unordered_set<std::string>& 路径) {
    const std::string 文件 = 家 + "/Library/Preferences/com.apple.finder.plist";
    std::ifstream 流(文件, std::ios::binary);
    if (!流) {
        return;
    }
    std::vector<unsigned char> 字节((std::istreambuf_iterator<char>(流)),
                                   std::istreambuf_iterator<char>());
    if (字节.empty()) {
        return;
    }
    CFDataRef 数据 = CFDataCreate(kCFAllocatorDefault, 字节.data(),
                                  static_cast<CFIndex>(字节.size()));
    if (数据 == nullptr) {
        return;
    }
    CFPropertyListRef 根 = CFPropertyListCreateWithData(kCFAllocatorDefault, 数据,
                                                        kCFPropertyListImmutable, nullptr, nullptr);
    if (根 != nullptr) {
        if (CFGetTypeID(根) == CFDictionaryGetTypeID()) {
            CFTypeRef 最近 = CFDictionaryGetValue(static_cast<CFDictionaryRef>(根),
                                                  CFSTR("FXRecentFolders"));
            if (最近 != nullptr) {
                收集活动字符串(最近, 0, 路径);
            }
        }
        CFRelease(根);
    }
    CFRelease(数据);
}
// Finder 别名文件（.alias）不是普通文件：最近列表里若记录的是别名，真正被打开的是目标。
// CFURLCreateBookmarkDataFromFile 能从别名文件读出书签数据；再解析成目标 URL。
// 读不出/损坏/非别名一律返回空，调用方保留原路径，不影响其它来源。
std::string 解析Finder别名(const std::string& 别名路径) {
    CFURLRef 别名URL = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(别名路径.data()),
        static_cast<CFIndex>(别名路径.size()), false);
    if (别名URL == nullptr) {
        return {};
    }
    CFDataRef 书签 = CFURLCreateBookmarkDataFromFile(kCFAllocatorDefault, 别名URL, nullptr);
    CFRelease(别名URL);
    if (书签 == nullptr) {
        return {};
    }
    Boolean 过期 = false;
    CFURLRef 目标URL = CFURLCreateByResolvingBookmarkData(
        kCFAllocatorDefault, 书签, kCFBookmarkResolutionWithoutUIMask, nullptr, nullptr, &过期,
        nullptr);
    CFRelease(书签);
    if (目标URL == nullptr) {
        return {};
    }
    CFStringRef 目标路径 = CFURLCopyFileSystemPath(目标URL, kCFURLPOSIXPathStyle);
    CFRelease(目标URL);
    if (目标路径 == nullptr) {
        return {};
    }
    const CFIndex 长度 = CFStringGetLength(目标路径);
    std::string 路径(static_cast<std::size_t>(长度) * 4 + 1, '\0');
    const bool 成功 = 长度 > 0 &&
                      CFStringGetCString(目标路径, 路径.data(),
                                         static_cast<CFIndex>(路径.size()),
                                         kCFStringEncodingUTF8) != false;
    CFRelease(目标路径);
    if (!成功) {
        return {};
    }
    路径.resize(std::strlen(路径.c_str()));
    return 路径;
}

// 最近列表里的 .alias 换成真实目标；解析失败的保留原条目（宁可少加分，不丢记录）。
void 展开最近别名(std::unordered_set<std::string>& 路径) {
    std::unordered_set<std::string> 展开;
    展开.reserve(路径.size());
    for (const std::string& 项 : 路径) {
        if (小写后缀(项) == "alias") {
            const std::string 目标 = 解析Finder别名(项);
            if (!目标.empty()) {
                展开.insert(目标);
                continue;
            }
        }
        展开.insert(项);
    }
    路径 = std::move(展开);
}
#endif

class POSIX用户活动评分器 final : public 用户活动评分器 {
public:
    void 刷新() override {
        std::unordered_set<std::string> 新集合;
        const std::string 家 = 家目录();
        if (!家.empty()) {
            for (const std::string& 候选 :
                 {家 + "/.local/share/recently-used.xbel", 家 + "/.recently-used.xbel"}) {
                std::ifstream 流(候选, std::ios::binary);
                if (!流) {
                    continue;
                }
                std::string 文本((std::istreambuf_iterator<char>(流)),
                                 std::istreambuf_iterator<char>());
                std::size_t 位置 = 0;
                while ((位置 = 文本.find("href=\"", 位置)) != std::string::npos) {
                    位置 += 6;
                    const std::size_t 结束 = 文本.find('"', 位置);
                    if (结束 == std::string::npos) {
                        break;
                    }
                    std::string 地址 = URL解码(std::string_view(文本).substr(位置, 结束 - 位置));
                    if (地址.rfind("file://", 0) == 0) {
                        地址.erase(0, 7);
                        if (地址.rfind("localhost/", 0) == 0) {
                            地址.erase(0, 9);  // 去掉 9 字符 "localhost"，保留根 '/'
                        }
                    }
                    if (!地址.empty() && 地址.front() == '/') {
                        新集合.insert(std::move(地址));
                    }
                    位置 = 结束 + 1;
                }
            }
        }
#if defined(__APPLE__)
        if (!家.empty()) {
            const std::string 共享目录 =
                家 + "/Library/Application Support/com.apple.sharedfilelist";
            for (const std::string& 候选 :
                 {共享目录 + "/com.apple.LSSharedFileList.RecentDocuments.sfl3",
                  共享目录 + "/com.apple.LSSharedFileList.RecentDocuments.sfl2"}) {
                读共享文件列表(候选, 新集合);
            }
            读应用最近文档(共享目录, 新集合);
            读最近应用(共享目录, 新集合);
            读Finder最近文件夹(家, 新集合);
            展开最近别名(新集合);
        }
#endif
        std::lock_guard<std::mutex> 锁(m_锁);
        m_路径 = std::move(新集合);
    }

    bool 命中(std::string_view 完整路径) const override {
        if (完整路径.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> 锁(m_锁);
        return m_路径.find(std::string(完整路径)) != m_路径.end();
    }

    std::vector<std::string> 取最近目标路径() const override {
        std::lock_guard<std::mutex> 锁(m_锁);
        return std::vector<std::string>(m_路径.begin(), m_路径.end());
    }

private:
    mutable std::mutex m_锁;
    std::unordered_set<std::string> m_路径;
};
}  // namespace

std::unique_ptr<用户活动评分器> 创建用户活动评分器() { return std::make_unique<POSIX用户活动评分器>(); }

}  // namespace 迅捷搜::平台

