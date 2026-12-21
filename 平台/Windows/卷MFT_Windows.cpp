#include "卷MFT_Windows.h"

#include "MFT原版/mft遍历.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <cstdint>
#include <string>

namespace 迅捷搜::平台::Windows {
namespace {

void 宽转UTF8到(const std::wstring& 宽, std::string& 输出) {
    输出.clear();
    if (宽.empty()) {
        return;
    }
    const int 长 = static_cast<int>(宽.size());
    char 栈缓冲[512];
    if (长 * 4 <= static_cast<int>(sizeof(栈缓冲))) {
        const int 实际 = ::WideCharToMultiByte(CP_UTF8, 0, 宽.data(), 长, 栈缓冲,
                                              static_cast<int>(sizeof(栈缓冲)), nullptr, nullptr);
        if (实际 > 0) {
            输出.assign(栈缓冲, static_cast<std::size_t>(实际));
        }
        return;
    }
    // 长路径/长文件名才走两遍：先问长度再精确分配。
    const int 需要 = ::WideCharToMultiByte(CP_UTF8, 0, 宽.data(), 长, nullptr, 0, nullptr, nullptr);
    if (需要 <= 0) {
        return;
    }
    // 复用输出串已有的容量；resize 不会缩小到需要以下再扩容。
    if (输出.capacity() < static_cast<std::size_t>(需要)) {
        输出.reserve(static_cast<std::size_t>(需要));
    }
    输出.resize(static_cast<std::size_t>(需要));
    const int 实际 = ::WideCharToMultiByte(CP_UTF8, 0, 宽.data(), 长, 输出.data(), 需要, nullptr, nullptr);
    if (实际 <= 0) {
        输出.clear();
        return;
    }
    输出.resize(static_cast<std::size_t>(实际));
}

// MFT 遍历层用 thread_local 记录信息 复用记录对象；这里同样把
// 索引::MFT记录 填进调用方给的缓冲区，避免每 3M 条记录都重建 vector/string。
void 填充记录(const MFT遍历::记录信息& 信息, 索引::MFT记录& 记录) {
    记录.flags = 信息.标志;
    记录.有效 = 信息.在用;
    记录.目录 = 信息.是目录;
    记录.扩展记录 = 信息.是扩展记录;
    记录.标准信息存在 = 信息.有标准信息;
    // P3-1 A（2026-12-10）：生产适配层也必须保留完整 FILEID。
    // mft遍历 已按 生成文件编号 生成 Seq<<48 | 记录号，这里直接取，不能再折成裸记录号。
    记录.文件编号 = static_cast<std::int64_t>(信息.文件编号);
    记录.源文件编号 = static_cast<std::int64_t>(信息.基记录);
    记录.标准创建时间 = static_cast<std::int64_t>(信息.标准创建时间);
    记录.标准修改时间 = static_cast<std::int64_t>(信息.标准写入时间);
    记录.标准访问时间 = static_cast<std::int64_t>(信息.标准访问时间);
    记录.标准文件属性 = static_cast<std::int32_t>(信息.标准文件属性);
    记录.文件大小 = static_cast<std::int64_t>(信息.匿名数据大小);
    记录.大小已知 = 信息.有匿名数据;

    // 已删除记录在 `归一化` 首行就会被 flags&1 丢弃；这里先返回空属性，
    // 避免为 3M 记录里的 1.6M 已删除项逐条做 UTF-16→UTF-8 转换与 vector 分配。
    if ((记录.flags & 0x0001) == 0 || !信息.在用) {
        记录.数据段.clear();
        记录.属性.clear();
        return;
    }

    const std::size_t 名数 = 信息.文件名列表.size();
    记录.属性.resize(名数);
    for (std::size_t i = 0; i < 名数; ++i) {
        const MFT遍历::文件名信息& 项 = 信息.文件名列表[i];
        索引::MFT文件名项& 输出 = 记录.属性[i];
        // P3-1 A：$FILE_NAME 的 parentFileReference 是完整 FILEID，保留高 16 位序列号。
        输出.父目录编号 = static_cast<std::int64_t>(项.父目录引用);
        输出.创建时间 = static_cast<std::int64_t>(项.创建时间);
        输出.修改时间 = static_cast<std::int64_t>(项.写入时间);
        输出.访问时间 = static_cast<std::int64_t>(项.访问时间);
        输出.文件属性 = static_cast<std::int32_t>(项.文件属性);
        输出.命名空间 = static_cast<std::int8_t>(项.命名空间);
        宽转UTF8到(项.名称, 输出.文件名);
    }
}

}  // namespace

void 转换记录(const MFT遍历::记录信息& 信息, 索引::MFT记录& 记录) {
    填充记录(信息, 记录);
}

MFT卷::~MFT卷() { 关闭(); }

bool MFT卷::打开(std::wstring_view 盘符) {
    关闭();
    wchar_t 字母 = 0;
    for (const wchar_t 字符 : 盘符) {
        if (字符 >= L'A' && 字符 <= L'Z') {
            字母 = 字符;
            break;
        }
        if (字符 >= L'a' && 字符 <= L'z') {
            字母 = static_cast<wchar_t>(字符 - L'a' + L'A');
            break;
        }
    }
    if (字母 == 0) {
        m_错误 = "盘符为空";
        return false;
    }

    const std::wstring 设备 = std::wstring(L"\\\\.\\") + 字母 + L":";
    HANDLE 句柄 = ::CreateFileW(设备.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) {
        m_错误 = "打开卷失败";
        return false;
    }

    NTFS_VOLUME_DATA_BUFFER 卷数据{};
    DWORD 返回长 = 0;
    if (::DeviceIoControl(句柄, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &卷数据, sizeof(卷数据), &返回长,
                          nullptr) == 0) {
        m_错误 = "FSCTL_GET_NTFS_VOLUME_DATA 失败";
        ::CloseHandle(句柄);
        return false;
    }
    if (卷数据.BytesPerCluster == 0 || 卷数据.BytesPerFileRecordSegment == 0) {
        m_错误 = "卷参数异常（簇/记录字节为 0）";
        ::CloseHandle(句柄);
        return false;
    }

    m_卷句柄 = 句柄;
    m_盘符字母 = 字母;
    m_簇字节 = 卷数据.BytesPerCluster;
    m_记录字节 = 卷数据.BytesPerFileRecordSegment;
    m_记录总数 = static_cast<std::size_t>(卷数据.MftValidDataLength.QuadPart /
                                         static_cast<std::int64_t>(卷数据.BytesPerFileRecordSegment));
    return true;
}

void MFT卷::关闭() {
    if (m_卷句柄 != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_卷句柄));
        m_卷句柄 = nullptr;
    }
    m_盘符字母 = 0;
    m_簇字节 = 0;
    m_记录字节 = 0;
    m_记录总数 = 0;
}

bool MFT卷::枚举(const std::function<bool(const 索引::MFT记录&, std::size_t, std::size_t)>& 回调) {
    if (m_盘符字母 == 0) {
        m_错误 = "卷未打开";
        return false;
    }

    // 局部桥：把原版 __stdcall 回调转成 std::function，并做字段映射
    struct 桥 {
        const std::function<bool(const 索引::MFT记录&, std::size_t, std::size_t)>* 回调;
        static bool __stdcall 调用(void* 上下文, const MFT遍历::记录信息& 信息, int 索引, int 总数) {
            const 桥* 自 = static_cast<const 桥*>(上下文);
            // 每线程一条可复用记录：容量随首条记录建立，后续只改字段/复用字符串缓冲。
            thread_local 索引::MFT记录 记录;
            填充记录(信息, 记录);
            return (*自->回调)(记录, static_cast<std::size_t>(索引), static_cast<std::size_t>(总数));
        }
    };

    桥 上下文{&回调};
    MFT遍历::枚举选项 选项;
    选项.整表载入内存 = false;  // 流式分块：边读边回调，进度可见，峰值内存只占流缓冲
    // 流缓冲/在飞路数可用 设置流缓冲字节/设置在飞读取数 覆盖（0 = 下面的生产默认）。
    选项.流缓冲字节 = m_流缓冲字节 != 0 ? m_流缓冲字节 : 16u * 1024u * 1024u;  // 16MB（4MB×4 路）：与 64MB 同速，峰值工作集降到 36.8MB
    选项.在飞读取数 = m_在飞读取数 > 0 ? m_在飞读取数 : 4;  // 读盘与解析重叠（mft遍历 默认值，显式写明）
    选项.跳过已删除 = true;       // 已删除记录不产生任何行，MFT 读取层直接丢弃，避免白建记录对象
    选项.跳过空闲段 = true;       // $BITMAP 空闲段整段跳过（原版 MFT 同口径），只读在用记录所在块
    选项.包含数据运行 = false;       // 只需文件名/大小/时间，运行表不落内存
    选项.合并扩展文件名 = m_合并文件扩展名;  // 默认保留基记录全名口径；索引层顺序归并路径用 false
    选项.合并扩展目录名 = m_合并目录扩展名;
    选项.合并扩展数据大小 = m_合并扩展数据大小;
    // 2026-12-10 四卷全盘实测（xjs_mft_bench，单进程单线程串行，回调只计数）：
    // 16MB（4MB×4 路）/ 无缓冲与 64MB 同速：四卷 44.393 s vs 44.537 s（3 轮总），
    // 峰值工作集 36.8MB vs 68.9MB；C 5.66–7.14 s、F 6.54–6.78 s。8 路在 C 盘反而慢约 5.4%，
    // 128MB 无稳定收益且峰值内存翻倍，缓冲读依赖系统缓存、会抬高缓存占用。
    // 调参前先重跑基准，不要用单轮结果下结论。

    const bool 成功 = MFT遍历::枚举NTFS的MFT(m_盘符字母, &上下文, &桥::调用, 选项);
    if (!成功) {
        m_错误 = "MFT 枚举失败";
    }
    return 成功;
}

}  // namespace 迅捷搜::平台::Windows

