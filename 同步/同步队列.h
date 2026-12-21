// 同步/同步队列.h
// 旧源：文件同步/同步队列
//   :5-122    文件队列成员 + API/USN 判重
//   :449-580  数量/删除指定盘/弹出/重试/清空
//   :582-770  压入普通监听事件（API）
//   :770-1034 压入USN硬链接/创建/重命名/删除/修改
//
// 语义要点（照旧源逐条）：
//   - 同一文件判定：API 四种路径关系；USN 文件编号+父目录编号+盘符+文件名长度+文件名内容 全等；
//   - 合并规则：
//       创建 + 历史[删除]        → 删旧、保留新创建
//       创建 + 历史[新建/修改]   → 丢弃新创建（已在队列里，无需重复）
//       删除 + 历史[新建/修改]   → 删旧、保留新删除
//       删除 + 历史[重命名]      → 不合并（重命名过程需要保留）
//       修改 + 历史[修改]        → 删旧、保留新修改
//       修改 + 历史[重命名]      → 旧事件标 合并了修改/查询属性，丢弃当前修改
//       修改 + 历史[新建/删除]   → 丢弃当前修改
//       重命名                   → 一定入队；若已有同编号且待查属性的历史，当前不再查属性
//       硬链接                   → 直接入队
//   - 弹出按时间窗口：USN 用记录变化时间、API 用压入时刻。
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "同步类型.h"

#include <functional>

namespace 迅捷搜::同步 {

struct USN记录;  // 定义见 USN记录.h

class 同步队列 {
public:
    // 旧源 压入对象指针：写压入时间后入队
    void 压入(同步事件 事件);

    // 旧源 压入普通监听事件（API 监听）。D-236：内置 API 队列背压——USN 路径已有
    // 批处理器.等待队列回落（软上限默认 3000，journal 可重放零丢失）；API 事件没有
    // journal 可回放，只能就地等待消费：队列 ≥ 软上限时让出/短睡等待，累计等待超过
    // m_API等待毫秒 仍 ≥ 硬上限则丢弃本事件并计数（安全阀：宁可丢一条变化，不能拖垮
    // 进程；消费线程活着时通常毫秒级回落，等待几乎不触发）。
    // 硬上限默认 20000 条（≈ 6~9MB 常驻），可用 xjs_SetValue 运行期调整。
    // 不等待背压 = 目录监听线程专用：暂停/扫描期间消费者不排水，监听线程若阻塞在队列
    // 背压里就无法重投 ReadDirectoryChangesW，Windows 在没有在飞 IRP 期间静默丢弃的
    // 变更不会给出溢出错误 → 永久缺行。此类调用方改为不阻塞（软上限~硬上限照常入队，
    // 满硬上限丢事件并返回假，由监听线程按溢出投递重扫对账）。
    // 任何丢弃都会经 通知丢弃 转成引擎的通用错误回调（见 设置丢弃通知）。
    bool 压入普通监听事件(文件变化类型 类型, bool 是否为目录, std::string_view 新路径,
                     std::string_view 旧路径, bool 不等待背压 = false,
                     bool* 因背压丢弃 = nullptr);

    // P1-1 旧源 :610-640 判重查库钩子（引擎注入；队列本身不持引擎，避免头文件成环）。
    // 读锁必须在队列互斥锁之前取、跨临界区持有、锁外释放；任一回调为空 = 不查库（按“库内无”退化）。
    void 设置数据库查询(std::function<bool()> 尝试取读锁,
                        std::function<bool(std::string_view)> 路径存在,
                        std::function<void()> 释放读锁);

    // 合并闸门（引擎注入）：返回真 = 库内状态与事件流不同步（消费暂停 / 正在遍历 / 加载中），
    // 压入普通监听事件 一律原样入队，不做任何依赖库内状态的合并。
    // 依据：链式改名合并、改名+删除改写旧路径、闪现抵消都以"库内 = 事件发生前"为前提；
    // 暂停期遍历线程仍在写库（可能已按事件发生后的状态建行），合并会把已生效的事件抵消掉，
    // 留下幽灵行 / 同一文件两行。消费线程按事件流顺序重放对任意库内状态都成立。
    void 设置合并闸门(std::function<bool()> 禁止合并);

    // 丢弃通知（引擎注入，构造期一次）：监听事件因队列满 / 内核缓冲溢出而不得不丢弃时触发，
    // 由引擎转成通用错误回调（XJS_EVENT_SYNC_ERROR）。目标键/文本仅在回调期间有效。
    // 触发线程 = 发生丢弃的线程（目录监听线程 / USN 读数线程）；回调内只允许短操作，
    // 禁止写库 / 等待引擎锁 / 扫盘（监听线程被拖住就不再重投 ReadDirectoryChangesW）。
    using 丢弃通知 = std::function<void(const std::string& 目标键, const std::string& 文本)>;
    void 设置丢弃通知(丢弃通知 通知);
    // 平台线程主动上报"不可避免的丢弃"（内核缓冲溢出 / USN 硬天花板）。
    // 内部按 1 秒节流并累计丢弃条数：风暴期每秒可能丢上千条，逐条进宿主回调会拖住监听线程。
    void 通知丢弃(const std::string& 目标键, const std::string& 文本);

    // 旧源 五类 USN 压入（内部含合并规则）。
    // 记录保持 const：同一记录对象可安全重复压入（合并判定按记录内容比对）；
    // 名字由 转同步事件 拷贝进事件，解析端已原地复用缓冲，不再有临时串分配。
    bool 压入USN硬链接(std::string_view 盘符, const USN记录& 记录, bool 实时 = false);
    bool 压入USN创建(std::string_view 盘符, const USN记录& 记录, bool 实时 = false);
    bool 压入USN重命名(std::string_view 盘符, const USN记录& 旧记录, const USN记录& 新记录,
                     bool 实时 = false);
    bool 压入USN删除(std::string_view 盘符, const USN记录& 记录, bool 实时 = false);
    bool 压入USN修改(std::string_view 盘符, const USN记录& 记录, bool 实时 = false);

    // D-411：平台层显式的“该已登记根路径的子树需要重新对账”。
    // 与行级事件链分开存放：重扫不是一条“修改”，绝不能走 压入普通监听事件 的合并规则。
    // 按根路径去重（去掉尾部多余分隔符；根 "/" 保留），同一根连续多次溢出只留一条，
    // 请求数量上限 = 已登记根数量，不会无限堆积。返回真 = 本次新建了请求。
    bool 压入重扫请求(std::string_view 根路径);
    std::size_t 待重扫数量() const;
    // 取走全部待重扫请求（保持入队顺序，追加到 输出）并清空待办。返回取走条数。
    std::size_t 取出待重扫(std::vector<std::string>& 输出);
    void 清空待重扫();

    // DOM-17 旧源 同步队列:582-770/770-1034：六类压入入口的第一行都是
    // 「如果 (m_文件搜索.读 ().退出) 返回 (假)」——引擎置退出标志后拒收新事件，
    // 避免停止/清空之后仍有在飞监视线程把事件塞回队列。压入重试 不检查（回队路径）。
    void 置退出标志(bool 退出) noexcept { m_退出标志.store(退出, std::memory_order_release); }

    // 旧源 压入重试：写锁升级失败时回队头，不刷新压入时间
    void 压入重试(同步事件 事件);

    // 旧源 弹出队列：队首事件距压入时刻不足 最小毫秒 则不出队
    std::optional<同步事件> 弹出(std::int64_t 最小毫秒);

    // 旧源 删除指定盘队列：盘符文本可为 "D" / "D:" / "D:\"
    std::size_t 删除指定盘(std::string_view 盘符文本);

    void 清空();
    std::size_t 数量() const;
    // 粗算常驻内存（只读诊断用，D-238 内存明细）：事件节点 + 各路径/名串容量 + 同文件索引。
    // 队列风暴期可达数十 MB，必须计入明细，否则与进程实际占用对不上。
    std::size_t 内存占用字节() const;

    // D-227④：阻塞等事件。压入即唤醒（实时性不受影响），超时返回 false。
    // 消费线程用它替代"每 1ms 醒一次查队列"的空转轮询——原版空闲近乎 0 CPU 正是因为没有这种轮询。
    bool 等待有事件(std::int64_t 毫秒);
    void 唤醒();
    // D-455：队首距「可出队」还差多少毫秒（-1=队列空；0=已可出队）。
    // 队首在去抖窗口内时，消费线程按这个剩余精确睡到窗口结束，而不是 2ms 短睡
    // （Windows 默认定时器 15.6ms，2ms 实际被量化成 ~30ms，实测空转 34 次/秒）。
    std::int64_t 队首剩余窗口毫秒(std::int64_t 最小毫秒) const;
    // D-455：睡到毫秒数满或任一压入/唤醒（不看队列是否非空），配合窗口剩余使用。
    void 等待变化(std::int64_t 毫秒);

    // 判重（旧源两个方法）：压入侧合并用，单测也直接验证
    static bool API是否同一文件(const 同步事件& 甲, const 同步事件& 乙);
    static bool USN是否同一文件(const 同步事件& 甲, const 同步事件& 乙);
    static bool 同一事件(const 同步事件& 甲, const 同步事件& 乙);

    // D-236：API 队列背压参数（测试可缩；生产默认 硬上限 20000 条 ≈ 6~9MB 常驻）。
    //   硬上限 = 丢弃阈值：监听线程不等待，队列达到即丢本条并触发溢出重扫对账；
    //   软上限 = 等待路径的回落阈值（= 硬上限/4；生产没有等待调用方，仅测试/工具用）；
    //   等待毫秒 = 等待路径超时（超时后仍 ≥ 硬上限才丢弃）。
    void 设置API队列上限(std::size_t 软上限, std::size_t 等待毫秒) {
        m_API队列软上限.store(软上限, std::memory_order_relaxed);
        m_API队列硬上限.store(软上限 * 4, std::memory_order_relaxed);
        m_API等待毫秒.store(等待毫秒, std::memory_order_relaxed);
    }
    // 运行期单独调硬上限（xjs_SetValue 走这里）：软上限自动 = 硬上限/4（至少 1）。
    void 设置API队列硬上限(std::size_t 硬上限) {
        m_API队列硬上限.store(硬上限, std::memory_order_relaxed);
        m_API队列软上限.store(硬上限 / 4 == 0 ? 1 : 硬上限 / 4, std::memory_order_relaxed);
    }
    void 设置API等待毫秒(std::size_t 毫秒) noexcept {
        m_API等待毫秒.store(毫秒, std::memory_order_relaxed);
    }
    std::size_t 取API队列硬上限() const noexcept {
        return m_API队列硬上限.load(std::memory_order_relaxed);
    }
    std::size_t 取API队列软上限() const noexcept {
        return m_API队列软上限.load(std::memory_order_relaxed);
    }
    std::size_t 取API等待毫秒() const noexcept {
        return m_API等待毫秒.load(std::memory_order_relaxed);
    }
    // USN 队列背压软上限（读线程等待消费阈值；硬天花板 = 软上限×16）。0 = 关闭背压。
    void 设置USN队列软上限(std::size_t 上限) noexcept {
        m_USN队列软上限.store(上限, std::memory_order_relaxed);
    }
    std::size_t 取USN队列软上限() const noexcept {
        return m_USN队列软上限.load(std::memory_order_relaxed);
    }
    // 目录监听内核缓冲字节（ReadDirectoryChangesW 缓冲）：0 = 平台默认
    // （本地固定盘 1MB / 网络盘与可移动盘 64KB）。缓冲在监听线程启动时分配一次，
    // 运行期改值对已在跑的监听线程无效，下次启动该监听线程才生效。
    void 设置监听缓冲字节(std::size_t 字节) noexcept {
        m_监听缓冲字节.store(字节, std::memory_order_relaxed);
    }
    std::size_t 取监听缓冲字节() const noexcept {
        return m_监听缓冲字节.load(std::memory_order_relaxed);
    }
    std::uint64_t 取API超额丢弃() const {
        return m_API超额丢弃.load(std::memory_order_relaxed);
    }
    // 退出标志已置位：压入入口统一拒收（监听线程据此区分“停止拒收”与“背压丢弃”）。
    // 说明：监听线程现在通过 因背压丢弃 输出参数判定丢弃；保留此只读查询仅供诊断。
    bool 正在退出() const noexcept {
        return m_退出标志.load(std::memory_order_acquire);
    }

private:
    // 队列内的一个事件位置：属于哪条链 + 该链上的迭代器。
    // std::list 迭代器在其它节点增删时保持有效，可安全长期持有。
    struct 队列位置 {
        bool 实时 = false;
        std::list<同步事件>::iterator 迭代;
    };

    // USN 同文件索引键：**数值键**（盘符首字符 + 文件编号 + 父目录编号 + 名字哈希）。
    // 旧实现用拼接字符串当键：压入构造一次、map 节点存一份、弹出再重建一次——每条事件
    // 三串堆分配。数值键零分配；64 位名哈希只负责选桶，**同桶不同名由使用方按
    // USN是否同一文件 回比真值兜底**（桶内位置都持有事件迭代器，可安全比较）。
    struct USN索引键 {
        std::int64_t 文件编号 = 0;
        std::int64_t 父目录编号 = 0;
        std::uint64_t 名哈希 = 0;
        char 盘符 = '\0';
        bool operator==(const USN索引键&) const = default;
    };
    struct USN索引键哈希 {
        std::size_t operator()(const USN索引键& 键) const noexcept {
            std::uint64_t 哈希 = 键.名哈希;
            哈希 ^= static_cast<std::uint64_t>(键.文件编号) * 0x9E3779B97F4A7C15ull;
            哈希 ^= static_cast<std::uint64_t>(键.父目录编号) * 0xC2B2AE3D27D4EB4Full;
            哈希 ^= static_cast<std::uint64_t>(static_cast<unsigned char>(键.盘符)) << 56;
            哈希 ^= 哈希 >> 33;
            哈希 *= 0xff51afd7ed558ccdull;
            哈希 ^= 哈希 >> 33;
            return static_cast<std::size_t>(哈希);
        }
    };
    // 同文件位置表：绝大多数键只有 1 个位置（重命名链/硬链接才会 2+）。
    // 1 内联槽 + 溢出数组：旧 vector 每键一个堆块（24B 头 + 块），积压 13 万时是 13 万次
    // 多余分配。内联版单位置键零堆分配，代价只有值里的 24B 溢出 vector 对象。
    struct 位置表 {
        队列位置 首项{};
        bool 有首项 = false;
        std::vector<队列位置> 其余;  // 仅在 ≥2 个位置时使用（首项恒为第 0 项）

        std::size_t 数量() const noexcept { return (有首项 ? 1u : 0u) + 其余.size(); }
        队列位置& 取(std::size_t 序) {
            return 序 == 0 ? 首项 : 其余[序 - 1];
        }
        void 添加(队列位置 项) {
            if (!有首项) {
                首项 = 项;
                有首项 = true;
            } else {
                其余.push_back(项);
            }
        }
        // 按序删除（顺序保持，与旧 vector::erase 同口径）
        void 按索引删除(std::size_t 序) {
            if (序 == 0) {
                if (!其余.empty()) {
                    首项 = 其余.front();
                    其余.erase(其余.begin());
                } else {
                    有首项 = false;
                }
            } else {
                其余.erase(其余.begin() + static_cast<std::ptrdiff_t>(序 - 1));
            }
        }
    };

    // 锁内入队（调用方已持锁）。已有键 = 压入侧判重时已经算好的 USN 键，避免再算一次。
    void 入队(同步事件 事件, const USN索引键* 已有键 = nullptr);
    std::list<同步事件>& 链(bool 实时);
    static USN索引键 USN键(const 同步事件& 事件);
    // 登记/注销同文件索引（仅 USN 事件；API 判重是路径关系，仍走线性扫描且事件量极低）
    void 登记位置(bool 实时, std::list<同步事件>::iterator 迭代, const USN索引键* 已有键 = nullptr);
    void 注销位置(bool 实时, std::list<同步事件>::iterator 迭代);
    // 合并规则用：按索引取某 USN 键的现有位置；返回 nullptr 表示无同文件历史
    位置表* 取位置(const USN索引键& 键);
    // D-236：API 背压等待（无锁自旋/短睡）。返回假 = 硬上限安全阀触发，本事件应丢弃。
    // 目标路径仅用于丢弃时的通知（错误回调的目标键）。
    bool 等待API背压(std::string_view 目标路径);

    // 运行期可调（xjs_SetValue）：监听线程读、宿主线程写 → 原子，避免数据竞争。
    std::atomic<std::size_t> m_API队列软上限{5000};   // = 硬上限/4，仅等待路径回落阈值
    std::atomic<std::size_t> m_API队列硬上限{20000};  // 丢弃阈值（默认 20000 条）
    std::atomic<std::size_t> m_API等待毫秒{3000};
    std::atomic<std::size_t> m_USN队列软上限{3000};   // USN 读线程背压阈值；硬天花板 = ×16
    std::atomic<std::size_t> m_监听缓冲字节{0};       // 0 = 平台默认（见 设置监听缓冲字节）
    std::atomic<std::uint64_t> m_API超额丢弃{0};  // 安全阀丢弃计数（诊断）
    std::function<bool()> m_尝试取读锁;
    std::function<bool(std::string_view)> m_路径存在;
    std::function<void()> m_释放读锁;
    std::function<bool()> m_禁止合并;  // 见 设置合并闸门
    丢弃通知 m_丢弃通知;               // 见 设置丢弃通知（构造期注入后只读）
    // 通知节流状态：独立锁，不与 m_锁 嵌套（丢弃路径在取队列锁之前就返回）。
    std::mutex m_通知锁;
    std::chrono::steady_clock::time_point m_上次丢弃通知{};
    std::uint64_t m_待报丢弃 = 0;

    mutable std::mutex m_锁;
    std::condition_variable m_条件;  // 压入/清空时唤醒消费线程（D-227④）
    // DOM-17：退出标志（旧源 m_文件搜索.读().退出）；置位后六类压入入口一律拒收
    std::atomic<bool> m_退出标志{false};
    // 两条 FIFO：实时/API 链优先弹出，补录链其次。
    // 旧实现单 deque + 线性扫描找实时事件 + 中间 erase，13 万积压时退化为 O(N²)
    // （每次压入/弹出都扫全队列），实测消费速率趋近 0、pending 只涨不降。
    std::list<同步事件> m_补录队列;
    std::list<同步事件> m_实时队列;
    // USN 同文件索引：数值键 → 位置表（通常 1 项，内联零分配）。
    // 键只含 64 位名哈希，碰撞由各合并循环用 USN是否同一文件 回比兜底。
    std::unordered_map<USN索引键, 位置表, USN索引键哈希> m_位置索引;
    // D-411 待重扫根路径：FIFO 顺序 + 集合去重（根数量 ≤ 已登记监听路径数，天然有界）。
    std::vector<std::string> m_待重扫;
    std::unordered_set<std::string> m_待重扫集合;
    std::uint64_t m_压入序号 = 0;  // 旧源 m_编号递增（调试/统计用）
};

}  // namespace 迅捷搜::同步
