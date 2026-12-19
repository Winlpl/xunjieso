// 平台/Unix/POSIX属性.h
// POSIX 文件属性位（与 Windows FILE_ATTRIBUTE_* 的宿主侧位义对齐）的唯一入口。
// 目录 0x10、只读 0x01、隐藏 0x02；Linux 的隐藏只看 '.' 前缀，
// macOS 另认 UF_HIDDEN（Finder“隐藏”/chflags hidden 设置的标志）。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <sys/stat.h>
#if defined(__APPLE__)
#include <sys/xattr.h>
#endif

namespace 迅捷搜::平台::Unix {

inline bool 名称隐藏(std::string_view 路径) {
    std::size_t 尾 = 路径.size();
    while (尾 > 1 && 路径[尾 - 1] == '/') {
        --尾;
    }
    const std::string_view 去尾 = 路径.substr(0, 尾);
    const std::size_t 斜杠 = 去尾.find_last_of('/');
    const std::size_t 起点 = 斜杠 == std::string_view::npos ? 0 : 斜杠 + 1;
    return 起点 < 去尾.size() && 去尾[起点] == '.';
}

// Finder 视为“包”的目录（.app/.framework/.photoslibrary 等）：扫描时按叶子项处理，不展开 Contents。
inline bool 是包目录名(std::string_view 名) {
#if defined(__APPLE__)
    static constexpr std::string_view 后缀表[] = {
        ".app", ".appex", ".framework", ".bundle", ".plugin", ".kext", ".xpc",
        ".qlgenerator", ".prefpane", ".saver", ".mdimporter", ".xcodeproj",
        ".xcworkspace", ".playground", ".xcarchive", ".dsym", ".pkg", ".mpkg",
        ".rtfd", ".pages", ".numbers", ".key", ".sketch", ".photoslibrary",
        ".musiclibrary", ".tvlibrary", ".imovielibrary", ".fcpbundle", ".logicx",
        ".band", ".backupbundle", ".sparsebundle",
    };
    for (const std::string_view 后缀 : 后缀表) {
        if (名.size() <= 后缀.size()) {
            continue;
        }
        const std::size_t 起点 = 名.size() - 后缀.size();
        bool 相等 = true;
        for (std::size_t i = 0; i < 后缀.size(); ++i) {
            char 字符 = 名[起点 + i];
            if (字符 >= 'A' && 字符 <= 'Z') {
                字符 = static_cast<char>(字符 - 'A' + 'a');
            }
            if (字符 != 后缀[i]) {
                相等 = false;
                break;
            }
        }
        if (相等) {
            return true;
        }
    }
#else
    (void)名;
#endif
    return false;
}

inline bool 标志隐藏(const struct stat& 状态) {
#if defined(__APPLE__) && defined(UF_HIDDEN)
    return (状态.st_flags & UF_HIDDEN) != 0;
#else
    (void)状态;
    return false;
#endif
}

// FinderInfo 的 kIsInvisible（0x4000）是 Finder“隐藏”勾选框写的位，和 UF_HIDDEN 不是同一处。
// 只在用户显式查属性时读，扫描主链不调用，避免每文件一次 xattr。
inline bool FinderInfo隐藏(std::string_view 路径) {
#if defined(__APPLE__)
    unsigned char 缓冲[32] = {};
    const ssize_t 长度 = ::getxattr(std::string(路径).c_str(), "com.apple.FinderInfo",
                                    缓冲, sizeof(缓冲), 0, 0);
    if (长度 < static_cast<ssize_t>(sizeof(缓冲))) {
        return false;
    }
    // FinderInfo: fdType(4) + fdCreator(4) + fdFlags(大端 2 字节) + ...
    return (缓冲[8] & 0x40u) != 0;  // kIsInvisible = 0x4000
#else
    (void)路径;
    return false;
#endif
}

inline std::uint32_t 文件属性位(std::string_view 路径, const struct stat& 状态,
                                bool 含FinderInfo = false) {
    std::uint32_t 属性 = S_ISDIR(状态.st_mode) ? 0x10u : 0u;
    if ((状态.st_mode & S_IWUSR) == 0) {
        属性 |= 0x01u;  // 只读
    }
    if (名称隐藏(路径) || 标志隐藏(状态) || (含FinderInfo && FinderInfo隐藏(路径))) {
        属性 |= 0x02u;  // 隐藏
    }
    return 属性;
}

}  // namespace 迅捷搜::平台::Unix
