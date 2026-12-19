// 平台/Unix/盘符枚举_POSIX.cpp
// D-152：把 POSIX 目录项包装成与 Windows $MFT 同形的 MFT记录，复用 索引/盘符枚举器
// 的归一化/父回填/评分回填整条链，避免 ScanPath 在 POSIX 上另走一条只写基础字段的旁路。
#include "盘符枚举_POSIX.h"
#include "POSIX编号.h"
#include "POSIX属性.h"
#include "POSIX时间.h"

#include "../../评分/文件评分器.h"

#include <filesystem>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::平台::Unix {
namespace {

std::int64_t 转FILETIME(const timespec& 时间) noexcept {
    if (时间.tv_sec == 0 && 时间.tv_nsec == 0) return 0;
    return (static_cast<std::int64_t>(时间.tv_sec) + 11644473600LL) * 10000000LL +
           static_cast<std::int64_t>(时间.tv_nsec) / 100;
}

/* 整卷根 "/" 下只跳过“挂载点/伪文件系统/系统缓存”整棵子树：这些目录里的条目
   要么属于别的卷（重复入库），要么读取会失败（VMware 共享目录 I/O error 实测会
   把 recursive_directory_iterator 直接终止，导致后面的 /Users、/Applications 全丢）。
   跳过的是子树，目录自身的行仍由调用方照常入库。 */
bool 根下应跳过整棵子树(const std::filesystem::path& 路径) {
    const std::string 文本 = 路径.lexically_normal().string();
#if defined(__APPLE__)
    static const char* const 跳过[] = {
        "/Volumes", "/System/Volumes", "/dev", "/Network",
        "/.Spotlight-V100", "/.fseventsd", "/.DocumentRevisions-V100", "/.Trashes",
        "/private/var/vm"
    };
#else
    static const char* const 跳过[] = {
        "/proc", "/sys", "/dev", "/run"
    };
#endif
    for (const char* 项 : 跳过) {
        if (文本 == 项) return true;
    }
    return false;
}

void 填记录(迅捷搜::索引::MFT记录& 记录, const std::filesystem::path& 路径,
            const 文件状态& 状态, std::int64_t 编号, std::int64_t 父编号, bool 视为包) {
    const bool 实际目录 = S_ISDIR(状态.基础.st_mode);
    记录.flags = static_cast<std::uint16_t>(
        0x0001u | ((实际目录 && !视为包) ? 0x0002u : 0u));
    记录.有效 = true;
    记录.目录 = 实际目录 && !视为包;
    记录.扩展记录 = false;
    记录.标准信息存在 = true;
    记录.文件编号 = 编号;
    记录.源文件编号 = 编号;
    // X2：真实 birth time（statx btime）；文件系统不支持时为 0（不可用），不再用 st_ctim 冒充。
    记录.标准创建时间 = 创建时间FILETIME(状态);
    记录.标准修改时间 = 转FILETIME(修改时间(状态.基础));
    记录.标准访问时间 = 转FILETIME(访问时间(状态.基础));
    const std::uint32_t 属性 = 文件属性位(路径.string(), 状态.基础);
    记录.标准文件属性 = static_cast<std::int32_t>(视为包 ? (属性 & ~std::uint32_t{0x10}) : 属性);
    记录.文件大小 = (记录.目录 || 视为包) ? 0 : static_cast<std::int64_t>(状态.基础.st_size);

    迅捷搜::索引::MFT文件名项 名项;
    名项.父目录编号 = 父编号;
    名项.创建时间 = 记录.标准创建时间;
    名项.修改时间 = 记录.标准修改时间;
    名项.访问时间 = 记录.标准访问时间;
    名项.文件属性 = 记录.标准文件属性;
    名项.命名空间 = 1;
    名项.文件名 = 路径.filename().string();
    if (!名项.文件名.empty()) {
        记录.属性.push_back(std::move(名项));
    }
}

}  // namespace

bool 枚举目录_POSIX(迅捷搜::存储::数据库内存& 内存, 迅捷搜::存储::名字池& 名字,
                   迅捷搜::索引::索引集合& 索引, std::string_view 根路径,
                   const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                   迅捷搜::索引::盘符枚举结果& 结果, std::string& 错误) {
    结果 = 迅捷搜::索引::盘符枚举结果{};
    错误.clear();
    std::string 根文本(根路径);
    while (根文本.size() > 1 && 根文本.back() == '/') {
        根文本.pop_back();
    }
    if (根文本.empty() || 根文本.front() != '/') {
        错误 = "根路径不是绝对路径";
        return false;
    }

    评分::文件评分器 评分器;  // POSIX 无 Windows 的 SystemRoot 等环境评分输入
    迅捷搜::索引::盘符枚举器 枚举器(内存, 名字, 索引, 评分器);

    const 迅捷搜::索引::MFT记录驱动 驱动 = [&](const std::function<bool(
            const 迅捷搜::索引::MFT记录&, std::size_t, std::size_t)>& 回调) {
        struct 待遍历 {
            std::filesystem::path 路径;
            std::int64_t 编号;
        };
        /* 显式栈 DFS，而不是 recursive_directory_iterator：后者在遇到一个读不了的
           子树（VMware 共享目录 / 受保护目录）时 increment(ec) 会把迭代器直接置 end，
           整盘扫描提前结束，后面的 /Users、/Applications 全丢。这里出错只丢当前目录，
           栈里其它目录继续。 */
        // D-462：根行是无 MFT 的路径托管号，DFS 顶层子项的父编号必须用本次实际根编号，
        // 不能再写 NTFS 根常量（否则父链断裂、顶层项会被当孤儿清掉）。
        std::vector<待遍历> 栈;
        栈.push_back({std::filesystem::path(根文本), 枚举器.根编号()});
        std::size_t 序号 = 0;
        std::error_code 错误码;
        while (!栈.empty()) {
            if (是否停止 && 是否停止()) return true;
            const 待遍历 当前 = 栈.back();
            栈.pop_back();
            std::filesystem::directory_iterator 迭代(
                当前.路径, std::filesystem::directory_options::skip_permission_denied, 错误码);
            if (错误码) {
                if (当前.路径 == std::filesystem::path(根文本)) {
                    错误 = "打开根目录失败";
                    return false;
                }
                错误码.clear();
                continue;
            }
            for (; 迭代 != std::filesystem::directory_iterator(); 迭代.increment(错误码)) {
                if (错误码) {
                    错误码.clear();
                    break;
                }
                if (是否停止 && 是否停止()) return true;
                const std::filesystem::path 路径 = 迭代->path();
                const bool 是符号链接 = 迭代->is_symlink(错误码);
                错误码.clear();
                文件状态 状态 {};
                if (!取文件状态(路径.c_str(), true, 状态)) {
                    continue;  // 竞态删除/无权限：跳过，不使整段回滚
                }
                const bool 实际目录 = S_ISDIR(状态.基础.st_mode);
                if (!实际目录 && !S_ISREG(状态.基础.st_mode)) {
                    continue;  // FIFO/socket/设备不是可搜索文件；FIFO 还会把正文读取卡死
                }
                const bool 包目录 = 实际目录 && Unix::是包目录名(路径.filename().string());
                const bool 是目录 = 实际目录 && !包目录;
                // 文件编号必须用链接自身的 lstat inode：若沿用目标 inode，指向真实目录的符号链接
                // 会与目标目录撞号并覆盖目录编号→ID 映射，把目标的子项挂到链接名下（D-464）。
                std::uint64_t 编号设备 = static_cast<std::uint64_t>(状态.基础.st_dev);
                std::uint64_t 编号inode = static_cast<std::uint64_t>(状态.基础.st_ino);
                if (是符号链接) {
                    文件状态 链接状态 {};
                    if (!取文件状态(路径.c_str(), false, 链接状态)) {
                        continue;
                    }
                    编号设备 = static_cast<std::uint64_t>(链接状态.基础.st_dev);
                    编号inode = static_cast<std::uint64_t>(链接状态.基础.st_ino);
                }
                const std::int64_t 编号 = POSIX合成编号(编号设备, 编号inode);

                迅捷搜::索引::MFT记录 记录;
                填记录(记录, 路径, 状态, 编号, 当前.编号, 包目录);
                if (记录.属性.empty()) {
                    continue;  // 根自身等无名记录：根行已由 开始盘符 写入
                }
                if (!回调(记录, 序号++, 0)) {
                    return true;  // 调用方停止：整体仍算正常跑完，由结果.已停止判定
                }
                if (是目录 && !是符号链接 &&
                    !根下应跳过整棵子树(路径)) {
                    栈.push_back({路径, 编号});
                }
            }
        }
        return true;
    };

    结果 = 枚举器.枚举分区(根文本, 驱动, 是否停止, 当前时间);
    if (!结果.成功) {
        错误 = 结果.已停止 ? "用户停止" : (结果.读盘失败 ? "读盘失败" : "入库失败（回滚）");
        return false;
    }
    return true;
}

}  // namespace 迅捷搜::平台::Unix
