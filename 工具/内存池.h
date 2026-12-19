// 工具/内存池.h
// 原版 w_内存 的 内存块对象类 / 内存池对象类（多规格固定块池，最佳适配 + 超限直通大页），
// 供 父目录子链索引 的块槽等高频小块场景使用：分配/释放在池内复用，
// 不走通用堆（避免数组拆分过多导致的反复申请/释放与堆驻留）。
// 整块内存统一走 PAL 大页分配器（平台::内存::申请大块）；原 mimalloc 已剥离（D-325）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "../平台/平台.h"

namespace 迅捷搜::工具 {

// 原版 内存块对象类（w_内存）：单一尺寸固定块池。
// 一整块大页内存按块尺寸原样切槽（不对齐），占用位图 + 旋转分配索引；
// 释放按指针区间反查块号清位。非线程安全（调用方持锁，原版同口径）。
class 固定块池 {
public:
    explicit 固定块池(平台::大页分配器& 分配器) noexcept : m_分配器(&分配器) {}
    固定块池(const 固定块池&) = delete;
    固定块池& operator=(const 固定块池&) = delete;
    固定块池(固定块池&& 其他) noexcept;
    固定块池& operator=(固定块池&& 其他) noexcept;
    ~固定块池();

    // 一次整块申请（大页申请失败自动降级 4K，PAL 内处理）；大页粒度余量折算成额外块。
    bool 创建(std::size_t 块数量, std::size_t 块尺寸);
    void 销毁();

    void* 分配();          // 无空闲返回 nullptr（扩容由 多规格内存池 决定）
    bool 释放(void* 块);   // 块必须来自本池（地址区间反查）

    std::size_t 块尺寸() const noexcept { return m_块尺寸; }
    std::size_t 总块数() const noexcept { return m_块数量; }
    std::size_t 剩余数量() const noexcept { return m_剩余; }
    std::size_t 位图字节() const noexcept { return m_占用.capacity() * sizeof(std::uint64_t); }
    bool 是否包含(const void* 块) const noexcept;
    bool 完全空闲() const noexcept { return m_块数量 > 0 && m_剩余 == m_块数量; }

private:
    平台::大页分配器* m_分配器 = nullptr;
    std::uint8_t* m_首地址 = nullptr;
    std::size_t m_块尺寸 = 0;
    std::size_t m_块数量 = 0;
    std::size_t m_剩余 = 0;
    std::size_t m_分配索引 = 0;          // 旋转起点（原版 m_分配索引）
    std::vector<std::uint64_t> m_占用;   // 占用位图（原版 m_内存是否占用）
};

// 原版 内存池对象类（w_内存）：多规格固定块池管理器。
// 池按块尺寸升序排列；分配=最佳适配（块尺寸∈[申请,申请×2] 窗口内取最贴近者，
// 同尺寸取剩余最少者把池填满，便于收缩整体归还）；池满追加同尺寸池（每次调用至多扩一次）；
// 申请大小超过 m_最大块尺寸 → 直通大页分配器（原版 系统兜底），释放按传入大小归还。
// 非线程安全（调用方持锁，原版 子链槽池 m_线程安全=假 同口径）。
class 多规格内存池 {
public:
    explicit 多规格内存池(平台::大页分配器& 分配器) noexcept;

    多规格内存池(const 多规格内存池&) = delete;
    多规格内存池& operator=(const 多规格内存池&) = delete;

    // 原版 扩容事件（KuoRongShiJian）：申请失败时由持有者决定新池的块数量/块尺寸。
    // 返回 false = 不扩容（原版事件返回 0）；块尺寸会被钳制到 [申请大小, 申请大小×2]。
    // 未设置时沿用默认 256 块（测试/通用小池口径）。
    using 扩容策略 = std::function<bool(std::size_t 申请大小, std::size_t& 块数量,
                                          std::size_t& 块尺寸)>;
    void 设置扩容策略(扩容策略 策略) { m_扩容策略 = std::move(策略); }
    // 同尺寸池写满后再挂新池时，块数量上限（0=沿用既有池的整池块数，原版口径）。
    // 名字池在“加载完成/批量建库结束”后设小上限：同步新增几条名字时不再一次预占整池。
    void 设置同尺寸扩容上限(std::size_t 上限) noexcept { m_同尺寸扩容块数上限 = 上限; }
    // 超过该尺寸的申请走分配器直通（原版 m_最大分配内存 / 回调返回 0 的兜底分界）。
    void 设置最大块尺寸(std::size_t 最大) noexcept { m_最大块尺寸 = 最大; }

    void* 分配(std::size_t 大小);
    // 返回 true=池内回收或直通分配器已释放；false=不属于任何池（调用方自行 malloc/free 兜底）。
    bool 释放(void* 块, std::size_t 大小);
    // 清空所有块池（不保留块池；用于按直方图精确预分配前释放旧池）。
    void 重置();
    // 空闲收缩：摘除“一个块都没在用”的整池，返回释放字节数。
    // 只摘全空池，块指针仍被外部持有的池不会动；调用方须持写锁保证无并发分配。
    std::size_t 释放全空池();
    // 按“块尺寸 + 精确块数”预挂一个池；不走扩容回调，块数就是最终预分配量。
    bool 预分配(std::size_t 块尺寸, std::size_t 块数量);

    std::size_t 最大块尺寸() const noexcept { return m_最大块尺寸; }
    // 池内当前使用中的字节数（诊断用；不含超限直通部分）
    std::size_t 池内占用字节() const noexcept;
    // 池实际向系统申请的整块字节数（含空闲槽/尾块，原版 取内存占用大小 口径）
    std::size_t 池已申请字节() const noexcept;
    std::size_t 池数量() const noexcept { return m_池.size(); }
    // 池管理器自身与各块池位图等管理开销（不含块内存）
    std::size_t 池管理开销字节() const noexcept;

private:
    固定块池* 找池(std::size_t 申请大小);

    平台::大页分配器& m_分配器;
    std::vector<固定块池> m_池;          // 按块尺寸升序
    std::size_t m_最大块尺寸 = 2048;     // 原版 m_最大分配内存（快速失败门槛/直通分界）
    std::size_t m_同尺寸扩容块数上限 = 0;  // 0=整池复制；>0=同步期小步扩容上限
    扩容策略 m_扩容策略;
};

}  // namespace 迅捷搜::工具
