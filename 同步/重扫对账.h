// 同步/重扫对账.h
// D-411：监听实现自己丢了事件（Linux inotify IN_Q_OVERFLOW / macOS FSEvents
// MustScanSubDirs 等）之后的“按已登记根子树重新对账”。
//
// 边界（与决策日志 D-411 同口径）：
//   - 只处理调用方排队的**已登记监听根路径**，绝不回退扫 "/" 或整机；
//   - 磁盘遍历不持引擎写锁；应用变更按目录分段持锁，遍历期间可停止/暂停；
//   - 只在独立后台线程里递归；同步消费者仅投递根路径（零磁盘 I/O），
//     因此不存在“消费者线程调 ScanPath/AllStop 再 join 自己”的死锁链；
//   - 排除目录沿用引擎注入的同一判定；被排除的子树不入库、不递归，其库内旧行
//     按“磁盘上已不存在”在删除段清掉（与扫描把排除目录删出库同口径）。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::工具 {
class 读写锁;
}
namespace 迅捷搜::平台 {
class 目录遍历器;
}

namespace 迅捷搜::同步 {

class 同步更新器;

// 一次根子树对账的结果（诊断/测试用）。
struct 重扫统计 {
    std::size_t 新增 = 0;
    std::size_t 更新 = 0;
    std::size_t 删除 = 0;
    std::size_t 遍历目录 = 0;
    std::size_t 遍历文件 = 0;
    std::size_t 不可读目录 = 0;  // 打不开的目录：其库内子树按“已见”保留，不做删除判定
    std::size_t 失败 = 0;        // 添加/改库被拒（行满、父行失效等）
    bool 根缺失 = false;         // 磁盘上根目录已不存在（只清库内该根子树）
    bool 中止 = false;           // 收到 停止（或暂停期间被停止）
    bool 成功 = false;           // 完整走完并通过删除段（根缺失也算成功清理）
};

class 重扫对账器 {
public:
    struct 配置 {
        同步更新器* 更新器 = nullptr;          // 引擎侧独立的第二实例（不与消费线程共享批内缓存）
        迅捷搜::工具::读写锁* 引擎锁 = nullptr;  // 应用变更时按目录加写锁；空 = 单测不加锁
        const std::atomic<bool>* 停止 = nullptr;
        const std::atomic<bool>* 暂停 = nullptr;  // 同步暂停时重扫挂起等待，不丢请求
        const std::atomic<bool>* 同步上级目录大小 = nullptr;  // 目录大小级联口径

        // 排除目录快照：对账开始前取一次（引擎实现内部加读锁拷贝），
        // 遍历期间用同一份列表，避免每条路径加锁，也避免对账途中口径漂移。
        std::function<std::vector<std::string>()> 排除目录快照{};
        // 根是否仍登记在监听集合（RemovePathEx 后不再对账；引擎实现内部读同步监控盘）。
        // 空 = 不校验（单测）。
        std::function<bool(std::string_view)> 根仍登记{};
        // 根是否是卷挂载点（扫描时平台判定；空 = 一律按普通目录处理）。
        // 卷被拔出的“根不存在”不能当磁盘删除清子树，交给盘变化 17 显式清索引。
        std::function<bool(std::string_view)> 根是卷根{};
        // 后缀 → 文件类型（筛选配置）；空 = 未知类型 1。
        std::function<std::int32_t(std::string_view)> 取后缀类型{};

        // 结果联动（引擎注入；单测可空）。
        // 批量删除通知：一次重扫的删除段结束后调用一次（位图按 槽数 建，沿用现有批量删除口径）。
        std::function<void(const std::vector<std::int32_t>&, const std::uint64_t*, std::size_t)>
            批量删除通知{};
        std::function<void()> 结果变化回调{};  // 增/改/删任一发生即调一次（批量口径）
        std::function<void(std::int32_t)> 行别名刷新{};  // 新增行补别名（desktop.ini/.desktop/.app）
    };

    explicit 重扫对账器(配置 参数);
    ~重扫对账器();
    重扫对账器(const 重扫对账器&) = delete;
    重扫对账器& operator=(const 重扫对账器&) = delete;

    // 排队一次根子树重扫。按规范根路径去重：同一根连续多次溢出只保留一条；
    // 待办上限 = 已登记根数量，不无限堆积。
    void 请求(std::string_view 根路径);
    std::size_t 待办数() const;

    // 启动/停止后台线程。停止可在持引擎写锁的上下文调用：工作线程等锁按 100ms 超时
    // 轮询停止标志，不会与持锁调用方互等；停止会清空待办（监听根已不再登记）。
    void 启动();
    void 停止();
    bool 运行中() const;

    // 同步执行一次对账（测试/诊断，不启线程）。不要求后台线程；仍遵守 停止/暂停。
    // 注意：与后台线程不可并发调用（内部复用一份“已见”位图）。
    重扫统计 对账一次(std::string_view 根路径);

    std::size_t 完成次数() const { return m_完成次数.load(std::memory_order_relaxed); }
    重扫统计 最近统计() const;

private:
    void 线程主循环();
    bool 等待可继续();  // 停止=false；暂停=true 时挂起等待
    bool 取写锁(bool& 已持锁);  // 超时轮询，返回真=已持锁
    void 标记已见(std::int32_t ID);
    bool 已见(std::int32_t ID) const;
    // 对账开始前已在根子树内的行：删除段只清理这批行中本轮没见到的（扫描期间
    // 同步线程新建/移入的行不参与删除判定，避免枚举快照之后的新行被误删）。
    void 标记起始存在(std::int32_t ID);
    bool 起始存在(std::int32_t ID) const;
    // 枚举一个目录并应用变更（写锁按目录短段持有）。返回假 = 中止（不完整，禁止进删除段）。
    bool 对账目录(const std::string& 目录路径, std::int32_t 目录ID, 重扫统计& 统计,
                 std::vector<std::pair<std::string, std::int32_t>>& 子目录栈,
                 std::size_t& 已应用条数);
    // 对账目录 的枚举快照可能早于实时同步写入：待刷新项记录快照时看到的行/值基线，
    // 锁外重读磁盘当前值，再取写锁校验基线未被同步线程改过才写回（已被改过 = 实时值权威）。
    struct 待刷新项 {
        std::string 路径;
        std::int32_t ID = -1;
        std::int32_t 目录ID = -1;
        bool 是目录 = false;
        std::int64_t 创建时间 = 0;
        std::int64_t 修改时间 = 0;
        std::int64_t 访问时间 = 0;
        std::int32_t 存储属性 = 0;  // 压缩后的文件属性（与行内存储值同口径）
        std::int64_t 大小 = 0;
        // 本轮对账 添加() 出来的新行：若锁外核对时路径已不存在/类型已翻转且行仍未被
        // 同步线程改过，说明枚举快照已过期，回滚该行（防止留下旧名幽灵行或空壳目录）。
        bool 本轮新增 = false;
    };
    bool 刷新待刷新项(std::vector<待刷新项>& 待刷新, 重扫统计& 统计);
    // 删除段：枚举 根ID 子树，把“本轮遍历没见到”的行整批摘除。返回假 = 中止。
    bool 删除段(std::int32_t 根ID, 重扫统计& 统计);
    // 删除行后立即按 ID 位图通知结果集（必须在行 ID 可能被复用之前调用：与消费线程
    // “删除事件 → 立即批量移除”同口径，禁止攒到最后再通知，否则新行复用槽会被误删）。
    void 通知删除(const std::vector<std::int32_t>& 已删除ID);

    配置 m_配置;
    bool m_级联大小 = false;
    std::unique_ptr<迅捷搜::平台::目录遍历器> m_遍历器;
    std::vector<std::string> m_排除目录;  // 本轮排除目录快照（对账期间只读）

    mutable std::mutex m_待办锁;
    std::condition_variable m_待办条件;
    std::deque<std::string> m_待办队列;
    std::unordered_set<std::string> m_待办集合;

    std::thread m_线程;
    std::atomic<bool> m_线程停止{false};
    std::atomic<bool> m_运行{false};

    std::atomic<std::size_t> m_完成次数{0};
    mutable std::mutex m_统计锁;
    重扫统计 m_最近统计;

    std::vector<std::uint64_t> m_已见位图;  // 对账期间行 ID → 已见；对账开始/结束清空
    std::vector<std::uint64_t> m_起始存在位图;  // 对账开始前根子树已有行 ID 位图
};

}  // namespace 迅捷搜::同步
