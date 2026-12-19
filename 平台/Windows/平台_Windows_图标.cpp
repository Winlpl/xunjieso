// 平台/Windows/平台_Windows_图标.cpp
// 从 平台_Windows.cpp 拆出：Windows 图标提供器（Shell 图标 + GDI+ 编 PNG + 缓存）。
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
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "../平台.h"
#include "平台_Windows_文本.h"
#include "../../工具/内存缓存.h"

namespace 迅捷搜::平台 {
using namespace Windows内部;

// 旧源 文件:3338-3424 `w_文件_取图标`：
//   SHCreateItemFromParsingName → IShellItemImageFactory::GetImage(SIIGBF_ICONONLY)
//   → CreateIconIndirect 把含 Alpha 的 HBITMAP 转 HICON → GDI+ 编 PNG（保留透明通道）。
// 文件不存在时原版返回空；本实现额外按扩展名取系统关联图标（DB 里的路径可能已失效），
// 但绝不把“通用 TXT”当默认图标。缓存口径见 文件图标:142-273：
//   - 目录/ico/exe/lnk 等按完整路径缓存（60 秒，防止拖动闪烁）；
//   - 普通后缀按“图标大小 + 后缀”缓存（30 分钟），失败不写空值。
class Windows图标提供器 final : public 图标提供器 {
public:
    bool 取图标(std::string_view 路径, int 边长, std::vector<unsigned char>& PNG) override {
        PNG.clear();
        if (路径.empty() || 边长 <= 0 || 边长 > 1024) {
            return false;
        }
        const std::wstring 宽路径 = UTF8转宽文本(路径);
        if (宽路径.empty()) {
            return false;
        }
        // 数据库根行存的是盘符 "C:" 而不是 "C:\"。Shell 把不带反斜杠的盘符解析成
        // “该盘当前目录”，目录属性成立后图标会变成普通文件夹；必须先补根反斜杠。
        const std::wstring Shell路径 = 补盘符根反斜杠(宽路径);

        const DWORD 属性 = ::GetFileAttributesW(Shell路径.c_str());
        const bool 存在 = 属性 != INVALID_FILE_ATTRIBUTES;
        const bool 是目录 = 存在 ? ((属性 & FILE_ATTRIBUTE_DIRECTORY) != 0)
                                : (路径.find("__xjs_default_dir__") != std::string_view::npos);

        const std::string 路径键 = 缓存键(边长, 路径);
        if (缓存().路径.取字节集(路径键, PNG)) {
            return true;
        }

        const std::string 后缀 = 文件后缀(路径);
        const bool 可按后缀缓存 =
            !是目录 && !后缀.empty() && !后缀动态(后缀) && 后缀全为字母数字(后缀);
        const std::string 后缀键 = 可按后缀缓存 ? 缓存键(边长, 后缀) : std::string();
        if (可按后缀缓存 && 缓存().后缀.取字节集(后缀键, PNG)) {
            return true;
        }

        COM初始化 COM;
        bool 成功 = false;
        if (存在) {
            成功 = 取Shell项图标(Shell路径, 边长, PNG);
        }
        if (!成功) {
            成功 = 取系统图标(Shell路径, 属性, 是目录, 边长, PNG);
        }
        if (!成功 || PNG.empty()) {
            return false;
        }

        // 成功结果才缓存：失败返回空，下次继续重试（原版曾有无条件写空图标导致长期空白）。
        缓存().路径.置字节集(路径键, PNG, false);
        if (可按后缀缓存) {
            缓存().后缀.置字节集(后缀键, PNG, false);
        }
        return true;
    }

    static std::size_t 取缓存内存() {
        return 缓存().路径.取内存占用() + 缓存().后缀.取内存占用();
    }

private:
    class COM初始化 {
    public:
        COM初始化() {
            结果 = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            需清理 = 结果 == S_OK || 结果 == S_FALSE;
        }
        ~COM初始化() {
            if (需清理) {
                ::CoUninitialize();
            }
        }
        bool 可用() const {
            // RPC_E_CHANGED_MODE：线程已是 MTA，COM 已初始化，Shell 项仍可用，只是不能反初始化。
            return 结果 == S_OK || 结果 == S_FALSE || 结果 == RPC_E_CHANGED_MODE;
        }
        COM初始化(const COM初始化&) = delete;
        COM初始化& operator=(const COM初始化&) = delete;

    private:
        HRESULT 结果 = E_FAIL;
        bool 需清理 = false;
    };

    struct 缓存集合 {
        工具::内存缓存对象 路径{60, 2000, 4};      // 原版 m_临时缓存图标：60 秒；仅 4 条（原版实测 4）
        工具::内存缓存对象 后缀{1800, 2000, 64};   // 原版 m_图标缓存：按后缀长期缓存
    };

    static 缓存集合& 缓存() {
        static 缓存集合 实例;
        return 实例;
    }

    static std::string 缓存键(int 边长, std::string_view 值) {
        return std::to_string(边长) + "|" + std::string(值);
    }

    static std::wstring 补盘符根反斜杠(const std::wstring& 路径) {
        if (路径.size() == 2 && 路径[1] == L':' &&
            ((路径[0] >= L'A' && 路径[0] <= L'Z') || (路径[0] >= L'a' && 路径[0] <= L'z'))) {
            return 路径 + L"\\";
        }
        return 路径;
    }

    static std::string 文件后缀(std::string_view 路径) {
        const std::size_t 斜杠 = 路径.find_last_of("\\/");
        const std::size_t 起点 = 斜杠 == std::string_view::npos ? 0 : 斜杠 + 1;
        const std::size_t 点 = 路径.find_last_of('.');
        if (点 == std::string_view::npos || 点 <= 起点 || 路径.size() - 点 > 24) {
            return {};
        }
        std::string 后缀(路径.substr(点));
        for (char& 字符 : 后缀) {
            if (字符 >= 'A' && 字符 <= 'Z') {
                字符 = static_cast<char>(字符 - 'A' + 'a');
            }
        }
        return 后缀;
    }

    static bool 后缀动态(std::string_view 后缀) {
        return 后缀 == ".exe" || 后缀 == ".ico" || 后缀 == ".lnk";
    }

    static bool 后缀全为字母数字(std::string_view 后缀) {
        for (std::size_t i = 1; i < 后缀.size(); ++i) {  // 跳过开头的 '.'
            const char 字符 = 后缀[i];
            const bool 数字 = 字符 >= '0' && 字符 <= '9';
            const bool 小写 = 字符 >= 'a' && 字符 <= 'z';
            const bool 大写 = 字符 >= 'A' && 字符 <= 'Z';
            if (!数字 && !小写 && !大写) {
                return false;
            }
        }
        return 后缀.size() > 1;
    }

    static bool 编码PNG(Gdiplus::Bitmap* 源图, int 边长, std::vector<unsigned char>& PNG) {
        if (源图 == nullptr) {
            return false;
        }
        std::unique_ptr<Gdiplus::Bitmap> 缩放图;
        Gdiplus::Bitmap* 输出图 = 源图;
        const int 源宽 = static_cast<int>(源图->GetWidth());
        const int 源高 = static_cast<int>(源图->GetHeight());
        if (源宽 != 边长 || 源高 != 边长) {
            缩放图 = std::make_unique<Gdiplus::Bitmap>(边长, 边长, PixelFormat32bppARGB);
            if (缩放图 == nullptr) {
                return false;
            }
            Gdiplus::Graphics 画布(缩放图.get());
            画布.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            画布.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
            画布.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            画布.Clear(Gdiplus::Color(0, 0, 0, 0));
            画布.DrawImage(源图, 0, 0, 边长, 边长);
            输出图 = 缩放图.get();
        }

        CLSID PNG编码器{};
        if (!取PNG编码器(PNG编码器)) {
            return false;
        }
        IStream* 流 = nullptr;
        if (::CreateStreamOnHGlobal(nullptr, TRUE, &流) != S_OK) {
            return false;
        }
        bool 成功 = 输出图->Save(流, &PNG编码器, nullptr) == Gdiplus::Ok;
        if (成功) {
            STATSTG 状态{};
            if (流->Stat(&状态, STATFLAG_NONAME) == S_OK) {
                HGLOBAL 句柄 = nullptr;
                if (::GetHGlobalFromStream(流, &句柄) == S_OK && 句柄 != nullptr) {
                    const std::size_t 长度 = static_cast<std::size_t>(状态.cbSize.QuadPart);
                    const void* 数据 = ::GlobalLock(句柄);
                    if (数据 != nullptr && 长度 > 0) {
                        PNG.assign(static_cast<const unsigned char*>(数据),
                                   static_cast<const unsigned char*>(数据) + 长度);
                        ::GlobalUnlock(句柄);
                    }
                }
            }
        }
        流->Release();
        return !PNG.empty();
    }

    // Shell 的 GetImage 返回 32bpp DIB，Alpha 直接可用；SHGetFileInfo 的 HICON 只有
    // AND 掩码时，GDI+ FromHICON 会把透明区判成不透明黑底，这里按掩码补 Alpha。
    static bool 从HBITMAP(Gdiplus::Bitmap*& 位图, HBITMAP 颜色位图, HBITMAP 掩码位图 = nullptr) {
        位图 = nullptr;
        if (颜色位图 == nullptr || !初始化GDI()) {
            return false;
        }
        BITMAP 颜色信息{};
        if (::GetObject(颜色位图, sizeof(颜色信息), &颜色信息) == 0 || 颜色信息.bmWidth <= 0 ||
            颜色信息.bmHeight == 0) {
            return false;
        }

        const int 宽 = 颜色信息.bmWidth;
        const int 高 = 颜色信息.bmHeight > 0 ? 颜色信息.bmHeight : -颜色信息.bmHeight;
        std::vector<unsigned char> 临时像素;
        const unsigned char* 源像素 = nullptr;
        std::size_t 源行字节 = static_cast<std::size_t>(宽) * 4;
        bool 源为自下而上 = true;
        if (颜色信息.bmBits != nullptr && 颜色信息.bmBitsPixel == 32) {
            源像素 = static_cast<const unsigned char*>(颜色信息.bmBits);
            源行字节 = static_cast<std::size_t>(颜色信息.bmWidthBytes);
            源为自下而上 = 颜色信息.bmHeight > 0;
        } else {
            // DDB / 非 32bpp：用 GetDIBits 转成 32bpp 顶朝下；Alpha 由掩码补。
            BITMAPINFO 头{};
            头.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            头.bmiHeader.biWidth = 宽;
            头.bmiHeader.biHeight = -高;
            头.bmiHeader.biPlanes = 1;
            头.bmiHeader.biBitCount = 32;
            头.bmiHeader.biCompression = BI_RGB;
            临时像素.resize(static_cast<std::size_t>(宽) * 高 * 4);
            HDC 画布 = ::GetDC(nullptr);
            if (画布 == nullptr ||
                ::GetDIBits(画布, 颜色位图, 0, 高, 临时像素.data(), &头, DIB_RGB_COLORS) == 0) {
                if (画布 != nullptr) ::ReleaseDC(nullptr, 画布);
                return false;
            }
            ::ReleaseDC(nullptr, 画布);
            源像素 = 临时像素.data();
            源行字节 = static_cast<std::size_t>(宽) * 4;
            源为自下而上 = false;
        }

        std::unique_ptr<Gdiplus::Bitmap> 目标(
            new Gdiplus::Bitmap(宽, 高, PixelFormat32bppARGB));
        if (目标 == nullptr) {
            return false;
        }
        Gdiplus::Rect 区域{0, 0, 宽, 高};
        Gdiplus::BitmapData 数据{};
        if (目标->LockBits(&区域, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &数据) !=
            Gdiplus::Ok) {
            return false;
        }
        const std::size_t 行字节 = static_cast<std::size_t>(宽) * 4;
        bool 全不透明 = true;
        for (int y = 0; y < 高; ++y) {
            const int 源行 = 源为自下而上 ? (高 - 1 - y) : y;
            auto* 目标行 = reinterpret_cast<unsigned char*>(数据.Scan0) +
                           static_cast<std::size_t>(y) * 数据.Stride;
            std::memcpy(目标行, 源像素 + static_cast<std::size_t>(源行) * 源行字节, 行字节);
            for (int x = 0; x < 宽; ++x) {
                if (目标行[static_cast<std::size_t>(x) * 4 + 3] != 255) {
                    全不透明 = false;
                    break;
                }
            }
        }

        // HICON 的颜色位图没有 Alpha（全 255）时，用 hbmMask 的 AND 掩码补透明：
        // 掩码位 1 = 透明，位 0 = 不透明。
        if (全不透明 && 掩码位图 != nullptr) {
            BITMAP 掩码信息{};
            if (::GetObject(掩码位图, sizeof(掩码信息), &掩码信息) != 0 &&
                掩码信息.bmBits != nullptr && 掩码信息.bmWidth == 宽 &&
                (掩码信息.bmHeight == 高 || 掩码信息.bmHeight == -高)) {
                const auto* 掩码像素 = static_cast<const unsigned char*>(掩码信息.bmBits);
                for (int y = 0; y < 高; ++y) {
                    const int 掩码行 = 掩码信息.bmHeight > 0 ? (高 - 1 - y) : y;
                    const auto* 源掩码行 =
                        掩码像素 + static_cast<std::size_t>(掩码行) * 掩码信息.bmWidthBytes;
                    auto* 目标行 = reinterpret_cast<unsigned char*>(数据.Scan0) +
                                   static_cast<std::size_t>(y) * 数据.Stride;
                    for (int x = 0; x < 宽; ++x) {
                        const unsigned char 位 =
                            源掩码行[static_cast<std::size_t>(x) / 8] &
                            (0x80u >> (x % 8));
                        if (位 != 0) {
                            目标行[static_cast<std::size_t>(x) * 4 + 0] = 0;
                            目标行[static_cast<std::size_t>(x) * 4 + 1] = 0;
                            目标行[static_cast<std::size_t>(x) * 4 + 2] = 0;
                            目标行[static_cast<std::size_t>(x) * 4 + 3] = 0;
                        }
                    }
                }
            }
        }
        目标->UnlockBits(&数据);
        位图 = 目标.release();
        return true;
    }

    static bool 从HICON(Gdiplus::Bitmap*& 位图, HICON 图标) {
        位图 = nullptr;
        if (图标 == nullptr || !初始化GDI()) {
            return false;
        }
        ICONINFO 图标信息{};
        if (::GetIconInfo(图标, &图标信息) == FALSE || 图标信息.hbmColor == nullptr) {
            if (图标信息.hbmMask != nullptr) ::DeleteObject(图标信息.hbmMask);
            return false;
        }
        const bool 成功 = 从HBITMAP(位图, 图标信息.hbmColor, 图标信息.hbmMask);
        ::DeleteObject(图标信息.hbmColor);
        if (图标信息.hbmMask != nullptr) ::DeleteObject(图标信息.hbmMask);
        return 成功;
    }

    static bool 取Shell项图标(const std::wstring& 宽路径, int 边长,
                             std::vector<unsigned char>& PNG) {
        IShellItemImageFactory* 工厂 = nullptr;
        const HRESULT 创建结果 = ::SHCreateItemFromParsingName(
            宽路径.c_str(), nullptr, IID_PPV_ARGS(&工厂));
        if (FAILED(创建结果) || 工厂 == nullptr) {
            return false;
        }
        SIZE 尺寸{static_cast<LONG>(边长), static_cast<LONG>(边长)};
        HBITMAP 位图句柄 = nullptr;
        const HRESULT 取图结果 = 工厂->GetImage(尺寸, SIIGBF_ICONONLY, &位图句柄);
        工厂->Release();
        if (FAILED(取图结果) || 位图句柄 == nullptr) {
            return false;
        }
        Gdiplus::Bitmap* 位图 = nullptr;
        const bool 转换成功 = 从HBITMAP(位图, 位图句柄);
        const bool 编码成功 = 转换成功 && 编码PNG(位图, 边长, PNG);
        delete 位图;
        ::DeleteObject(位图句柄);
        return 编码成功;
    }

    static bool 取系统图标(const std::wstring& 宽路径, DWORD 属性, bool 是目录, int 边长,
                          std::vector<unsigned char>& PNG) {
        std::wstring 查询名 = 宽路径;
        DWORD 查询属性 = 属性;
        DWORD 标志 = SHGFI_ICON | (边长 <= 16 ? SHGFI_SMALLICON : SHGFI_LARGEICON);
        if (属性 == INVALID_FILE_ATTRIBUTES) {
            // SHGetFileInfo 对“整条路径都不存在”的文件会失败；只拿文件名按扩展名查关联图标。
            const std::size_t 斜杠 = 宽路径.find_last_of(L"\\/");
            查询名 = 斜杠 == std::wstring::npos ? 宽路径 : 宽路径.substr(斜杠 + 1);
            if (查询名.empty()) {
                return false;
            }
            if (是目录 || 查询名 == L"__xjs_default_dir__") {
                查询名 = L"folder";
                查询属性 = FILE_ATTRIBUTE_DIRECTORY;
            } else {
                查询属性 = FILE_ATTRIBUTE_NORMAL;
            }
            标志 |= SHGFI_USEFILEATTRIBUTES;
        }

        SHFILEINFOW 文件信息{};
        if (::SHGetFileInfoW(查询名.c_str(), 查询属性, &文件信息, sizeof(文件信息), 标志) == 0 ||
            文件信息.hIcon == nullptr) {
            return false;
        }
        Gdiplus::Bitmap* 位图 = nullptr;
        const bool 转换成功 = 从HICON(位图, 文件信息.hIcon);
        const bool 编码成功 = 转换成功 && 编码PNG(位图, 边长, PNG);
        delete 位图;
        ::DestroyIcon(文件信息.hIcon);
        return 编码成功;
    }

    // GDI+ 是进程级单例：多线程各自 Startup/Shutdown 会让另一线程的图像对象失效。
    static bool 初始化GDI() {
        static std::once_flag 标志;
        static bool 成功 = false;
        std::call_once(标志, [] {
            Gdiplus::GdiplusStartupInput 启动输入;
            ULONG_PTR 令牌 = 0;
            成功 = Gdiplus::GdiplusStartup(&令牌, &启动输入, nullptr) == Gdiplus::Ok;
        });
        return 成功;
    }

    static bool 取PNG编码器(CLSID& 编码器) {
        UINT 数量 = 0;
        UINT 字节 = 0;
        if (Gdiplus::GetImageEncodersSize(&数量, &字节) != Gdiplus::Ok || 字节 == 0) {
            return false;
        }
        // GetImageEncodersSize 返回的是字节数，不保证等于 数量 * sizeof(ImageCodecInfo)；
        // 按字节分配，避免用 vector<ImageCodecInfo>(数量) 少分配导致堆越界。
        std::vector<unsigned char> 缓冲(字节);
        auto* 列表 = reinterpret_cast<Gdiplus::ImageCodecInfo*>(缓冲.data());
        if (Gdiplus::GetImageEncoders(数量, 字节, 列表) != Gdiplus::Ok) {
            return false;
        }
        for (UINT i = 0; i < 数量; ++i) {
            const auto& 项 = 列表[i];
            if (::lstrcmpW(项.MimeType, L"image/png") == 0) {
                编码器 = 项.Clsid;
                return true;
            }
        }
        return false;
    }
};

std::unique_ptr<图标提供器> 创建图标提供器() { return std::make_unique<Windows图标提供器>(); }

std::size_t 取图标提供器缓存内存() { return Windows图标提供器::取缓存内存(); }

}  // namespace 迅捷搜::平台
