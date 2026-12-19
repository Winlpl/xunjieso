// 平台/Windows/USN监听_Windows.cpp
// 旧源：MFT:1310-1320（创建USN）、:1280-1308（删除USN）、:1335-1355（是否被覆盖）、
//      :1370-1382（是否被重建）、:1393-1403（会话编号）、:1430-1440（起点）、:1450-1459（终点）、
//      :1486-1589（开始监听：READ_USN_JOURNAL 循环）
#include "USN监听_Windows.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <string>

namespace 迅捷搜::平台::Windows {
namespace {

// P1-2（重开 D-213/D-221）：原版 MFT:1500-1507 READ_USN_JOURNAL_DATA.ReasonMask
// 实际是 21 位，不是旧注释所称的“7 位”——CLOSE/BASIC_INFO_CHANGE/HARD_LINK/NAMED_DATA/
// EA/SECURITY/STREAM 等全在下发范围，再由 USN分派器 逐位折算（硬链接→变化类型10、
// BASIC_INFO→修改）。少收这些位会让硬链接与基本信息修改事件永久缺失。
constexpr DWORD 关心原因 =
    USN_REASON_BASIC_INFO_CHANGE | USN_REASON_CLOSE | USN_REASON_COMPRESSION_CHANGE |
    USN_REASON_DATA_EXTEND | USN_REASON_DATA_OVERWRITE | USN_REASON_DATA_TRUNCATION |
    USN_REASON_EA_CHANGE | USN_REASON_ENCRYPTION_CHANGE | USN_REASON_FILE_CREATE |
    USN_REASON_FILE_DELETE | USN_REASON_HARD_LINK_CHANGE | USN_REASON_INDEXABLE_CHANGE |
    USN_REASON_NAMED_DATA_EXTEND | USN_REASON_NAMED_DATA_OVERWRITE |
    USN_REASON_NAMED_DATA_TRUNCATION | USN_REASON_OBJECT_ID_CHANGE |
    USN_REASON_RENAME_NEW_NAME | USN_REASON_RENAME_OLD_NAME |
    USN_REASON_REPARSE_POINT_CHANGE | USN_REASON_SECURITY_CHANGE | USN_REASON_STREAM_CHANGE;

bool 查询日志(HANDLE 句柄, USN_JOURNAL_DATA& 数据) {
    数据 = {};
    DWORD 返回字节 = 0;
    return ::DeviceIoControl(句柄, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &数据, sizeof(数据),
                             &返回字节, nullptr) != FALSE;
}

}  // namespace

USN监听::~USN监听() { 关闭(); }

bool USN监听::打开(char 盘符字母) {
    关闭();
    if (盘符字母 >= 'a' && 盘符字母 <= 'z') {
        盘符字母 = static_cast<char>(盘符字母 - 'a' + 'A');
    }
    if (盘符字母 < 'A' || 盘符字母 > 'Z') {
        return false;
    }
    const std::wstring 路径 = L"\\\\.\\" + std::wstring(1, 盘符字母) + L":";
    const HANDLE 句柄 = ::CreateFileW(路径.c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                      0, nullptr);
    if (句柄 == INVALID_HANDLE_VALUE) {
        return false;
    }
    m_句柄 = 句柄;
    m_盘符 = 盘符字母;
    return true;
}

void USN监听::关闭() {
    if (m_句柄 != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_句柄));
        m_句柄 = nullptr;
    }
    m_盘符 = 0;
}

bool USN监听::是否已打开() const noexcept { return m_句柄 != nullptr; }

bool USN监听::创建USN日志() {
    if (m_句柄 == nullptr) {
        return false;
    }
    CREATE_USN_JOURNAL_DATA 参数{0, 0};
    DWORD 返回字节 = 0;
    return ::DeviceIoControl(static_cast<HANDLE>(m_句柄), FSCTL_CREATE_USN_JOURNAL, &参数,
                             sizeof(参数), nullptr, 0, &返回字节, nullptr) != FALSE;
}

bool USN监听::删除USN日志(bool 等待删除完成) {
    if (m_句柄 == nullptr) {
        return false;
    }
    DELETE_USN_JOURNAL_DATA 参数{};
    参数.UsnJournalID = static_cast<DWORDLONG>(取会话编号());
    参数.DeleteFlags = USN_DELETE_FLAG_DELETE;
    DWORD 返回字节 = 0;
    BOOL 状态 = ::DeviceIoControl(static_cast<HANDLE>(m_句柄), FSCTL_DELETE_USN_JOURNAL, &参数,
                                  sizeof(参数), nullptr, 0, &返回字节, nullptr);
    if (等待删除完成) {
        while (状态) {
            USN_JOURNAL_DATA 数据{};
            if (查询日志(static_cast<HANDLE>(m_句柄), 数据) || ::GetLastError() != 1178) {
                break;
            }
            ::Sleep(10);  // 旧源 :1299：还在删除中，10ms 后重试
        }
    }
    return 状态 != FALSE;
}

std::int64_t USN监听::取会话编号() const {
    if (m_句柄 == nullptr) {
        return 0;
    }
    USN_JOURNAL_DATA 数据{};
    if (!查询日志(static_cast<HANDLE>(m_句柄), 数据)) {
        return 0;
    }
    return static_cast<std::int64_t>(数据.UsnJournalID);
}

std::int64_t USN监听::取起点编号() const {
    if (m_句柄 == nullptr) {
        return 0;
    }
    USN_JOURNAL_DATA 数据{};
    if (!查询日志(static_cast<HANDLE>(m_句柄), 数据)) {
        return 0;
    }
    return static_cast<std::int64_t>(数据.FirstUsn);
}

std::int64_t USN监听::取终点编号() const {
    if (m_句柄 == nullptr) {
        return 0;
    }
    USN_JOURNAL_DATA 数据{};
    if (!查询日志(static_cast<HANDLE>(m_句柄), 数据)) {
        return 0;
    }
    return static_cast<std::int64_t>(数据.NextUsn);
}

bool USN监听::USN是否被覆盖(std::int64_t 编号) const {
    if (m_句柄 == nullptr || 编号 == 0) {
        return false;  // 旧源 :1330：初始化的不算覆盖
    }
    USN_JOURNAL_DATA 数据{};
    if (!查询日志(static_cast<HANDLE>(m_句柄), 数据)) {
        return true;  // 查询失败按「已被覆盖」保守处理
    }
    return 编号 < static_cast<std::int64_t>(数据.FirstUsn);
}

bool USN监听::USN是否被重建(std::int64_t 会话编号) const {
    if (m_句柄 == nullptr || 会话编号 == 0) {
        return false;
    }
    USN_JOURNAL_DATA 数据{};
    if (!查询日志(static_cast<HANDLE>(m_句柄), 数据)) {
        return true;
    }
    return 会话编号 != static_cast<std::int64_t>(数据.UsnJournalID);
}

USN监听::读批结果 USN监听::读一批(std::int64_t 起点编号, std::vector<std::uint8_t>& 缓冲,
                                  std::uint32_t 原因掩码) {
    读批结果 结果;
    if (m_句柄 == nullptr) {
        结果.错误码 = 6;  // ERROR_INVALID_HANDLE
        return 结果;
    }
    if (缓冲.size() < 4096) {
        缓冲.resize(建议缓冲字节());
    }
    const HANDLE 句柄 = static_cast<HANDLE>(m_句柄);

    USN_JOURNAL_DATA 日志{};
    if (!查询日志(句柄, 日志)) {
        // 旧源 :1488-1494：未开启则创建后重查，仍失败就放弃本轮
        if (!创建USN日志() || !查询日志(句柄, 日志)) {
            结果.错误码 = ::GetLastError();
            return 结果;
        }
    }

    const USN 起点 = (起点编号 == 0) ? 日志.FirstUsn : static_cast<USN>(起点编号);
    READ_USN_JOURNAL_DATA_V0 读参数{};
    读参数.StartUsn = 起点;
    读参数.ReasonMask = (原因掩码 != 0) ? 原因掩码 : 关心原因;
    读参数.ReturnOnlyOnClose = FALSE;
    // D-448 / D-455：BytesToWaitFor=0 → 有数据立即返回、没数据也立即返回，**不在内核里阻塞**。
    // 实测该 ioctl 忽略 Timeout：BytesToWaitFor=1 时读线程会一直睡到有匹配记录（退出只能靠
    // CancelSynchronousIo，拔出的卷可能取消失效）；BytesToWaitFor=0 时若剩余记录全被 ReasonMask
    // 滤掉同样会睡死。两条都堵过，所以引擎一律不阻塞——空闲节奏交给调用方的条件变量等待。
    读参数.Timeout = 0;
    读参数.BytesToWaitFor = 0;
    读参数.UsnJournalID = 日志.UsnJournalID;

    DWORD 返回字节 = 0;
    BOOL 状态 = ::DeviceIoControl(句柄, FSCTL_READ_USN_JOURNAL, &读参数, sizeof(读参数),
                                  缓冲.data(), static_cast<DWORD>(缓冲.size()), &返回字节,
                                  nullptr);
    if (!状态) {
        const DWORD 错误 = ::GetLastError();
        // 旧源 :1523-1538：1178/1179 → 重建 journal 后重试一次
        if (错误 == 1178 || 错误 == 1179) {
            if (创建USN日志() && 查询日志(句柄, 日志)) {
                读参数.UsnJournalID = 日志.UsnJournalID;
                读参数.StartUsn = 日志.FirstUsn;
                返回字节 = 0;
                状态 = ::DeviceIoControl(句柄, FSCTL_READ_USN_JOURNAL, &读参数, sizeof(读参数),
                                         缓冲.data(), static_cast<DWORD>(缓冲.size()), &返回字节,
                                         nullptr);
            }
        }
        if (!状态) {
            结果.错误码 = 错误;
            return 结果;
        }
    }

    if (返回字节 <= sizeof(USN)) {
        结果.成功 = true;
        结果.空闲 = true;   // 旧源 :1547：只有「下一 USN」头，没有记录
        结果.有效字节 = 返回字节;
        // 没有匹配记录 ≠ 没有下一编号：缓冲首 8 字节恒为「下一 USN」。ReasonMask 滤掉整段
        // 记录时该编号已前进，必须回传，否则补录游标卡在该段、实时侧每轮重扫（下一编号=0）。
        if (返回字节 >= sizeof(USN)) {
            结果.下一编号 = *reinterpret_cast<const USN*>(缓冲.data());
        }
        return 结果;
    }

    结果.成功 = true;
    结果.空闲 = false;
    结果.有效字节 = 返回字节;
    结果.下一编号 = *reinterpret_cast<const USN*>(缓冲.data());  // 旧源 :1586

    // 旧源 :1558-1579：逐条走 RecordLength，双防线（最小长度/越界）由调用方解析时再校验
    const std::size_t 起点偏移 = sizeof(USN);
    std::size_t 偏移 = 起点偏移;
    while (偏移 < 返回字节) {
        const USN_RECORD* 记录 = reinterpret_cast<const USN_RECORD*>(缓冲.data() + 偏移);
        if (记录->RecordLength < sizeof(USN_RECORD)) {
            break;
        }
        if (偏移 + 记录->RecordLength > 返回字节) {
            break;
        }
        ++结果.记录数;
        偏移 += 记录->RecordLength;
    }
    return 结果;
}

}  // namespace 迅捷搜::平台::Windows
