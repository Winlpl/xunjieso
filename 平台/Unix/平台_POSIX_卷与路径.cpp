// 平台/Unix/平台_POSIX_卷与路径.cpp
// POSIX 卷枚举、卷类型识别、路径语义与卷提供器；与 平台_POSIX.cpp 同属 Linux/macOS 共用实现。
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/vfs.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"
#include "POSIX系统内部挂载.h"
#include "平台_POSIX_卷内部.h"

namespace 迅捷搜::平台 {

namespace {
// 需要排除的伪文件系统类型（不参与文件索引）
bool 是伪文件系统(const std::string& 类型) {
    static const char* const 排除表[] = {
        "proc", "sysfs", "tmpfs", "devtmpfs", "devpts", "cgroup", "cgroup2", "pstore",
        "securityfs", "debugfs", "tracefs", "configfs", "fusectl", "mqueue", "hugetlbfs",
        "nsfs", "bpf", "autofs", "binfmt_misc", "efivarfs", "rpc_pipefs", "devfs",
    };
    for (const char* 项 : 排除表) {
        if (类型 == 项) {
            return true;
        }
    }
    return false;
}

struct 挂载项 {
    std::string 设备;
    std::string 挂载点;
    std::string 类型;
    std::uint32_t 标志 = 0;
};

// /proc/mounts 把空格等字符写成 \040 这类三位八进制；不反转义会把挂载点拆错。
std::string 反转义挂载字段(const std::string& 源) {
    std::string 结果;
    结果.reserve(源.size());
    for (std::size_t i = 0; i < 源.size(); ++i) {
        if (源[i] == '\\' && i + 3 < 源.size() && 源[i + 1] >= '0' && 源[i + 1] <= '7' &&
            源[i + 2] >= '0' && 源[i + 2] <= '7' && 源[i + 3] >= '0' && 源[i + 3] <= '7') {
            const int 字节 = (源[i + 1] - '0') * 64 + (源[i + 2] - '0') * 8 + (源[i + 3] - '0');
            结果.push_back(static_cast<char>(字节));
            i += 3;
        } else {
            结果.push_back(源[i]);
        }
    }
    return 结果;
}

bool 是网络文件系统(const std::string& 类型) {
    static const char* const 网络表[] = {
        "cifs", "smb3", "smbfs", "nfs", "nfs4", "sshfs", "fuse.sshfs", "afs", "9p",
        "davfs", "fuse.davfs2", "ceph", "glusterfs", "lustre", "webdav",
    };
    for (const char* 项 : 网络表) {
        if (类型 == 项) {
            return true;
        }
    }
    return false;
}

bool 是光盘文件系统(const std::string& 类型) {
    return 类型 == "iso9660" || 类型 == "udf" || 类型 == "cd9660";
}

#if !defined(__APPLE__)
// Linux 的 removable 位在 /sys/class/block/<设备>/removable；分区目录不一定带该文件，
// 因此先试设备自身，再去掉分区后缀试父设备（sdb1→sdb、nvme0n1p1→nvme0n1）。
bool 读可移动标志(const std::string& 设备名) {
    if (设备名.empty()) {
        return false;
    }
    std::ifstream 流("/sys/class/block/" + 设备名 + "/removable");
    int 值 = 0;
    return (流 >> 值) && 值 != 0;
}

std::string 块设备父名(const std::string& 设备名) {
    std::size_t 尾 = 设备名.size();
    while (尾 > 0 && std::isdigit(static_cast<unsigned char>(设备名[尾 - 1]))) {
        --尾;
    }
    if (尾 == 设备名.size() || 尾 == 0) {
        return {};
    }
    std::string 父 = 设备名.substr(0, 尾);
    if (父.size() > 1 && 父.back() == 'p' &&
        (父.rfind("nvme", 0) == 0 || 父.rfind("mmcblk", 0) == 0)) {
        父.pop_back();
    }
    return 父;
}

bool 是块设备可移动(const std::string& 设备) {
    if (设备.rfind("/dev/", 0) != 0) {
        return false;
    }
    const std::string 设备名 = 设备.substr(5);
    if (设备名.empty() || 设备名.find('/') != std::string::npos) {
        return false;
    }
    if (读可移动标志(设备名)) {
        return true;
    }
    const std::string 父名 = 块设备父名(设备名);
    return !父名.empty() && 父名 != 设备名 && 读可移动标志(父名);
}
#endif

卷类型 识别卷类型(const 挂载项& 项) {
#if defined(__APPLE__)
    if ((项.标志 & MNT_LOCAL) == 0) {
        return 卷类型::网络;
    }
#else
    if (是网络文件系统(项.类型)) {
        return 卷类型::网络;
    }
#endif
    if (是光盘文件系统(项.类型)) {
        return 卷类型::光驱;
    }
#if defined(__APPLE__)
    // macOS 没有统一的 removable 位；/Volumes/* 是 Finder 的“外接/可推出”区，
    // 网络卷已在上面先判掉，这里把其余外接挂载归为可移动。
    if (项.挂载点.rfind("/Volumes/", 0) == 0) {
        return 卷类型::可移动;
    }
#else
    if (是块设备可移动(项.设备)) {
        return 卷类型::可移动;
    }
#endif
    return 卷类型::固定;
}

#if defined(__APPLE__)
// APFS 把系统卷拆成 /、/System/Volumes/Data、Preboot、VM 等；对用户只有一个“系统盘”。
// Data 通过 firmlink 出现在 /Users、/Applications 等路径下，不能再占一个盘符；其余内部卷也不该
// 出现在“我的电脑”里。隐藏的 /Volumes/.timemachine 是本地快照挂载，同样不占槽位。
// 判定实现见 POSIX系统内部挂载.h（目录遍历共用同一入口）。
#endif

// 同一张挂载表给 卷提供器 / 路径语义 共用：槽位顺序、根路径、类型必须来自同一份快照，
// 否则“卷根(B) 指向 /mnt/B”这类映射会和枚举结果漂移。
std::vector<挂载项> 枚举本机挂载项() {
    std::vector<挂载项> 结果;
    std::unordered_set<std::string> 已见;
#if defined(__APPLE__)
    struct statfs* 表 = nullptr;
    const int 数量 = ::getmntinfo(&表, MNT_NOWAIT);
    for (int i = 0; i < 数量; ++i) {
        const struct statfs& 条目 = 表[i];
        const std::string 类型(条目.f_fstypename);
        if (类型.empty() || 是伪文件系统(类型)) {
            continue;
        }
        const std::string 挂载点(条目.f_mntonname);
        if (挂载点.empty() || 是系统内部挂载点(挂载点) || !已见.insert(挂载点).second) {
            continue;
        }
        挂载项 项;
        项.设备 = 条目.f_mntfromname;
        项.挂载点 = 挂载点;
        项.类型 = 类型;
        项.标志 = static_cast<std::uint32_t>(条目.f_flags);
        结果.push_back(std::move(项));
    }
#else
    std::ifstream 挂载表("/proc/mounts");
    std::string 行;
    std::unordered_set<std::uint64_t> 已见设备号;
    while (std::getline(挂载表, 行)) {
        std::istringstream 解析(行);
        std::string 设备;
        std::string 挂载点;
        std::string 类型;
        解析 >> 设备 >> 挂载点 >> 类型;
        if (挂载点.empty() || 类型.empty() || 是伪文件系统(类型)) {
            continue;
        }
        设备 = 反转义挂载字段(设备);
        挂载点 = 反转义挂载字段(挂载点);
        if (挂载点.empty() || !已见.insert(挂载点).second) {
            continue;
        }
        // 同一设备被 bind 到 /etc/hosts、/var/lib/... 时不应多出盘符；真分区 st_dev 各不相同。
        // 这里按 st_dev 判重而不是按设备字符串：overlay 根与宿主 bind 的设备名可能完全不同。
        struct stat 状态 {};
        if (::stat(挂载点.c_str(), &状态) == 0 &&
            !已见设备号.insert(static_cast<std::uint64_t>(状态.st_dev)).second) {
            continue;
        }
        挂载项 项;
        项.设备 = std::move(设备);
        项.挂载点 = std::move(挂载点);
        项.类型 = std::move(类型);
        结果.push_back(std::move(项));
    }
#endif
    // 容器或极简系统可能读不到挂载表：至少保留根卷，避免扫描器看到“零个卷”。
    if (结果.empty()) {
        挂载项 根;
        根.挂载点 = "/";
        根.类型 = "unknown";
        结果.push_back(std::move(根));
    }
    // 槽位 A 必须稳定指向根；其余按挂载表原序，和旧实现的 A='/' 假设一致。
    std::stable_sort(结果.begin(), 结果.end(), [](const 挂载项& 左, const 挂载项& 右) {
        return 左.挂载点 == "/" && 右.挂载点 != "/";
    });
    return 结果;
}

// 卷表按 2 秒 TTL 缓存：Linux 每路径都读 /proc/mounts 会把扫描拖成 IO 瓶颈；
// macOS getmntinfo 虽便宜，但同一份槽位序也不该在每个文件上重建。挂载变化 2 秒内可见。
std::shared_ptr<const std::vector<挂载项>> 取挂载快照(bool 强制刷新 = false) {
    static std::mutex 锁;
    static std::shared_ptr<const std::vector<挂载项>> 缓存;
    static std::chrono::steady_clock::time_point 上次刷新;
    const auto 现在 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> 保护(锁);
        if (!强制刷新 && 缓存 && 现在 - 上次刷新 < std::chrono::seconds(2)) {
            return 缓存;
        }
    }
    auto 新快照 = std::make_shared<const std::vector<挂载项>>(枚举本机挂载项());
    {
        std::lock_guard<std::mutex> 保护(锁);
        缓存 = 新快照;
        上次刷新 = 现在;
    }
    return 新快照;
}
}  // namespace

const std::unordered_set<std::string>& 取挂载点集合() {
    thread_local std::shared_ptr<const std::vector<挂载项>> 已建快照;
    thread_local std::unordered_set<std::string> 集合;
    thread_local std::chrono::steady_clock::time_point 上次检查;
    const auto 现在 = std::chrono::steady_clock::now();
    if (已建快照 == nullptr || 现在 - 上次检查 >= std::chrono::seconds(2)) {
        上次检查 = 现在;
        const auto 当前 = 取挂载快照();
        if (当前 != 已建快照) {
            已建快照 = 当前;
            集合.clear();
            集合.reserve(当前->size());
            for (const 挂载项& 项 : *当前) {
                集合.insert(项.挂载点);
            }
        }
    }
    return 集合;
}

// ============================================================================
// 2. 路径语义
// ============================================================================
#if defined(__APPLE__)
// macOS：pathconf 的 _PC_CASE_SENSITIVE 按路径所在卷返回；无此能力位的旧系统回退“不敏感”。
bool 卷大小写敏感(std::string_view 路径) {
#if defined(_PC_CASE_SENSITIVE)
    const std::string 文本(路径);
    const long 结果 = ::pathconf(文本.c_str(), _PC_CASE_SENSITIVE);
    if (结果 >= 0) {
        return 结果 != 0;
    }
#else
    (void)路径;
#endif
    return false;
}
#endif

#if defined(__linux__)
// Linux 常见“按文件名不区分大小写”的挂载类型：FAT/VFAT、exFAT、NTFS、CIFS/SMB。
// ext4/xfs/btrfs/tmpfs/overlay 等默认区分大小写；statfs 失败时按区分处理，宁可精确匹配。
bool 卷大小写敏感(std::string_view 路径) {
    struct statfs 信息 {};
    const std::string 文本(路径);
    if (::statfs(文本.c_str(), &信息) != 0) {
        return true;
    }
    switch (信息.f_type) {
        case 0x2d00:      // MSDOS_SUPER_MAGIC：FAT/VFAT
        case 0x2011BAB0:  // EXFAT_SUPER_MAGIC
        case 0x5346544e:  // NTFS_SB_MAGIC
        case 0xff534d42:  // CIFS_SUPER_MAGIC
        case 0xfe534d42:  // SMB2_SUPER_MAGIC
        case 0x517b:      // SMB_SUPER_MAGIC（旧 smbfs）
            return false;
        default:
            return true;
    }
}
#endif

class POSIX路径语义 final : public 路径语义 {
public:
    bool 大小写敏感() const override {
#if defined(__APPLE__)
        return 卷大小写敏感("/");  // 根卷（启动盘）大小写敏感；其余卷走 路径大小写敏感
#else
        return 卷大小写敏感("/");
#endif
    }
    bool 路径大小写敏感(std::string_view 路径) const override {
#if defined(__APPLE__)
        return 卷大小写敏感(路径);
#else
        return 卷大小写敏感(路径);
#endif
    }
    char 分隔符() const override { return '/'; }

    // X10（2026-12-07）：只压缩连续 '/' 与去尾部 '/'，**不解析 "." / ".."**（与接口注释一致）。
    // 要词法等价请用 std::filesystem::path::lexically_normal()。
    std::string 规范化(std::string_view 路径) const override {
        std::string 结果;
        结果.reserve(路径.size());
        for (char 字符 : 路径) {
            if (字符 == '/' && !结果.empty() && 结果.back() == '/') {
                continue;
            }
            结果.push_back(字符);
        }
        while (结果.size() > 1 && 结果.back() == '/') {
            结果.pop_back();
        }
        return 结果;
    }

    std::string 卷根(char 盘符) const override {
        if (盘符 >= 'a' && 盘符 <= 'z') {
            盘符 = static_cast<char>(盘符 - 'a' + 'A');
        }
        if (盘符 < 'A' || 盘符 > 'Z') {
            return {};
        }
        const auto 挂载 = 取挂载快照();
        const std::size_t 序号 = static_cast<std::size_t>(盘符 - 'A');
        if (序号 < 挂载->size()) {
            return (*挂载)[序号].挂载点;  // 与 卷提供器 同一份枚举序，B 就是真实第二个挂载点
        }
        if (盘符 == 'A') {
            return "/";  // 挂载表读不到时 枚举本机挂载项 已兜底根卷，这里只是防御
        }
        return {};  // 未知槽位不伪造 /mnt/X，调用方按“卷不存在”处理
    }

    bool 是绝对路径(std::string_view 路径) const override {
        return !路径.empty() && 路径.front() == '/';
    }

    char 取盘符(std::string_view 路径) const override {
        if (路径.empty() || 路径.front() != '/') {
            return '\0';
        }
        const auto 挂载 = 取挂载快照();
        std::size_t 最佳长度 = 0;
        char 最佳盘符 = '\0';
        for (std::size_t i = 0; i < 挂载->size(); ++i) {
            const std::string& 根 = (*挂载)[i].挂载点;
            if (根.empty() || 路径.size() < 根.size() ||
                路径.substr(0, 根.size()) != std::string_view(根)) {
                continue;
            }
            // "/mnt/data2" 不能被 "/mnt/data" 误判；根 "/" 只允许全等或后接 "/"。
            if (根 != "/" && 路径.size() > 根.size() && 路径[根.size()] != '/') {
                continue;
            }
            if (根.size() > 最佳长度) {
                最佳长度 = 根.size();
                最佳盘符 = static_cast<char>('A' + i);
            }
        }
        return 最佳盘符;
    }
};

// ============================================================================
// 3. 卷提供器（Linux /proc/mounts；macOS getmntinfo）
// ============================================================================
class POSIX卷提供器 final : public 卷提供器 {
public:
    std::vector<卷信息> 枚举卷() const override {
        const auto 挂载 = 取挂载快照(true);  // 枚举是卷变化的检测点：这里强制读一份新的
        std::vector<卷信息> 结果;
        结果.reserve(挂载->size());
        for (std::size_t i = 0; i < 挂载->size() && i < 26; ++i) {
            卷信息 信息;
            信息.盘符 = static_cast<char>('A' + i);
            信息.类型 = static_cast<int>(识别卷类型((*挂载)[i]));
            信息.根路径 = (*挂载)[i].挂载点;
            结果.push_back(std::move(信息));
        }
        return 结果;
    }

    std::uint32_t 取卷位图() const override {
        const auto 挂载 = 取挂载快照();
        std::uint32_t 位图 = 0;
        for (std::size_t i = 0; i < 挂载->size() && i < 26; ++i) {
            位图 |= (1u << i);
        }
        return 位图;  // 与 枚举卷 的槽位一一对应；POSIX 用挂载序代替 Windows 盘符位图
    }

    bool 卷存在(char 盘符) const override {
        if (盘符 >= 'a' && 盘符 <= 'z') {
            盘符 = static_cast<char>(盘符 - 'a' + 'A');
        }
        if (盘符 < 'A' || 盘符 > 'Z') {
            return false;
        }
        return static_cast<std::size_t>(盘符 - 'A') < 取挂载快照()->size();
    }
};

std::unique_ptr<路径语义> 创建路径语义() { return std::make_unique<POSIX路径语义>(); }
std::unique_ptr<卷提供器> 创建卷提供器() { return std::make_unique<POSIX卷提供器>(); }

}  // namespace 迅捷搜::平台

