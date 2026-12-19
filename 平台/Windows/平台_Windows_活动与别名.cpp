// 平台/Windows/平台_Windows_活动与别名.cpp
// 从 平台_Windows.cpp 拆出：用户活动评分器（Recent）与别名来源（desktop.ini）。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <strsafe.h>

#include <atomic>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../平台.h"
#include "平台_Windows_文本.h"

namespace 迅捷搜::平台 {
using namespace Windows内部;

// ============================================================================
// 12. 用户活动评分器
// ============================================================================
class Windows用户活动评分器 final : public 用户活动评分器 {
public:
    void 刷新() override {
        std::unordered_set<std::string> 新文件;
        std::vector<std::string> 新路径;
        std::wstring 目录 = 最近目录();
        if (目录.empty()) {
            std::lock_guard<std::mutex> 锁(m_锁);
            m_最近文件 = std::move(新文件);
            m_最近路径 = std::move(新路径);
            return;
        }
        std::wstring 通配 = 目录 + L"\\*.lnk";
        WIN32_FIND_DATAW 数据{};
        HANDLE 查找 = ::FindFirstFileW(通配.c_str(), &数据);
        if (查找 == INVALID_HANDLE_VALUE) {
            std::lock_guard<std::mutex> 锁(m_锁);
            m_最近文件 = std::move(新文件);
            m_最近路径 = std::move(新路径);
            return;
        }
        do {
            if (数据.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            std::string 名 = 宽文本转UTF8(数据.cFileName);
            if (名.size() > 4) {
                新文件.insert(名.substr(0, 名.size() - 4));
            }
            新路径.push_back(宽文本转UTF8((目录 + L"\\" + 数据.cFileName).c_str()));
        } while (::FindNextFileW(查找, &数据) != FALSE);
        ::FindClose(查找);
        std::lock_guard<std::mutex> 锁(m_锁);
        m_最近文件 = std::move(新文件);
        m_最近路径 = std::move(新路径);
    }

    bool 命中(std::string_view 完整路径) const override {
        if (完整路径.empty()) {
            return false;
        }
        std::size_t 起点 = 完整路径.find_last_of("\\/");
        std::string_view 文件名 = 起点 == std::string_view::npos ? 完整路径 : 完整路径.substr(起点 + 1);
        std::size_t 点 = 文件名.find_last_of('.');
        std::string_view 主名 = 点 == std::string_view::npos ? 文件名 : 文件名.substr(0, 点);
        std::lock_guard<std::mutex> 锁(m_锁);
        return m_最近文件.find(std::string(主名)) != m_最近文件.end();
    }

    std::vector<std::string> 取最近目标路径() const override {
        std::vector<std::string> 路径;
        {
            std::lock_guard<std::mutex> 锁(m_锁);
            路径 = m_最近路径;
        }
        std::vector<std::string> 目标;
        目标.reserve(路径.size());
        // Recent\*.lnk 是 Shell 快捷方式；旧源 快速访问类 用 查询快捷方式 取真实目标。
        const HRESULT 初始化 = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool 需要反初始化 = SUCCEEDED(初始化);
        for (const std::string& 快捷方式 : 路径) {
            IShellLinkW* 链接 = nullptr;
            if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(&链接))) ||
                链接 == nullptr) {
                continue;
            }
            IPersistFile* 文件 = nullptr;
            if (SUCCEEDED(链接->QueryInterface(IID_PPV_ARGS(&文件))) && 文件 != nullptr) {
                const std::wstring 宽路径 = UTF8转宽文本(快捷方式);
                if (SUCCEEDED(文件->Load(宽路径.c_str(), STGM_READ))) {
                    wchar_t 缓冲[MAX_PATH * 4] = {};
                    WIN32_FIND_DATAW 查找数据{};
                    if (SUCCEEDED(链接->GetPath(缓冲, static_cast<int>(sizeof(缓冲) / sizeof(缓冲[0])),
                                                &查找数据, SLGP_RAWPATH)) &&
                        缓冲[0] != L'\0') {
                        目标.push_back(宽文本转UTF8(缓冲));
                    }
                }
                文件->Release();
            }
            链接->Release();
        }
        if (需要反初始化) {
            ::CoUninitialize();
        }
        return 目标;
    }

private:
    static std::wstring 最近目录() {
        wchar_t 缓冲[MAX_PATH] = {};
        if (::SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, 缓冲) != S_OK) {
            return {};
        }
        return std::wstring(缓冲) + L"\\Microsoft\\Windows\\Recent";
    }

    mutable std::mutex m_锁;
    std::unordered_set<std::string> m_最近文件;
    std::vector<std::string> m_最近路径;
};

// ============================================================================
// 13. 别名来源（desktop.ini 一路；EXE 产品名/lnk 在原版中为注释状态，不实现）
// 旧源 枚举文件:855-981（遍历后处理）、:1456-1548（单目录刷新）：
//   [.ShellClassInfo] LocalizedResourceName → desktop.ini 所在目录自身；
//   [LocalizedFileNames] 键=完整文件名（两侧都转小写，无主名回退）；
//   值必须经 w_文件_取别名 → SHLoadIndirectString 解析，失败返回空，绝不保留 @... 原串。
// ============================================================================
class Windows别名来源 final : public 别名来源 {
public:
    Windows别名来源() {
        // 旧源 w_文件_取别名 注释“特别注意: 需要初始化COM”。
        // 扫描/同步线程可能已以 MTA 初始化；RPC_E_CHANGED_MODE 时保持原模式继续调用。
        m_COM结果 = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        m_需反初始化 = SUCCEEDED(m_COM结果);
    }
    ~Windows别名来源() override {
        if (m_需反初始化) {
            ::CoUninitialize();
        }
    }

    std::vector<std::string> 取别名(std::string_view 完整路径) override {
        std::vector<std::string> 结果;
        if (完整路径.empty()) {
            return 结果;
        }
        std::string 路径(完整路径);
        const std::size_t 起点 = 路径.find_last_of("\\/");
        const std::string 文件名 = (起点 == std::string::npos) ? 路径 : 路径.substr(起点 + 1);
        if (文件名.empty()) {
            return 结果;
        }
        const std::string 目录 = (起点 == std::string::npos) ? std::string() : 路径.substr(0, 起点);
        const 目录数据& 数据 = 取目录数据(目录);
        if (数据.文件别名.empty()) {
            return 结果;
        }
        // 原版 LocalizedFileNames 的主键与文件名都转小写，按完整文件名匹配；
        // 不做“完整名找不到再找主名”的回退（旧版回退会把 foo 的别名误套到 foo.txt）。
        const std::wstring 宽完整名 = 小写宽文本(UTF8转宽文本(文件名));
        auto 迭代 = 数据.文件别名.find(宽完整名);
        if (迭代 == 数据.文件别名.end()) {
            return 结果;
        }
        const std::wstring 解析后 = 解析间接字符串(迭代->second);
        if (!解析后.empty()) {
            结果.push_back(宽文本转UTF8(解析后.c_str()));
        }
        return 结果;
    }

    std::string 取目录别名(std::string_view desktop_ini路径) override {
        if (desktop_ini路径.empty()) {
            return {};
        }
        std::string 路径(desktop_ini路径);
        const std::size_t 起点 = 路径.find_last_of("\\/");
        const std::string 目录 = (起点 == std::string::npos) ? std::string() : 路径.substr(0, 起点);
        const 目录数据& 数据 = 取目录数据(目录);
        const std::wstring 解析后 = 解析间接字符串(数据.目录别名);
        if (解析后.empty()) {
            return {};
        }
        return 宽文本转UTF8(解析后.c_str());
    }

    void 清空缓存() override { m_ini缓存.clear(); }

private:
    struct 目录数据 {
        std::unordered_map<std::wstring, std::wstring> 文件别名;  // 小写完整文件名 → 原始资源引用
        std::wstring 目录别名;                                      // 原始资源引用
    };

    static std::wstring 去引号(std::wstring 文本) {
        if (文本.size() >= 2 && 文本.front() == L'"' && 文本.back() == L'"') {
            文本 = 文本.substr(1, 文本.size() - 2);
        }
        return 文本;
    }

    static std::wstring 小写宽文本(std::wstring 文本) {
        if (!文本.empty()) {
            ::CharLowerBuffW(文本.data(), static_cast<DWORD>(文本.size()));
        }
        return 文本;
    }

    // desktop.ini 的 LocalizedFileNames 一次整段读入并缓存：
    // 旧实现对同一目录的每个子项都调用 GetPrivateProfileStringW（每次都读 ini），
    // 全盘 4.7M 行时别名阶段会放大到 1.6s；缓存后每个目录只读一次。
    const 目录数据& 取目录数据(const std::string& 目录) {
        auto 已缓存 = m_ini缓存.find(目录);
        if (已缓存 != m_ini缓存.end()) return 已缓存->second;
        目录数据 数据;
        const std::string ini = (目录.empty() ? std::string() : 目录 + "\\") + "desktop.ini";
        const std::wstring 宽ini = UTF8转宽文本(ini);
        // GetPrivateProfileSectionW 的固定缓冲会在超大 LocalizedFileNames 段截断；
        // 原版枚举文件:879-981 是完整读 desktop.ini，这里按返回值动态扩缓冲直到
        // “装得下”或 4M 字符上限（上限仅防御异常 ini，正常系统 desktop.ini 远小于此）。
        // 每次扩缓冲都重读整段，避免把截断的半段键值误当别名。
        std::vector<wchar_t> 缓冲(32768, L'\0');
        DWORD 返回 = 0;
        for (;;) {
            const DWORD 容量 = static_cast<DWORD>(缓冲.size());
            返回 = ::GetPrivateProfileSectionW(
                L"LocalizedFileNames", 缓冲.data(), 容量, 宽ini.c_str());
            // 返回值为复制到的字符数（含末尾 NUL）；小于容量-2 说明整段已装入。
            if (返回 == 0 || 返回 + 2 < 容量 ||
                缓冲.size() >= 4u * 1024u * 1024u) {
                break;
            }
            缓冲.assign(缓冲.size() * 2, L'\0');
        }
        if (返回 != 0) {
            const wchar_t* 行 = 缓冲.data();
            while (*行 != L'\0') {
                const wchar_t* 等号 = std::wcschr(行, L'=');
                if (等号 != nullptr && 等号 != 行) {
                    std::wstring 键 = 小写宽文本(去引号(std::wstring(行, static_cast<std::size_t>(等号 - 行))));
                    std::wstring 值 = 去引号(std::wstring(等号 + 1));
                    if (!键.empty() && !值.empty()) {
                        数据.文件别名.emplace(std::move(键), std::move(值));
                    }
                }
                行 += std::wcslen(行) + 1;
            }
        }
        // 文件夹别名：原版取哈希表 ".shellclassinfo"/"localizedresourcename"（键大小写不敏感）。
        wchar_t 文件夹值[4096] = {};
        ::GetPrivateProfileStringW(L".ShellClassInfo", L"LocalizedResourceName", L"",
                                   文件夹值, static_cast<DWORD>(std::size(文件夹值)), 宽ini.c_str());
        数据.目录别名 = 去引号(std::wstring(文件夹值));
        // D-232：条目预算——缓存是 thread_local 常驻（消费线程逐目录累积，含没有
        // desktop.ini 的负缓存项），几十万目录风暴后常驻数十 MB 且空闲不还。
        // 超预算整块清空（D-227 批内缓存同款双重淘汰的最简形）：命中路径重读一次 ini，可接受。
        if (m_ini缓存.size() >= ini缓存预算) {
            m_ini缓存.clear();
        }
        const auto 插入 = m_ini缓存.emplace(目录, std::move(数据));
        return 插入.first->second;
    }

    // 旧源 w_文件_取别名：SHLoadIndirectString(4096 字符缓冲)，SUCCEEDED 才返回文本，失败返回空。
    // 纯文本（非 @ 开头）也走同一语义；实测 SHLoadIndirectString 对纯文本原样返回。
    std::wstring 解析间接字符串(const std::wstring& 原始) {
        if (原始.empty()) {
            return {};
        }
        auto 已缓存 = m_资源缓存.find(原始);
        if (已缓存 != m_资源缓存.end()) {
            return 已缓存->second;
        }
        const std::wstring 输入 = 去引号(原始);
        std::wstring 结果;
        if (!输入.empty()) {
            if (输入.front() != L'@') {
                结果 = 输入;
            } else {
                wchar_t 缓冲[4096] = {};
                const HRESULT 结果码 =
                    ::SHLoadIndirectString(输入.c_str(), 缓冲, static_cast<UINT>(std::size(缓冲)), nullptr);
                if (SUCCEEDED(结果码)) {
                    结果.assign(缓冲);
                }
            }
        }
        // D-232：同为 thread_local 常驻，同预算整块归还。预算检查必须在 emplace 之前
        // （同 取目录数据 口径）：先 emplace 再 clear 会失效刚取得的迭代器，return 读已释放节点=UAF。
        if (m_资源缓存.size() >= ini缓存预算) {
            m_资源缓存.clear();
        }
        const auto 插入 = m_资源缓存.emplace(原始, 结果);
        return 插入.first->second;
    }

    std::unordered_map<std::string, 目录数据> m_ini缓存;
    std::unordered_map<std::wstring, std::wstring> m_资源缓存;
    HRESULT m_COM结果 = E_FAIL;
    bool m_需反初始化 = false;

    // 条目预算（D-232）：32768 项 ≈ 数 MB 上限，超了整块归还
    static constexpr std::size_t ini缓存预算 = 1u << 15;
};

std::unique_ptr<用户活动评分器> 创建用户活动评分器() { return std::make_unique<Windows用户活动评分器>(); }

std::unique_ptr<别名来源> 创建别名来源() { return std::make_unique<Windows别名来源>(); }

}  // namespace 迅捷搜::平台
