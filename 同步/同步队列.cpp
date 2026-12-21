// 同步/同步队列.cpp
// 旧源：文件同步/同步队列:37-121（API/USN 同一文件判定）、:449-571（数量/删除指定盘/弹出/重试/清空）
#include "同步队列.h"

#include "USN记录.h"
#include "重扫根路径.h"
#include "../平台/平台.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

namespace 迅捷搜::同步 {
namespace {

double 单调秒() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// 引擎读锁的 RAII（队列侧）。锁序铁律不变：引擎读锁先于队列互斥锁取、跨临界区持有、
// 在队列锁之外释放；取不到就按"无锁"退化，绝不阻塞监听线程。
// 用守卫而不是手写配对：临界区里 入队() 的 push_back 可能抛 bad_alloc，栈展开时手写的
// m_锁.unlock() 与 释放读锁() 都会被跳过 —— 队列永久锁死 + 引擎读锁永久泄漏（全局死锁）。
struct 引擎读锁守卫 {
    引擎读锁守卫(const std::function<bool()>* 尝试取, const std::function<void()>* 释放)
        : m_释放(释放) {
        if (尝试取 != nullptr && *尝试取 && (*尝试取)()) {
            已持锁 = true;
        }
    }
    ~引擎读锁守卫() {
        if (已持锁 && m_释放 != nullptr && *m_释放) {
            (*m_释放)();
        }
    }
    引擎读锁守卫(const 引擎读锁守卫&) = delete;
    引擎读锁守卫& operator=(const 引擎读锁守卫&) = delete;

    bool 已持锁 = false;

private:
    const std::function<void()>* m_释放 = nullptr;
};

// "D" / "d:" / "D:\\" → "D:"（旧源 :466-470 只取首字母大写 + 冒号）
std::string 规范盘符键(std::string_view 盘符文本) {
    std::string 输出;
    for (const char 字符 : 盘符文本) {
        if (字符 == '\\' || 字符 == '/') {
            break;
        }
        if (字符 >= 'a' && 字符 <= 'z') {
            输出.push_back(static_cast<char>(字符 - 'a' + 'A'));
        } else if (字符 >= 'A' && 字符 <= 'Z') {
            输出.push_back(字符);
        }
        if (!输出.empty()) {
            break;  // 只要首个字母
        }
    }
    if (!输出.empty()) {
        输出.push_back(':');
    }
    return 输出;
}

// 名字 64 位哈希（FNV-1a）：只用于同文件索引选桶，碰撞由合并循环按名字真值回比兜底。
std::uint64_t 名字哈希(std::string_view 文本) {
    std::uint64_t 哈希 = 1469598103934665603ull;
    for (const char 字符 : 文本) {
        哈希 ^= static_cast<std::uint64_t>(static_cast<unsigned char>(字符));
        哈希 *= 1099511628211ull;
    }
    return 哈希;
}

// 路径是否以 前缀 开头（DOM-14 旧源 是否以文本开头：Windows 不区分 ASCII 大小写，
// POSIX 字节精确）。删除指定盘 与 待重扫请求删除 共用这一份口径。
bool 路径前缀命中(std::string_view 路径, std::string_view 前缀) {
    if (前缀.empty() || 路径.size() < 前缀.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 前缀.size(); ++i) {
        char 甲 = 路径[i];
        char 乙 = 前缀[i];
        if (迅捷搜::平台::默认路径大小写不敏感()) {
            甲 = static_cast<char>(甲 >= 'A' && 甲 <= 'Z' ? 甲 - 'A' + 'a' : 甲);
            乙 = static_cast<char>(乙 >= 'A' && 乙 <= 'Z' ? 乙 - 'A' + 'a' : 乙);
        }
        if (甲 != 乙) {
            return false;
        }
    }
    if (路径.size() == 前缀.size()) {
        return true;
    }
    // POSIX 上仍可能出现 Windows 盘符形态的索引键（D: 映射卷）；盘符前缀的
    // 下一字符可能是 '\'，不能按 POSIX 原生路径只认 '/'。
    const bool 盘符前缀 = 前缀.size() >= 2 && 前缀[1] == ':' &&
                          ((前缀[0] >= 'A' && 前缀[0] <= 'Z') ||
                           (前缀[0] >= 'a' && 前缀[0] <= 'z'));
    if (盘符前缀) {
        if (前缀.size() >= 3 && (前缀.back() == '\\' || 前缀.back() == '/')) {
            return true;
        }
        const char 盘符边界 = 路径[前缀.size()];
        return 盘符边界 == '\\' || 盘符边界 == '/';
    }
    // D-412：POSIX 监听根是目录路径（"/home/user" 不能命中 "/home/username"）；
    // Windows 盘符键 "C:" 的下一字符是 '\\'，同样按边界判定。前缀自身以分隔符
    // 结尾（根 "/"）时，后续任意子路径都算命中。
    if (迅捷搜::平台::是路径分隔符(前缀.back())) {
        return true;
    }
    const char 边界 = 路径[前缀.size()];
    return 迅捷搜::平台::是路径分隔符(边界);
}

}  // namespace

std::list<同步事件>& 同步队列::链(bool 实时) {
    return 实时 ? m_实时队列 : m_补录队列;
}

// 同文件索引键：盘符首字符 + 文件编号 + 父目录编号 + 名字 64 位哈希（与 USN是否同一文件
// 全等口径配合：哈希只选桶，真值回比在各合并循环里做）。数值键零字符串分配。
同步队列::USN索引键 同步队列::USN键(const 同步事件& 事件) {
    return USN索引键{事件.文件编号, 事件.父目录编号, 名字哈希(事件.文件名),
                      事件.当前盘符.empty() ? '\0' : 事件.当前盘符.front()};
}

void 同步队列::登记位置(bool 实时, std::list<同步事件>::iterator 迭代,
                        const USN索引键* 已有键) {
    if (迭代->监听类型 != 分区监听类型::USN) return;
    m_位置索引[已有键 != nullptr ? *已有键 : USN键(*迭代)].添加(队列位置{实时, 迭代});
}

void 同步队列::注销位置(bool 实时, std::list<同步事件>::iterator 迭代) {
    const USN索引键 键 = USN键(*迭代);
    auto 项 = m_位置索引.find(键);
    if (项 == m_位置索引.end()) return;
    auto& 位置表 = 项->second;
    for (std::size_t i = 0; i < 位置表.数量(); ++i) {
        if (位置表.取(i).实时 == 实时 && 位置表.取(i).迭代 == 迭代) {
            位置表.按索引删除(i);
            break;
        }
    }
    if (位置表.数量() == 0) m_位置索引.erase(项);
}

同步队列::位置表* 同步队列::取位置(const USN索引键& 键) {
    auto 项 = m_位置索引.find(键);
    return 项 == m_位置索引.end() ? nullptr : &项->second;
}

void 同步队列::入队(同步事件 事件, const USN索引键* 已有键) {
    // D-331：性能路径不做逐事件落盘诊断。
    事件.压入时间 = 单调秒();
    ++m_压入序号;
    const bool 实时 = 事件.实时 || 事件.监听类型 == 分区监听类型::API;
    auto& 容器 = 链(实时);
    容器.push_back(std::move(事件));
    登记位置(实时, std::prev(容器.end()), 已有键);
    m_条件.notify_one();
}

void 同步队列::压入(同步事件 事件) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return;  // DOM-17：退出后拒收
    }
    std::lock_guard<std::mutex> 锁(m_锁);
    入队(std::move(事件));
}

bool 同步队列::压入USN硬链接(std::string_view 盘符, const USN记录& 记录, bool 实时) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;  // DOM-17 旧源 同步队列:776-779：退出 → 返回假
    }
    同步事件 事件 = 转同步事件(记录, 盘符, 文件变化类型::NTFS_硬链接);
    事件.实时 = 实时;
    std::lock_guard<std::mutex> 锁(m_锁);
    入队(std::move(事件));
    return true;
}

bool 同步队列::压入USN创建(std::string_view 盘符, const USN记录& 记录, bool 实时) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;  // DOM-17 旧源 :801-804
    }
    同步事件 事件 = 转同步事件(记录, 盘符, 文件变化类型::新建);
    事件.实时 = 实时;
    std::lock_guard<std::mutex> 锁(m_锁);
    const USN索引键 键 = USN键(事件);
    bool 允许加入 = true;
    if (auto* 位置表 = 取位置(键)) {
        for (std::size_t i = 0; i < 位置表->数量();) {
            const 队列位置 位置 = 位置表->取(i);
            // 键是 64 位名哈希：同桶可能有不同文件（碰撞），必须按名字真值回比后再合并。
            if (!USN是否同一文件(*位置.迭代, 事件)) {
                ++i;
                continue;
            }
            // 旧源 :828-838：删除+新建=保留新建；新建/修改+新建=丢弃当前新建
            if (位置.迭代->变化类型 == 文件变化类型::删除) {
                链(位置.实时).erase(位置.迭代);
                位置表->按索引删除(i);
                continue;
            }
            if (位置.迭代->变化类型 == 文件变化类型::新建 ||
                位置.迭代->变化类型 == 文件变化类型::修改) {
                允许加入 = false;
            }
            ++i;
        }
        if (位置表->数量() == 0) m_位置索引.erase(键);
    }
    if (允许加入) {
        入队(std::move(事件), &键);
    }
    return 允许加入;
}

bool 同步队列::压入USN重命名(std::string_view 盘符, const USN记录& 旧记录,
                             const USN记录& 新记录, bool 实时) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;  // DOM-17 旧源 :862-865
    }
    同步事件 事件 = 转同步事件(新记录, 盘符, 文件变化类型::重命名);
    事件.实时 = 实时;
    事件.旧文件名 = 旧记录.文件名;
    事件.旧父目录编号 = 旧记录.父目录编号;
    std::lock_guard<std::mutex> 锁(m_锁);
    const USN索引键 键 = USN键(事件);
    // 旧源 :880-893：已有同编号且待查属性的历史 → 当前不再查属性（前面的重命名无需重复取属性）
    if (auto* 位置表 = 取位置(键)) {
        for (std::size_t i = 0; i < 位置表->数量(); ++i) {
            const 队列位置& 位置 = 位置表->取(i);
            if (!USN是否同一文件(*位置.迭代, 事件)) continue;  // 名哈希碰撞：桶内可能是别的文件
            if (位置.迭代->查询文件属性) {
                事件.查询文件属性 = false;
                break;
            }
        }
    }
    入队(std::move(事件), &键);
    return true;
}

bool 同步队列::压入USN删除(std::string_view 盘符, const USN记录& 记录, bool 实时) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;  // DOM-17 旧源 :913-916
    }
    同步事件 事件 = 转同步事件(记录, 盘符, 文件变化类型::删除);
    事件.实时 = 实时;
    std::lock_guard<std::mutex> 锁(m_锁);
    const USN索引键 键 = USN键(事件);
    bool 允许加入 = true;
    if (auto* 位置表 = 取位置(键)) {
        for (std::size_t i = 0; i < 位置表->数量();) {
            const 队列位置 位置 = 位置表->取(i);
            if (!USN是否同一文件(*位置.迭代, 事件)) {  // 名哈希碰撞：桶内可能是别的文件
                ++i;
                continue;
            }
            // 旧源 :939-951：新建/修改 + 删除 = 保留删除；重命名 + 删除 = 不合并（重命名过程需要保留）
            if (位置.迭代->变化类型 == 文件变化类型::新建 ||
                位置.迭代->变化类型 == 文件变化类型::修改) {
                链(位置.实时).erase(位置.迭代);
                位置表->按索引删除(i);
                continue;
            }
            ++i;
        }
        if (位置表->数量() == 0) m_位置索引.erase(键);
    }
    if (允许加入) {
        入队(std::move(事件), &键);
    }
    return 允许加入;
}

bool 同步队列::压入USN修改(std::string_view 盘符, const USN记录& 记录, bool 实时) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;  // DOM-17 旧源 :972-975
    }
    同步事件 事件 = 转同步事件(记录, 盘符, 文件变化类型::修改);
    事件.实时 = 实时;
    std::lock_guard<std::mutex> 锁(m_锁);
    const USN索引键 键 = USN键(事件);
    bool 允许加入 = true;
    if (auto* 位置表 = 取位置(键)) {
        for (std::size_t i = 0; i < 位置表->数量();) {
            const 队列位置 位置 = 位置表->取(i);
            if (!USN是否同一文件(*位置.迭代, 事件)) {  // 名哈希碰撞：桶内可能是别的文件
                ++i;
                continue;
            }
            if (位置.迭代->变化类型 == 文件变化类型::修改) {
                // 旧源 :1001-1006：修改 + 修改 = 保留新修改
                链(位置.实时).erase(位置.迭代);
                位置表->按索引删除(i);
                continue;
            }
            if (位置.迭代->变化类型 == 文件变化类型::重命名) {
                // 旧源 :1007-1014：重命名继承修改，旧事件标合并并强制查属性
                位置.迭代->合并了修改 = true;
                位置.迭代->查询文件属性 = true;
                允许加入 = false;
            } else {
                // 旧源 :1015-1018：新建/删除 + 修改 = 丢弃当前修改
                允许加入 = false;
            }
            ++i;
        }
        if (位置表->数量() == 0) m_位置索引.erase(键);
    }
    if (允许加入) {
        入队(std::move(事件), &键);
    }
    return 允许加入;
}

// D-236：API 队列背压等待（见 头文件注释）。无锁自旋/短睡，超时后若队列仍在
// 硬上限之上则丢弃本事件（安全阀）并上报丢弃通知。
bool 同步队列::等待API背压(std::string_view 目标路径) {
    const std::size_t 软上限 = m_API队列软上限.load(std::memory_order_relaxed);
    const std::size_t 硬上限 = m_API队列硬上限.load(std::memory_order_relaxed);
    const std::size_t 等待毫秒 = m_API等待毫秒.load(std::memory_order_relaxed);
    const auto 起 = std::chrono::steady_clock::now();
    std::size_t 自旋 = 0;
    for (;;) {
        const std::size_t 数 = 数量();
        if (数 < 软上限) {
            return true;
        }
        const bool 超时 =
            等待毫秒 == 0 ||
            std::chrono::steady_clock::now() - 起 >=
                std::chrono::milliseconds(等待毫秒);
        if (超时 && 数 >= 硬上限) {
            m_API超额丢弃.fetch_add(1, std::memory_order_relaxed);
            通知丢弃(std::string(目标路径),
                    "目录监听事件队列已达硬上限且等待超时，本次变化被丢弃");
            return false;  // 安全阀：丢本条（消费线程已长时间无进展）
        }
        if (超时) {
            return true;  // 超时但队列尚未到硬上限：照常入队（宁可多背，不丢）
        }
        if (++自旋 < 64) {
            std::this_thread::yield();
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(300));
            自旋 = 0;
        }
    }
}

void 同步队列::设置数据库查询(std::function<bool()> 尝试取读锁,
                               std::function<bool(std::string_view)> 路径存在,
                               std::function<void()> 释放读锁) {
    m_尝试取读锁 = std::move(尝试取读锁);
    m_路径存在 = std::move(路径存在);
    m_释放读锁 = std::move(释放读锁);
}

void 同步队列::设置合并闸门(std::function<bool()> 禁止合并) {
    m_禁止合并 = std::move(禁止合并);
}

void 同步队列::设置丢弃通知(丢弃通知 通知) {
    m_丢弃通知 = std::move(通知);
}

// 丢弃上报：最多每秒通知一次，文本里带上节流窗口内累计丢弃条数。
// 必须在不持有 m_锁 时调用（丢弃路径都在取队列锁之前返回）。
void 同步队列::通知丢弃(const std::string& 目标键, const std::string& 文本) {
    if (!m_丢弃通知) {
        return;  // 单测/工具未注入：什么都不做
    }
    const auto 现在 = std::chrono::steady_clock::now();
    std::uint64_t 本次累计 = 0;
    {
        std::lock_guard<std::mutex> 锁(m_通知锁);
        ++m_待报丢弃;
        // 首次丢弃立即通知；之后 1 秒内只累计，避免风暴期把监听线程拖进宿主回调。
        if (m_上次丢弃通知.time_since_epoch().count() != 0 &&
            现在 - m_上次丢弃通知 < std::chrono::seconds(1)) {
            return;
        }
        m_上次丢弃通知 = 现在;
        本次累计 = m_待报丢弃;
        m_待报丢弃 = 0;
    }
    std::string 全文 = 文本;
    全文 += "（本次上报累计丢弃 " + std::to_string(本次累计) + " 条）";
    m_丢弃通知(目标键, 全文);  // 锁外触发：宿主回调不得反过来等队列锁
}

bool 同步队列::压入普通监听事件(文件变化类型 类型, bool 是否为目录, std::string_view 新路径,
                                std::string_view 旧路径, bool 不等待背压, bool* 因背压丢弃) {
    if (因背压丢弃 != nullptr) {
        *因背压丢弃 = false;
    }
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;  // DOM-17 旧源 同步队列:586-589 / vpkg:926-929：退出 → 返回假
    }
    if (不等待背压) {
        // 监听线程不能阻塞：消费者暂停（扫描/加载/用户暂停）期间队列只进不出，
        // 监听线程若卡在等待里就不再重投 ReadDirectoryChangesW，之后的变更会静默丢失。
        // 软上限 ~ 硬上限之间照常入队；达硬上限丢本事件并计数，由调用方触发根重扫。
        if (数量() >= m_API队列硬上限.load(std::memory_order_relaxed)) {
            m_API超额丢弃.fetch_add(1, std::memory_order_relaxed);
            if (因背压丢弃 != nullptr) {
                *因背压丢弃 = true;
            }
            通知丢弃(std::string(新路径),
                    "目录监听事件队列已达硬上限，本次变化被丢弃（由监听线程投递溢出重扫对账）");
            return false;
        }
    } else if (!等待API背压(新路径)) {
        return false;  // 硬上限安全阀：本事件丢弃（调用方不计数）
    }
    同步事件 待加入;
    待加入.监听类型 = 分区监听类型::API;
    待加入.变化类型 = 类型;
    待加入.文件属性 = 是否为目录 ? 属性_目录 : 0;
    待加入.新文件路径.assign(新路径);
    待加入.旧文件路径.assign(旧路径);

    // P1-1 旧源 同步队列:610-640：删除/新建要先查库（判定“闪现文件”/“删除+新建”）。
    // 锁序铁律：引擎读锁在队列互斥锁之前取，跨临界区持有，锁外释放；
    // 遍历/加载中取不到读锁 → 按“库内无”退化，绝不阻塞监听线程。
    // 两把锁都由 RAII 收：入队() 抛 bad_alloc 时手写配对会漏解锁（队列锁死 + 读锁泄漏）。
    // 合并闸门：暂停/遍历/加载期库内状态与事件流不同步 → 不查库、不合并，原样入队。
    const bool 禁止合并 = m_禁止合并 && m_禁止合并();
    引擎读锁守卫 读守卫{!禁止合并 && (类型 == 文件变化类型::删除 || 类型 == 文件变化类型::新建)
                            ? &m_尝试取读锁 : nullptr,
                        &m_释放读锁};
    const bool 已持读锁 = 读守卫.已持锁;
    const bool 需要查库 =
        !禁止合并 && (类型 == 文件变化类型::删除 || 类型 == 文件变化类型::新建);
    // 遍历/加载期取不到读锁（或正在遍历直接返回假）：库内是否存在未知，不能当成“库内无”
    // 做闪现抵消——扫描可能刚把该文件写进库，抵消掉删除事件会留下删不掉的幽灵行。
    // 未注入数据库查询（单测）维持原语义（按库内无处理）。
    const bool 库内未知 = 需要查库 && m_尝试取读锁 && !已持读锁;
    bool 库内存在 = false;

    std::lock_guard<std::mutex> 锁(m_锁);
    if (已持读锁 && m_路径存在) {
        库内存在 = m_路径存在(待加入.新文件路径);
    }

    bool 允许加入 = true;
    // API 事件量极低，按原版线性扫描两条链（实时链 + 补录链）。
    // 禁止合并时扫描 0 条：整段规则都以“库内 = 事件发生前”为前提，暂停期一律原样入队。
    // 不能写成 `条件 ? initializer_list<...>{} : initializer_list<...>{&a,&b}` 再存进变量：
    // 三元式产出的 initializer_list 临时对象底层数组在整条语句结束即销毁，循环解到悬垂指针
    // （Windows 栈上碰巧未被覆盖；Linux -O2 直接段错误）。显式数组长度覆盖整个作用域。
    std::list<同步事件>* 合并容器[2] = {&m_实时队列, &m_补录队列};
    const std::size_t 合并容器数 = 禁止合并 ? 0u : 2u;
    for (std::size_t 容器序 = 0; 容器序 < 合并容器数; ++容器序) {
        std::list<同步事件>* 容器 = 合并容器[容器序];
        for (auto 迭代 = 容器->begin(); 迭代 != 容器->end();) {
            if (迭代->监听类型 != 分区监听类型::API) {
                ++迭代;
                continue;
            }
            const 文件变化类型 历史 = 迭代->变化类型;
            const bool 路径相同 = 待加入.新文件路径 == 迭代->新文件路径;
            bool 删除历史 = false;

            switch (待加入.变化类型) {
                case 文件变化类型::修改:
                    if (历史 == 文件变化类型::修改 && 路径相同) {
                        删除历史 = true;  // 修改+修改=保留新修改
                    } else if (历史 == 文件变化类型::新建 && 路径相同) {
                        允许加入 = false;  // 新建+修改=新建（新建时读最新数据）
                    } else if (历史 == 文件变化类型::重命名 && 路径相同) {
                        迭代->合并了修改 = true;  // 重命名+修改=重命名，改名成功后补写属性
                        允许加入 = false;
                    } else if (历史 == 文件变化类型::删除 && 路径相同) {
                        允许加入 = false;  // 删除+修改=删除（文件已死）
                    }
                    break;
                case 文件变化类型::新建:
                    if (历史 == 文件变化类型::删除 && 路径相同) {
                        删除历史 = true;  // 删除+新建：库内存在→修改，库内无→新建
                        if (库内存在) {
                            待加入.变化类型 = 文件变化类型::修改;
                        }
                    } else if ((历史 == 文件变化类型::新建 || 历史 == 文件变化类型::修改) &&
                               路径相同) {
                        允许加入 = false;  // 新建/修改+新建=丢弃当前新建
                    }
                    break;
                case 文件变化类型::删除:
                    if (历史 == 文件变化类型::新建 && 路径相同) {
                        删除历史 = true;  // 新建+删除：库内无=闪现抵消，库内有/未知=删除
                        if (!库内存在 && !库内未知) {
                            允许加入 = false;
                        }
                    } else if (历史 == 文件变化类型::修改 && 路径相同) {
                        删除历史 = true;  // 修改+删除=删除
                    } else if (历史 == 文件变化类型::重命名 && 路径相同) {
                        // A→B 后删 B 等价于删 A（库里还在旧路径 A）
                        待加入.新文件路径 = 迭代->旧文件路径;
                        删除历史 = true;
                    }
                    break;
                case 文件变化类型::重命名:
                    if (历史 == 文件变化类型::新建 && 待加入.旧文件路径 == 迭代->新文件路径) {
                        // 新建A + A→B = 新建B
                        待加入.变化类型 = 文件变化类型::新建;
                        待加入.旧文件路径.clear();
                        删除历史 = true;
                    } else if (历史 == 文件变化类型::修改 &&
                               待加入.旧文件路径 == 迭代->新文件路径) {
                        // 修改A + A→B = 重命名A→B（改名后补写属性）
                        待加入.合并了修改 = true;
                        删除历史 = true;
                    } else if (历史 == 文件变化类型::删除 &&
                               待加入.旧文件路径 == 迭代->新文件路径) {
                        允许加入 = false;  // 删除A + A→B = 删除A（文件已死，不可改名）
                    } else if (历史 == 文件变化类型::重命名 &&
                               待加入.旧文件路径 == 迭代->新文件路径) {
                        // A→B, B→C = A→C；合并标记随旧路径移交。
                        // 例外：存在别的待处理重命名正要把某个文件改到 A（例如 A→TMP、B→A、
                        // TMP→B 的互换/环形改名）时，A→B 与 B→C 的链式合并会跨过 B→A，
                        // 把整串改名折叠成错误的单条甚至自映射（A→TMP + TMP→B 合出 A→B，
                        // 却丢了 B→A，行身份/大小对调丢失）。这类有环链必须按原顺序逐条消费。
                        bool 有环碰撞 = 迭代->旧文件路径 == 待加入.新文件路径;
                        if (!有环碰撞) {
                            for (const std::list<同步事件>* 扫描容器 : {&m_实时队列, &m_补录队列}) {
                                for (const 同步事件& 扫描项 : *扫描容器) {
                                    if (&扫描项 == &*迭代) continue;
                                    if (扫描项.监听类型 == 分区监听类型::API &&
                                        扫描项.变化类型 == 文件变化类型::重命名 &&
                                        扫描项.新文件路径 == 迭代->旧文件路径) {
                                        有环碰撞 = true;
                                        break;
                                    }
                                }
                                if (有环碰撞) break;
                            }
                        }
                        if (!有环碰撞) {
                            待加入.旧文件路径 = 迭代->旧文件路径;
                            待加入.合并了修改 = 迭代->合并了修改;
                            删除历史 = true;
                        }
                    }
                    break;
                default:
                    break;
            }

            if (删除历史) {
                迭代 = 容器->erase(迭代);
                continue;
            }
            ++迭代;
        }
    }

    if (允许加入) {
        入队(std::move(待加入));
    }
    // 队列互斥锁由 锁 守卫析构释放；引擎读锁由 读守卫 析构在队列锁之外释放。
    return 允许加入;
}

void 同步队列::压入重试(同步事件 事件) {
    std::lock_guard<std::mutex> 锁(m_锁);
    ++m_压入序号;
    // 回实时链队头：重试事件优先处理；不刷新压入时间（老事件立即通过时间窗口）
    m_实时队列.push_front(std::move(事件));
    登记位置(true, m_实时队列.begin());
}

std::optional<同步事件> 同步队列::弹出(std::int64_t 最小毫秒) {
    std::lock_guard<std::mutex> 锁(m_锁);
    // 实时/API 链优先，补录链其次；两条都是 FIFO，O(1) 取队首。
    // 关键：实时链队首若还在去抖窗口内，必须继续尝试补录链——否则系统持续有文件活动时
    // （实时链总有新事件）补录链会被永久挡住，消费线程整秒不动（实测 rate 频繁为 0）。
    const auto 通过窗口 = [最小毫秒](const 同步事件& 事件) {
        double 时刻 = 事件.压入时间;
        if (事件.监听类型 == 分区监听类型::USN) {
            // DOM-11：变化时间 = 100ns（1601 起），去抖窗口按 100ns 整数比较，
            // 亚秒不丢（旧源 弹出队列 取时间间隔毫秒口径，同步队列:529-545；
            // 原版 取变化时间 = FILETIME→OLE 亚秒保留，USN:243-249）。
            const std::int64_t 现在点 =
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count() /
                100 +
                116444736000000000LL;  // 秒数_1601到1970 × 1e7
            const std::int64_t 间隔 = 现在点 - 事件.变化时间;
            if (间隔 < 0) {
                // 系统时间被回拨（NTP 校时 / 手动改时间）：差值恒负会让下面的窗口判断恒假，
                // 事件永久卡在队列里、同步从此不再更新。回拨时退到入队时刻（单调时钟）判定，
                // 保证事件一定能出队。
                return 单调秒() - 时刻 > static_cast<double>(最小毫秒) / 1000.0;
            }
            return 间隔 > 最小毫秒 * 10000LL;  // 1ms = 1e4 × 100ns
        }
        const double 现在 = 单调秒();
        return 现在 - 时刻 > static_cast<double>(最小毫秒) / 1000.0;
    };
    std::list<同步事件>* 容器 = nullptr;
    bool 实时链 = false;
    if (!m_实时队列.empty() && 通过窗口(m_实时队列.front())) {
        容器 = &m_实时队列;
        实时链 = true;
    } else if (!m_补录队列.empty() && 通过窗口(m_补录队列.front())) {
        容器 = &m_补录队列;
    }
    if (容器 == nullptr) {
        return std::nullopt;  // 队列空，或两条链队首都还在去抖窗口内
    }
    const auto 迭代 = 容器->begin();
    const bool 是USN = 迭代->监听类型 == 分区监听类型::USN;
    // 先按事件原值注销索引，再搬走事件：move 后名字缓冲已转移，键会算错。
    if (是USN) 注销位置(实时链, 迭代);
    同步事件 事件 = std::move(*迭代);
    容器->erase(迭代);
    return 事件;
}

std::size_t 同步队列::删除指定盘(std::string_view 盘符文本) {
    const std::string 盘符键 = 规范盘符键(盘符文本);
    std::size_t 删除数 = 0;
    std::lock_guard<std::mutex> 锁(m_锁);
    const auto 命中 = [&](const 同步事件& 事件) {
        if (事件.监听类型 == 分区监听类型::USN) {
            return !盘符键.empty() && 事件.当前盘符 == 盘符键;
        }
        // DOM-14 旧源 vpkg_同步队列.cpp:805/809：是否以文本开头A(路径, 盘符文本, FALSE)
        // ——第三参=FALSE 不区分大小写（vpkg_C_文本类.cpp:131-133）。
        return 路径前缀命中(事件.新文件路径, 盘符文本) ||
               路径前缀命中(事件.旧文件路径, 盘符文本);
    };
    for (std::list<同步事件>* 容器 : {&m_实时队列, &m_补录队列}) {
        for (auto 迭代 = 容器->begin(); 迭代 != 容器->end();) {
            if (命中(*迭代)) {
                迭代 = 容器->erase(迭代);
                ++删除数;
            } else {
                ++迭代;
            }
        }
    }
    // 节点删除后迭代器索引整体失效：整表重建（仅移除监控盘时调用，低频）。
    m_位置索引.clear();
    for (auto 迭代 = m_补录队列.begin(); 迭代 != m_补录队列.end(); ++迭代) 登记位置(false, 迭代);
    for (auto 迭代 = m_实时队列.begin(); 迭代 != m_实时队列.end(); ++迭代) 登记位置(true, 迭代);
    // D-411：被移除的监听根（POSIX 传完整路径）名下待重扫请求一并作废——
    // 根已不再监听，重扫它会把“宿主主动停止监听”误当成磁盘删除来清库。
    std::vector<std::string> 保留;
    保留.reserve(m_待重扫.size());
    for (std::string& 根 : m_待重扫) {
        if (路径前缀命中(根, 盘符文本)) {
            m_待重扫集合.erase(根);
            ++删除数;
        } else {
            保留.push_back(std::move(根));
        }
    }
    m_待重扫.swap(保留);
    return 删除数;
}

void 同步队列::清空() {
    std::lock_guard<std::mutex> 锁(m_锁);
    m_补录队列.clear();
    m_实时队列.clear();
    m_位置索引.clear();
    m_待重扫.clear();
    m_待重扫集合.clear();
}

std::size_t 同步队列::数量() const {
    std::lock_guard<std::mutex> 锁(m_锁);
    return m_补录队列.size() + m_实时队列.size();
}

// D-411：待重扫请求独立于事件链。退出标志置位后与其它压入入口同口径拒收，
// 避免停止/清空之后监视线程把最后一条溢出请求塞回来。
bool 同步队列::压入重扫请求(std::string_view 根路径) {
    if (m_退出标志.load(std::memory_order_acquire)) {
        return false;
    }
    const std::string 根 = 规范重扫根路径(根路径);
    if (根.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_锁);
    if (!m_待重扫集合.insert(根).second) {
        return false;  // 同一根已在排队：合并，不重复堆积
    }
    m_待重扫.push_back(根);
    m_条件.notify_one();  // 消费线程可能正阻塞在 等待有事件 上
    return true;
}

std::size_t 同步队列::待重扫数量() const {
    std::lock_guard<std::mutex> 锁(m_锁);
    return m_待重扫.size();
}

std::size_t 同步队列::取出待重扫(std::vector<std::string>& 输出) {
    std::lock_guard<std::mutex> 锁(m_锁);
    const std::size_t 数量 = m_待重扫.size();
    if (数量 == 0) {
        return 0;
    }
    输出.insert(输出.end(), std::make_move_iterator(m_待重扫.begin()),
                std::make_move_iterator(m_待重扫.end()));
    m_待重扫.clear();
    m_待重扫集合.clear();
    return 数量;
}

void 同步队列::清空待重扫() {
    std::lock_guard<std::mutex> 锁(m_锁);
    m_待重扫.clear();
    m_待重扫集合.clear();
}

// D-238：一条事件的常驻 = 节点与 struct 自身 + 5 个 string 的堆容量（短串走 SSO 时
// capacity 仍按 SSO 缓冲算，不会重复计，故直接累加 capacity 即可）。
std::size_t 同步队列::内存占用字节() const {
    std::lock_guard<std::mutex> 锁(m_锁);
    auto 事件字节 = [](const 同步事件& 项) -> std::size_t {
        return sizeof(同步事件) + 2 * sizeof(void*) +  // std::list 节点前后指针
               项.新文件路径.capacity() + 项.旧文件路径.capacity() + 项.当前盘符.capacity() +
               项.文件名.capacity() + 项.旧文件名.capacity();
    };
    std::size_t 占用 = sizeof(*this);
    for (const auto& 项 : m_补录队列) {
        占用 += 事件字节(项);
    }
    for (const auto& 项 : m_实时队列) {
        占用 += 事件字节(项);
    }
    for (const auto& 根 : m_待重扫) {
        占用 += sizeof(std::string) + 根.capacity();
    }
    // 同文件索引：数值键（无键串堆块）+ 位置表（1 项内联，无 vector 堆块）。
    // 桶数组容量（unordered_map 自身的 bucket 数组）不逐个计，按 1 指针/节点估。
    for (const auto& 项 : m_位置索引) {
        占用 += sizeof(项) + 1 * sizeof(void*) + 项.second.其余.capacity() * sizeof(队列位置);
    }
    return 占用;
}

bool 同步队列::等待有事件(std::int64_t 毫秒) {
    std::unique_lock<std::mutex> 锁(m_锁);
    // D-455：谓词改成「有新压入」，不再用「队列非空」。
    // 旧谓词在队首还卡在去抖窗口时立即返回（队列里有事件），消费线程随即空转，
    // 实测空闲 28~34 次/秒唤醒；新谓词只在真有压入/待重扫时醒，窗口结束由
    // 队首剩余窗口毫秒 + 等待变化 精确控制。
    const std::uint64_t 起点序号 = m_压入序号;
    return m_条件.wait_for(
        锁, std::chrono::milliseconds(毫秒 < 0 ? 0 : 毫秒),
        [this, 起点序号] { return m_压入序号 != 起点序号 || !m_待重扫.empty(); });
}

void 同步队列::唤醒() { m_条件.notify_all(); }

std::int64_t 同步队列::队首剩余窗口毫秒(std::int64_t 最小毫秒) const {
    std::lock_guard<std::mutex> 锁(m_锁);
    if (m_实时队列.empty() && m_补录队列.empty()) {
        return -1;
    }
    // 与 弹出 的 通过窗口 同口径：USN 用记录变化时间（100ns，1601 起），API 用压入时刻。
    const std::int64_t 现在点 =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count() /
            100 +
        116444736000000000LL;
    const double 窗口秒 = static_cast<double>(最小毫秒) / 1000.0;
    std::int64_t 剩余 = -1;
    auto 算链 = [&](const std::list<同步事件>& 链) {
        if (链.empty()) {
            return;
        }
        const 同步事件& 队首 = 链.front();
        std::int64_t 本;
        if (队首.监听类型 == 分区监听类型::USN) {
            const std::int64_t 间隔 = 现在点 - 队首.变化时间;
            if (间隔 < 0) {
                // 系统时间回拨：退回入队时刻判定（与 弹出 的回拨分支一致）
                const double 已过 = 单调秒() - 队首.压入时间;
                本 = 已过 > 窗口秒 ? 0
                                    : static_cast<std::int64_t>((窗口秒 - 已过) * 1000.0) + 1;
            } else {
                本 = 间隔 >= 最小毫秒 * 10000LL
                         ? 0
                         : (最小毫秒 - 间隔 / 10000LL) + 1;  // +1 保证醒来时窗口已过
            }
        } else {
            const double 已过 = 单调秒() - 队首.压入时间;
            本 = 已过 > 窗口秒 ? 0 : static_cast<std::int64_t>((窗口秒 - 已过) * 1000.0) + 1;
        }
        if (剩余 < 0 || 本 < 剩余) {
            剩余 = 本;
        }
    };
    算链(m_实时队列);
    算链(m_补录队列);
    return 剩余;
}

void 同步队列::等待变化(std::int64_t 毫秒) {
    if (毫秒 <= 0) {
        return;
    }
    std::unique_lock<std::mutex> 锁(m_锁);
    // 无谓词：任一 notify（压入/唤醒/清空）都提前返回，醒来由调用方重算窗口剩余。
    m_条件.wait_for(锁, std::chrono::milliseconds(毫秒));
}

bool 同步队列::API是否同一文件(const 同步事件& 甲, const 同步事件& 乙) {
    if (甲.监听类型 != 分区监听类型::API || 乙.监听类型 != 分区监听类型::API) {
        return false;
    }
    // 情况1：新路径相同（删除后副本操作的是新文件，如 删除A + 新建A）
    if (!甲.新文件路径.empty() && 甲.新文件路径 == 乙.新文件路径) {
        if (甲.变化类型 == 文件变化类型::删除 && 乙.变化类型 != 文件变化类型::删除) {
            return false;
        }
        return true;
    }
    // 情况2：本对象新路径 == 副本旧路径（重命名链）
    if (乙.变化类型 == 文件变化类型::重命名 && !甲.新文件路径.empty() &&
        甲.新文件路径 == 乙.旧文件路径) {
        if (甲.变化类型 == 文件变化类型::删除) {
            return false;
        }
        return true;
    }
    // 情况3：两个重命名事件的旧路径相同（同一个旧文件）
    if (甲.变化类型 == 文件变化类型::重命名 && 乙.变化类型 == 文件变化类型::重命名 &&
        !甲.旧文件路径.empty() && 甲.旧文件路径 == 乙.旧文件路径) {
        return true;
    }
    // 情况4：本对象旧路径 == 副本新路径 → 不同文件
    return false;
}

bool 同步队列::USN是否同一文件(const 同步事件& 甲, const 同步事件& 乙) {
    if (甲.监听类型 != 分区监听类型::USN || 乙.监听类型 != 分区监听类型::USN) {
        return false;
    }
    if (甲.文件编号 != 乙.文件编号 || 甲.父目录编号 != 乙.父目录编号) {
        return false;
    }
    if (甲.文件名.size() != 乙.文件名.size() || 甲.文件名 != 乙.文件名) {
        return false;
    }
    return 甲.当前盘符 == 乙.当前盘符;
}

bool 同步队列::同一事件(const 同步事件& 甲, const 同步事件& 乙) {
    if (甲.监听类型 != 乙.监听类型) {
        return false;
    }
    return 甲.监听类型 == 分区监听类型::USN ? USN是否同一文件(甲, 乙) : API是否同一文件(甲, 乙);
}

}  // namespace 迅捷搜::同步

