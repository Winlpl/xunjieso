// 平台/内存.cpp
// 统一内存分配层（D-325 收口 / D-326 段式切分）。全平台同一份实现：
//
//   ┌─ 段（64KB 起，按类增长） ────────────────────────────────┐
//   │ 16B/32B/.../512B 固定槽，自由槽链复用；整段空了退成空洞，     │
//   │ 补段优先切空洞复用地址（段表按偏移升序，在用段/空洞共表）      │
//   └──────────────────────────────────────────────────────────┘
//   小对象（≤512B）进段切槽；>512B 走带 16B 块头的直块；
//   页粒度大块（数据表/名字池/默认查询序）仍走 VirtualAlloc/mmap。
//
//   地址识别：一次性保留 4GB（Windows MEM_RESERVE / POSIX PROT_NONE mmap）作为段空间，
//   段按 16KB 对齐切分；每 16KB 页在 g_页类 里登记所属尺寸类（0=未提交）。
//   释放时用 指针→页号→类 反查，O(1)，不需要每个对象挂块头。
//   段空间申请失败时自动退化为“直块”路径，功能不受影响。
//
//   全局 operator new / delete（含数组/对齐/nothrow 全部重载）在 **Windows** 转发到同一层；
//   非 Windows 不替换（跨 DSO 的 STL 会与本库内联代码混用两个分配器，见文件尾注释）。
#include "内存.h"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

#include "内存原语.h"


namespace 迅捷搜::平台::内存 {

namespace {

// 内部不变量破坏：打一行出错位置后直接崩（红线：不变量破坏要崩 + 插桩，禁止静默防御）。
[[noreturn]] void 崩不变量(const char* 位置, int 行) noexcept {
    std::fprintf(stderr, "[xunjieso::内存] 内部不变量破坏 @%s:%d\n", 位置, 行);
    std::fflush(stderr);
    std::abort();
}

// ============================================================================
// 段空间与尺寸类
// ============================================================================

constexpr std::size_t k段粒度 = 16 * 1024;   // 页表/提交粒度（Windows/Linux 4KB、macOS 16KB 的公约数）
constexpr std::size_t k最大小对象 = 512;       // 只把 ≤512B 高频小对象切槽：实测利用率 91%，再大反而输给直块
constexpr std::size_t k最小段 = 64 * 1024;   // 段按 64KB 起（只预留，提交按 16KB 按需）；实测 16KB 起段数+24%、专用反升 0.78MB
constexpr std::size_t k最大段 = 2 * 1024 * 1024;
constexpr std::size_t k提交块 = 16 * 1024;   // 段内按需提交的步长（未用到的段尾不提交）

#if defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__) || defined(__arm64__)
constexpr std::size_t k保留字节 = static_cast<std::size_t>(4) << 30;  // 64 位保留 4GB 虚拟地址
#else
constexpr std::size_t k保留字节 = static_cast<std::size_t>(512) << 20;
#endif
constexpr std::size_t k页表项数 = k保留字节 / k段粒度;

// 尺寸类：只服务 ≤512B 的切槽小对象，16B 步进共 32 档（512B 以上走直块）。
// 槽字节恒为 16 的倍数，保证 operator new 16 字节对齐。
constexpr std::size_t k类数 = 32;
constexpr std::size_t k缓存每类 = 16;  // 每线程每类缓存槽数

constexpr std::size_t 类槽字节(std::size_t 类) noexcept { return (类 + 1) * 16; }

constexpr std::size_t 取类索引(std::size_t 字节) noexcept {
    return 字节 <= 512 ? (字节 + 15) / 16 - 1 : k类数;  // k类数 = 走直块
}

constexpr bool 是二的幂(std::size_t 值) noexcept { return 值 != 0 && (值 & (值 - 1)) == 0; }
constexpr std::size_t 规整字节(std::size_t 字节) noexcept { return 字节 == 0 ? 1 : 字节; }
constexpr std::size_t 对齐上(std::size_t 值, std::size_t 对齐) noexcept {
    return (值 + 对齐 - 1) & ~(对齐 - 1);
}

// ============================================================================
// 原子统计
// ============================================================================

std::atomic<std::uint64_t> g_申请次数{0};
std::atomic<std::uint64_t> g_释放次数{0};
std::atomic<std::uint64_t> g_活动申请数{0};
std::atomic<std::uint64_t> g_小对象申请次数{0};
std::atomic<std::uint64_t> g_直块申请次数{0};
std::atomic<std::uint64_t> g_大块申请次数{0};
std::atomic<std::uint64_t> g_段申请次数{0};
std::atomic<std::uint64_t> g_在用块数{0};
std::atomic<std::uint64_t> g_段数{0};
std::atomic<std::uint64_t> g_直块数{0};
std::atomic<std::uint64_t> g_大块数{0};
std::atomic<std::uint64_t> g_峰值块数{0};
std::atomic<std::uint64_t> g_累计申请字节{0};
std::atomic<std::uint64_t> g_段提交字节{0};
std::atomic<std::uint64_t> g_小对象活动数{0};
std::atomic<std::uint64_t> g_小对象槽字节{0};
std::atomic<std::uint64_t> g_直块活动字节{0};
std::atomic<std::uint64_t> g_大块活动字节{0};
// 诊断：释放/重分配 收到"落在段空间内、但该页已 decommit"的指针（调用方悬垂指针）。
// 归零是健康状态；非零说明有 UAF 路径，指向已归还页的内存被二次使用。
std::atomic<std::uint64_t> g_段内悬垂释放次数{0};

void 记块增() noexcept {
    const std::uint64_t 在用 = g_在用块数.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::uint64_t 峰值 = g_峰值块数.load(std::memory_order_relaxed);
    while (在用 > 峰值) {
        if (g_峰值块数.compare_exchange_weak(峰值, 在用, std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
            break;
        }
    }
}

void 记块减() noexcept { g_在用块数.fetch_sub(1, std::memory_order_acq_rel); }

void 记申请(std::size_t 字节) noexcept {
    g_申请次数.fetch_add(1, std::memory_order_relaxed);
    g_活动申请数.fetch_add(1, std::memory_order_relaxed);
    g_累计申请字节.fetch_add(static_cast<std::uint64_t>(字节), std::memory_order_relaxed);
}

void 记释放() noexcept {
    g_释放次数.fetch_add(1, std::memory_order_relaxed);
    g_活动申请数.fetch_sub(1, std::memory_order_acq_rel);
}

// ============================================================================
// 段空间初始化（惰性，首次分配时执行）
// ============================================================================

std::atomic<int> g_区状态{0};  // 0 未初始化 / 1 初始化中 / 2 就绪
// 区基/区字节 只在 初始化堆区() 里写一次，之后只读。用 atomic 是为了消除数据竞争：
// 释放()/重分配() 不走 确保堆区()，若另一线程此刻正在初始化并写这两个变量，
// 裸读是标准意义的 UB（实务上读到半成品 → 段内指针被判成直块 → 读已 decommit 页）。
std::atomic<std::uintptr_t> g_区基{0};
std::atomic<std::size_t> g_区字节{0};
std::atomic<std::uintptr_t> g_区游标{0};

// 区空间快照：仅在 g_区状态==2（就绪）后返回真。写侧先写 区基/区字节 再
// g_区状态.store(2, release)；读侧 acquire 读到 2 之后才读基/字节 —— 发布-订阅关系
// 保证读到的不是半成品。凡是不经 确保堆区() 的读点（释放/重分配）都必须走这个门禁。
inline bool 取区快照(std::uintptr_t& 基, std::size_t& 字节) noexcept {
    if (g_区状态.load(std::memory_order_acquire) != 2) {
        return false;
    }
    基 = g_区基.load(std::memory_order_relaxed);
    字节 = g_区字节.load(std::memory_order_relaxed);
    return 基 != 0 && 字节 != 0;
}

bool 提交段内存(std::size_t 偏移, std::size_t 字节) noexcept {
    std::uintptr_t 基 = 0;
    std::size_t 总 = 0;
    if (!取区快照(基, 总) || 偏移 > 总 || 字节 > 总 - 偏移) {
        return false;
    }
    return 内存原语::提交段页(reinterpret_cast<void*>(基 + 偏移), 字节);
}

void 初始化堆区() noexcept {
    std::size_t 可用 = 0;
    const std::uintptr_t 基 = 内存原语::保留段空间(k保留字节, k段粒度, 可用);
    if (基 != 0) {
        g_区基.store(基, std::memory_order_relaxed);
        g_区字节.store(可用, std::memory_order_relaxed);
    }
}

void 确保堆区() noexcept {
    if (g_区状态.load(std::memory_order_acquire) == 2) {
        return;
    }
    int 期望 = 0;
    if (g_区状态.compare_exchange_strong(期望, 1, std::memory_order_acq_rel)) {
        初始化堆区();
        g_区状态.store(2, std::memory_order_release);
        return;
    }
    while (g_区状态.load(std::memory_order_acquire) != 2) {
        std::this_thread::yield();
    }
}

// 每 16KB 页登记所属尺寸类（存 类+1；0=未提交/非段）。
std::atomic<std::uint8_t> g_页类[k页表项数];

// 提交段内 [偏移, 偏移+字节)（必须页对齐）并登记页类；未提交的段尾不占提交内存。
bool 提交页范围(std::size_t 偏移, std::size_t 字节, std::uint8_t 类值) noexcept {
    if (字节 == 0 || (偏移 % k段粒度) != 0 || (字节 % k段粒度) != 0) {
        return false;
    }
    if (!提交段内存(偏移, 字节)) {
        return false;
    }
    const std::size_t 首页 = 偏移 / k段粒度;
    const std::size_t 末页 = (偏移 + 字节) / k段粒度;
    for (std::size_t 页 = 首页; 页 < 末页; ++页) {
        g_页类[页].store(类值, std::memory_order_relaxed);
    }
    g_段提交字节.fetch_add(字节, std::memory_order_relaxed);
    return true;
}

// ============================================================================
// 尺寸类状态与自旋锁
// ============================================================================

class 自旋锁 {
public:
    void 锁() noexcept {
        std::size_t 自旋 = 0;
        while (m_占用.exchange(true, std::memory_order_acquire)) {
            while (m_占用.load(std::memory_order_relaxed)) {
                if (++自旋 >= 64) {
                    自旋 = 0;
                    std::this_thread::yield();
                }
            }
        }
    }

    void 解() noexcept { m_占用.store(false, std::memory_order_release); }

private:
    std::atomic<bool> m_占用{false};
};

struct 类状态 {
    自旋锁 锁;
    void* 自由头 = nullptr;
    std::uint32_t 自由数 = 0;
    char* 段当前 = nullptr;
    char* 段尾 = nullptr;
    char* 提交尾 = nullptr;  // 段内已提交水位：段当前越过它才提交下一块
    std::size_t 下段字节 = 0;
};

// 段登记表：按 偏移 升序、互不重叠，覆盖 [0, 区游标) 全部地址。
// 每条记录要么是在用段（类 < k类数），要么是已回收的地址空洞（类 == k空洞类）：
// 整段回收把段记录改成空洞并与相邻空洞合并，补段 先从这里切（段表空洞复用），
// 只有没有空洞可用时才往后切 g_区游标 —— 长跑进程不会把 4GB 保留区耗在"只增不减的游标"上。
// 表是定长静态数组：补段在类锁内调用，绝不能再走 operator new（会递归回池里）。
// 记录数上界：区字节/k最小段 ≤ k段记录上限（4GB/64KB = 65536），记录非重叠且每条 ≥k最小段，
// 因此表永远不会满（表满 = 内部不变量破坏，直接崩）。所有读写都必须在 g_段记录锁 内。
struct 段记录 {
    std::size_t 偏移 = 0;   // 相对 g_区基
    std::size_t 字节 = 0;   // 恒 >0（在用段的段长 / 空洞的长度）
    std::uint16_t 类 = 0;   // 尺寸类；k空洞类 = 地址空洞
};
constexpr std::uint16_t k空洞类 = 0xFFFFu;
constexpr std::size_t k段记录上限 = 1 << 16;
段记录 g_段记录[k段记录上限];
std::atomic<std::size_t> g_段记录数{0};
自旋锁 g_段记录锁;

// 按下标插一条记录（表按 偏移 升序）。调用方保证 位置 正确、已持 g_段记录锁。
void 表插入(std::size_t 位置, std::size_t 偏移, std::size_t 字节, std::uint16_t 类) noexcept {
    const std::size_t 数 = g_段记录数.load(std::memory_order_relaxed);
    if (数 >= k段记录上限) {
        崩不变量(__FILE__, __LINE__);  // 内部不变量：非重叠记录每条 ≥k最小段，4GB 区最多正好 k段记录上限 条
    }
    for (std::size_t i = 数; i > 位置; --i) {
        g_段记录[i] = g_段记录[i - 1];
    }
    g_段记录[位置].偏移 = 偏移;
    g_段记录[位置].字节 = 字节;
    g_段记录[位置].类 = 类;
    g_段记录数.store(数 + 1, std::memory_order_release);
}

// 删一条记录（后续记录整体前移）。已持 g_段记录锁。
void 表删除(std::size_t 位置) noexcept {
    const std::size_t 数 = g_段记录数.load(std::memory_order_relaxed);
    if (位置 >= 数) {
        崩不变量(__FILE__, __LINE__);
    }
    for (std::size_t i = 位置; i + 1 < 数; ++i) {
        g_段记录[i] = g_段记录[i + 1];
    }
    g_段记录数.store(数 - 1, std::memory_order_release);
}

// 按偏移二分查记录；没有落在任何记录内返回 记录数。已持 g_段记录锁。
std::size_t 表查寻(std::size_t 偏移) noexcept {
    const std::size_t 数 = g_段记录数.load(std::memory_order_relaxed);
    std::size_t 左 = 0;
    std::size_t 右 = 数;
    while (左 < 右) {
        const std::size_t 中 = (左 + 右) / 2;
        if (g_段记录[中].偏移 + g_段记录[中].字节 <= 偏移) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    if (左 < 数 && 偏移 >= g_段记录[左].偏移) {
        return 左;
    }
    return 数;
}

// 索引 处（必须已是空洞）与紧邻空洞合并（先向后、再向前），返回合并后的下标。已持 g_段记录锁。
std::size_t 并空洞(std::size_t 索引) noexcept {
    std::size_t 数 = g_段记录数.load(std::memory_order_relaxed);
    if (索引 >= 数 || g_段记录[索引].类 != k空洞类) {
        崩不变量(__FILE__, __LINE__);
    }
    while (索引 + 1 < 数 && g_段记录[索引 + 1].类 == k空洞类 &&
           g_段记录[索引].偏移 + g_段记录[索引].字节 == g_段记录[索引 + 1].偏移) {
        g_段记录[索引].字节 += g_段记录[索引 + 1].字节;
        表删除(索引 + 1);
        数 = g_段记录数.load(std::memory_order_relaxed);
    }
    while (索引 > 0 && g_段记录[索引 - 1].类 == k空洞类 &&
           g_段记录[索引 - 1].偏移 + g_段记录[索引 - 1].字节 == g_段记录[索引].偏移) {
        g_段记录[索引 - 1].字节 += g_段记录[索引].字节;
        表删除(索引);
        --索引;
        数 = g_段记录数.load(std::memory_order_relaxed);
    }
    return 索引;
}

// 把 偏移 处的在用段（必须属于 类）回收成空洞并合并相邻空洞。已持 g_段记录锁。
void 回收为空洞(std::size_t 偏移, std::uint16_t 类) noexcept {
    const std::size_t 索引 = 表查寻(偏移);
    const std::size_t 数 = g_段记录数.load(std::memory_order_relaxed);
    if (索引 >= 数 || g_段记录[索引].偏移 != 偏移 || g_段记录[索引].类 != 类) {
        崩不变量(__FILE__, __LINE__);  // 内部不变量：回收/回滚的段必须仍是表内同类的在用记录
    }
    g_段记录[索引].类 = k空洞类;
    并空洞(索引);
}

// 缓存代：整页回收前自增一次，各线程下次进分配器时把旧缓存槽还回自由链（见 取小对象/还小对象）。
// 还压在缓存里、没进自由链的槽让所在页这轮凑不满，不会被误回收；下一轮换代还链后再回收。
std::atomic<std::uint64_t> g_缓存代{1};
thread_local std::uint64_t g_本线程缓存代 = 0;

类状态 g_类[k类数]{};

// 每线程每类缓存若干槽，减少跨线程争锁；线程退出时析构函数把缓存槽还回自由链，
// 否则短命线程（每次搜索新建的 std::thread 等）缓存的槽会从自由链永久丢失，所在页永远凑不满。
struct 线程槽缓存 {
    void* 槽[k类数][k缓存每类]{};
    std::uint16_t 数[k类数]{};
    ~线程槽缓存() noexcept;
};
thread_local 线程槽缓存 g_线程缓存;

// 把本线程缓存槽还回自由链：整页回收换代或线程退出时用。槽所在页没被回收，必须归还
// （不能丢——丢了这片页就永远凑不满、所在段也永远空洞化不了）。
void 归还线程缓存槽(线程槽缓存& 缓存) noexcept {
    for (std::size_t 类 = 0; 类 < k类数; ++类) {
        const std::uint16_t 数 = 缓存.数[类];
        if (数 == 0) {
            continue;
        }
        类状态& 状态 = g_类[类];
        状态.锁.锁();
        for (std::uint16_t i = 0; i < 数; ++i) {
            void* 项 = 缓存.槽[类][i];
            *reinterpret_cast<void**>(项) = 状态.自由头;
            状态.自由头 = 项;
            ++状态.自由数;
        }
        状态.锁.解();
        缓存.数[类] = 0;
    }
}

线程槽缓存::~线程槽缓存() noexcept { 归还线程缓存槽(*this); }

void 作废线程缓存() noexcept { 归还线程缓存槽(g_线程缓存); }

// ============================================================================
// 段内切槽
// ============================================================================

bool 补段(类状态& 状态, std::size_t 类) noexcept {
    const std::size_t 槽 = 类槽字节(类);
    std::size_t 段 = 状态.下段字节;
    if (段 == 0) {
        段 = 槽 * 8;
        if (段 < k最小段) {
            段 = k最小段;
        }
    } else {
        段 *= 2;
        if (段 > k最大段) {
            段 = k最大段;
        }
    }
    段 = 对齐上(段, k段粒度);

    std::uintptr_t 区基 = 0;
    std::size_t 区字节 = 0;
    if (!取区快照(区基, 区字节)) {
        return false;  // 区未就绪：调用方退化为直块
    }

    // ① 先找空洞复用（段表空洞复用）：挑「装得下 段 的最小空洞」（最佳适配），不把大洞切碎；
    //    连装得下的都没有时，把最大的空洞整块吃下（实字节 < 段，仍比往后切游标划算）。
    // ② 没有空洞可用才切 g_区游标；游标恒在段表末尾之后（偏移最大），直接追加。
    std::size_t 偏移 = 0;
    std::size_t 实字节 = 段;
    g_段记录锁.锁();
    const std::size_t 记录数 = g_段记录数.load(std::memory_order_relaxed);
    std::size_t 拣 = 记录数;
    std::size_t 拣字节 = 0;
    for (std::size_t i = 0; i < 记录数; ++i) {
        if (g_段记录[i].类 != k空洞类) {
            continue;
        }
        const std::size_t 长 = g_段记录[i].字节;
        if (长 >= 段 && (拣 == 记录数 || 长 < 拣字节)) {
            拣 = i;
            拣字节 = 长;
        }
    }
    if (拣 == 记录数) {
        for (std::size_t i = 0; i < 记录数; ++i) {
            if (g_段记录[i].类 == k空洞类 && g_段记录[i].字节 > 拣字节) {
                拣 = i;
                拣字节 = g_段记录[i].字节;
            }
        }
        if (拣 != 记录数) {
            实字节 = 拣字节;
        }
    }
    if (拣 != 记录数) {
        偏移 = g_段记录[拣].偏移;
        if (拣字节 >= 段 && 拣字节 - 段 < k最小段) {
            // 切完剩的尾巴不足最小段：不制造碎洞，整块吃下
            实字节 = 拣字节;
        }
        g_段记录[拣].类 = static_cast<std::uint16_t>(类);
        g_段记录[拣].字节 = 实字节;
        if (拣字节 > 实字节) {
            表插入(拣 + 1, 偏移 + 实字节, 拣字节 - 实字节, k空洞类);
        }
    } else {
        const std::size_t 游标 = g_区游标.load(std::memory_order_relaxed);
        if (游标 > 区字节 || 段 > 区字节 - 游标) {
            g_段记录锁.解();
            return false;  // 区空间耗尽：调用方退化为直块
        }
        偏移 = 游标;
        g_区游标.store(游标 + 段, std::memory_order_relaxed);
        表插入(记录数, 偏移, 段, static_cast<std::uint16_t>(类));
    }
    g_段记录锁.解();

    // 只提交首块（16KB，小段则整段）；余下段尾等 bump 走到再提交。
    const std::size_t 首块 = 实字节 < k提交块 ? 实字节 : k提交块;
    const std::uint8_t 类值 = static_cast<std::uint8_t>(类 + 1);
    if (!提交页范围(偏移, 首块, 类值)) {
        // 提交失败：把刚占的地址还成空洞（新切游标的也一样，游标不回退，空洞复用会再发出这段）
        g_段记录锁.锁();
        回收为空洞(偏移, static_cast<std::uint16_t>(类));
        g_段记录锁.解();
        return false;
    }

    状态.段当前 = reinterpret_cast<char*>(区基 + 偏移);
    状态.段尾 = 状态.段当前 + 实字节;
    状态.提交尾 = 状态.段当前 + 首块;
    状态.下段字节 = 段;   // 增长档位按“本来想要的段大小”记账，别被小空洞带缩水

    g_段申请次数.fetch_add(1, std::memory_order_relaxed);
    g_段数.fetch_add(1, std::memory_order_relaxed);
    记块增();
    return true;
}

// 从类池取一个“已提交”的空槽（自由链或当前段余量），不触发补段。
void* 取现有槽(类状态& 状态, std::size_t 类) noexcept {
    const std::size_t 槽 = 类槽字节(类);
    if (状态.自由头 != nullptr) {
        void* 指针 = 状态.自由头;
        状态.自由头 = *reinterpret_cast<void**>(指针);
        if (状态.自由数 > 0) {
            --状态.自由数;
        }
        return 指针;
    }
    if (状态.段当前 != nullptr && static_cast<std::size_t>(状态.段尾 - 状态.段当前) >= 槽) {
        if (状态.段当前 + 槽 > 状态.提交尾) {
            // bump 快走到未提交水位：提交下一块（最多 64KB），不够再提交。
            const std::size_t 余 = static_cast<std::size_t>(状态.段尾 - 状态.提交尾);
            const std::size_t 块 = 余 < k提交块 ? 余 : k提交块;
            const std::size_t 偏移 = static_cast<std::size_t>(
                状态.提交尾 - reinterpret_cast<char*>(g_区基.load(std::memory_order_relaxed)));
            if (!提交页范围(偏移, 块, static_cast<std::uint8_t>(类 + 1))) {
                return nullptr;  // 提交失败：调用方退化为直块
            }
            状态.提交尾 += 块;
        }
        void* 指针 = 状态.段当前;
        状态.段当前 += 槽;
        return 指针;
    }
    return nullptr;
}

// 从类池取一个槽；类别锁内完成“自由链→当前段→补段”。
void* 取一个槽(类状态& 状态, std::size_t 类) noexcept {
    if (void* 指针 = 取现有槽(状态, 类)) {
        return 指针;
    }
    if (!补段(状态, 类)) {
        return nullptr;
    }
    const std::size_t 槽 = 类槽字节(类);
    void* 指针 = 状态.段当前;
    状态.段当前 += 槽;
    return 指针;
}

void* 取小对象(std::size_t 类) noexcept {
    const std::uint64_t 代 = g_缓存代.load(std::memory_order_acquire);
    if (g_本线程缓存代 != 代) {
        作废线程缓存();
        g_本线程缓存代 = 代;
    }
    std::uint16_t& 缓存数 = g_线程缓存.数[类];
    if (缓存数 > 0) {
        --缓存数;
        return g_线程缓存.槽[类][缓存数];
    }

    类状态& 状态 = g_类[类];
    状态.锁.锁();
    void* 首个 = 取一个槽(状态, 类);
    std::uint16_t 已取 = 0;
    if (首个 != nullptr) {
        // 顺手补线程缓存；只取已提交段的余量/自由槽，绝不为此额外开段。
        while (已取 < k缓存每类 - 1) {
            void* 槽指针 = 取现有槽(状态, 类);
            if (槽指针 == nullptr) {
                break;
            }
            g_线程缓存.槽[类][已取++] = 槽指针;
        }
    }
    状态.锁.解();

    g_线程缓存.数[类] = 已取;
    return 首个;
}

void 还小对象(void* 指针, std::size_t 类) noexcept {
    g_小对象活动数.fetch_sub(1, std::memory_order_relaxed);
    g_小对象槽字节.fetch_sub(类槽字节(类), std::memory_order_relaxed);
    const std::uint64_t 代 = g_缓存代.load(std::memory_order_acquire);
    if (g_本线程缓存代 != 代) {
        作废线程缓存();
        g_本线程缓存代 = 代;
    }
    std::uint16_t& 缓存数 = g_线程缓存.数[类];
    if (缓存数 < k缓存每类) {
        g_线程缓存.槽[类][缓存数++] = 指针;
        return;
    }

    类状态& 状态 = g_类[类];
    状态.锁.锁();
    for (std::uint16_t i = 0; i < 缓存数; ++i) {
        void* 项 = g_线程缓存.槽[类][i];
        *reinterpret_cast<void**>(项) = 状态.自由头;
        状态.自由头 = 项;
        ++状态.自由数;
    }
    状态.锁.解();

    g_线程缓存.槽[类][0] = 指针;
    缓存数 = 1;
}

// ============================================================================
// 直块（>512B / 对齐 / 段失效兜底）
// ============================================================================

// SSE 指令会按 16B 对齐访问 operator new 的返回值；本结构刻意用 alignas 撑到 32B。
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)   // “结构因对齐说明符被填充”正是本处意图
#endif
struct alignas(16) 直块头 {
    std::uint64_t 魔数;
    std::uint64_t 字节;
    // 申请对齐() 专用：_aligned_malloc / posix_memalign 的原始指针。
    // 对齐块的载荷是手工对齐的，头跟着载荷走；_aligned_free 必须归还原始指针而非头。
    // 申请()（malloc）路径显式写 nullptr —— 这个字段绝不能留未初始化。
    void* 原始;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
static_assert(sizeof(直块头) % alignof(std::max_align_t) == 0,
              "直块载荷必须满足 operator new 的默认对齐");
constexpr std::uint64_t k直块魔数 = 0x584A534D454D3031ull;  // "XJSMEM01"

constexpr std::size_t 最小对齐 = alignof(std::max_align_t);

}  // namespace

// ============================================================================
// 通用分配
// ============================================================================

void* 申请(std::size_t 字节) noexcept {
    const std::size_t 实际 = 规整字节(字节);

    if (k最大小对象 != 0 && 实际 <= k最大小对象) {
        确保堆区();
        std::uintptr_t 区基 = 0;
        std::size_t 区字节 = 0;
        if (取区快照(区基, 区字节)) {
            const std::size_t 类 = 取类索引(实际);
            void* 指针 = 取小对象(类);
            if (指针 != nullptr) {
                g_小对象申请次数.fetch_add(1, std::memory_order_relaxed);
                g_小对象活动数.fetch_add(1, std::memory_order_relaxed);
                g_小对象槽字节.fetch_add(类槽字节(类), std::memory_order_relaxed);
                记申请(实际);
                return 指针;
            }
        }
    }

    const std::size_t 总字节 = sizeof(直块头) + 实际;
    直块头* 头 = static_cast<直块头*>(std::malloc(总字节));
    if (头 == nullptr) {
        return nullptr;
    }
    头->魔数 = k直块魔数;
    头->字节 = 实际;
    头->原始 = nullptr;  // malloc 路径没有"原始指针"概念；必须显式写，否则 释放对齐() 会读到未初始化内存
    g_直块申请次数.fetch_add(1, std::memory_order_relaxed);
    g_直块数.fetch_add(1, std::memory_order_relaxed);
    g_直块活动字节.fetch_add(实际, std::memory_order_relaxed);
    记块增();
    记申请(实际);
    return 头 + 1;
}

void* 申请对齐(std::size_t 字节, std::size_t 对齐) noexcept {
    if (!是二的幂(对齐)) {
        return nullptr;  // 对齐必须是 2 的幂（_aligned_malloc / posix_memalign 共同要求）
    }
    if (对齐 < 最小对齐) {
        对齐 = 最小对齐;
    }
    const std::size_t 实际 = 规整字节(字节);
    // 带头的对齐块：原始块按 最小对齐 分配，头紧贴载荷之前、载荷再手工对齐到 对齐。
    // 头里的 原始 记下 _aligned_malloc/posix_memalign 的原始指针 —— _aligned_free 必须
    // 原样归还它（载荷是手工对齐的，不能直接还）。
    const std::size_t 总字节 = sizeof(直块头) + 实际 + 对齐;
    void* 原始 = 内存原语::对齐分配(总字节, 最小对齐);

    if (原始 == nullptr) {
        return nullptr;
    }
    const std::uintptr_t 载荷 =
        对齐上(reinterpret_cast<std::uintptr_t>(原始) + sizeof(直块头), 对齐);
    直块头* 头 = reinterpret_cast<直块头*>(载荷 - sizeof(直块头));
    头->魔数 = k直块魔数;
    头->字节 = 实际;
    头->原始 = 原始;
    g_直块申请次数.fetch_add(1, std::memory_order_relaxed);
    g_直块数.fetch_add(1, std::memory_order_relaxed);
    g_直块活动字节.fetch_add(实际, std::memory_order_relaxed);  // 与 申请() 同口径
    记块增();
    记申请(实际);
    return reinterpret_cast<void*>(载荷);
}

void* 重分配(void* 指针, std::size_t 字节) noexcept {
    if (指针 == nullptr) {
        return 申请(字节);
    }
    if (字节 == 0) {
        释放(指针);
        return nullptr;
    }

    const std::uintptr_t 地址 = reinterpret_cast<std::uintptr_t>(指针);
    std::size_t 旧容量 = 0;
    bool 是段内 = false;
    std::uintptr_t 区基 = 0;
    std::size_t 区字节 = 0;
    if (取区快照(区基, 区字节) && 地址 >= 区基 && 地址 - 区基 < 区字节) {
        const std::size_t 页 = (地址 - 区基) / k段粒度;
        const std::uint8_t 类值 = 页 < k页表项数 ? g_页类[页].load(std::memory_order_relaxed) : 0;
        if (类值 != 0) {
            旧容量 = 类槽字节(类值 - 1);  // 槽容量是原申请字节的上界
            是段内 = true;
        }
    }
    if (!是段内) {
        // 段内但页类为 0 = 该页已被 释放空闲页() 解除提交：悬垂指针。绝不能去读
        // 指针-16 的直块魔数 —— 那块内存已 decommit，读即 AV。
        std::uintptr_t 基 = 0;
        std::size_t 总 = 0;
        if (取区快照(基, 总) && 地址 >= 基 && 地址 - 基 < 总) {
            g_段内悬垂释放次数.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        直块头* 头 = static_cast<直块头*>(指针) - 1;
        if (头->魔数 != k直块魔数) {
            return nullptr;  // 外来指针，不能重分配
        }
        旧容量 = static_cast<std::size_t>(头->字节);
    }

    void* 新指针 = 申请(字节);  // 新申请 + 旧释放，活动申请数净增 0
    if (新指针 == nullptr) {
        return nullptr;
    }
    std::memcpy(新指针, 指针, 旧容量 < 字节 ? 旧容量 : 字节);
    释放(指针);
    return 新指针;
}

void 释放(void* 指针) noexcept {
    if (指针 == nullptr) {
        return;
    }

    const std::uintptr_t 地址 = reinterpret_cast<std::uintptr_t>(指针);
    std::uintptr_t 区基 = 0;
    std::size_t 区字节 = 0;
    if (取区快照(区基, 区字节) && 地址 >= 区基 && 地址 - 区基 < 区字节) {
        // 落在段空间内：只可能来自本分配器的段内切槽，绝不会是 malloc 直块。
        const std::size_t 页 = (地址 - 区基) / k段粒度;
        const std::uint8_t 类值 = 页 < k页表项数 ? g_页类[页].load(std::memory_order_relaxed) : 0;
        if (类值 != 0) {
            还小对象(指针, static_cast<std::size_t>(类值 - 1));
            记释放();
            return;
        }
        // 段内但页类为 0 = 该页已被 释放空闲页() 解除提交：调用方的悬垂指针（UAF）。
        // 绝不能 fall through 去读 指针-16 的直块魔数 —— 那块内存已 decommit，读即 AV。
        g_段内悬垂释放次数.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    直块头* 头 = static_cast<直块头*>(指针) - 1;
    if (头->魔数 != k直块魔数) {
        return;  // 外来指针：忽略，避免误改分配器状态
    }
    const std::uint64_t 直块字节 = 头->字节;
    头->魔数 = 0;  // 抹掉魔数：二次释放会因校验不过而安全返回，不再动已还的块
    std::free(头);
    g_直块数.fetch_sub(1, std::memory_order_relaxed);
    g_直块活动字节.fetch_sub(直块字节, std::memory_order_relaxed);
    记块减();
    记释放();
}

void 释放对齐(void* 指针) noexcept {
    if (指针 == nullptr) {
        return;
    }
    // 不做来源校验：申请对齐()/释放对齐() 必须配对是 operator new/delete 的标准契约，
    // 属内部不变量，不是外部输入。
    //  · 上一版在这里验 k直块魔数 —— 但 申请() 的普通 malloc 块也带同一个魔数，校验会
    //    放行它，然后读它从未写过的 头->原始（未初始化内存）→ _aligned_free(野指针)，
    //    比不校验更糟。魔数拦不住任何它声称要拦的东西。
    //  · 申请() 现在把 原始 显式写成 nullptr：万一仍被混用，_aligned_free(nullptr) 是
    //    空操作（泄漏），不是野指针 free。
    直块头* 头 = static_cast<直块头*>(指针) - 1;
    const std::uint64_t 直块字节 = 头->字节;
    void* 原始 = 头->原始;  // 载荷是手工对齐的，_aligned_free 必须还原始指针而非头
    内存原语::对齐释放(原始);

    g_直块数.fetch_sub(1, std::memory_order_relaxed);
    g_直块活动字节.fetch_sub(直块字节, std::memory_order_relaxed);
    记块减();
    记释放();
}

// ============================================================================
// 页粒度大块
// ============================================================================

void* 申请大块(std::size_t 字节, bool 允许大页) noexcept {
    if (字节 == 0) {
        return nullptr;
    }
    void* 指针 = 内存原语::申请大块映射(字节, 允许大页);

    if (指针 == nullptr) {
        return nullptr;
    }
    g_大块申请次数.fetch_add(1, std::memory_order_relaxed);
    g_大块数.fetch_add(1, std::memory_order_relaxed);
    g_大块活动字节.fetch_add(字节, std::memory_order_relaxed);
    记块增();
    记申请(字节);
    return 指针;
}

void 释放大块(void* 指针, std::size_t 字节) noexcept {
    if (指针 == nullptr) {
        return;
    }
    内存原语::释放大块映射(指针, 字节);

    g_大块数.fetch_sub(1, std::memory_order_relaxed);
    g_大块活动字节.fetch_sub(字节, std::memory_order_relaxed);
    记块减();
    记释放();
}

// 块内子区间归还/再提交（见 内存.h 语义）。只做 OS 原语，不记账：
// 大块的活动字节口径按申请块整体算，页归还属于"块内空闲"，不是释放。
bool 归还大块页(void* 指针, std::size_t 字节) noexcept {
    if (指针 == nullptr || 字节 == 0) {
        return false;
    }
    return 内存原语::解除大块页(指针, 字节);

}

bool 提交大块页(void* 指针, std::size_t 字节) noexcept {
    if (指针 == nullptr || 字节 == 0) {
        return false;
    }
    return 内存原语::提交大块页(指针, 字节);

}

// ============================================================================
// 段内空闲页回收（大查询收口后把空页还给系统）
// ============================================================================

namespace {

// 解除一页的提交；成功返回 true（内容丢弃，页类表由调用方清）。
bool 解除页提交(void* 地址) noexcept {
    return 内存原语::解除段页(地址, k段粒度);

}

// 自由槽按偏移找所属段（段表按偏移升序、互不重叠）；找不到返回 数量（越界）。
std::size_t 定位段(const 段记录* 段, std::size_t 数量, std::size_t 偏移) noexcept {
    std::size_t 左 = 0;
    std::size_t 右 = 数量;
    while (左 < 右) {
        const std::size_t 中 = (左 + 右) / 2;
        if (段[中].偏移 + 段[中].字节 <= 偏移) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    if (左 < 数量 && 偏移 >= 段[左].偏移) {
        return 左;
    }
    return 数量;
}

}  // namespace

std::size_t 释放空闲页() noexcept {

    std::uintptr_t 区基 = 0;
    std::size_t 区字节 = 0;
    if (!取区快照(区基, 区字节)) {
        return 0;
    }
    const std::uint64_t 已提交 = g_段提交字节.load(std::memory_order_relaxed);
    const std::uint64_t 存活槽 = g_小对象槽字节.load(std::memory_order_relaxed);
    // 提交量不大、或存活占比高（碎片为主）时不值得整轮扫自由链。
    // 阈值 2 倍而非 8 倍：57 万组大分组收口后段利用率常在 40% 左右（存活 423MB /
    // 提交 1.02GB），旧 8 倍口径直接跳过，整轮空页一页也还不回去。低于一半存活就扫。
    if (已提交 < (64ull << 20) || 存活槽 * 2 > 已提交) {
        return 0;
    }
    // 自增缓存代：各线程旧缓存槽下次进分配器时还回自由链。
    // 还压在缓存里的槽这轮不在自由链上，所在页凑不满，不会被误回收（下一轮换代补上）。
    // 调用线程自己的缓存槽先当场还回——否则本线程缓存的槽会把当前段整段钉住，这轮回收不到。
    归还线程缓存槽(g_线程缓存);
    g_本线程缓存代 = g_缓存代.fetch_add(1, std::memory_order_acq_rel) + 1;
    const std::size_t 页总数 = 区字节 / k段粒度;
    auto* 计数 = static_cast<std::uint16_t*>(std::calloc(页总数, sizeof(std::uint16_t)));
    void** 丢弃头 = static_cast<void**>(std::calloc(页总数, sizeof(void*)));
    if (计数 == nullptr || 丢弃头 == nullptr) {
        std::free(计数);
        std::free(丢弃头);
        return 0;
    }


    std::size_t 归还字节 = 0;
    for (std::size_t 类 = 0; 类 < k类数; ++类) {
        类状态& 状态 = g_类[类];
        const std::size_t 槽 = 类槽字节(类);
        状态.锁.锁();
        if (状态.自由头 == nullptr) {
            状态.锁.解();
            continue;
        }
        // ① 收集本类的在用段（偏移升序）。末段 = 当前段：bump 还会往里走，
        //    只有"已提交的每一页都空"时才整段归还并断开 bump 指针，否则一页都不碰。
        //    段表是全类共享的：补段 在**别的**类锁内持 g_段记录锁 改表（追加/切空洞），
        //    这里读必须持同一把锁 —— 否则撕裂读（偏移/字节/类 三字段写了一半）。
        //    锁序与 补段 一致（类锁 → 段记录锁），不会死锁。
        std::size_t 本类数 = 0;
        段记录* 段 = nullptr;
        std::size_t 数量 = 0;
        g_段记录锁.锁();
        const std::size_t 段总数 = g_段记录数.load(std::memory_order_acquire);
        for (std::size_t i = 0; i < 段总数; ++i) {
            if (g_段记录[i].类 == 类) {
                ++本类数;
            }
        }
        if (本类数 != 0) {
            段 = static_cast<段记录*>(std::malloc(本类数 * sizeof(段记录)));
            if (段 != nullptr) {
                for (std::size_t i = 0; i < 段总数; ++i) {
                    if (g_段记录[i].类 == 类) {
                        段[数量++] = g_段记录[i];
                    }
                }
            }
        }
        g_段记录锁.解();
        if (数量 == 0) {
            std::free(段);  // 段 为 nullptr 时 free 是空操作
            状态.锁.解();
            continue;
        }
        const std::size_t 当前偏移 =
            状态.段当前 != nullptr
                ? static_cast<std::size_t>(状态.段当前 - reinterpret_cast<char*>(区基))
                : static_cast<std::size_t>(-1);
        // 当前段 = 覆盖 bump 游标的这条段记录（同类段互不重叠，段表按偏移升序，二分定位）。
        // **页数必须是段内已提交页数（提交水位页 − 段首页），不能拿提交水位的绝对页号**：
        // 绝对页号随区用量线性长，③b 又拿它当循环次数从段内页起数，两者相加会把 计数
        // 数组越界（2026-12-18 xunjieso.dll+0x86860 AV 就落在它的清零循环里）。
        std::size_t 当前段序 = 数量;   // 数量 = 没有当前段（状态.段当前 == nullptr）
        std::size_t 当前段首页 = static_cast<std::size_t>(-1);
        std::size_t 当前已提交页 = 0;   // 当前段从段首页到提交水位的页数（不含未提交的段尾）
        if (当前偏移 != static_cast<std::size_t>(-1)) {
            当前段序 = 定位段(段, 数量, 当前偏移);
            if (当前段序 >= 数量) {
                // 游标正好停在某段尾（段被 bump 用尽，还没等到下一次 补段）：也算当前段 ——
                // 整段回收时必须走"是当前"分支把 bump 指针一起清掉，不能当无主段处理。
                for (std::size_t i = 0; i < 数量; ++i) {
                    if (段[i].偏移 + 段[i].字节 == 当前偏移) {
                        当前段序 = i;
                        break;
                    }
                }
            }
            if (当前段序 >= 数量) {
                崩不变量(__FILE__, __LINE__);  // 内部不变量：bump 游标必落在本类某条在用段记录内（或正好停在段尾）
            }
            当前段首页 = 段[当前段序].偏移 / k段粒度;
            const std::size_t 提交页 = static_cast<std::size_t>(
                状态.提交尾 - reinterpret_cast<char*>(区基)) / k段粒度;
            if (提交页 < 当前段首页 || 提交页 - 当前段首页 > 段[当前段序].字节 / k段粒度) {
                崩不变量(__FILE__, __LINE__);  // 内部不变量：提交水位必落在当前段内
            }
            当前已提交页 = 提交页 - 当前段首页;
        }

        // ② 数自由链：每个槽可能跨两页，两页都记一笔（跨页槽必须在两页都空时才允许回收）
        std::memset(计数, 0, 页总数 * sizeof(std::uint16_t));
        for (void* 项 = 状态.自由头; 项 != nullptr; 项 = *reinterpret_cast<void**>(项)) {
            const std::size_t 偏移 =
                static_cast<std::size_t>(static_cast<char*>(项) - reinterpret_cast<char*>(区基));
            if (定位段(段, 数量, 偏移) >= 数量) {
                崩不变量(__FILE__, __LINE__);  // 内部不变量：自由链上的槽必属于本类某个在用段
            }
            const std::size_t 首页 = 偏移 / k段粒度;
            const std::size_t 末页 = (偏移 + 槽 - 1) / k段粒度;
            if (计数[首页] != 0xFFFFu) {
                ++计数[首页];
            }
            if (末页 != 首页 && 计数[末页] != 0xFFFFu) {
                ++计数[末页];
            }
        }
        // ③ 标可回收页：页内应存在的槽（按段基相位算，含从上一页跨进来的那一个）全部在自由链上。
        //    跨页槽若另一端所在页已解除提交（页类==0：上一轮回收过或当前段未提交的尾页），
        //    那个槽回收时已摘链作废，这里的应有数必须把它扣掉，否则邻页永远凑不满、整段永远空洞化不了。
        for (std::size_t i = 0; i < 数量; ++i) {
            const std::size_t 首页 = 段[i].偏移 / k段粒度;
            const std::size_t 页数 = 段[i].字节 / k段粒度;
            // 已发槽只到 bump 游标为止：当前段已提交页里，游标之后还没发出的槽不能算进「应有」，
            // 否则当前段永远凑不满，整段回收永远轮不到它（实测残 20 页不还）。
            // 非当前段 bump 已走满（余量 <槽 才换段），已发槽数 = 字节/槽。
            std::size_t 已发槽数 = 段[i].字节 / 槽;
            if (i == 当前段序 && 状态.段当前 != nullptr) {
                const std::size_t 游标偏移 = static_cast<std::size_t>(
                    状态.段当前 - reinterpret_cast<char*>(区基));
                已发槽数 = (游标偏移 - 段[i].偏移) / 槽;
            }
            const std::size_t 最大槽号 = 已发槽数 == 0 ? 0 : 已发槽数 - 1;
            for (std::size_t k2 = 0; k2 < 页数; ++k2) {
                const std::size_t 页 = 首页 + k2;
                if (已发槽数 == 0) {
                    计数[页] = 0xFFFFu;
                    continue;
                }
                const std::size_t 页起 = 页 * k段粒度 - 段[i].偏移;
                const std::size_t 页止 = 页起 + k段粒度 - 1;
                const std::size_t 起槽 = 页起 / 槽;
                std::size_t 止槽 = 页止 / 槽;
                if (止槽 > 最大槽号) {
                    止槽 = 最大槽号;
                }
                if (起槽 > 止槽) {
                    计数[页] = 0xFFFFu;   // 该页全是未发槽/段尾碎片，没有占用的槽
                    continue;
                }
                std::size_t 应有 = 止槽 - 起槽 + 1;
                if (k2 > 0 && 起槽 * 槽 < 页起 &&
                    g_页类[页 - 1].load(std::memory_order_relaxed) == 0) {
                    --应有;   // 从上一页跨进来的槽已随上一页回收摘链
                }
                if (k2 + 1 < 页数 && (止槽 + 1) * 槽 > 页止 + 1 &&
                    g_页类[页 + 1].load(std::memory_order_relaxed) == 0) {
                    --应有;   // 跨到下一页的槽已随下一页回收摘链（或下一页尚未提交）
                }
                if (计数[页] > 应有) {
                    崩不变量(__FILE__, __LINE__);  // 自由链上的槽数不可能超过该页应有槽数（含已摘跨页槽扣减）
                }
                if (应有 == 0 || 计数[页] == 应有) {
                    计数[页] = 0xFFFFu;
                }
            }
        }
        // ③b 当前段不能逐页归还（bump 指针还在段里），只要有一页不满就整段放弃：
        //     先把已标页的标记撤掉，免得下面重建自由链把它们误摘。
        if (当前段序 < 数量 && 当前已提交页 > 0) {
            const std::size_t 起 = 当前段首页;
            bool 全空 = true;
            for (std::size_t k2 = 0; k2 < 当前已提交页; ++k2) {
                if (计数[起 + k2] != 0xFFFFu) {
                    全空 = false;
                    break;
                }
            }
            if (!全空) {
                for (std::size_t k2 = 0; k2 < 当前已提交页; ++k2) {
                    if (计数[起 + k2] == 0xFFFFu) {
                        计数[起 + k2] = 0;
                    }
                }
            }
        }
        // ④ 先摘链、再解除提交 —— 顺序不能反：自由链的 next 指针就写在槽本身，
        //    先 MEM_DECOMMIT 再遍历链会读到已解除页上的槽直接 AV。
        //    被摘的槽按「首页」暂存在 丢弃头[页] 的临时链里（此刻页仍已提交，可安全改写）；
        //    解除失败的页（macOS 恒失败等）随后把槽还回自由链，不能永久丢槽/卡死整段回收。
        std::memset(丢弃头, 0, 页总数 * sizeof(void*));
        void* 新头 = nullptr;
        std::uint32_t 新数 = 0;
        for (void* 项 = 状态.自由头; 项 != nullptr;) {
            void* 下一 = *reinterpret_cast<void**>(项);
            const std::size_t 偏移 =
                static_cast<std::size_t>(static_cast<char*>(项) - reinterpret_cast<char*>(区基));
            const std::size_t 首页 = 偏移 / k段粒度;
            const std::size_t 末页 = (偏移 + 槽 - 1) / k段粒度;
            const bool 摘 = 计数[首页] == 0xFFFFu || 计数[末页] == 0xFFFFu;
            if (摘) {
                *reinterpret_cast<void**>(项) = 丢弃头[首页];
                丢弃头[首页] = 项;
            } else {
                *reinterpret_cast<void**>(项) = 新头;
                新头 = 项;
                ++新数;
            }
            项 = 下一;
        }
        状态.自由头 = 新头;
        状态.自由数 = 新数;
        // ⑤ 逐页解除提交：解除成功的页保留 0xFFFF 标记给⑥判定用；失败的计数清 0。
        for (std::size_t i = 0; i < 数量; ++i) {
            const std::size_t 首页 = 段[i].偏移 / k段粒度;
            const bool 是当前 = (i == 当前段序);
            const std::size_t 页数 = 是当前 ? 当前已提交页 : 段[i].字节 / k段粒度;
            for (std::size_t k2 = 0; k2 < 页数; ++k2) {
                const std::size_t 页 = 首页 + k2;
                if (计数[页] != 0xFFFFu) {
                    continue;
                }
                void* 地址 = reinterpret_cast<void*>(区基 + 页 * k段粒度);
                if (!解除页提交(地址)) {
                    计数[页] = 0;
                    continue;
                }
                g_页类[页].store(0, std::memory_order_relaxed);
                g_段提交字节.fetch_sub(k段粒度, std::memory_order_relaxed);
                归还字节 += k段粒度;
            }
        }
        // ⑤b 把解除失败页（页类仍非 0）上的暂存槽取回：跨页槽只有两端页都还在提交中才还链；
        //     另一端已解除提交的永久作废（邻页下一轮按页类 0 扣应有数，不会卡死整段回收）。
        //     首页已解除提交的页内存已不可访问，整个遗留链表直接丢弃（只清数组，不解引用）。
        for (std::size_t 页 = 0; 页 < 页总数; ++页) {
            void* 项 = 丢弃头[页];
            if (项 == nullptr ||
                g_页类[页].load(std::memory_order_relaxed) == 0) {
                continue;
            }
            while (项 != nullptr) {
                void* 下一 = *reinterpret_cast<void**>(项);
                const std::size_t 偏移 =
                    static_cast<std::size_t>(static_cast<char*>(项) - reinterpret_cast<char*>(区基));
                const std::size_t 末页 = (偏移 + 槽 - 1) / k段粒度;
                if (g_页类[末页].load(std::memory_order_relaxed) != 0) {
                    *reinterpret_cast<void**>(项) = 状态.自由头;
                    状态.自由头 = 项;
                    ++状态.自由数;
                }
                项 = 下一;
            }
        }
        // ⑥ 整段回收：该段每一页都已不占提交内存（页类全 0；未提交的段尾本来就是 0）时，
        //    段记录转成空洞并合并相邻空洞。当前段走这条必须连 bump 指针一起清，下次从最小段重长。
        for (std::size_t i = 0; i < 数量; ++i) {
            const std::size_t 首页 = 段[i].偏移 / k段粒度;
            const std::size_t 页数 = 段[i].字节 / k段粒度;
            bool 整段空 = true;
            for (std::size_t k2 = 0; k2 < 页数; ++k2) {
                if (g_页类[首页 + k2].load(std::memory_order_relaxed) != 0) {
                    整段空 = false;
                    break;
                }
            }
            if (!整段空) {
                continue;
            }
            if (i == 当前段序) {
                状态.段当前 = nullptr;
                状态.段尾 = nullptr;
                状态.提交尾 = nullptr;
                状态.下段字节 = 0;
            }
            // 段记录 → 空洞并与相邻空洞合并（段表空洞复用）：后续 补段 优先从这里切，游标不再只增不减。
            // 在用块数/段数口径 = 当前活动段块数：转空洞时扣回，之后复用空洞再 补段 时重新记增。
            g_段数.fetch_sub(1, std::memory_order_relaxed);
            记块减();
            g_段记录锁.锁();
            回收为空洞(段[i].偏移, static_cast<std::uint16_t>(类));
            g_段记录锁.解();
        }
        std::free(段);
        状态.锁.解();
    }
    std::free(丢弃头);
    std::free(计数);

    return 归还字节 / k段粒度;
}
// ============================================================================
// 统计与空闲归还
// ============================================================================

统计 取统计() noexcept {
    统计 结果;
    结果.申请次数 = g_申请次数.load(std::memory_order_relaxed);
    结果.释放次数 = g_释放次数.load(std::memory_order_relaxed);
    结果.活动申请数 = g_活动申请数.load(std::memory_order_relaxed);
    结果.小对象申请次数 = g_小对象申请次数.load(std::memory_order_relaxed);
    结果.直块申请次数 = g_直块申请次数.load(std::memory_order_relaxed);
    结果.大块申请次数 = g_大块申请次数.load(std::memory_order_relaxed);
    结果.段申请次数 = g_段申请次数.load(std::memory_order_relaxed);
    结果.在用块数 = g_在用块数.load(std::memory_order_relaxed);
    结果.段数 = g_段数.load(std::memory_order_relaxed);
    结果.直块数 = g_直块数.load(std::memory_order_relaxed);
    结果.大块数 = g_大块数.load(std::memory_order_relaxed);
    结果.峰值块数 = g_峰值块数.load(std::memory_order_relaxed);
    结果.累计申请字节 = g_累计申请字节.load(std::memory_order_relaxed);
    结果.段提交字节 = g_段提交字节.load(std::memory_order_relaxed);
    结果.小对象活动数 = g_小对象活动数.load(std::memory_order_relaxed);
    结果.小对象槽字节 = g_小对象槽字节.load(std::memory_order_relaxed);
    结果.直块活动字节 = g_直块活动字节.load(std::memory_order_relaxed);
    结果.大块活动字节 = g_大块活动字节.load(std::memory_order_relaxed);
    return 结果;
}

void 归还空闲内存() noexcept {
    内存原语::归还libc空闲();

}

}  // namespace 迅捷搜::平台::内存

// ============================================================================
// 全局 operator new / delete：**仅 Windows** 替换（非 Windows 刻意不做，见下）
//
// 非 Windows 上共享库内的 operator new/delete 是隐藏符号（CMAKE_CXX_VISIBILITY_PRESET
// hidden），只截获本库内联代码；libstdc++.so/libc++.dylib 里的 std::getline、
// std::string::_M_mutate 等仍调用系统分配器。同一个 std::string 的缓冲区于是
// “本库内 substr 段池分配 → getline 扩容时 glibc free”两边交替，直接
// `free(): invalid pointer`（2026-12-22 Linux 启动崩溃实锤栈）。
// 因此非 Windows 上 STL 统一走系统分配器；引擎自己的显式分配（平台::内存::申请 /
// 申请大块 等）照旧走本层，互不混用。
// ============================================================================
#if defined(_WIN32)

namespace {

[[nodiscard]] void* 新分配(std::size_t 字节) {
    void* 指针 = 迅捷搜::平台::内存::申请(字节);
    if (指针 == nullptr) {
        throw std::bad_alloc();
    }
    return 指针;
}

[[nodiscard]] void* 新分配对齐(std::size_t 字节, std::size_t 对齐) {
    void* 指针 = 迅捷搜::平台::内存::申请对齐(字节, 对齐);
    if (指针 == nullptr) {
        throw std::bad_alloc();
    }
    return 指针;
}

}  // namespace

void* operator new(std::size_t 字节) { return 新分配(字节); }
void* operator new[](std::size_t 字节) { return 新分配(字节); }

void operator delete(void* 指针) noexcept { 迅捷搜::平台::内存::释放(指针); }
void operator delete[](void* 指针) noexcept { 迅捷搜::平台::内存::释放(指针); }
void operator delete(void* 指针, std::size_t) noexcept { 迅捷搜::平台::内存::释放(指针); }
void operator delete[](void* 指针, std::size_t) noexcept { 迅捷搜::平台::内存::释放(指针); }

void* operator new(std::size_t 字节, const std::nothrow_t&) noexcept {
    return 迅捷搜::平台::内存::申请(字节);
}
void* operator new[](std::size_t 字节, const std::nothrow_t&) noexcept {
    return 迅捷搜::平台::内存::申请(字节);
}
void operator delete(void* 指针, const std::nothrow_t&) noexcept {
    迅捷搜::平台::内存::释放(指针);
}
void operator delete[](void* 指针, const std::nothrow_t&) noexcept {
    迅捷搜::平台::内存::释放(指针);
}

void* operator new(std::size_t 字节, std::align_val_t 对齐) {
    return 新分配对齐(字节, static_cast<std::size_t>(对齐));
}
void* operator new[](std::size_t 字节, std::align_val_t 对齐) {
    return 新分配对齐(字节, static_cast<std::size_t>(对齐));
}
void operator delete(void* 指针, std::align_val_t) noexcept {
    迅捷搜::平台::内存::释放对齐(指针);
}
void operator delete[](void* 指针, std::align_val_t) noexcept {
    迅捷搜::平台::内存::释放对齐(指针);
}
void operator delete(void* 指针, std::size_t, std::align_val_t) noexcept {
    迅捷搜::平台::内存::释放对齐(指针);
}
void operator delete[](void* 指针, std::size_t, std::align_val_t) noexcept {
    迅捷搜::平台::内存::释放对齐(指针);
}

void* operator new(std::size_t 字节, std::align_val_t 对齐, const std::nothrow_t&) noexcept {
    return 迅捷搜::平台::内存::申请对齐(字节, static_cast<std::size_t>(对齐));
}
void* operator new[](std::size_t 字节, std::align_val_t 对齐, const std::nothrow_t&) noexcept {
    return 迅捷搜::平台::内存::申请对齐(字节, static_cast<std::size_t>(对齐));
}
void operator delete(void* 指针, std::align_val_t, const std::nothrow_t&) noexcept {
    迅捷搜::平台::内存::释放对齐(指针);
}
void operator delete[](void* 指针, std::align_val_t, const std::nothrow_t&) noexcept {
    迅捷搜::平台::内存::释放对齐(指针);
}

#endif  // _WIN32（全局 operator new/delete 替换）
