// 平台/Windows/文件属性_Windows.cpp
// 旧源 Lua搜索:6483-6733 meta 表：Shell 属性系统（与资源管理器「详细信息」同源）。
// propsys.dll 全动态加载（免链接 propsys.lib），函数局部 static 惰性初始化；
// DLL 加载期不做 LoadLibrary（避免加载器锁）。每次调用真实打开磁盘文件，慢，禁止热路径。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <propsys.h>

#include <algorithm>
#include <cstring>

#include "../平台.h"

namespace 迅捷搜::平台 {
namespace {

using 函数_打开属性库 = HRESULT(WINAPI*)(PCWSTR, IBindCtx*, GETPROPERTYSTOREFLAGS, REFIID, void**);
using 函数_键名转键 = HRESULT(WINAPI*)(PCWSTR, PROPERTYKEY*);
using 函数_键转键名 = HRESULT(WINAPI*)(REFPROPERTYKEY, PWSTR*);
using 函数_清属性 = HRESULT(WINAPI*)(PROPVARIANT*);
using 函数_释放内存 = void(WINAPI*)(void*);

// allowLoad=假 只查已加载模块（ole32 在 CoInitializeEx 后必然已加载）
void *取过程地址(const wchar_t *模块, const char *函数, bool 允许加载) {
    HMODULE 句柄 = ::GetModuleHandleW(模块);
    if (句柄 == nullptr && 允许加载) {
        句柄 = ::LoadLibraryW(模块);
    }
    return 句柄 != nullptr ? reinterpret_cast<void *>(::GetProcAddress(句柄, 函数)) : nullptr;
}

// SHGetPropertyStoreFromParsingName 的导出模块是 shell32.dll（实测 dumpbin：propsys 无此导出）。
// 旧源 Lua搜索:6502 写 propsys.dll 会取到空过程地址、meta 恒 nil——此处按真实导出改为 shell32，
// 属根因修复；PSGetPropertyKeyFromName/PSGetNameFromPropertyKey 仍在 propsys.dll。
函数_打开属性库 取打开属性库() {
    static 函数_打开属性库 函数 = reinterpret_cast<函数_打开属性库>(
        取过程地址(L"shell32.dll", "SHGetPropertyStoreFromParsingName", true));
    return 函数;
}

函数_键名转键 取键名转键() {
    static 函数_键名转键 函数 = reinterpret_cast<函数_键名转键>(
        取过程地址(L"propsys.dll", "PSGetPropertyKeyFromName", true));
    return 函数;
}

函数_键转键名 取键转键名() {
    static 函数_键转键名 函数 = reinterpret_cast<函数_键转键名>(
        取过程地址(L"propsys.dll", "PSGetNameFromPropertyKey", true));
    return 函数;
}

函数_清属性 取清属性() {
    static 函数_清属性 函数 = reinterpret_cast<函数_清属性>(
        取过程地址(L"ole32.dll", "PropVariantClear", false));
    return 函数;
}

函数_释放内存 取释放内存() {
    static 函数_释放内存 函数 = reinterpret_cast<函数_释放内存>(
        取过程地址(L"ole32.dll", "CoTaskMemFree", false));
    return 函数;
}

// 线程已初始化（任一套间）返回真且本次取得配对计数（需 CoUninitialize）
bool 确保COM(bool &需反初始化) {
    HRESULT 结果 = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (结果 == RPC_E_CHANGED_MODE) {
        结果 = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // 已按 STA 初始化：换同款再取
    }
    需反初始化 = SUCCEEDED(结果);
    return 需反初始化;
}

std::wstring 窄转宽(std::string_view 源) {
    if (源.empty()) {
        return std::wstring();
    }
    const int 长度 = ::MultiByteToWideChar(CP_UTF8, 0, 源.data(), static_cast<int>(源.size()), nullptr, 0);
    if (长度 <= 0) {
        return std::wstring();
    }
    std::wstring 目标(static_cast<std::size_t>(长度), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, 源.data(), static_cast<int>(源.size()), 目标.data(), 长度);
    return 目标;
}

std::string 宽转窄(const wchar_t *源) {
    if (源 == nullptr || 源[0] == L'\0') {
        return std::string();
    }
    const int 长度 = ::WideCharToMultiByte(CP_UTF8, 0, 源, -1, nullptr, 0, nullptr, nullptr);
    if (长度 <= 1) {
        return std::string();
    }
    std::string 目标(static_cast<std::size_t>(长度 - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 源, -1, 目标.data(), 长度, nullptr, nullptr);
    return 目标;
}

// 1601-01-01 UTC 100 纳秒 → 13 位 Unix 毫秒（全引擎同尺度）；0 = 无值
属性值 时间值(std::int64_t 百纳秒) {
    属性值 值;
    if (百纳秒 == 0) {
        return 值;
    }
    值.类型 = 属性值类型::整数;
    值.整数值 = 百纳秒 / 10000 - 11644473600000LL;
    return 值;
}

属性值 标量值(const PROPVARIANT &源) {
    属性值 值;
    switch (源.vt) {
        case VT_BOOL: 值.类型 = 属性值类型::布尔; 值.布尔值 = 源.boolVal != VARIANT_FALSE; break;
        case VT_I1: 值.类型 = 属性值类型::整数; 值.整数值 = 源.cVal; break;
        case VT_UI1: 值.类型 = 属性值类型::整数; 值.整数值 = 源.bVal; break;
        case VT_I2: 值.类型 = 属性值类型::整数; 值.整数值 = 源.iVal; break;
        case VT_UI2: 值.类型 = 属性值类型::整数; 值.整数值 = 源.uiVal; break;
        case VT_I4:
        case VT_INT:
        case VT_ERROR: 值.类型 = 属性值类型::整数; 值.整数值 = 源.lVal; break;
        case VT_UI4:
        case VT_UINT: 值.类型 = 属性值类型::整数; 值.整数值 = 源.ulVal; break;
        case VT_I8: 值.类型 = 属性值类型::整数; 值.整数值 = 源.hVal.QuadPart; break;
        case VT_UI8: 值.类型 = 属性值类型::整数; 值.整数值 = 源.uhVal.QuadPart; break;
        case VT_R4: 值.类型 = 属性值类型::小数; 值.小数值 = 源.fltVal; break;
        case VT_R8: 值.类型 = 属性值类型::小数; 值.小数值 = 源.dblVal; break;
        case VT_FILETIME:
            值 = 时间值(reinterpret_cast<const ULARGE_INTEGER *>(&源.filetime)->QuadPart);
            break;
        case VT_LPWSTR:
        case VT_BSTR:
            值.类型 = 属性值类型::文本;
            值.文本值 = 宽转窄(源.vt == VT_LPWSTR ? 源.pwszVal : 源.bstrVal);
            break;
        default:
            break;  // CLSID/BLOB/SAFEARRAY 等：引擎用不上 → 无（Lua nil）
    }
    return 值;
}

// VT_VECTOR 多值 → 属性值数组；不支持的逐元素仍占位（类型 无 → Lua nil）
属性值 多值结果(const PROPVARIANT &源) {
    属性值 值;
    值.类型 = 属性值类型::无;
    值.是多值 = true;
    const ULONG 个数 = 源.calpwstr.cElems;  // 所有 CA* 结构前缀均为 ULONG cElems
    值.多值.reserve(std::min<std::size_t>(个数, 4096));
    const VARTYPE 元素类型 = static_cast<VARTYPE>(源.vt & VT_TYPEMASK);
    for (ULONG i = 0; i < 个数; ++i) {
        属性值 元素;
        switch (元素类型) {
            case VT_LPWSTR: 元素.类型 = 属性值类型::文本; 元素.文本值 = 宽转窄(源.calpwstr.pElems[i]); break;
            case VT_I2: 元素.类型 = 属性值类型::整数; 元素.整数值 = 源.cai.pElems[i]; break;
            case VT_UI2: 元素.类型 = 属性值类型::整数; 元素.整数值 = 源.caui.pElems[i]; break;
            case VT_I4: 元素.类型 = 属性值类型::整数; 元素.整数值 = 源.cal.pElems[i]; break;
            case VT_UI4: 元素.类型 = 属性值类型::整数; 元素.整数值 = 源.caul.pElems[i]; break;
            case VT_I8: 元素.类型 = 属性值类型::整数; 元素.整数值 = 源.cah.pElems[i].QuadPart; break;
            case VT_UI8: 元素.类型 = 属性值类型::整数; 元素.整数值 = 源.cauh.pElems[i].QuadPart; break;
            case VT_R4: 元素.类型 = 属性值类型::小数; 元素.小数值 = 源.caflt.pElems[i]; break;
            case VT_R8: 元素.类型 = 属性值类型::小数; 元素.小数值 = 源.cadbl.pElems[i]; break;
            case VT_BOOL: 元素.类型 = 属性值类型::布尔; 元素.布尔值 = 源.cabool.pElems[i] != VARIANT_FALSE; break;
            case VT_FILETIME:
                元素 = 时间值(reinterpret_cast<const ULARGE_INTEGER *>(&源.cafiletime.pElems[i])->QuadPart);
                break;
            default:
                break;
        }
        值.多值.push_back(std::move(元素));
    }
    return 值;
}

bool 相等规范名(std::string_view 左, const char *右) {
    const std::size_t 右长 = std::strlen(右);
    if (左.size() != 右长) {
        return false;
    }
    for (std::size_t i = 0; i < 左.size(); ++i) {
        const char 左小 = 左[i] >= 'A' && 左[i] <= 'Z' ? static_cast<char>(左[i] + ('a' - 'A')) : 左[i];
        const char 右小 = 右[i] >= 'A' && 右[i] <= 'Z' ? static_cast<char>(右[i] + ('a' - 'A')) : 右[i];
        if (左小 != 右小) {
            return false;
        }
    }
    return true;
}

IPropertyStore *打开属性库(const std::wstring &路径) {
    const 函数_打开属性库 函数 = 取打开属性库();
    if (函数 == nullptr) {
        return nullptr;
    }
    IPropertyStore *库 = nullptr;
    // GPS_BESTEFFORT：没有属性处理器的文件返回基础库，而不是整体失败
    if (FAILED(函数(路径.c_str(), nullptr, GPS_BESTEFFORT, __uuidof(IPropertyStore),
                    reinterpret_cast<void **>(&库)))) {
        return nullptr;
    }
    return 库;
}

}  // namespace

bool 读取基础文件信息(std::string_view 路径UTF8, 基础文件信息 &信息) {
    if (路径UTF8.empty()) {
        return false;
    }
    const std::wstring 路径 = 窄转宽(路径UTF8);
    if (路径.empty()) {
        return false;
    }
    WIN32_FILE_ATTRIBUTE_DATA 数据{};
    if (!::GetFileAttributesExW(路径.c_str(), GetFileExInfoStandard, &数据)) {
        return false;
    }
    const auto 转64 = [](const FILETIME &时间) -> std::int64_t {
        ULARGE_INTEGER 值{};
        值.LowPart = 时间.dwLowDateTime;
        值.HighPart = 时间.dwHighDateTime;
        return static_cast<std::int64_t>(值.QuadPart);
    };
    信息 = 基础文件信息{};
    信息.是目录 = (数据.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    信息.大小 = 信息.是目录 ? 0 : static_cast<std::uint64_t>(数据.nFileSizeLow) |
                                  (static_cast<std::uint64_t>(数据.nFileSizeHigh) << 32);
    信息.创建时间 = 转64(数据.ftCreationTime);
    信息.修改时间 = 转64(数据.ftLastWriteTime);
    信息.访问时间 = 转64(数据.ftLastAccessTime);
    信息.属性 = 数据.dwFileAttributes;
    return true;
}

bool 路径是挂载点(std::string_view 路径UTF8) {
    // Windows 卷根就是盘符根："C:" / "C:\" / "C:/"（不带尾分隔符的 ABI 形态也认）。
    if (路径UTF8.size() == 2) {
        const char 首 = 路径UTF8[0];
        return ((首 >= 'A' && 首 <= 'Z') || (首 >= 'a' && 首 <= 'z')) && 路径UTF8[1] == ':';
    }
    if (路径UTF8.size() == 3) {
        const char 首 = 路径UTF8[0];
        return ((首 >= 'A' && 首 <= 'Z') || (首 >= 'a' && 首 <= 'z')) &&
               路径UTF8[1] == ':' && (路径UTF8[2] == '\\' || 路径UTF8[2] == '/');
    }
    return false;
}

bool 读取文件属性(std::string_view 路径UTF8, std::string_view 键名, 属性值 &值) {
    值 = 属性值{};
    if (路径UTF8.empty() || 键名.empty()) {
        return false;
    }
    const std::wstring 路径 = 窄转宽(路径UTF8);
    const std::wstring 键 = 窄转宽(键名);
    if (路径.empty() || 键.empty()) {
        return false;
    }
    bool 需反初始化 = false;
    if (!确保COM(需反初始化)) {
        return false;
    }
    bool 成功 = false;
    IPropertyStore *库 = 打开属性库(路径);
    const 函数_键名转键 取键 = 取键名转键();
    PROPERTYKEY 属性键;
    PROPVARIANT 属性值;
    ::ZeroMemory(&属性值, sizeof(属性值));  // PropVariantInit
    if (库 != nullptr && 取键 != nullptr && SUCCEEDED(取键(键.c_str(), &属性键)) &&
        SUCCEEDED(库->GetValue(属性键, &属性值))) {
        if (属性值.vt & VT_VECTOR) {
            值 = 多值结果(属性值);
        } else if (属性值.vt == VT_UI8 && 相等规范名(键名, "System.Media.Duration")) {
            // 歌曲时长原始=100 纳秒 VT_UI8：特例换算毫秒（与全引擎毫秒口径一致）
            // 旧源用 PKEY_Media_Duration 的 fmtid/pid 判定；键名正是解析它的来源，等价。
            值.类型 = 属性值类型::整数;
            值.整数值 = static_cast<std::int64_t>(属性值.uhVal.QuadPart / 10000);
        } else {
            值 = 标量值(属性值);
        }
        成功 = true;  // GetValue 成功即算读到；VT_EMPTY/不支持类型 → 类型无 → Lua nil
    }
    const 函数_清属性 清属性 = 取清属性();
    if (清属性 != nullptr) {
        清属性(&属性值);
    }
    if (库 != nullptr) {
        库->Release();
    }
    if (需反初始化) {
        ::CoUninitialize();
    }
    return 成功;
}

bool 枚举文件属性名(std::string_view 路径UTF8, std::vector<std::string> &键名) {
    键名.clear();
    if (路径UTF8.empty()) {
        return false;
    }
    const std::wstring 路径 = 窄转宽(路径UTF8);
    if (路径.empty()) {
        return false;
    }
    bool 需反初始化 = false;
    if (!确保COM(需反初始化)) {
        return false;
    }
    bool 成功 = false;
    IPropertyStore *库 = 打开属性库(路径);
    const 函数_键转键名 取名 = 取键转键名();
    const 函数_释放内存 释放 = 取释放内存();
    if (库 != nullptr && 取名 != nullptr) {
        DWORD 个数 = 0;
        if (SUCCEEDED(库->GetCount(&个数))) {
            键名.reserve(个数);
            for (DWORD i = 0; i < 个数; ++i) {
                PROPERTYKEY 键;
                PWSTR 名 = nullptr;
                if (!SUCCEEDED(库->GetAt(i, &键))) {
                    continue;
                }
                if (!SUCCEEDED(取名(键, &名)) || 名 == nullptr) {
                    continue;
                }
                std::string 窄名 = 宽转窄(名);  // 空名跳过
                if (释放 != nullptr) {
                    释放(名);  // PSGetNameFromPropertyKey 契约 = CoTaskMemFree
                }
                if (!窄名.empty()) {
                    键名.push_back(std::move(窄名));
                }
            }
            成功 = true;
        }
    }
    if (库 != nullptr) {
        库->Release();
    }
    if (需反初始化) {
        ::CoUninitialize();
    }
    return 成功;
}

}  // namespace 迅捷搜::平台
