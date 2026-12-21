// 平台/Windows/文件属性查询_Windows.cpp
// 旧源 文件同步更新:193-246（文件属性查询类）/ USN:1688（按ID打开文件）
//
// 每盘缓存一个卷句柄（\\.\X:），按 USN 事件的 64 位文件引用号(FRN)直接取属性，
// 绕过"父编号→库ID→逐级拼路径"：
//   · NTFS 且该卷实测能读记录（添加盘时用卷根目录的 FRN 探一次）：一次
//     DeviceIoControl(FSCTL_GET_NTFS_FILE_RECORD) 读 MFT 文件记录，$STANDARD_INFORMATION
//     给时间/属性、未命名 $DATA 给真实大小——全程不开文件句柄。实测单次 6–11µs；
//     "OpenFileById + GetFileInformationByHandle + CloseHandle" 是 178µs，其中关闭句柄
//     一项就占 68%（C 77µs / D 69µs / F 94µs），锁争用为 0。
//   · 其余情况（非 NTFS / 该卷读不了记录）：OpenFileById + GetFileInformationByHandle。
// 读记录失败（文件已删 / 记录号对不上 / 结构异常）一律返回 false，**不逐条回退**——
// 回放里大量事件指向已删文件，逐条再开一次句柄会把均值从 7µs 拉到 15µs。
// 返回 false 时调用方不会改走按路径查询：USN 新建/修改事件直接拒入库（宁可不写，
// 也不写 0 大小/当前时间这类脏值），重命名保留旧行值。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../平台.h"

namespace 迅捷搜::平台 {
namespace {

// FILE_ID_DESCRIPTOR: dwSize(4) + Type(4) + union(FileId=8 / ExtendedFileId=16) => 24 字节。
struct 文件ID描述符 {
    DWORD dwSize;
    int Type;                 // FileIdType = 0
    LARGE_INTEGER FileId;
    BYTE 保留[8];             // 补齐到 sizeof(FILE_ID_DESCRIPTOR)=24
};
static_assert(sizeof(文件ID描述符) == 24, "FILE_ID_DESCRIPTOR must be 24 bytes");
constexpr int 文件ID类型 = 0;  // FileIdType

// FSCTL_GET_NTFS_FILE_RECORD
//   = CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 26, METHOD_BUFFERED, FILE_ANY_ACCESS)
constexpr DWORD 取NTFS文件记录 = 0x00090068u;
// 输入 8 字节（FileReferenceNumber），输出 = 12 字节头 + 文件记录。
// 记录长度随簇大小走（512B 簇 1024 字节，4K 簇 4096 字节），按上限给缓冲。
constexpr std::size_t 记录头字节 = 12;
constexpr std::size_t 记录最大字节 = 4096;

// MFT 文件记录头（FILE_RECORD_SEGMENT_HEADER）偏移
constexpr std::size_t 记录头_首属性偏移 = 0x14;
constexpr std::size_t 记录头_标志 = 0x16;
constexpr std::size_t 记录头_硬链接数 = 0x12;  // USHORT ReferenceCount（硬链接数）
constexpr std::uint16_t 记录标志_使用中 = 0x0001;
constexpr std::uint16_t 记录标志_是目录 = 0x0002;
// 属性类型
constexpr std::uint32_t 属性_标准信息 = 0x10;
constexpr std::uint32_t 属性_数据 = 0x80;
constexpr std::uint32_t 属性_重解析点 = 0xC0;
constexpr std::uint32_t 属性_结束标记 = 0xFFFFFFFFu;

// 记录头/属性头里的定长字段一律按字节拷贝读出：记录缓冲只保证 8 字节对齐，
// 字段本身可能落在奇数偏移上，直接转成整数指针是未定义行为。
inline std::uint16_t 读16(const BYTE* 地址) {
    std::uint16_t 值 = 0;
    std::memcpy(&值, 地址, sizeof(值));
    return 值;
}
inline std::uint32_t 读32(const BYTE* 地址) {
    std::uint32_t 值 = 0;
    std::memcpy(&值, 地址, sizeof(值));
    return 值;
}
inline std::uint64_t 读64(const BYTE* 地址) {
    std::uint64_t 值 = 0;
    std::memcpy(&值, 地址, sizeof(值));
    return 值;
}

// 读 MFT 记录的结果分类：只有"结构异常"才值得再开一次句柄（文件多半还在）。
enum class 记录结果 {
    成功,
    已删除,     // 记录标志无"使用中"：文件已删，事件本就不需要值，不回退
    陈旧,       // ioctl 失败 / 记录号对不上：多为已删或陈旧事件，不回退
    结构异常,   // 魔数不是 FILE / 记录长度异常 / 缺 $STANDARD_INFORMATION /
                //   非目录却没有未命名 $DATA（ATTRIBUTE_LIST、多 extent）→ 回退按句柄查一次
};

// 从 MFT 文件记录解析：$STANDARD_INFORMATION 的时间/属性 + 未命名 $DATA 的真实大小。
// FSCTL_GET_NTFS_FILE_RECORD 返回的记录内核已经还原过更新序列（扇区尾是原始值），
// 这里不能再做一遍 USA 还原，否则会把校验值写进数据、解析全部失败。
记录结果 从MFT记录取信息(const BYTE* 记录, std::size_t 长度, 基础文件信息& 信息) {
    if (长度 < 0x30 || std::memcmp(记录, "FILE", 4) != 0) return 记录结果::结构异常;
    const std::uint16_t 标志 = 读16(记录 + 记录头_标志);
    if ((标志 & 记录标志_使用中) == 0) return 记录结果::已删除;
    const bool 是目录 = (标志 & 记录标志_是目录) != 0;

    基础文件信息 结果{};
    结果.是目录 = 是目录;
    结果.硬链接数 = 读16(记录 + 记录头_硬链接数);
    bool 有标准 = false;
    bool 有数据 = false;
    bool 有重解析点 = false;
    std::uint64_t 数据大小 = 0;
    std::size_t 偏移 = 读16(记录 + 记录头_首属性偏移);
    while (偏移 + 8 <= 长度) {
        const std::uint32_t 类型 = 读32(记录 + 偏移);
        if (类型 == 属性_结束标记) break;
        const std::uint32_t 属性长 = 读32(记录 + 偏移 + 4);
        // 属性长恒为 8 字节对齐且不小于 0x18，异常即停（也不会原地打转）。
        if (属性长 < 0x18 || 偏移 + 属性长 > 长度) break;
        const BYTE 非常驻 = 记录[偏移 + 8];
        const BYTE 名称长 = 记录[偏移 + 9];
        if (类型 == 属性_标准信息 && 非常驻 == 0) {
            const std::size_t 值偏 = 偏移 + 读16(记录 + 偏移 + 0x14);
            if (值偏 + 0x30 <= 长度) {
                // $STANDARD_INFORMATION：创建 / 修改 / MFT变更 / 访问 / 属性位
                结果.创建时间 = static_cast<std::int64_t>(读64(记录 + 值偏));
                结果.修改时间 = static_cast<std::int64_t>(读64(记录 + 值偏 + 8));
                结果.访问时间 = static_cast<std::int64_t>(读64(记录 + 值偏 + 0x18));
                结果.属性 = 读32(记录 + 值偏 + 0x20);
                有标准 = true;
            }
        } else if (类型 == 属性_数据 && 名称长 == 0) {   // 未命名 $DATA（命名流不算）
            if (非常驻 == 0) {
                if (偏移 + 0x18 <= 长度) {
                    数据大小 = 读32(记录 + 偏移 + 0x10);   // 常驻：值长度
                    有数据 = true;
                }
            } else if (偏移 + 0x38 <= 长度) {
                数据大小 = 读64(记录 + 偏移 + 0x30);       // 非常驻：真实大小（非已分配大小）
                有数据 = true;
            }
        } else if (类型 == 属性_重解析点) {
            有重解析点 = true;
        }
        偏移 += 属性长;
    }
    if (!有标准) return 记录结果::结构异常;
    // 非目录却没有未命名 $DATA：主记录里的数据在扩展记录（ATTRIBUTE_LIST / 多 extent），
    // 写 0 会让行大小与父目录汇总全错 —— 当结构异常处理，交给按句柄查询取真实大小。
    if (!是目录 && !有数据) return 记录结果::结构异常;
    结果.大小 = 是目录 ? 0 : 数据大小;
    // 属性位与按路径查询（GetFileAttributesExW）同口径：目录位、重解析点位由记录结构给出，
    // $STANDARD_INFORMATION 只存其余位；一个位都没有时补 NORMAL。
    if (是目录) 结果.属性 |= FILE_ATTRIBUTE_DIRECTORY;
    if (有重解析点) 结果.属性 |= FILE_ATTRIBUTE_REPARSE_POINT;
    if (结果.属性 == 0) 结果.属性 = FILE_ATTRIBUTE_NORMAL;
    信息 = 结果;
    return 记录结果::成功;
}

// 一次 ioctl 取记录，不创建/关闭任何文件句柄。
// 记录号只比低 48 位：本引擎的"文件编号"高 16 位不是 NTFS 序列号（实测与记录头序列号
// 对不上，比 64 位会全部不匹配）；记录是否还在使用由记录头标志判断。
记录结果 读MFT记录(HANDLE 卷句柄, std::uint64_t 编号, 基础文件信息& 信息) {
    LONGLONG 输入[1] = {static_cast<LONGLONG>(编号)};
    alignas(8) BYTE 输出[记录头字节 + 记录最大字节] = {};
    DWORD 返回字节 = 0;
    if (!::DeviceIoControl(卷句柄, 取NTFS文件记录, 输入, sizeof(输入),
                           输出, sizeof(输出), &返回字节, nullptr)) {
        return 记录结果::陈旧;
    }
    if (返回字节 < 记录头字节) return 记录结果::结构异常;
    if ((读64(输出) & 0x0000FFFFFFFFFFFFull) != (编号 & 0x0000FFFFFFFFFFFFull)) {
        return 记录结果::陈旧;
    }
    const std::uint32_t 记录长 = 读32(输出 + 8);
    if (记录长 < 0x30 || 记录长 > 记录最大字节 || 记录头字节 + 记录长 > 返回字节) {
        return 记录结果::结构异常;
    }
    return 从MFT记录取信息(输出 + 记录头字节, 记录长, 信息);
}

// 卷级探测：该卷能不能读 MFT 文件记录。用卷根目录的 FRN 实读一次——与运行期同一口径，
// 不猜记录号（内核会校验序列号，随便给个记录号探测不准）。探测失败就整盘走按句柄查询。
bool 探测可读记录(HANDLE 卷句柄, char 盘符字母) {
    const std::wstring 根路径 = std::wstring(1, 盘符字母) + L":\\";
    HANDLE 根句柄 = ::CreateFileW(根路径.c_str(), FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (根句柄 == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION 根信息{};
    const BOOL 取到 = ::GetFileInformationByHandle(根句柄, &根信息);
    ::CloseHandle(根句柄);
    if (!取到) return false;
    const std::uint64_t 编号 =
        (static_cast<std::uint64_t>(根信息.nFileIndexHigh) << 32) | 根信息.nFileIndexLow;
    基础文件信息 试探{};
    return 读MFT记录(卷句柄, 编号, 试探) == 记录结果::成功;
}

// 非 MFT 路径：OpenFileById + GetFileInformationByHandle（非 NTFS 卷 / 该卷读不了记录）。
// 标志必须带 BACKUP_SEMANTICS（否则目录按 ID 打不开句柄）与 OPEN_REPARSE_POINT
// （重解析点取链接自身，与读 MFT 记录、按路径查询同口径）；实测这个组合也比
// FILE_ATTRIBUTE_NORMAL 快（56µs vs 78µs）。
bool 按句柄取信息(HANDLE 卷句柄, std::uint64_t 编号, 基础文件信息& 信息) {
    文件ID描述符 描述{};
    描述.dwSize = sizeof(文件ID描述符);
    描述.Type = 文件ID类型;
    描述.FileId.QuadPart = static_cast<LONGLONG>(编号);

    HANDLE 文件句柄 = ::OpenFileById(卷句柄, reinterpret_cast<LPFILE_ID_DESCRIPTOR>(&描述),
                                     FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr,
                                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
    if (文件句柄 == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION 数据{};
    const BOOL 成功 = ::GetFileInformationByHandle(文件句柄, &数据);
    ::CloseHandle(文件句柄);
    if (!成功) return false;

    const auto 转64 = [](const FILETIME& 时间) -> std::int64_t {
        ULARGE_INTEGER 值{};
        值.LowPart = 时间.dwLowDateTime;
        值.HighPart = 时间.dwHighDateTime;
        return static_cast<std::int64_t>(值.QuadPart);
    };
    信息 = 基础文件信息{};
    信息.是目录 = (数据.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    信息.大小 = 信息.是目录
                    ? 0
                    : ((static_cast<std::uint64_t>(数据.nFileSizeHigh) << 32) | 数据.nFileSizeLow);
    信息.创建时间 = 转64(数据.ftCreationTime);
    信息.修改时间 = 转64(数据.ftLastWriteTime);
    信息.访问时间 = 转64(数据.ftLastAccessTime);
    信息.属性 = 数据.dwFileAttributes;
    信息.硬链接数 = 数据.nNumberOfLinks;
    return true;
}

std::string 宽转UTF8文本(const wchar_t* 文本, int 字符数) {
    if (文本 == nullptr || 字符数 <= 0) return {};
    const int 字节数 =
        ::WideCharToMultiByte(CP_UTF8, 0, 文本, 字符数, nullptr, 0, nullptr, nullptr);
    if (字节数 <= 0) return {};
    std::string 输出(static_cast<std::size_t>(字节数), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 文本, 字符数, 输出.data(), 字节数, nullptr, nullptr);
    return 输出;
}

std::wstring UTF8转宽文本(std::string_view 文本) {
    if (文本.empty()) return {};
    const int 字符数 = ::MultiByteToWideChar(CP_UTF8, 0, 文本.data(),
                                             static_cast<int>(文本.size()), nullptr, 0);
    if (字符数 <= 0) return {};
    std::wstring 输出(static_cast<std::size_t>(字符数), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, 文本.data(), static_cast<int>(文本.size()),
                          输出.data(), 字符数);
    return 输出;
}

// FindFirstFileNameW/FindNextFileNameW 枚举一个路径同源的全部硬链接名（卷相对路径，
// 形如 "\dir\file"）；前缀盘符拼成完整路径。任何一步失败都返回空列表。
// 注意：FindFirstFileNameW 第一参是路径字符串（LPCWSTR），不是文件句柄。
std::vector<std::string> 枚举硬链接(WORD 盘符字母, const std::wstring& 任一链接路径) {
    std::vector<std::string> 结果;
    if (盘符字母 == 0 || 任一链接路径.empty()) return 结果;
    std::vector<wchar_t> 缓冲(32768, L'\0');
    DWORD 长度 = static_cast<DWORD>(缓冲.size());
    const HANDLE 查找句柄 =
        ::FindFirstFileNameW(任一链接路径.c_str(), 0, &长度, 缓冲.data());
    if (查找句柄 == INVALID_HANDLE_VALUE) return 结果;
    for (;;) {
        std::wstring 相对(缓冲.data(), 长度);
        while (!相对.empty() && 相对.back() == L'\0') 相对.pop_back();
        if (!相对.empty()) {
            std::wstring 完整;
            完整.push_back(static_cast<wchar_t>(盘符字母));
            完整.push_back(L':');
            if (相对[0] != L'\\' && 相对[0] != L'/') 完整.push_back(L'\\');
            完整 += 相对;
            std::string UTF8 = 宽转UTF8文本(完整.c_str(), static_cast<int>(完整.size()));
            if (!UTF8.empty()) 结果.push_back(std::move(UTF8));
        }
        长度 = static_cast<DWORD>(缓冲.size());
        if (!::FindNextFileNameW(查找句柄, &长度, 缓冲.data())) break;
    }
    ::FindClose(查找句柄);
    return 结果;
}

struct 卷项 {
    HANDLE 句柄 = INVALID_HANDLE_VALUE;
    bool 可读记录 = false;   // NTFS 且该卷实测能读 MFT 文件记录
};

}  // namespace

struct 文件属性查询::实现 {
    // 读写锁：查询持共享锁做完整段 I/O，添加/移除/清空持独占锁换句柄。
    // 拔盘时关卷句柄不能落在"某个查询正拿着它做 DeviceIoControl"的中间——句柄值被系统
    // 复用后，那次调用会打到别的对象上。查询之间互不阻塞，同步风暴期不会被串成一条线。
    mutable std::shared_mutex 锁;
    std::unordered_map<char, 卷项> 卷表;   // 盘符大写字母 → 卷句柄

    // 读记录失败取证（下标 = 盘符 - 'A'）。查询持共享锁并发跑，必须用原子量。
    // "记录已删"是正常结局不计；陈旧与结构异常都要计，结构异常还单独计一次回退。
    mutable std::atomic<std::uint64_t> 读记录失败[26];
    mutable std::atomic<std::uint64_t> 结构异常回退[26];

    实现() {
        for (auto& 值 : 读记录失败) 值.store(0, std::memory_order_relaxed);
        for (auto& 值 : 结构异常回退) 值.store(0, std::memory_order_relaxed);
    }

    void 记失败(char 盘符字母, bool 结构异常) const {
        if (盘符字母 < 'A' || 盘符字母 > 'Z') return;
        const int 序 = 盘符字母 - 'A';
        读记录失败[序].fetch_add(1, std::memory_order_relaxed);
        if (结构异常) 结构异常回退[序].fetch_add(1, std::memory_order_relaxed);
    }
};

文件属性查询::文件属性查询() : m_实现(std::make_unique<实现>()) {}
文件属性查询::~文件属性查询() { 清空(); }

bool 文件属性查询::添加盘(char 盘符字母) {
    盘符字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    if (盘符字母 < 'A' || 盘符字母 > 'Z') return false;
    // 在锁外打开卷，避免 CreateFile 期间阻塞其它查询。
    const std::wstring 路径 = L"\\\\.\\" + std::wstring(1, 盘符字母) + L":";
    // 只读卷句柄：两条路径都只需读取元数据；实测 GENERIC_READ 比 READ|WRITE 每条快约 30µs。
    HANDLE 句柄 = ::CreateFileW(路径.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) return false;
    // 文件系统名：只有 NTFS 才可能读 MFT 文件记录；再实读一次卷根目录的记录确认该卷支持
    // （不支持/权限不足就整盘走 OpenFileById，不在运行期逐条回退）。
    const std::wstring 根路径 = std::wstring(1, 盘符字母) + L":\\";
    wchar_t 文件系统名[16] = {};
    const bool 是NTFS =
        ::GetVolumeInformationW(根路径.c_str(), nullptr, 0, nullptr, nullptr, nullptr,
                                文件系统名, 16) != FALSE &&
        _wcsicmp(文件系统名, L"NTFS") == 0;
    const bool 可读记录 = 是NTFS && 探测可读记录(句柄, 盘符字母);
    // 独占锁换句柄：已有旧句柄一律换成本次新开的——拔插/重格式化后旧句柄已失效，
    // 复用它会让该盘所有属性查询失败到进程重启。重复添加仍是幂等返回 true。
    std::unique_lock<std::shared_mutex> 守卫(m_实现->锁);
    auto 已有 = m_实现->卷表.find(盘符字母);
    if (已有 != m_实现->卷表.end()) {
        const HANDLE 旧句柄 = 已有->second.句柄;
        已有->second = 卷项{句柄, 可读记录};
        if (旧句柄 != INVALID_HANDLE_VALUE) ::CloseHandle(旧句柄);
        return true;
    }
    m_实现->卷表.emplace(盘符字母, 卷项{句柄, 可读记录});
    return true;
}

void 文件属性查询::移除盘(char 盘符字母) {
    盘符字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    // 独占锁：等在飞的查询收尾再关句柄。拔盘路径由 处理分区被移除 调用。
    std::unique_lock<std::shared_mutex> 守卫(m_实现->锁);
    auto 项 = m_实现->卷表.find(盘符字母);
    if (项 == m_实现->卷表.end()) return;
    const HANDLE 待关 = 项->second.句柄;
    m_实现->卷表.erase(项);
    if (待关 != INVALID_HANDLE_VALUE) ::CloseHandle(待关);
}

void 文件属性查询::清空() {
    std::unique_lock<std::shared_mutex> 守卫(m_实现->锁);
    std::vector<HANDLE> 待关;
    待关.reserve(m_实现->卷表.size());
    for (auto& 项 : m_实现->卷表) {
        if (项.second.句柄 != INVALID_HANDLE_VALUE) 待关.push_back(项.second.句柄);
    }
    m_实现->卷表.clear();
    for (HANDLE 句柄 : 待关) ::CloseHandle(句柄);
}

bool 文件属性查询::查询(char 盘符字母, std::uint64_t 文件编号, 基础文件信息& 信息) const {
    盘符字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    if (文件编号 == 0) return false;
    // 共享锁：查询之间并发，移除盘/清空等在飞的查询收尾才关句柄。
    std::shared_lock<std::shared_mutex> 守卫(m_实现->锁);
    auto 项 = m_实现->卷表.find(盘符字母);
    if (项 == m_实现->卷表.end()) return false;
    const HANDLE 卷句柄 = 项->second.句柄;
    if (卷句柄 == INVALID_HANDLE_VALUE) return false;

    if (项->second.可读记录) {
        const 记录结果 结果 = 读MFT记录(卷句柄, 文件编号, 信息);
        if (结果 == 记录结果::成功) return true;
        m_实现->记失败(盘符字母, 结果 == 记录结果::结构异常);
        // 已删 / 陈旧：事件本就不需要值，直接 false，不再二次打盘。
        if (结果 != 记录结果::结构异常) return false;
        // 结构异常：文件多半还在，回退按句柄查一次 —— 宁可多一次 I/O，也不把活文件
        // 漏索引（上层对取不到属性的新建/修改事件是直接拒入库的）。
    }
    return 按句柄取信息(卷句柄, 文件编号, 信息);
}

bool 文件属性查询::枚举硬链接路径(char 盘符字母, std::uint64_t 文件编号,
                                  std::vector<std::string>& 完整路径列表) const {
    完整路径列表.clear();
    盘符字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    if (盘符字母 < 'A' || 盘符字母 > 'Z' || 文件编号 == 0) return false;
    std::shared_lock<std::shared_mutex> 守卫(m_实现->锁);
    auto 项 = m_实现->卷表.find(盘符字母);
    if (项 == m_实现->卷表.end() || 项->second.句柄 == INVALID_HANDLE_VALUE) return false;
    文件ID描述符 描述{};
    描述.dwSize = sizeof(文件ID描述符);
    描述.Type = 文件ID类型;
    描述.FileId.QuadPart = static_cast<LONGLONG>(文件编号);
    HANDLE 文件句柄 = ::OpenFileById(项->second.句柄, reinterpret_cast<LPFILE_ID_DESCRIPTOR>(&描述),
                                     FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr,
                                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
    if (文件句柄 == INVALID_HANDLE_VALUE) return false;
    const DWORD 需长 = ::GetFinalPathNameByHandleW(文件句柄, nullptr, 0, FILE_NAME_NORMALIZED);
    if (需长 == 0) {
        ::CloseHandle(文件句柄);
        return false;
    }
    std::wstring 路径(static_cast<std::size_t>(需长) + 1, L'\0');
    const DWORD 取长 =
        ::GetFinalPathNameByHandleW(文件句柄, 路径.data(), 需长 + 1, FILE_NAME_NORMALIZED);
    ::CloseHandle(文件句柄);
    if (取长 == 0 || 取长 > 需长) return false;
    路径.resize(取长);
    if (路径.size() >= 4 && 路径.compare(0, 4, L"\\\\?\\") == 0) {
        路径.erase(0, 4);  // 去掉本地卷路径的 \\?\ 前缀
    }
    完整路径列表 = 枚举硬链接(static_cast<WORD>(盘符字母), 路径);
    return !完整路径列表.empty();
}

bool 枚举文件硬链接路径(std::string_view 路径UTF8, std::vector<std::string>& 完整路径列表) {
    完整路径列表.clear();
    if (路径UTF8.empty()) return false;
    const std::wstring 宽路径 = UTF8转宽文本(路径UTF8);
    if (宽路径.empty()) return false;
    HANDLE 文件句柄 = ::CreateFileW(宽路径.c_str(), FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                    nullptr);
    if (文件句柄 == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION 数据{};
    const BOOL 成功 = ::GetFileInformationByHandle(文件句柄, &数据);
    ::CloseHandle(文件句柄);
    if (!成功 || 数据.nNumberOfLinks <= 1) return false;  // 单链接无兄弟行，省一次枚举
    WORD 盘符字母 = 0;
    if (宽路径.size() >= 3 && 宽路径[1] == L':') {
        wchar_t 字 = 宽路径[0];
        if (字 >= L'a' && 字 <= L'z') 字 = static_cast<wchar_t>(字 - L'a' + L'A');
        if (字 >= L'A' && 字 <= L'Z') 盘符字母 = static_cast<WORD>(字);
    }
    if (盘符字母 == 0) return false;
    完整路径列表 = 枚举硬链接(盘符字母, 宽路径);
    return !完整路径列表.empty();
}

std::uint64_t 文件属性查询::读记录失败数(char 盘符字母) const {
    盘符字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    if (盘符字母 < 'A' || 盘符字母 > 'Z') return 0;
    return m_实现->读记录失败[盘符字母 - 'A'].load(std::memory_order_relaxed);
}

std::uint64_t 文件属性查询::结构异常回退数(char 盘符字母) const {
    盘符字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    if (盘符字母 < 'A' || 盘符字母 > 'Z') return 0;
    return m_实现->结构异常回退[盘符字母 - 'A'].load(std::memory_order_relaxed);
}

}  // namespace 迅捷搜::平台
