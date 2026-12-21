// 平台/Unix/文件属性_POSIX.cpp
// 旧源 Lua搜索:6483-6733 meta 表在 Windows 走 Shell 属性库；POSIX 没有
// propsys 等价物，这里按 POSIX 原生 stat 提供最小但真实的属性集，不做自造属性库。
// 口径与 Windows 实现保持一致：时间输出 13 位 Unix 毫秒；大小是字节；目录 IsFolder=真。
// 注意：X2（2026-12-07）起 Linux 的 DateCreated 走 statx(STATX_BTIME) 取真实 birth time；
// 文件系统不支持时返回 0（不可用），不再用 st_ctim（inode 变更时间）冒充创建时间。
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "../平台.h"
#include "POSIX属性.h"
#include "POSIX时间.h"

namespace 迅捷搜::平台 {
namespace {

std::int64_t 转Unix毫秒(const struct timespec& 时间) {
    return static_cast<std::int64_t>(时间.tv_sec) * 1000LL +
           static_cast<std::int64_t>(时间.tv_nsec) / 1000000LL;
}

// 属性名大小写不敏感（旧源 meta 表契约）；只折 ASCII，与 Windows 侧一致。
bool 相等键(std::string_view 左, std::string_view 右) {
    if (左.size() != 右.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 左.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(左[i]);
        const unsigned char b = static_cast<unsigned char>(右[i]);
        const unsigned char al = a >= 'A' && a <= 'Z' ? static_cast<unsigned char>(a + 32) : a;
        const unsigned char bl = b >= 'A' && b <= 'Z' ? static_cast<unsigned char>(b + 32) : b;
        if (al != bl) {
            return false;
        }
    }
    return true;
}

std::string 取文件名(std::string_view 路径) {
    const std::size_t 斜杠 = 路径.find_last_of('/');
    if (斜杠 == std::string_view::npos) {
        return std::string(路径);
    }
    return std::string(路径.substr(斜杠 + 1));
}

std::string 取扩展名(std::string_view 文件名) {
    const std::size_t 点 = 文件名.find_last_of('.');
    if (点 == std::string_view::npos) {
        return {};
    }
    return std::string(文件名.substr(点));
}

std::string 去尾斜杠(std::string_view 路径) {
    std::size_t 尾 = 路径.size();
    while (尾 > 1 && 路径[尾 - 1] == '/') {
        --尾;
    }
    return std::string(路径.substr(0, 尾));
}

// 父目录路径：/foo/bar → /foo；/foo → /。根自身返回 /。
std::string 取父路径(std::string_view 路径) {
    const std::string 规整 = 去尾斜杠(路径);
    const std::size_t 斜杠 = 规整.find_last_of('/');
    if (斜杠 == std::string::npos) {
        return {};
    }
    if (斜杠 == 0) {
        return "/";
    }
    return 规整.substr(0, 斜杠);
}

std::string 取父名(std::string_view 路径) {
    const std::string 父 = 取父路径(路径);
    if (父.empty() || 父 == "/") {
        return {};
    }
    return 取文件名(父);
}

bool 取状态(std::string_view 路径UTF8, Unix::文件状态& 状态) {
    if (路径UTF8.empty()) {
        return false;
    }
    // 用 stat 而不是 lstat：与 Windows 打开目标文件、读取其属性的语义一致。
    // X2：Linux 走 statx，一次 syscall 同时拿基础字段 + 真实 birth time。
    return Unix::取文件状态(std::string(路径UTF8).c_str(), true, 状态);
}

}  // namespace

bool 读取基础文件信息(std::string_view 路径UTF8, 基础文件信息& 信息) {
    Unix::文件状态 状态{};
    if (!取状态(路径UTF8, 状态)) {
        return false;
    }
    信息 = 基础文件信息{};
    信息.是目录 = S_ISDIR(状态.基础.st_mode);
    信息.大小 = 信息.是目录 ? 0 : static_cast<std::uint64_t>(状态.基础.st_size);
    // 数据库时间列是「1601 起秒」；这里按 FILETIME 口径输出，调用方统一除 10000000。
    // 创建时间 = 真实 birth time；文件系统不支持时为 0（不可用），不再拿 st_ctim 冒充。
    信息.创建时间 = Unix::创建时间FILETIME(状态);
    信息.修改时间 = (static_cast<std::int64_t>(Unix::修改时间(状态.基础).tv_sec) + 11644473600LL) * 10000000LL +
                    static_cast<std::int64_t>(Unix::修改时间(状态.基础).tv_nsec) / 100;
    信息.访问时间 = (static_cast<std::int64_t>(Unix::访问时间(状态.基础).tv_sec) + 11644473600LL) * 10000000LL +
                    static_cast<std::int64_t>(Unix::访问时间(状态.基础).tv_nsec) / 100;
    信息.属性 = Unix::文件属性位(路径UTF8, 状态.基础);
    return true;
}

bool 枚举文件硬链接路径(std::string_view, std::vector<std::string>& 完整路径列表) {
    完整路径列表.clear();
    return false;  // POSIX 同步走 API 路径轨，硬链接无稳定文件编号概念，不聚合
}

bool 路径是挂载点(std::string_view 路径UTF8) {
    if (路径UTF8.empty()) {
        return false;
    }
    const std::string 规整 = 去尾斜杠(路径UTF8);
    if (规整 == "/") {
        return true;  // POSIX 根恒是挂载点（根卷），与父目录 st_dev 比较无意义
    }
    Unix::文件状态 自身{};
    if (!取状态(规整, 自身)) {
        return false;
    }
    const std::string 父路径 = 取父路径(规整);
    if (父路径.empty()) {
        return false;
    }
    Unix::文件状态 父{};
    if (!取状态(父路径, 父)) {
        return false;
    }
    return 自身.基础.st_dev != 父.基础.st_dev;
}

// POSIX 没有 NTFS FRN / OpenFileById 概念；按ID查询恒失败。POSIX 的文件事件全部来自
// API 监听（按路径取属性），不会走到这里；即便走到，返回 false 也只让该事件按类型处置。
struct 文件属性查询::实现 {};
文件属性查询::文件属性查询() : m_实现(std::make_unique<实现>()) {}
文件属性查询::~文件属性查询() = default;
bool 文件属性查询::添加盘(char) { return false; }
void 文件属性查询::移除盘(char) {}
void 文件属性查询::清空() {}
bool 文件属性查询::查询(char, std::uint64_t, 基础文件信息&) const { return false; }
bool 文件属性查询::枚举硬链接路径(char, std::uint64_t,
                                 std::vector<std::string>& 完整路径列表) const {
    完整路径列表.clear();
    return false;
}
std::uint64_t 文件属性查询::读记录失败数(char) const { return 0; }
std::uint64_t 文件属性查询::结构异常回退数(char) const { return 0; }

bool 读取文件属性(std::string_view 路径UTF8, std::string_view 键名, 属性值& 值) {
    值 = 属性值{};
    Unix::文件状态 状态 {};
    if (!取状态(路径UTF8, 状态)) {
        return false;
    }

    if (相等键(键名, "System.Size")) {
        值.类型 = 属性值类型::整数;
        值.整数值 = static_cast<std::int64_t>(状态.基础.st_size);
        return true;
    }
    if (相等键(键名, "System.IsFolder")) {
        值.类型 = 属性值类型::布尔;
        值.布尔值 = S_ISDIR(状态.基础.st_mode);
        return true;
    }
    if (相等键(键名, "System.FileAttributes")) {
        值.类型 = 属性值类型::整数;
        值.整数值 = static_cast<std::int64_t>(Unix::文件属性位(路径UTF8, 状态.基础, true));
        return true;
    }
    if (相等键(键名, "System.IsReadOnly")) {
        值.类型 = 属性值类型::布尔;
        值.布尔值 = (状态.基础.st_mode & S_IWUSR) == 0;
        return true;
    }
    if (相等键(键名, "System.DateCreated")) {
        值.类型 = 属性值类型::整数;
        值.整数值 = Unix::创建时间Unix毫秒(状态);  // 不支持 birth time 时为 0（不可用）
        return true;
    }
    if (相等键(键名, "System.DateModified")) {
        值.类型 = 属性值类型::整数;
        值.整数值 = 转Unix毫秒(Unix::修改时间(状态.基础));
        return true;
    }
    if (相等键(键名, "System.DateAccessed")) {
        值.类型 = 属性值类型::整数;
        值.整数值 = 转Unix毫秒(Unix::访问时间(状态.基础));
        return true;
    }
    if (相等键(键名, "System.FileName")) {
        值.类型 = 属性值类型::文本;
        值.文本值 = 取文件名(路径UTF8);
        return true;
    }
    if (相等键(键名, "System.FileExtension")) {
        值.类型 = 属性值类型::文本;
        值.文本值 = 取扩展名(取文件名(路径UTF8));
        return true;
    }
    // Windows Shell 同名的显示键；POSIX 用 stat 路径直接拼，不做本地化。
    if (相等键(键名, "System.ItemNameDisplay")) {
        值.类型 = 属性值类型::文本;
        值.文本值 = 取文件名(去尾斜杠(路径UTF8));
        return true;
    }
    if (相等键(键名, "System.ItemPathDisplay")) {
        值.类型 = 属性值类型::文本;
        值.文本值 = 去尾斜杠(路径UTF8);
        return true;
    }
    if (相等键(键名, "System.ItemFolderNameDisplay")) {
        值.类型 = 属性值类型::文本;
        值.文本值 = 取父名(路径UTF8);
        return true;
    }
    if (相等键(键名, "System.ItemFolderPathDisplay")) {
        值.类型 = 属性值类型::文本;
        值.文本值 = 取父路径(路径UTF8);
        return true;
    }
    return false;
}

bool 枚举文件属性名(std::string_view 路径UTF8, std::vector<std::string>& 键名) {
    键名.clear();
    Unix::文件状态 状态 {};
    if (!取状态(路径UTF8, 状态)) {
        return false;
    }
    键名.reserve(9);
    键名.emplace_back("System.Size");
    键名.emplace_back("System.IsFolder");
    键名.emplace_back("System.FileAttributes");
    键名.emplace_back("System.IsReadOnly");
    键名.emplace_back("System.DateCreated");
    键名.emplace_back("System.DateModified");
    键名.emplace_back("System.DateAccessed");
    键名.emplace_back("System.FileName");
    键名.emplace_back("System.FileExtension");
    键名.emplace_back("System.ItemNameDisplay");
    键名.emplace_back("System.ItemPathDisplay");
    键名.emplace_back("System.ItemFolderNameDisplay");
    键名.emplace_back("System.ItemFolderPathDisplay");
    return true;
}

}  // namespace 迅捷搜::平台
