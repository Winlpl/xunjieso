// 平台/Windows/API监听_Windows.cpp
#include "API监听_Windows.h"

#include <windows.h>

#include <chrono>
#include <vector>

#include "../../工具/线程类型.h"

namespace 迅捷搜::平台::Windows {
namespace {

std::string 宽转UTF8(const wchar_t* 文本, int 字符数) {
    if (文本 == nullptr || 字符数 <= 0) {
        return {};
    }
    const int 字节数 =
        ::WideCharToMultiByte(CP_UTF8, 0, 文本, 字符数, nullptr, 0, nullptr, nullptr);
    std::string 输出(static_cast<std::size_t>(字节数), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 文本, 字符数, 输出.data(), 字节数, nullptr, nullptr);
    return 输出;
}

// 新建/重命名的目录标志：保留一次 stat 作为「消费者预读失败」时的兜底
// （消费者阶段2 会按完整路径预读属性，成功后以预读为准；这里只在读不到属性时才用到）。
// 修改通知不 stat：一次复制/编译会连发几十条 MODIFIED，逐条 stat 是纯浪费（属性由预读统一给）。
bool 是否目录路径(const std::wstring& 路径) {
    const DWORD 属性 = ::GetFileAttributesW(路径.c_str());
    return 属性 != INVALID_FILE_ATTRIBUTES && (属性 & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

constexpr DWORD 默认过滤 = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                             FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                             FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION |
                             FILE_NOTIFY_CHANGE_SECURITY;

// 待定删除（REMOVED 暂存）的最大等待：大小写改名的配对 RENAMED_OLD 紧随其后到达，
// 真删除等不到配对，超时后按删除冲刷。
constexpr DWORD 待定删除等待毫秒 = 50;

}  // namespace

API监听线程::API监听线程(std::wstring 目录路径, 同步::同步队列& 队列,
                         溢出回调 溢出)
    : m_目录路径(std::move(目录路径)), m_队列(队列), m_溢出回调(std::move(溢出)) {
    // 盘符前缀：首个字母 + ":\"，与 USN 事件保持同一套盘符口径
    for (const wchar_t 字符 : m_目录路径) {
        if ((字符 >= L'A' && 字符 <= L'Z') || (字符 >= L'a' && 字符 <= L'z')) {
            const wchar_t 大写 = (字符 >= L'a') ? static_cast<wchar_t>(字符 - L'a' + L'A') : 字符;
            m_盘符前缀 = std::wstring(1, 大写) + L":\\";
            break;
        }
    }
    // ReadDirectoryChangesW 的 FILE_NOTIFY_INFORMATION 文件名是「相对被监听目录」的，
    // 拼完整路径必须用监听目录前缀（监听整盘时二者等价）
    m_目录前缀 = m_目录路径;
    if (!m_目录前缀.empty() && m_目录前缀.back() != L'\\') {
        m_目录前缀.push_back(L'\\');
    }
}

API监听线程::~API监听线程() { 停止(); }

void API监听线程::启动() {
    if (m_运行.load()) {
        return;
    }
    m_停止.store(false);
    // 停止唤醒事件：手动重置，只在 停止() 里 SetEvent 一次；循环退出后由 停止() 关闭。
    m_停止事件 = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (m_停止事件 == nullptr) {
        m_打开状态.store(2);
        m_停止.store(true);
        return;
    }
    m_运行.store(true);
    m_线程 = std::thread([this] {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DIR_WATCH);
        循环();
    });
}

void API监听线程::停止() {
    m_停止.store(true);
    if (m_停止事件 != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_停止事件));
    }
    if (m_线程.joinable()) {
        m_线程.join();
    }
    if (m_停止事件 != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_停止事件));
        m_停止事件 = nullptr;
    }
    m_运行.store(false);
}

API监听线程::累计 API监听线程::取累计() const {
    std::lock_guard<std::mutex> 锁(m_统计锁);
    return m_累计;
}

void API监听线程::请求溢出重扫() {
    if (!m_溢出回调) {
        return;
    }
    const std::string 根 = 宽转UTF8(m_目录路径.c_str(), static_cast<int>(m_目录路径.size()));
    m_溢出回调(根);  // 只排队，不在此线程扫盘
}

void API监听线程::通知内核溢出() {
    const std::string 根 = 宽转UTF8(m_目录路径.c_str(), static_cast<int>(m_目录路径.size()));
    m_队列.通知丢弃(根, "目录监听内核缓冲溢出（ERROR_NOTIFY_ENUM_DIR），该段变化已被系统丢弃");
}

void API监听线程::循环() {
    const HANDLE 目录句柄 =
        ::CreateFileW(m_目录路径.c_str(), FILE_LIST_DIRECTORY,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_EXISTING,
                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (目录句柄 == INVALID_HANDLE_VALUE) {
        m_打开状态.store(2);
        m_运行.store(false);
        return;
    }
    m_打开状态.store(1);

    const HANDLE 事件 = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (事件 == nullptr) {
        ::CloseHandle(目录句柄);  // 与 INVALID_HANDLE 分支同口径：失败须关已开句柄并停运行标记
        m_打开状态.store(2);
        m_运行.store(false);
        return;
    }
    // 缓冲按卷类型给：本地固定盘 1MB（应对大批量文件操作），网络盘/可移动盘 64KB
    // （共享与 FAT/exFAT 常见 ERROR_NOTIFY_ENUM_DIR，外部实现 ChangeWatcher 同口径：
    //  1MB → 64KB 是净省内存，且更小缓冲能更早看到溢出、少丢一段事件）。
    // 队列侧可覆盖（xjs_SetValue 的 XJS_VALUE_SYNC_WATCH_BUFFER_BYTES）：0 = 用上面的平台默认；
    // 缓冲在循环外分配一次，运行期改值下次启动该监听线程才生效。
    const DWORD 类型 = ::GetDriveTypeW(m_盘符前缀.c_str());
    const std::size_t 平台默认缓冲 =
        (类型 == DRIVE_FIXED && m_目录路径.rfind(L"\\\\", 0) != 0) ? 1024u * 1024u : 64u * 1024u;
    const std::size_t 覆盖缓冲 = m_队列.取监听缓冲字节();
    const std::size_t 缓冲字节 = 覆盖缓冲 != 0 ? 覆盖缓冲 : 平台默认缓冲;
    std::vector<std::uint8_t> 缓冲(缓冲字节);
    OVERLAPPED 重叠{};
    重叠.hEvent = 事件;
    bool IRP挂起 = false;  // 是否有在飞的 ReadDirectoryChangesW IRP；退出前须排空（同 mft遍历 的在飞守卫）

    while (!m_停止.load()) {
        ::ResetEvent(事件);
        重叠 = OVERLAPPED{};
        重叠.hEvent = 事件;
        const BOOL 投递返回 = ::ReadDirectoryChangesW(目录句柄, 缓冲.data(), static_cast<DWORD>(缓冲.size()), TRUE,
                                 默认过滤, nullptr, &重叠, nullptr);
        if (!投递返回) {
            const DWORD 投递错误 = ::GetLastError();
            // 句柄以 FILE_FLAG_OVERLAPPED 打开且传入 OVERLAPPED：正常结果是
            // ERROR_IO_PENDING（异步挂起），不是读失败。旧写法把它当错误会让循环
            // 每 5ms 重投一次、永远收不到完成通知（D-413 实测批次恒为 0）。
            if (投递错误 != ERROR_IO_PENDING) {
                // 投递即失败也可能是 ERROR_NOTIFY_ENUM_DIR（句柄缓冲已溢出时下一次
                // ReadDirectoryChangesW 直接返回溢出而不是挂起）：与完成分支同口径，
                // 计溢出并投递重扫，不能只记读错误把整段变更丢掉。
                bool 请求重扫 = false;
                {
                    std::lock_guard<std::mutex> 锁(m_统计锁);
                    if (投递错误 == ERROR_NOTIFY_ENUM_DIR) {
                        ++m_累计.溢出;
                        请求重扫 = static_cast<bool>(m_溢出回调);
                    } else {
                        ++m_累计.读错误;
                    }
                }
                IRP挂起 = false;  // 投递失败，无在飞 IRP
                if (投递错误 == ERROR_NOTIFY_ENUM_DIR) {
                    通知内核溢出();  // 溢出丢弃无法避免：上报通用错误回调
                }
                if (请求重扫) {
                    请求溢出重扫();
                } else if (投递错误 != ERROR_NOTIFY_ENUM_DIR) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                continue;
            }
        }
        IRP挂起 = true;

        // 有待定删除时最多等 50ms：真删除（以及跨目录移动只有 REMOVED+ADDED 的情况）
        // 不会等来 RENAMED_OLD，超时后按普通删除冲刷；配对来的大小写改名会先到，
        // 在 处理缓冲 里已被识别并丢弃，走不到超时。无待定删除时 INFINITE 零轮询。
        // 超时只冲刷待定删除，IRP 仍挂在飞，必须继续等同一个事件，不能重投把旧 IRP 丢掉。
        DWORD 等待 = WAIT_TIMEOUT;
        HANDLE 等待数组[2] = {事件, static_cast<HANDLE>(m_停止事件)};
        while (等待 == WAIT_TIMEOUT) {
            const DWORD 等待毫秒 = m_待定删除路径.empty() ? INFINITE : 待定删除等待毫秒;
            等待 = ::WaitForMultipleObjects(2, 等待数组, FALSE, 等待毫秒);
            if (等待 == WAIT_TIMEOUT) {
                if (冲刷待定删除()) {
                    std::lock_guard<std::mutex> 锁(m_统计锁);
                    ++m_累计.压入;
                }
            }
        }
        if (等待 == WAIT_OBJECT_0 + 1) {
            break;  // 停止
        }
        if (等待 != WAIT_OBJECT_0) {
            continue;
        }

        DWORD 字节 = 0;
        if (!::GetOverlappedResult(目录句柄, &重叠, &字节, FALSE)) {
            const DWORD 错误 = ::GetLastError();
            bool 请求重扫 = false;
            {
                std::lock_guard<std::mutex> 锁(m_统计锁);
                if (错误 == ERROR_NOTIFY_ENUM_DIR) {
                    // 缓冲溢出：本批变化已在内核侧丢弃，无法逐条补。文件夹根监听注入
                    // 了溢出回调，由引擎把根路径排进重扫对账队列；卷根 USN 回退监听
                    // 不注入，仍只留计数，避免一次溢出触发整卷递归对账。
                    ++m_累计.溢出;
                    请求重扫 = static_cast<bool>(m_溢出回调);
                } else {
                    ++m_累计.读错误;
                }
            }
            IRP挂起 = false;  // 已回收（失败）
            if (错误 == ERROR_NOTIFY_ENUM_DIR) {
                通知内核溢出();  // 溢出丢弃无法避免：上报通用错误回调
            }
            if (请求重扫) {
                请求溢出重扫();
            }
            continue;
        }
        IRP挂起 = false;  // 已回收（成功）
        if (字节 > 0) {
            处理缓冲(缓冲.data());
        }
    }

    // 退出前把待定删除落成真删除（停止时队列已拒收则自然丢弃）。
    (void)冲刷待定删除();
    // 句柄关闭前排空在飞 IRP：CancelIoEx 只请求取消不等待，若直接 CloseHandle 并返回，
    // 异步 IRP 可能仍写已释放的栈 OVERLAPPED/缓冲（UAF）。仅有在飞 IRP 时才排空，
    // 否则 GetOverlappedResult(TRUE) 会因无 IRP 唤醒事件而阻塞（同 mft遍历 的在飞守卫）。
    if (IRP挂起) {
        ::CancelIoEx(目录句柄, &重叠);
        DWORD 取消字节 = 0;
        ::GetOverlappedResult(目录句柄, &重叠, &取消字节, TRUE);
    }
    ::CloseHandle(事件);
    ::CloseHandle(目录句柄);
}

bool API监听线程::冲刷待定删除() {
    if (m_待定删除路径.empty()) {
        return false;
    }
    std::wstring 路径 = std::move(m_待定删除路径);
    m_待定删除路径.clear();
    const std::string 路径UTF8 = 宽转UTF8(路径.c_str(), static_cast<int>(路径.size()));
    // 删除后已查不到属性，按文件处理（旧源同样以变化类型为准）。
    // 监听线程不阻塞队列：队列满硬上限被丢弃时投递重扫兜底。
    bool 背压丢弃 = false;
    if (m_队列.压入普通监听事件(同步::文件变化类型::删除, false, 路径UTF8, {}, true,
                                &背压丢弃)) {
        return true;
    }
    if (背压丢弃) {
        请求溢出重扫();
    }
    return false;
}

void API监听线程::处理缓冲(const std::uint8_t* 缓冲) {
    const auto* 通知 = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(缓冲);
    std::size_t 通知数 = 0;
    std::size_t 压入数 = 0;
    // 批内去重：一次复制/编译/大文件写入会连续产生几十条 MODIFIED，
    // 逐条入队只能靠队列合并兜底，还要白白多做一次属性查询。
    // 同 外部实现 ChangeWatcher.cpp:62,87（written.insert(...).second 只压一次）。
    m_本批修改.clear();
    bool 首批 = true;
    bool 本批已请求重扫 = false;
    // 监听线程绝不阻塞在队列背压里（否则不再重投 ReadDirectoryChangesW，暂停/扫描期间
    // 的内核变更会在没有在飞 IRP 时被静默丢失且不报溢出）。队列达硬上限丢事件时请求根重扫。
    const auto 压入 = [this, &本批已请求重扫](同步::文件变化类型 类型, bool 目录,
                                            const std::string& 新路径,
                                            const std::string& 旧路径) -> bool {
        bool 背压丢弃 = false;
        if (m_队列.压入普通监听事件(类型, 目录, 新路径, 旧路径, true, &背压丢弃)) {
            return true;
        }
        // 返回假也可能是正常的合并去重（新建+修改等）；只有硬上限丢弃才需要重扫兜底。
        if (背压丢弃 && !本批已请求重扫) {
            本批已请求重扫 = true;
            请求溢出重扫();
        }
        return false;
    };

    while (true) {
        // FILE_NOTIFY_INFORMATION 的文件名本身是 UTF-16，直接用它拼完整路径，避免 UTF-8 二次转换失真
        const std::wstring 相对宽(通知->FileName,
                                  static_cast<std::size_t>(通知->FileNameLength) / sizeof(wchar_t));
        const std::wstring 全路径 = m_目录前缀 + 相对宽;
        const std::string 全路径UTF8 = 宽转UTF8(全路径.c_str(), static_cast<int>(全路径.size()));
        ++通知数;
        const DWORD 动作 = 通知->Action;

        // RENAMED_OLD 与 RENAMED_NEW 通常同批，但缓冲边界可能把两者拆到相邻两个
        // completion；跨批保留旧名只在紧邻的下一条仍是 RENAMED_NEW 时有效。
        if (首批 && 动作 != FILE_ACTION_RENAMED_NEW_NAME && !m_旧全路径.empty()) {
            m_旧全路径.clear();
        }
        首批 = false;

        // 大小写改名（文件）：系统先单独投 REMOVED(旧名)，再投 RENAMED_OLD(同旧名)+
        // RENAMED_NEW(新名)。前一条 REMOVED 是伪删除：若直接按删除入队，会把行删掉，
        // 后面的改名又会被队列合并规则当“删除后的改名”吞掉，行永久消失。
        // 所以 REMOVED 只暂存：下一条若是同路径的 RENAMED_OLD 就丢弃，否则先冲刷成真删除。
        bool 是伪删除 = false;
        if (!m_待定删除路径.empty()) {
            if (动作 == FILE_ACTION_RENAMED_OLD_NAME &&
                ::_wcsicmp(全路径.c_str(), m_待定删除路径.c_str()) == 0) {
                m_待定删除路径.clear();
                m_旧全路径 = 全路径;
                是伪删除 = true;
            } else if (冲刷待定删除()) {
                ++压入数;
            }
        }

        if (!是伪删除) {
            switch (动作) {
                case FILE_ACTION_ADDED: {
                    // 目录标志保留一次 stat 作兜底（消费者阶段2 的预读通常会覆盖它）。
                    const bool 目录 = 是否目录路径(全路径);
                    if (压入(同步::文件变化类型::新建, 目录, 全路径UTF8, {})) {
                        ++压入数;
                    }
                    break;
                }
                case FILE_ACTION_REMOVED: {
                    // 暂存待定删除：真删除由超时/后续不配对通知冲刷，大小写改名由配对丢弃。
                    m_待定删除路径 = 全路径;
                    break;
                }
                case FILE_ACTION_MODIFIED: {
                    if (!m_本批修改.insert(全路径UTF8).second) {
                        break;  // 同批重复修改 → 丢弃
                    }
                    if (压入(同步::文件变化类型::修改, false, 全路径UTF8, {})) {
                        ++压入数;
                    }
                    break;
                }
                case FILE_ACTION_RENAMED_OLD_NAME:
                    m_旧全路径 = 全路径;
                    break;
                case FILE_ACTION_RENAMED_NEW_NAME: {
                    // 目录标志同样保留 stat 兜底（重命名低频，不构成热点）。
                    const bool 目录 = 是否目录路径(全路径);
                    if (!m_旧全路径.empty()) {
                        const std::string 旧UTF8 =
                            宽转UTF8(m_旧全路径.c_str(), static_cast<int>(m_旧全路径.size()));
                        if (压入(同步::文件变化类型::重命名, 目录, 全路径UTF8, 旧UTF8)) {
                            ++压入数;
                        }
                        m_旧全路径.clear();
                    } else {
                        if (压入(同步::文件变化类型::新建, 目录, 全路径UTF8, {})) {
                            ++压入数;
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        }

        if (通知->NextEntryOffset == 0) {
            break;
        }
        通知 = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(
            reinterpret_cast<const std::uint8_t*>(通知) + 通知->NextEntryOffset);
    }

    std::lock_guard<std::mutex> 锁(m_统计锁);
    ++m_累计.批次;
    m_累计.通知 += 通知数;
    m_累计.压入 += 压入数;
}

}  // namespace 迅捷搜::平台::Windows