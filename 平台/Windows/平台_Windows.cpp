// 平台/Windows/平台_Windows.cpp
// Windows 平台抽象层实现。本文件是全工程唯一允许出现 Windows API 与 OS 宏的地方之一
// （另一处是同目录其它 平台/Windows/*.cpp）；业务层零 OS 宏。
//
// 阶段0 已落地：编码转换、路径语义、卷提供器、目录遍历器、原子落盘、内存映射、大页分配、
//              机器标识、崩溃捕获、别名来源(desktop.ini)、用户活动评分器(Recent 文件名口径)。
// 阶段待落地（此处显式返回"不可用"，不得伪装成功）：
//   卷快速索引器 —— 阶段3，按 平台/Windows/MFT原版/mft遍历.cpp/h 改编；
//   变更监听器   —— 阶段4，USN Journal 全套（断点续传）；
//   图标提供器   —— 阶段8，SHGetFileInfo + WIC 编 PNG。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <psapi.h>
#include <strsafe.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")

#include <unordered_set>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cwchar>

#include "../平台.h"
#include "平台_Windows_文本.h"
#include "平台_Windows_监听路径.h"
#include "卷MFT_Windows.h"
#include "../../工具/摘要.h"
#include "../../工具/内存缓存.h"

namespace 迅捷搜::平台 {
using namespace Windows内部;
namespace {

std::int64_t 文件时间转整数(const FILETIME& 时间) {
    ULARGE_INTEGER 值{};
    值.LowPart = 时间.dwLowDateTime;
    值.HighPart = 时间.dwHighDateTime;
    return static_cast<std::int64_t>(值.QuadPart);
}

bool 是盘符字母(char 字符) {
    return (字符 >= 'A' && 字符 <= 'Z') || (字符 >= 'a' && 字符 <= 'z');
}

}  // namespace

// ============================================================================
// 1. 编码转换
// ============================================================================
class Windows编码转换 final : public 编码转换 {
public:
    std::size_t 宽转窄(const wchar_t* 源, std::size_t 源字符数, std::string& 目标) const override {
        目标.clear();
        if (源 == nullptr || 源字符数 == 0) {
            return 0;
        }
        int 字节数 = ::WideCharToMultiByte(CP_UTF8, 0, 源, static_cast<int>(源字符数), nullptr, 0, nullptr,
                                           nullptr);
        if (字节数 <= 0) {
            return 0;
        }
        目标.resize(static_cast<std::size_t>(字节数) + 1, '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, 源, static_cast<int>(源字符数), 目标.data(), 字节数, nullptr, nullptr);
        return static_cast<std::size_t>(字节数);
    }

    std::size_t 窄转宽(std::string_view 源, std::wstring& 目标) const override {
        目标.clear();
        if (源.empty()) {
            return 0;
        }
        int 字符数 = ::MultiByteToWideChar(CP_UTF8, 0, 源.data(), static_cast<int>(源.size()), nullptr, 0);
        if (字符数 <= 0) {
            return 0;
        }
        目标.resize(static_cast<std::size_t>(字符数) + 1, L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, 源.data(), static_cast<int>(源.size()), 目标.data(), 字符数);
        return static_cast<std::size_t>(字符数);
    }
};

// ============================================================================
// 2. 路径语义
// ============================================================================
class Windows路径语义 final : public 路径语义 {
public:
    bool 大小写敏感() const override { return false; }
    char 分隔符() const override { return '\\'; }

    std::string 规范化(std::string_view 路径) const override {
        std::string 结果;
        结果.reserve(路径.size());
        char 上一个 = '\0';
        for (char 字符 : 路径) {
            char 当前 = (字符 == '/') ? '\\' : 字符;
            if (当前 == '\\' && 上一个 == '\\') {
                continue;
            }
            结果.push_back(当前);
            上一个 = 当前;
        }
        // 根路径 "C:\" 统一成 "C:"（提示词：根不带反斜杠）；其余去尾部反斜杠。
        while (!结果.empty() && 结果.back() == '\\') {
            结果.pop_back();
        }
        return 结果;
    }

    std::string 卷根(char 盘符) const override {
        if (!是盘符字母(盘符)) {
            return {};
        }
        char 大写 = static_cast<char>(盘符 >= 'a' ? 盘符 - 32 : 盘符);
        return std::string(1, 大写) + ':';
    }

    bool 是绝对路径(std::string_view 路径) const override {
        return 路径.size() >= 3 && 是盘符字母(路径[0]) && 路径[1] == ':' &&
               (路径[2] == '\\' || 路径[2] == '/');
    }

    char 取盘符(std::string_view 路径) const override {
        if (路径.size() < 2 || !是盘符字母(路径[0]) || 路径[1] != ':') {
            return '\0';
        }
        return static_cast<char>(路径[0] >= 'a' ? 路径[0] - 32 : 路径[0]);
    }
};

// ============================================================================
// 3. 卷提供器
// ============================================================================
class Windows卷提供器 final : public 卷提供器 {
public:
    std::vector<卷信息> 枚举卷() const override {
        std::vector<卷信息> 结果;
        std::uint32_t 位图 = ::GetLogicalDrives();
        for (char 字母 = 'A'; 字母 <= 'Z'; ++字母) {
            if ((位图 & (1u << (字母 - 'A'))) == 0) {
                continue;
            }
            std::wstring 根 = std::wstring(1, 字母) + L":\\";
            UINT 类型 = ::GetDriveTypeW(根.c_str());
            if (类型 == DRIVE_UNKNOWN) {
                continue;
            }
            卷信息 信息;
            信息.盘符 = 字母;
            信息.类型 = static_cast<int>(类型);
            信息.根路径 = std::string(1, 字母) + ':';
            结果.push_back(std::move(信息));
        }
        return 结果;
    }

    std::uint32_t 取卷位图() const override { return ::GetLogicalDrives(); }

    bool 卷存在(char 盘符) const override {
        if (!是盘符字母(盘符)) {
            return false;
        }
        char 大写 = static_cast<char>(盘符 >= 'a' ? 盘符 - 32 : 盘符);
        std::wstring 根 = std::wstring(1, 大写) + L":\\";
        // DRIVE_NO_ROOT_DIR(1) 也是“根路径无效”，不能与 DRIVE_UNKNOWN 混为一谈：
        // subst /d、拔盘后盘符消失时 GetDriveTypeW 返回 1，旧口径会误判“仍存在”。
        const UINT 类型 = ::GetDriveTypeW(根.c_str());
        return 类型 != DRIVE_UNKNOWN && 类型 != DRIVE_NO_ROOT_DIR;
    }
};

// ============================================================================
// 4. 目录遍历器
// ============================================================================
class Windows目录遍历器 final : public 目录遍历器 {
public:
    bool 枚举(std::string_view 目录, const std::function<bool(const 目录项&)>& 回调) override {
        if (目录.empty() || 回调 == nullptr) {
            return false;
        }
        std::string 通配(目录);
        while (!通配.empty() && (通配.back() == '\\' || 通配.back() == '/')) {
            通配.pop_back();
        }
        通配 += "\\*";
        std::wstring 宽通配 = UTF8转宽文本(通配);
        WIN32_FIND_DATAW 数据{};
        HANDLE 查找 = ::FindFirstFileW(宽通配.c_str(), &数据);
        if (查找 == INVALID_HANDLE_VALUE) {
            return false;
        }
        bool 继续 = true;
        do {
            const wchar_t* 名 = 数据.cFileName;
            if ((名[0] == L'.' && 名[1] == L'\0') || (名[0] == L'.' && 名[1] == L'.' && 名[2] == L'\0')) {
                continue;
            }
            目录项 项;
            项.名称 = 宽文本转UTF8(名);
            项.是目录 = (数据.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            项.大小 = 项.是目录 ? 0 : (static_cast<std::uint64_t>(数据.nFileSizeHigh) << 32) |
                                      static_cast<std::uint64_t>(数据.nFileSizeLow);
            项.文件编号 = 0;  // WIN32_FIND_DATA 不提供 FILEID：NTFS 走 MFT 路径，无 FRN 介质由上层枚举/路径入库分配路径托管号
            项.属性 = 数据.dwFileAttributes;
            项.创建时间 = 文件时间转整数(数据.ftCreationTime);
            项.修改时间 = 文件时间转整数(数据.ftLastWriteTime);
            项.访问时间 = 文件时间转整数(数据.ftLastAccessTime);
            继续 = 回调(项);
        } while (继续 && ::FindNextFileW(查找, &数据) != FALSE);
        ::FindClose(查找);
        return 继续;
    }
};

// ============================================================================
// 5. 卷快速索引器（阶段3：NTFS $MFT 直读）
// ============================================================================
class Windows卷快速索引器 final : public 卷快速索引器 {
public:
    bool 可用(char 盘符) const override {
        if (!是盘符字母(盘符)) return false;
        const char 大写 = static_cast<char>(盘符 >= 'a' ? 盘符 - 32 : 盘符);
        wchar_t 根[4] = {static_cast<wchar_t>(大写), L':', L'\\', L'\0'};
        if (::GetDriveTypeW(根) != DRIVE_FIXED) return false;
        wchar_t 文件系统[32] = {};
        if (::GetVolumeInformationW(根, nullptr, 0, nullptr, nullptr, nullptr, 文件系统, 32) == 0) {
            return false;
        }
        return 文件系统[0] == L'N' || 文件系统[0] == L'n';
    }

    bool 枚举(char 盘符, const std::function<bool(const MFT记录&)>& 回调, bool 整载) override {
        (void)整载;  // MFT卷 当前固定流式读，整载只是接口兼容位
        if (!可用(盘符) || 回调 == nullptr) return false;
        const char 大写 = static_cast<char>(盘符 >= 'a' ? 盘符 - 32 : 盘符);
        Windows::MFT卷 卷;
        if (!卷.打开(std::wstring(1, static_cast<wchar_t>(大写)))) return false;
        const bool 成功 = 卷.枚举([&回调](const 索引::MFT记录& 记录, std::size_t, std::size_t) {
            // 平台::MFT记录 只携带一个文件名：按 $FILE_NAME 项逐个回调（DOS 8.3 短名
            // 与原版 MFT:272-313 口径一致，无条件丢弃）。
            for (const 索引::MFT文件名项& 名项 : 记录.属性) {
                if (名项.命名空间 == 2 || 名项.文件名.empty()) continue;
                MFT记录 项;
                项.文件编号 = static_cast<std::uint64_t>(记录.文件编号);
                项.父编号 = static_cast<std::uint64_t>(名项.父目录编号);
                项.属性 = static_cast<std::uint32_t>(名项.文件属性);
                项.大小 = 记录.目录 ? 0 : static_cast<std::uint64_t>(记录.文件大小);
                项.创建时间 = 名项.创建时间;
                项.修改时间 = 名项.修改时间;
                项.访问时间 = 名项.访问时间;
                项.名称 = 名项.文件名;
                项.是目录 = 记录.目录;
                项.已删除 = (记录.flags & 0x0001) == 0;
                项.是扩展记录 = 记录.扩展记录;
                if (!回调(项)) return false;
            }
            return true;
        });
        卷.关闭();
        return 成功;
    }
};

// ============================================================================
// 6. 变更监听器（阶段4）
// Windows 实时监听由 平台/Windows/API监听_Windows.cpp 的 ReadDirectoryChangesW 实现，
// 不走 USN 变更监听器这一层。这里明确返回 nullptr，不能返回“启动恒 false”的死桩。
// 卷根 USN 回退监听另在引擎同步线程内处理。
// ============================================================================

// ============================================================================
// 7. 原子落盘器
// ============================================================================
class Windows原子写出流 final : public 原子写出流 {
public:
    Windows原子写出流(std::string 临时路径, std::string 正式路径)
        : m_临时路径(std::move(临时路径)), m_正式路径(std::move(正式路径)) {}

    ~Windows原子写出流() override { 放弃(); }

    bool 写(const void* 数据, std::size_t 字节数) override {
        if (m_句柄 == INVALID_HANDLE_VALUE) {
            return false;
        }
        if (字节数 == 0) {
            return true;
        }
        const unsigned char* 游标 = static_cast<const unsigned char*>(数据);
        std::size_t 剩余 = 字节数;
        while (剩余 > 0) {
            DWORD 本次 = static_cast<DWORD>(剩余 > 0x7FFFFFFFu ? 0x7FFFFFFFu : 剩余);
            DWORD 实写 = 0;
            if (::WriteFile(m_句柄, 游标, 本次, &实写, nullptr) == FALSE || 实写 != 本次) {
                return false;
            }
            游标 += 实写;
            剩余 -= 实写;
            m_已写 += 实写;
        }
        return true;
    }

    bool 提交(std::string* 错误) override {
        if (m_句柄 == INVALID_HANDLE_VALUE) {
            if (错误 != nullptr) {
                *错误 = "临时文件未打开";
            }
            return false;
        }
        bool 成功 = ::FlushFileBuffers(m_句柄) != FALSE;
        ::CloseHandle(m_句柄);
        m_句柄 = INVALID_HANDLE_VALUE;
        if (!成功) {
            ::DeleteFileW(UTF8转宽文本(m_临时路径).c_str());
            if (错误 != nullptr) {
                *错误 = "临时文件落盘失败";
            }
            return false;
        }
        std::wstring 宽临时 = UTF8转宽文本(m_临时路径);
        std::wstring 宽正式 = UTF8转宽文本(m_正式路径);
        if (::MoveFileExW(宽临时.c_str(), 宽正式.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
            ::DeleteFileW(宽临时.c_str());
            if (错误 != nullptr) {
                *错误 = "原子替换失败";
            }
            return false;
        }
        m_已清理 = true;
        return true;
    }

    void 放弃() override {
        if (m_句柄 != INVALID_HANDLE_VALUE) {
            ::CloseHandle(m_句柄);
            m_句柄 = INVALID_HANDLE_VALUE;
        }
        if (!m_已清理 && !m_临时路径.empty()) {
            ::DeleteFileW(UTF8转宽文本(m_临时路径).c_str());
            m_已清理 = true;  // 只清一次
        }
    }

    void 重置句柄(HANDLE 句柄) { m_句柄 = 句柄; }
    std::uint64_t 已写字节数() const { return m_已写; }

private:
    std::string m_临时路径;
    std::string m_正式路径;
    HANDLE m_句柄 = INVALID_HANDLE_VALUE;
    std::uint64_t m_已写 = 0;
    bool m_已清理 = false;
};

class Windows原子落盘器 final : public 原子落盘器 {
public:
    std::unique_ptr<原子写出流> 开始(const std::string& 目标路径, std::string* 错误) override {
        if (目标路径.empty()) {
            if (错误 != nullptr) {
                *错误 = "目标路径为空";
            }
            return nullptr;
        }
        // 唯一临时名 + CREATE_NEW：固定 "<目标>.tmp" 会被预先放置的硬链接/符号链接劫持——
        // CREATE_ALWAYS 会跟随链接把任意文件截断覆写（实测：硬链接场景下受害者文件被清空），
        // MoveFileEx 还会把链接本身搬成正式文件。
        // CREATE_NEW 遇到任何已存在路径一律失败（实测返回 ERROR_FILE_EXISTS，CREATE_ALWAYS
        // 才是 ERROR_ALREADY_EXISTS，两个都要认），换序号重试即可；
        // 再加 FILE_FLAG_OPEN_REPARSE_POINT：符号链接本身不被跟随，与 POSIX O_EXCL 同义。
        // 失败只报错误，不触碰任何已有文件。
        static std::atomic<std::uint32_t> 序号{0};
        HANDLE 句柄 = INVALID_HANDLE_VALUE;
        std::string 临时;
        for (int 尝试 = 0; 尝试 < 64 && 句柄 == INVALID_HANDLE_VALUE; ++尝试) {
            const std::uint32_t 本次 = 序号.fetch_add(1, std::memory_order_relaxed);
            临时 = 目标路径 + ".tmp." +
                   std::to_string(static_cast<long long>(::GetCurrentProcessId())) + "." +
                   std::to_string(本次);
            句柄 = ::CreateFileW(UTF8转宽文本(临时).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (句柄 == INVALID_HANDLE_VALUE) {
                const DWORD 失败码 = ::GetLastError();
                if (失败码 != ERROR_FILE_EXISTS && 失败码 != ERROR_ALREADY_EXISTS) {
                    break;
                }
            }
        }
        if (句柄 == INVALID_HANDLE_VALUE) {
            if (错误 != nullptr) {
                *错误 = "无法创建临时文件";
            }
            return nullptr;
        }
        auto 流 = std::make_unique<Windows原子写出流>(临时, 目标路径);
        流->重置句柄(句柄);
        return 流;
    }
};

// ============================================================================
// 8. 内存映射文件
// ============================================================================
class Windows内存映射文件 final : public 内存映射文件 {
public:
    ~Windows内存映射文件() override { 关闭(); }

    bool 打开(const std::string& 路径, std::string* 错误) override {
        关闭();
        std::wstring 宽路径 = UTF8转宽文本(路径);
        m_文件 = ::CreateFileW(宽路径.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_文件 == INVALID_HANDLE_VALUE) {
            if (错误 != nullptr) {
                *错误 = "打开文件失败";
            }
            return false;
        }
        LARGE_INTEGER 大小{};
        if (::GetFileSizeEx(m_文件, &大小) == FALSE) {
            关闭();
            if (错误 != nullptr) {
                *错误 = "取文件大小失败";
            }
            return false;
        }
        if (大小.QuadPart == 0) {
            关闭();
            if (错误 != nullptr) {
                *错误 = "文件为空";
            }
            return false;
        }
        m_长度 = static_cast<std::size_t>(大小.QuadPart);
        m_映射 = ::CreateFileMappingW(m_文件, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (m_映射 == nullptr) {
            关闭();
            if (错误 != nullptr) {
                *错误 = "创建映射失败";
            }
            return false;
        }
        m_数据 = ::MapViewOfFile(m_映射, FILE_MAP_READ, 0, 0, 0);
        if (m_数据 == nullptr) {
            关闭();
            if (错误 != nullptr) {
                *错误 = "映射视图失败";
            }
            return false;
        }
        return true;
    }

    const void* 数据() const override { return m_数据; }
    std::size_t 长度() const override { return m_长度; }

    void 关闭() override {
        if (m_数据 != nullptr) {
            ::UnmapViewOfFile(m_数据);
            m_数据 = nullptr;
        }
        if (m_映射 != nullptr) {
            ::CloseHandle(m_映射);
            m_映射 = nullptr;
        }
        if (m_文件 != INVALID_HANDLE_VALUE) {
            ::CloseHandle(m_文件);
            m_文件 = INVALID_HANDLE_VALUE;
        }
        m_长度 = 0;
    }

private:
    HANDLE m_文件 = INVALID_HANDLE_VALUE;
    HANDLE m_映射 = nullptr;
    const void* m_数据 = nullptr;
    std::size_t m_长度 = 0;
};

// ============================================================================
// 9. 大页分配器
// ============================================================================
class Windows大页分配器 final : public 大页分配器 {
public:
    void* 分配(std::size_t 字节数, bool 允许大页) override {
        // 大页尝试与普通提交、失败回退、计数全部收口在 平台/内存 的 申请大块。
        return 内存::申请大块(字节数, 允许大页);
    }

    void 释放(void* 指针, std::size_t 字节数) override {
        内存::释放大块(指针, 字节数);
    }

    bool 归还页(void* 指针, std::size_t 字节数) override {
        return 内存::归还大块页(指针, 字节数);
    }

    bool 提交页(void* 指针, std::size_t 字节数) override {
        return 内存::提交大块页(指针, 字节数);
    }
};

// ============================================================================
// 10.1 时区偏移（分钟，Bias 约定 UTC = 本地 + Bias）
// ============================================================================
int 取时区偏移分钟() {
    TIME_ZONE_INFORMATION 信息{};
    const DWORD 结果 = ::GetTimeZoneInformation(&信息);
    // P2-41 / 蜗牛模块 w_系统:3525-3527：系统时间 API 异常返回 -480 分钟。
    if (结果 == TIME_ZONE_ID_INVALID) {
        return -480;
    }
    int 偏移 = static_cast<int>(信息.Bias);
    if (结果 == TIME_ZONE_ID_STANDARD) {
        偏移 += static_cast<int>(信息.StandardBias);
    } else if (结果 == TIME_ZONE_ID_DAYLIGHT) {
        偏移 += static_cast<int>(信息.DaylightBias);
    }
    return 偏移;
}

// ============================================================================
// 10. 机器标识
// ============================================================================
std::string 取机器标识() {
    HKEY 键 = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY,
                        &键) != ERROR_SUCCESS) {
        return "?";
    }
    wchar_t 缓冲[256] = {};
    DWORD 类型 = 0;
    DWORD 字节数 = sizeof(缓冲) - sizeof(wchar_t);
    bool 成功 = ::RegQueryValueExW(键, L"MachineGuid", nullptr, &类型, reinterpret_cast<LPBYTE>(缓冲),
                                   &字节数) == ERROR_SUCCESS &&
               类型 == REG_SZ;
    ::RegCloseKey(键);
    if (!成功 || 缓冲[0] == L'\0') {
        return "?";
    }
    return 宽文本转UTF8(缓冲);
}







// ============================================================================
// 11. 文件内容读取（旧源 文件句柄类：只读打开 → 取真实大小 → 按上限整份读入）
// ============================================================================
bool 取文件大小(const std::string& 路径, std::size_t& 字节数) {
    WIN32_FILE_ATTRIBUTE_DATA 信息{};
    if (::GetFileAttributesExW(UTF8转宽文本(路径).c_str(), GetFileExInfoStandard, &信息) == FALSE) {
        return false;
    }
    if ((信息.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;  // 目录不当作可读内容
    }
    ULARGE_INTEGER 大小{};
    大小.LowPart = 信息.nFileSizeLow;
    大小.HighPart = 信息.nFileSizeHigh;
    字节数 = static_cast<std::size_t>(大小.QuadPart);
    return true;
}

class Windows随机读文件 final : public 随机读文件 {
public:
    ~Windows随机读文件() override { 关闭(); }

    bool 打开(const std::string& 路径, std::string* 错误) override {
        关闭();
        const std::wstring 宽路径 = UTF8转宽文本(路径);
        m_句柄 = ::CreateFileW(宽路径.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (m_句柄 == INVALID_HANDLE_VALUE) {
            if (错误 != nullptr) *错误 = "打开文件失败";
            return false;
        }
        LARGE_INTEGER 大小{};
        if (::GetFileSizeEx(m_句柄, &大小) == FALSE || 大小.QuadPart < 0) {
            关闭();
            if (错误 != nullptr) *错误 = "读取文件大小失败";
            return false;
        }
        m_长度 = static_cast<std::uint64_t>(大小.QuadPart);
        m_位置 = ~std::uint64_t{0};
        return true;
    }

    std::uint64_t 长度() const override { return m_长度; }

    bool 读取(std::uint64_t 偏移, void* 目标, std::size_t 字节数) override {
        if (m_句柄 == INVALID_HANDLE_VALUE) return false;
        if (字节数 == 0) return true;
        if (目标 == nullptr || 偏移 > m_长度 || 字节数 > m_长度 - 偏移) return false;
        if (m_位置 != 偏移) {
            LARGE_INTEGER 位移{};
            位移.QuadPart = static_cast<LONGLONG>(偏移);
            if (::SetFilePointerEx(m_句柄, 位移, nullptr, FILE_BEGIN) == FALSE) {
                m_位置 = ~std::uint64_t{0};
                return false;
            }
            m_位置 = 偏移;
        }
        auto* 输出 = static_cast<std::uint8_t*>(目标);
        std::size_t 已读 = 0;
        while (已读 < 字节数) {
            const std::size_t 剩余 = 字节数 - 已读;
            const DWORD 本次请求 =
                剩余 > (std::size_t{1} << 30) ? (DWORD{1} << 30) : static_cast<DWORD>(剩余);
            DWORD 本次读到 = 0;
            if (::ReadFile(m_句柄, 输出 + 已读, 本次请求, &本次读到, nullptr) == FALSE ||
                本次读到 == 0) {
                m_位置 = ~std::uint64_t{0};
                return false;
            }
            已读 += static_cast<std::size_t>(本次读到);
        }
        m_位置 = 偏移 + 字节数;
        return true;
    }

    void 关闭() override {
        if (m_句柄 != INVALID_HANDLE_VALUE) {
            ::CloseHandle(m_句柄);
            m_句柄 = INVALID_HANDLE_VALUE;
        }
        m_长度 = 0;
        m_位置 = ~std::uint64_t{0};
    }

private:
    HANDLE m_句柄 = INVALID_HANDLE_VALUE;
    std::uint64_t m_长度 = 0;
    std::uint64_t m_位置 = 0;
};

std::unique_ptr<随机读文件> 创建随机读文件() { return std::make_unique<Windows随机读文件>(); }

bool 读取文件内容(const std::string& 路径, std::size_t 最大字节, std::string& 目标,
                  const std::function<bool()>& 取消) {
    目标.clear();
    const std::wstring 宽路径 = UTF8转宽文本(路径);
    const HANDLE 句柄 =
        ::CreateFileW(宽路径.c_str(), GENERIC_READ,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                      FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER 大小{};
    if (::GetFileSizeEx(句柄, &大小) == FALSE || 大小.QuadPart < 0 ||
        static_cast<std::size_t>(大小.QuadPart) > 最大字节) {
        ::CloseHandle(句柄);
        return false;
    }
    const std::size_t 长度 = static_cast<std::size_t>(大小.QuadPart);
    目标.resize(长度);
    std::size_t 已读 = 0;
    while (已读 < 长度) {
        if (取消 && 取消()) {
            目标.clear();
            ::CloseHandle(句柄);
            return false;
        }
        // 1MB 分块：大文件读取途中也能及时响应取消（旧源 文件句柄类 的循环检查口径）。
        const std::size_t 本次 = (长度 - 已读) > (std::size_t{1} << 20) ? (std::size_t{1} << 20)
                                                                        : (长度 - 已读);
        DWORD 本次读到 = 0;
        if (::ReadFile(句柄, 目标.data() + 已读, static_cast<DWORD>(本次), &本次读到, nullptr) == FALSE ||
            本次读到 == 0) {
            目标.clear();
            ::CloseHandle(句柄);
            return false;
        }
        已读 += static_cast<std::size_t>(本次读到);
    }
    ::CloseHandle(句柄);
    return true;
}

bool 计算文件MD5(const std::string& 路径, std::string& 摘要大写,
                 const std::function<bool()>& 取消) {
    摘要大写.clear();
    const std::wstring 宽路径 = UTF8转宽文本(路径);
    const HANDLE 句柄 =
        ::CreateFileW(宽路径.c_str(), GENERIC_READ,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                      FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) {
        return false;
    }
    工具::摘要MD5 计算器;
    计算器.重置();
    std::string 缓冲;
    缓冲.resize(std::size_t{1} << 20);  // 1MB；流式读，不按文件大小分配
    bool 成功 = true;
    while (true) {
        if (取消 && 取消()) {
            成功 = false;
            break;
        }
        DWORD 本次读到 = 0;
        if (::ReadFile(句柄, 缓冲.data(), static_cast<DWORD>(缓冲.size()), &本次读到, nullptr) == FALSE) {
            if (::GetLastError() != ERROR_HANDLE_EOF) 成功 = false;
            break;
        }
        if (本次读到 == 0) break;
        计算器.更新(缓冲.data(), static_cast<std::size_t>(本次读到));
    }
    ::CloseHandle(句柄);
    if (!成功) return false;
    摘要大写 = 工具::摘要转大写(计算器.完成());
    return true;
}
// ============================================================================
// 12. 文本映射（Lua 五表文本访问器的 模式 参数）
// 旧源头：Lua搜索 宿主_文本转换（LCMapStringW(LOCALE_INVARIANT) 口径），Lua_API手册 §4/§5。
// ============================================================================
bool 转换文本(std::string_view 源, int 模式, std::string &目标) {
    if (源.empty()) {
        目标.clear();
        return true;
    }
    if (模式 == 1 || 模式 == 2) {
        bool 全ASCII = true;
        for (const char 字符 : 源) {
            if (static_cast<unsigned char>(字符) >= 0x80) {
                全ASCII = false;
                break;
            }
        }
        if (全ASCII) {
            // LOCALE_INVARIANT 对 ASCII 的大小写映射与单字节规则一致；纯 ASCII 名字
            // 直接走快路径，避免每行做 UTF-8→UTF-16→LCMapStringW→UTF-8 往返。
            const bool 到大写 = 模式 == 2;
            目标.resize(源.size());
            for (std::size_t i = 0; i < 源.size(); ++i) {
                unsigned char 字符 = static_cast<unsigned char>(源[i]);
                if (到大写) {
                    if (字符 >= 'a' && 字符 <= 'z') 字符 = static_cast<unsigned char>(字符 - 32);
                } else {
                    if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<unsigned char>(字符 + 32);
                }
                目标[i] = static_cast<char>(字符);
            }
            return true;
        }
    }
    目标.assign(源.begin(), 源.end());  // 其余模式：原样（避免上层再多一次分支拷贝）
    DWORD 映射 = 0;
    switch (模式) {
        case 1: 映射 = LCMAP_LOWERCASE; break;
        case 2: 映射 = LCMAP_UPPERCASE; break;
        case 3: 映射 = LCMAP_HALFWIDTH; break;
        case 4: 映射 = LCMAP_FULLWIDTH; break;
        default: return true;
    }
    const std::wstring 宽源 = UTF8转宽文本(源);
    if (宽源.empty()) {
        return false;
    }
    const int 长度 = ::LCMapStringW(LOCALE_INVARIANT, 映射, 宽源.c_str(), static_cast<int>(宽源.size()), nullptr, 0);
    if (长度 <= 0) {
        return false;
    }
    std::wstring 宽目标(static_cast<std::size_t>(长度), L'\0');
    if (::LCMapStringW(LOCALE_INVARIANT, 映射, 宽源.c_str(), static_cast<int>(宽源.size()), 宽目标.data(),
                       长度) <= 0) {
        return false;
    }
    目标 = 宽文本转UTF8(宽目标.c_str(), 长度);
    return true;
}

std::string_view 平台名() { return "Windows"; }

// ============================================================================
// 12.1 单盘辅助（2026-12-17 自 接口/实现_同步.cpp 收口：接口层不再直接调 Win32 API）
// ============================================================================
int 取盘符卷类型(char 盘符字母) {
    if (!是盘符字母(盘符字母)) {
        return 0;
    }
    const char 大写 = static_cast<char>(盘符字母 >= 'a' ? 盘符字母 - 32 : 盘符字母);
    const std::wstring 根 = std::wstring(1, 大写) + L":\\";
    return static_cast<int>(::GetDriveTypeW(根.c_str()));
}

bool 可打开卷句柄(char 盘符字母) {
    if (!是盘符字母(盘符字母)) {
        return false;
    }
    const char 大写 = static_cast<char>(盘符字母 >= 'a' ? 盘符字母 - 32 : 盘符字母);
    const std::wstring 路径 = L"\\\\.\\" + std::wstring(1, 大写) + L":";
    const HANDLE 句柄 = ::CreateFileW(路径.c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) {
        return false;
    }
    ::CloseHandle(句柄);
    return true;
}

// ============================================================================
// 12.2 同步监听辅助（2026-12-17 自 引擎/引擎对象_同步恢复.cpp 收口）
// ============================================================================
bool 监控键是目录(const std::string& 键) { return Windows::监听路径是目录(键); }

bool 监控键需要盘符断点(const std::string& 键) { return !Windows::监听路径是目录(键); }

bool 卷USN断点有效(char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号) {
    if (!是盘符字母(盘符字母)) {
        return true;
    }
    const char 大写 = static_cast<char>(盘符字母 >= 'a' ? 盘符字母 - 32 : 盘符字母);
    const std::wstring 路径 = L"\\\\.\\" + std::wstring(1, 大写) + L":";
    const HANDLE 句柄 = ::CreateFileW(路径.c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) {
        return true;  // 卷打不开（权限/盘不在）：不算覆盖，交由读线程按错误路径处理
    }
    USN_JOURNAL_DATA 数据{};
    DWORD 返回字节 = 0;
    const BOOL 查询成功 = ::DeviceIoControl(句柄, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &数据,
                                             sizeof(数据), &返回字节, nullptr);
    ::CloseHandle(句柄);
    if (!查询成功) {
        return false;  // 原 USN监听 口径：查询失败保守按“已被重建/覆盖”处理
    }
    const bool 已重建 =
        会话编号 != 0 && 会话编号 != static_cast<std::int64_t>(数据.UsnJournalID);
    const bool 已覆盖 =
        起点编号 != 0 && 起点编号 < static_cast<std::int64_t>(数据.FirstUsn);
    return !已重建 && !已覆盖;
}

恢复监听键结果 恢复监听键判定(const std::string& 文本, std::string& 规范键) {
    // D-413：盘符数组现在也可能存文件夹监听根（"D:\\某目录"），不能再把所有文本都截成
    // 首字母 "D:"——那会把目录监听恢复成整卷 USN。
    const std::string 规范 = Windows::规范监听路径(文本);
    if (Windows::监听路径是卷根(规范)) {
        规范键 = 规范;
        return 恢复监听键结果::有效;
    }
    if (Windows::监听路径是目录(规范)) {
        基础文件信息 监听信息{};
        if (读取基础文件信息(规范, 监听信息) && 监听信息.是目录) {
            规范键 = 规范;
            return 恢复监听键结果::有效;
        }
        return 恢复监听键结果::失效;
    }
    return 恢复监听键结果::忽略;
}

int 自动恢复同步延迟毫秒() {
    // 只在正式宿主里延迟；测试/探针进程保持加载后立即恢复同步。
    wchar_t 模块路径[4096] = {};
    if (::GetModuleFileNameW(nullptr, 模块路径, 4096) == 0) {
        return 0;
    }
    std::wstring 模块名(模块路径);
    const std::size_t 斜杠 = 模块名.find_last_of(L"\\/");
    if (斜杠 != std::wstring::npos) {
        模块名.erase(0, 斜杠 + 1);
    }
    return _wcsicmp(模块名.c_str(), L"SnailQuickSearch.exe") == 0 ? 8000 : 0;
}

bool 进程是管理员() {
    // DOM-2 旧源 w_程序_是否拥有管理员权限：当前线程令牌是否在 Administrators 组
    // （CheckTokenMembership 与旧 IsUserAnAdmin 同语义；新版 SDK 头已不再声明后者）。
    BOOL 是管理员 = FALSE;
    SID_IDENTIFIER_AUTHORITY 授权 = SECURITY_NT_AUTHORITY;
    PSID 管理员组 = nullptr;
    if (::AllocateAndInitializeSid(&授权, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                   DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &管理员组)) {
        if (!::CheckTokenMembership(nullptr, 管理员组, &是管理员)) {
            是管理员 = FALSE;
        }
        ::FreeSid(管理员组);
    }
    return 是管理员 != FALSE;
}

bool 卷支持USN(char 盘符字母) {
    if (!是盘符字母(盘符字母)) return false;
    const char 大写 = static_cast<char>(盘符字母 >= 'a' ? 盘符字母 - 32 : 盘符字母);
    // 探测句柄只要设备级访问（dwDesiredAccess=0），避免把“宿主未提权”误判成“盘不可监听”；
    // 盘不存在/非 NTFS 仍会立即失败，由 API 层置 61。
    const std::wstring 卷路径 = L"\\\\.\\" + std::wstring(1, 大写) + L":";
    const HANDLE 卷句柄 = ::CreateFileW(卷路径.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, 0, nullptr);
    if (卷句柄 == INVALID_HANDLE_VALUE) {
        return false;
    }
    ::CloseHandle(卷句柄);
    wchar_t 文件系统[16] = {};
    const std::wstring 根路径 = std::wstring(1, 大写) + L":\\";
    return ::GetVolumeInformationW(根路径.c_str(), nullptr, 0, nullptr, nullptr, nullptr,
                                   文件系统, 16) &&
           _wcsicmp(文件系统, L"NTFS") == 0;
}

std::uint32_t 取卷存在位图() { return static_cast<std::uint32_t>(::GetLogicalDrives()); }

bool 平台使用USN同步() { return true; }

bool 卷是NTFS(char 盘符字母) {
    if (!是盘符字母(盘符字母)) return false;
    const char 大写 = static_cast<char>(盘符字母 >= 'a' ? 盘符字母 - 32 : 盘符字母);
    wchar_t 卷根[4] = {static_cast<wchar_t>(大写), L':', L'\\', L'\0'};
    wchar_t 文件系统[32] = {};
    if (!::GetVolumeInformationW(卷根, nullptr, 0, nullptr, nullptr, nullptr, 文件系统, 32)) {
        return false;
    }
    return 文件系统[0] == L'N' || 文件系统[0] == L'n';
}

bool 进程已提权() {
    // 只读 TokenElevation，不改令牌；语义与原 实现_数据库_扫描_根路径.cpp 本地实现一致。
    HANDLE 令牌 = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &令牌)) return false;
    TOKEN_ELEVATION 状态{};
    DWORD 长 = sizeof(状态);
    const bool 已提权 =
        ::GetTokenInformation(令牌, TokenElevation, &状态, sizeof(状态), &长) &&
        状态.TokenIsElevated != 0;
    ::CloseHandle(令牌);
    return 已提权;
}

bool 本地时间(const std::time_t* 秒, std::tm& 输出) {
    return 秒 != nullptr && ::localtime_s(&输出, 秒) == 0;
}

bool 读取环境变量(const char* 名称, std::string& 值) {
    值.clear();
    if (名称 == nullptr || *名称 == '\0') return false;
    std::size_t 长度 = 0;
    char* 缓冲 = nullptr;
    if (::_dupenv_s(&缓冲, &长度, 名称) != 0 || 缓冲 == nullptr) return false;
    值.assign(缓冲);
    std::free(缓冲);
    return true;
}

std::string 系统盘别名值() {
    std::string 值;
    if (读取环境变量("SystemDrive", 值) && !值.empty()) return 值;
    return "C:";
}

std::string 当前用户名() {
    std::string 值;
    if (读取环境变量("USERNAME", 值)) return 值;
    return {};
}

std::vector<std::string> 枚举默认扫描根() {
    std::vector<std::string> 根列表;
    const std::uint32_t 掩码 = 取卷存在位图();
    for (int 序号 = 0; 序号 < 26; ++序号) {
        if ((掩码 & (1u << 序号)) == 0) continue;
        const char 字母 = static_cast<char>('A' + 序号);
        const int 类型 = 取盘符卷类型(字母);
        if (类型 != static_cast<int>(卷类型::固定) &&
            类型 != static_cast<int>(卷类型::可移动)) {
            continue;
        }
        const char 根[4] = {字母, ':', '\\', '\0'};
        根列表.emplace_back(根);
    }
    return 根列表;
}

std::string_view 默认快捷方式后缀预设() { return "LNK"; }
std::string_view 默认程序后缀预设() { return "EXE,BAT,MSI"; }
std::string_view 默认压缩包后缀预设() {
    return "RAR,ZIP,ZIPX,7Z,ISO,IMG,ISZ,CAB,ARJ,ACE,ALZ,UUE,TAR,GZ,GZIP,TGZ,TPZ,BZIP2,BZ2,BZ,TBZ,"
           "XPI,WIM,SWM,XAR,DEB,DMG,HFS,CPIO,LZMA,LZMA86,SPLIT,001";
}

std::vector<默认黑名单组> 平台默认黑名单组() {
    return {
        {"*:\\$RECYCLE.BIN\\*;*\\$WINDOWS.~BT\\*;*\\System Volume Information\\*;*\\Windows.old\\*;"
         "*\\PerfLogs\\*",
         "回收站/系统卷/升级残留"},
        {"*\\Windows\\Temp\\*;*\\Windows\\WinSxS\\*;*\\Windows\\SoftwareDistribution\\*;"
         "*\\Windows\\Installer\\*;*\\Windows\\Prefetch\\*;*\\Windows\\Minidump\\*;*\\Windows\\Logs\\*;"
         "*\\Windows\\Debug\\*;*\\Windows\\Panther\\*;*\\Windows\\AppCompat\\*;*\\Windows\\CSC\\*;"
         "*\\Windows\\Boot\\*",
         "Windows 临时与日志目录"},
        {"*\\Windows\\System32\\config\\*;*\\Windows\\System32\\LogFiles\\*;"
         "*\\Windows\\System32\\CatRoot\\*;*\\Windows\\System32\\DriverStore\\*;"
         "*\\Windows\\SysWOW64\\DriverStore\\*;*\\Windows\\assembly\\*;*\\Windows\\Microsoft.NET\\*;"
         "*\\Windows\\servicing\\*;*\\Windows\\SystemResources\\*",
         "Windows 组件与驱动仓库"},
        {"*\\Program Files\\WindowsApps\\*;*\\ProgramData\\Package Cache\\*;"
         "*\\ProgramData\\Microsoft\\Windows\\WER\\*",
         "商店应用与安装缓存"},
        {"*\\AppData\\Local\\Temp\\*;*\\AppData\\Local\\CrashDumps\\*;*\\AppData\\Local\\Packages\\*;"
         "*\\AppData\\Local\\Microsoft\\Windows\\INetCache\\*;"
         "*\\AppData\\Local\\Microsoft\\Windows\\Explorer\\*;*\\Microsoft\\OneDrive\\*",
         "用户缓存与同步程序目录"},
    };
}

bool 监听键同卷(const std::string& 键, char 大写字母, const std::string& 根路径) {
    (void)根路径;  // Windows 盘符键 "X:" 直接按首字母判卷；根路径参数只服务 POSIX
    if (键.size() < 2 || 键[1] != ':') return false;
    return std::toupper(static_cast<unsigned char>(键[0])) == 大写字母;
}

bool 枚举自动监听盘(std::vector<std::string>& 盘符列表) {
    // 老库可能没有盘符数组：按本机固定/可移动盘恢复，不触碰网络盘/光驱。
    const DWORD 掩码 = ::GetLogicalDrives();
    for (int 序号 = 0; 序号 < 26; ++序号) {
        if ((掩码 & (1u << 序号)) == 0) continue;
        const int 类型 = 取盘符卷类型(static_cast<char>('A' + 序号));
        if (类型 != static_cast<int>(卷类型::固定) &&
            类型 != static_cast<int>(卷类型::可移动)) continue;
        std::string 盘符(1, static_cast<char>('A' + 序号));
        盘符.push_back(':');
        盘符列表.push_back(std::move(盘符));
    }
    return true;
}

// ============================================================================
// 12.3 本地编码（2026-12-17 自 查询/内容片段.cpp 下沉）
// ============================================================================
namespace {

// ANSI 正文的双字节边界：Windows 的 CP_ACP 在中文环境是 GBK（首字节 0x81-0xFE，
// 尾字节 0x40-0xFE 且不是 0x7F）。不能靠“连续 >=0x81 的字节数奇偶”猜边界：
// ASCII 会打断计数，且尾字节可能落在 0x40-0x7F；必须从行首这个已知边界正向扫。
bool 本地编码尾字节(unsigned char 字节) noexcept {
    return 字节 >= 0x40 && 字节 <= 0xFE && 字节 != 0x7F;
}

}  // namespace

bool 本地编码转UTF8(const char* 源, int 长度, std::string& 输出) {
    输出.clear();
    if (长度 <= 0) {
        return true;
    }
    const int 宽长 = ::MultiByteToWideChar(CP_ACP, 0, 源, 长度, nullptr, 0);
    if (宽长 <= 0) {
        return false;
    }
    std::wstring 宽(static_cast<std::size_t>(宽长), L'\0');
    if (::MultiByteToWideChar(CP_ACP, 0, 源, 长度, 宽.data(), 宽长) != 宽长) {
        return false;
    }
    const int 窄长 = ::WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), 宽长, nullptr, 0, nullptr, nullptr);
    if (窄长 <= 0) {
        return false;
    }
    输出.resize(static_cast<std::size_t>(窄长));
    return ::WideCharToMultiByte(CP_UTF8, 0, 宽.c_str(), 宽长, 输出.data(), 窄长, nullptr, nullptr) == 窄长;
}

void 本地编码对齐窗口(const char* 缓冲, std::int64_t 总长, std::int64_t 行首,
                    std::int64_t& 窗起, std::int64_t& 窗止) noexcept {
    std::int64_t p = 行首;
    while (p < 窗起 && p < 总长) {
        const unsigned char 首 = static_cast<unsigned char>(缓冲[p]);
        p += (首 >= 0x81 && 首 <= 0xFE && p + 1 < 总长 &&
              本地编码尾字节(static_cast<unsigned char>(缓冲[p + 1]))) ? 2 : 1;
    }
    if (p > 窗起) {
        窗起 = (p >= 2) ? p - 2 : 0;   // 起点落在双字节中间：退回该字符首字节
    }
    if (窗起 < 行首) {
        窗起 = 行首;
    }

    p = 行首;
    while (p < 窗止 && p < 总长) {
        const unsigned char 首 = static_cast<unsigned char>(缓冲[p]);
        p += (首 >= 0x81 && 首 <= 0xFE && p + 1 < 总长 &&
              本地编码尾字节(static_cast<unsigned char>(缓冲[p + 1]))) ? 2 : 1;
    }
    if (p > 窗止) {
        窗止 = p;   // 终点落在双字节中间：补到该字符之后（后续统一按上限裁剪）
    }
    if (窗止 > 总长) {
        窗止 = 总长;
    }
}

bool 是应用包目录名(std::string_view 名称) {
    (void)名称;
    return false;
}

bool 是应用文件名(std::string_view 文件名) {
    (void)文件名;
    return false;
}

// ============================================================================
// 13. 进程内存（诊断用）
//   走 K32GetProcessMemoryInfo（kernel32 导出，Win7+ 都有，不必额外链 psapi.lib）：
//   PrivateUsage = 已提交的私有字节（与宿主任务管理器"提交大小"同源），
//   WorkingSetSize = 当前工作集（任务管理器"内存(专用工作集)"的来源之一）。
//   英文/中文列名混用容易对不上，报告里两个都给。
// ============================================================================
进程内存 取进程内存占用() noexcept {
    PROCESS_MEMORY_COUNTERS_EX 计数{};
    计数.cb = static_cast<DWORD>(sizeof(计数));
    if (::K32GetProcessMemoryInfo(::GetCurrentProcess(),
                                  reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&计数),
                                  static_cast<DWORD>(sizeof(计数))) == FALSE) {
        return {};
    }
    进程内存 结果;
    结果.专用字节 = static_cast<std::size_t>(计数.PrivateUsage);
    结果.工作集字节 = static_cast<std::size_t>(计数.WorkingSetSize);
    return 结果;
}


// ============================================================================
// 工厂
// ============================================================================
std::unique_ptr<编码转换> 创建编码转换() { return std::make_unique<Windows编码转换>(); }
std::unique_ptr<路径语义> 创建路径语义() { return std::make_unique<Windows路径语义>(); }
std::unique_ptr<卷提供器> 创建卷提供器() { return std::make_unique<Windows卷提供器>(); }
std::unique_ptr<目录遍历器> 创建目录遍历器() { return std::make_unique<Windows目录遍历器>(); }
std::unique_ptr<卷快速索引器> 创建卷快速索引器() { return std::make_unique<Windows卷快速索引器>(); }
std::unique_ptr<变更监听器> 创建变更监听器() { return nullptr; }
std::unique_ptr<原子落盘器> 创建原子落盘器() { return std::make_unique<Windows原子落盘器>(); }
std::unique_ptr<内存映射文件> 创建内存映射文件() { return std::make_unique<Windows内存映射文件>(); }
std::unique_ptr<大页分配器> 创建大页分配器() { return std::make_unique<Windows大页分配器>(); }

}  // namespace 迅捷搜::平台
