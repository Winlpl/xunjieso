// 平台/Unix/POSIX时间.h
// POSIX 文件时间的字段名在 Linux 与 macOS 上不同：Linux 用 st_atim/st_mtim/st_ctim，
// macOS 用 st_atimespec/st_mtimespec/st_birthtimespec（创建时间是 birth time，不是 ctime）。
// 三个使用点（文件属性、目录遍历、POSIX 盘符枚举）必须共用这一份取字段入口，
// 禁止在各自文件里再写一套 #if __APPLE__，否则新增平台或改字段时必漏一处。
//
// X2（2026-12-07）：Linux 的「创建时间」原先取 st_ctim —— 那是 inode 变更时间，chmod /
// 改属主 / 增删硬链接都会改它，与创建时间语义不符（实测 chmod 后「创建时间」发生变化）。
// 现在统一走 statx(STATX_BTIME) 取真实 birth time：**一次 syscall** 同时拿齐 stat 的全部
// 基础字段 + btime，不叠加第二次 syscall（扫描热路径每文件只有一次状态查询）。
// 内核 / 文件系统 / glibc 不支持 statx 或不返回 btime 时，`有创建时间` 为假，上层写 0
// （= 创建时间不可用），**绝不再拿 st_ctim 冒充**。
#pragma once

#include <sys/stat.h>
#if defined(__linux__)
#include <fcntl.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <cstdint>

namespace 迅捷搜::平台::Unix {

inline const struct timespec& 访问时间(const struct stat& 状态) noexcept {
#if defined(__APPLE__)
    return 状态.st_atimespec;
#else
    return 状态.st_atim;
#endif
}

inline const struct timespec& 修改时间(const struct stat& 状态) noexcept {
#if defined(__APPLE__)
    return 状态.st_mtimespec;
#else
    return 状态.st_mtim;
#endif
}

// 统一状态入口的结果：`基础` 与 struct stat 同形（调用方照常读 st_mode/st_size/st_dev/st_ino）；
// `有创建时间` / `创建` 是真实 birth time（Linux=statx btime，macOS=st_birthtimespec）。
struct 文件状态 {
    struct stat 基础{};
    bool 有创建时间 = false;
    struct timespec 创建{};
};

// 取文件状态。跟随符号链接 = stat 语义（与 Windows 打开目标读属性一致）；否则 lstat 语义。
// 返回假 = 路径不存在 / 无权限 / 竞态删除，调用方按原有「跳过这一项」处理。
inline bool 取文件状态(const char* 路径, bool 跟随符号链接, 文件状态& 出) noexcept {
    出 = 文件状态{};
    if (路径 == nullptr) {
        return false;
    }
#if defined(__linux__) && defined(STATX_BTIME)
    struct statx 扩展{};
    const int 标志 = 跟随符号链接 ? 0 : AT_SYMLINK_NOFOLLOW;
    // 注意：glibc 的 struct statx 没有 stx_dev（那是内核 <linux/stat.h> 的字段名），
    // 设备号要由 stx_dev_major/minor 经 makedev 还原；STATX_DEV 宏在 glibc 2.35 也没有，
    // 而内核对 statx 总会填 major/minor，所以这里不请求该标志。
    if (::statx(AT_FDCWD, 路径, 标志, STATX_BASIC_STATS | STATX_BTIME, &扩展) == 0) {
        出.基础.st_dev = ::makedev(扩展.stx_dev_major, 扩展.stx_dev_minor);
        出.基础.st_ino = 扩展.stx_ino;
        出.基础.st_mode = 扩展.stx_mode;
        出.基础.st_nlink = 扩展.stx_nlink;
        出.基础.st_uid = 扩展.stx_uid;
        出.基础.st_gid = 扩展.stx_gid;
        出.基础.st_size = static_cast<off_t>(扩展.stx_size);
        出.基础.st_blksize = static_cast<blksize_t>(扩展.stx_blksize);
        出.基础.st_blocks = static_cast<blkcnt_t>(扩展.stx_blocks);
        // statx 的时间戳是 statx_timestamp（tv_sec + tv_nsec），不是 timespec，必须逐字段搬。
        出.基础.st_atim.tv_sec = 扩展.stx_atime.tv_sec;
        出.基础.st_atim.tv_nsec = 扩展.stx_atime.tv_nsec;
        出.基础.st_mtim.tv_sec = 扩展.stx_mtime.tv_sec;
        出.基础.st_mtim.tv_nsec = 扩展.stx_mtime.tv_nsec;
        出.基础.st_ctim.tv_sec = 扩展.stx_ctime.tv_sec;
        出.基础.st_ctim.tv_nsec = 扩展.stx_ctime.tv_nsec;
        if ((扩展.stx_mask & STATX_BTIME) != 0) {
            出.有创建时间 = true;
            出.创建.tv_sec = 扩展.stx_btime.tv_sec;
            出.创建.tv_nsec = 扩展.stx_btime.tv_nsec;
        }
        return true;
    }
    // 老内核 / 沙箱拦截（ENOSYS/EINVAL/EPERM）才回落 stat；其余错误按失败返回。
    if (errno != ENOSYS && errno != EINVAL && errno != EPERM) {
        return false;
    }
#endif
    const int 结果 = 跟随符号链接 ? ::stat(路径, &出.基础) : ::lstat(路径, &出.基础);
    if (结果 != 0) {
        return false;
    }
#if defined(__APPLE__)
    出.有创建时间 = true;
    出.创建 = 出.基础.st_birthtimespec;
#endif
    return true;
}

// 创建时间 → FILETIME（1601 起 100ns）。不可用返回 0，宿主按「创建时间不可用」处理。
inline std::int64_t 创建时间FILETIME(const 文件状态& 状态) noexcept {
    if (!状态.有创建时间) {
        return 0;
    }
    return (static_cast<std::int64_t>(状态.创建.tv_sec) + 11644473600LL) * 10000000LL +
           static_cast<std::int64_t>(状态.创建.tv_nsec) / 100;
}

// 创建时间 → Unix 毫秒（属性查询口径）。不可用返回 0。
inline std::int64_t 创建时间Unix毫秒(const 文件状态& 状态) noexcept {
    if (!状态.有创建时间) {
        return 0;
    }
    return static_cast<std::int64_t>(状态.创建.tv_sec) * 1000LL +
           static_cast<std::int64_t>(状态.创建.tv_nsec) / 1000000LL;
}

}  // namespace 迅捷搜::平台::Unix
