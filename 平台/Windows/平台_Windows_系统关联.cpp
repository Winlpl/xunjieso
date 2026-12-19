// 平台/Windows/平台_Windows_系统关联.cpp
// Windows 系统文件关联后缀：HKCR 64/32 位视图合并枚举（自 工具/系统关联后缀.cpp 下沉）。
// 原实现逐条语义不变：枚举 "." 开头的后缀键 → 默认值 ProgID →
// ProgID\Shell\<动词>\Command 默认值解析出绝对路径 exe 才算已关联。
#include <windows.h>

#include <cctype>
#include <cwchar>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../平台.h"

namespace 迅捷搜::平台 {
namespace {

// 旧源 枚举_评分:322-381 枚举进程关联后缀 + :383-432 初始化所有关联后缀
// 判定链（与旧版逐条对齐）：
//   1. 枚举 HKCR 根（64/32 位视图两次合并，w_系统_注册表_枚举健 第 4 参），收集 "." 开头键；
//   2. 读 .ext 键【默认值】= ProgID（取文本注册项 口径），空 ProgID 无产出；
//   3. 枚举 ProgID\Shell\<动词>（直接子键，非递归，全仓无 SystemFileAssociations）；
//   4. 读 ProgID\Shell\<动词>\Command 的【默认值】→ 解析进程 → 【非空且为绝对路径】才算关联；
//   5. 不查 .ext\shell 自挂（旧版从不看 .ext 键自己的 shell）。
// 最终结果 = 所有判定成功的 ProgID 挂的后缀并集，小写、不含点。

// w_系统_注册表_枚举健(根类, 路径, 数组, 真/假) 的两个视图
constexpr REGSAM 枚举视图[] = {KEY_WOW64_64KEY, KEY_WOW64_32KEY};

HKEY 打开键(const std::wstring &路径, REGSAM 视图位) {
    HKEY 键 = nullptr;
    if (::RegOpenKeyExW(HKEY_CLASSES_ROOT, 路径.c_str(), 0, KEY_READ | 视图位, &键) ==
        ERROR_SUCCESS) {
        return 键;
    }
    return nullptr;
}

// 枚举一个键的直接子键名（不做递归——旧源 枚举健 本就只列一层）
std::vector<std::wstring> 枚举子键(const std::wstring &路径, REGSAM 视图位) {
    std::vector<std::wstring> 结果;
    HKEY 键 = 打开键(路径, 视图位);
    if (键 == nullptr) {
        return 结果;
    }
    for (DWORD i = 0;; ++i) {
        wchar_t 名[512] = {};
        DWORD 长 = static_cast<DWORD>(sizeof(名) / sizeof(名[0]));
        FILETIME 写入{};
        const LONG 状态 = ::RegEnumKeyExW(键, i, 名, &长, nullptr, nullptr, nullptr, &写入);
        if (状态 == ERROR_NO_MORE_ITEMS) break;
        if (状态 != ERROR_SUCCESS || 长 == 0) continue;
        结果.emplace_back(名);
    }
    ::RegCloseKey(键);
    return 结果;
}

// 旧源 取文本注册项(根类, "路径\\")：读键默认值；失败/非文本 → 空文本
std::wstring 读默认值(const std::wstring &路径, REGSAM 视图位) {
    HKEY 键 = 打开键(路径, 视图位);
    if (键 == nullptr) {
        return {};
    }
    wchar_t 数据[1024] = {};
    DWORD 类型 = 0;
    DWORD 长 = static_cast<DWORD>(sizeof(数据) - sizeof(数据[0]));
    const LONG 状态 =
        ::RegQueryValueExW(键, L"", nullptr, &类型, reinterpret_cast<BYTE *>(数据), &长);
    ::RegCloseKey(键);
    if (状态 != ERROR_SUCCESS || 类型 != REG_SZ || 长 < sizeof(wchar_t)) {
        return {};
    }
    长 /= sizeof(wchar_t);
    if (长 > 0 && 数据[长 - 1] == L'\0') {
        --长;
    }
    return std::wstring(数据, 长);
}

bool 以exe结尾(const std::wstring &文本) noexcept {
    if (文本.size() < 4) {
        return false;
    }
    const std::size_t 偏移 = 文本.size() - 4;
    static const wchar_t exe后缀[] = {L'.', L'e', L'x', L'e'};
    for (std::size_t i = 0; i < 4; ++i) {
        wchar_t 甲 = 文本[偏移 + i];
        if (甲 >= L'A' && 甲 <= L'Z') {
            甲 = static_cast<wchar_t>(甲 + 32);  // 旧源 是否以文本结束(..., ".exe", 假) 不区分大小写
        }
        if (甲 != exe后缀[i]) {
            return false;
        }
    }
    return true;
}

// 旧源 枚举_评分:291-318 解析进程：Command 行 → exe 路径。
// "D:\a.exe" "%1" → D:\a.exe；无引号时收到空格且已收出 ".exe" 结尾即收束；
// 引号内第二个引号（或引号内已有内容后再遇引号）即收束。
std::wstring 解析进程(const std::wstring &命令行) {
    int 双引号 = 0;
    std::wstring 返回值;
    for (std::size_t i = 0; i < 命令行.size(); ++i) {
        const wchar_t 当前字符 = 命令行[i];
        if (当前字符 == L'"') {
            ++双引号;
            if (双引号 % 2 == 0 || !返回值.empty()) {
                // 删自身首尾空(返回值)
                std::size_t 起 = 0;
                std::size_t 止 = 返回值.size();
                while (起 < 止 && 返回值[起] == L' ') ++起;
                while (止 > 起 && 返回值[止 - 1] == L' ') --止;
                return 返回值.substr(起, 止 - 起);
            }
            continue;  // 到循环尾：首个开引号不进返回值
        }
        if (双引号 == 0 && 当前字符 == L' ' && 以exe结尾(返回值)) {
            return 返回值;
        }
        返回值.push_back(当前字符);
    }
    return 返回值;
}

// 旧源 蜗牛 文件 w_文件_是否为合法路径(路径, 真)（= w_文件_是否为绝对路径）：
// UNC（\\ 开头）或 盘符路径（X:...），且偏移之后不含 ? * < > : " |。
bool 为绝对路径(const std::wstring &路径) noexcept {
    std::size_t 偏移 = 0;
    if (路径.size() >= 2 && 路径[0] == L'\\' && 路径[1] == L'\\') {
        偏移 = 2;
    } else if (路径.size() >= 2) {
        const wchar_t 首 = 路径[0];
        const bool 字母 = (首 >= L'a' && 首 <= L'z') || (首 >= L'A' && 首 <= L'Z');
        if (!字母 || 路径[1] != L':') {
            return false;
        }
        偏移 = 2;
    } else {
        return false;
    }
    for (std::size_t i = 偏移; i < 路径.size(); ++i) {
        switch (路径[i]) {
            case L'?':
            case L'*':
            case L'<':
            case L'>':
            case L':':
            case L'"':
            case L'|':
                return false;
            default:
                break;
        }
    }
    return true;
}

std::string 宽转窄(const wchar_t *文本) {
    const std::size_t 长 = std::wcslen(文本);
    if (长 == 0) {
        return {};
    }
    char 窄[512] = {};
    const int 实际 = ::WideCharToMultiByte(CP_UTF8, 0, 文本, static_cast<int>(长), 窄,
                                          static_cast<int>(sizeof(窄) - 1), nullptr, nullptr);
    if (实际 <= 0) {
        return {};
    }
    return std::string(窄, static_cast<std::size_t>(实际));
}

// 旧源 枚举_评分:354-369：ProgID\Shell\<动词>\Command 默认值经 解析进程 后
// 必须非空且为绝对路径，ProgID 挂的全部后缀才计入。
bool ProgID已关联(const std::wstring &ProgID) {
    const std::wstring Shell路径 = ProgID + L"\\Shell";
    for (const REGSAM 视图位 : 枚举视图) {
        for (const std::wstring &动词 : 枚举子键(Shell路径, 视图位)) {
            const std::wstring 命令 = 读默认值(Shell路径 + L"\\" + 动词 + L"\\Command", 视图位);
            const std::wstring 进程 = 解析进程(命令);
            if (进程.empty() || !为绝对路径(进程)) {
                continue;
            }
            return true;
        }
    }
    return false;
}

}  // namespace

std::vector<std::string> 枚举系统已关联后缀() {
    // 旧源先建 ProgID → ["*.ext", ...] 表再逐 ProgID 判定（同一 ProgID 判一次，
    // 命中则其全部后缀并入）。64/32 视图合并由 枚举子键 两个视图轮转实现。
    std::unordered_map<std::wstring, std::vector<std::string>> 程序名称表;
    for (const REGSAM 视图位 : 枚举视图) {
        for (const std::wstring &名 : 枚举子键(L"", 视图位)) {
            if (名.empty() || 名[0] != L'.' || 名.size() < 2) {
                continue;  // 只收 "." 开头的后缀键
            }
            const std::wstring ProgID = 读默认值(名, 视图位);
            if (ProgID.empty()) {
                continue;  // 旧源空 ProgID 键枚举 "\Shell\" 恒失败，无产出
            }
            std::string 裸 = 宽转窄(名.c_str() + 1);
            for (char &字符 : 裸) {
                字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
            }
            if (!裸.empty()) {
                程序名称表[ProgID].push_back(std::move(裸));
            }
        }
    }

    std::vector<std::string> 结果;
    std::unordered_set<std::string> 已有;
    结果.reserve(程序名称表.size() * 2);
    for (const auto &项 : 程序名称表) {
        if (!ProgID已关联(项.first)) {
            continue;
        }
        for (const std::string &后缀 : 项.second) {
            if (已有.insert(后缀).second) {
                结果.push_back(后缀);
            }
        }
    }
    return 结果;
}

}  // namespace 迅捷搜::平台