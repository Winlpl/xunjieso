// 结果/搜索结果集.h
// 旧源：src/搜索结果 的 `文件搜索结果` 收官第 1 步所需切片——
//   :2397-2605 事件方法（即将搜索/过程/完成/失败/增量/片段，含返回值透传与交换进结果集）
//   :2720-2766 追加部分结果（指纹复查 + 增量事件）
//   :1030-1033 SQL 错误信息/位置/长度（UI 高亮出错部分）
//   :199-470 查询顺序（等待查询ID + 排序字段/方式 + 是否匹配默认查询）
// 事件指针仅在回调期间有效，宿主必须立即深拷贝（xunjieso.h 事件注释同款警示）。
// 结果对象的完整 API 面（26 排序读回/图标/选中集等）归 8-B result 组（88 个导出）。
#pragma once

#include "../SQL/SQL输出.h"
#include "../查询/搜索参数.h"  // 搜索设置 / 搜索类型
#include "../查询/文件名搜索.h"  // 类型筛选 / 搜索任务控制
#include "../Lua/Lua用户函数.h"
#include "../工具/原子共享指针.h"
#include "Lua统计列.h"
#include "用户输入.h"
#include "运行时评分排序器.h"
#include "../筛选器/文件筛选器.h"
#include "../算法/位图.h"  // D-226：选中集改位图（1 bit/ID，替代 unordered_set）

#include <atomic>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::平台 {
class 任务组;
}

namespace 迅捷搜::查询 {
class 单文件评估器;
}

namespace 迅捷搜::结果 {

// 结果级回调登记槽（旧源 API:4483 置回调事件 / src/搜索结果:2641-2703）
// 按 xjs_result_event_type 下标存；这是不可变快照里的一个元素，不单独共享。
struct 结果回调槽 {
    const void* 函数 = nullptr;
    const void* 用户数据 = nullptr;
};

// B3：事件回调表的**不可变快照**。
// 原实现是「xjs_result 的 32 槽裸数组」+「本类的 8 个 std::function 槽」两张表，
// 写侧（xjs_result_SetCallback）无锁直写、读侧（搜索线程/TBB 工作线程/图标线程）无锁直读：
//   · 读侧分两次 load（函数、用户数据）→ 可能拿到不同次写入拼出来的配对；
//   · 并发读写 std::function 是 UB（内部堆 target 被写侧释放后读侧仍在调用）→ UAF。
// 现在写侧构造一份新的完整快照后原子发布，读侧一次原子 load 拿到
// std::shared_ptr<const 事件回调快照>，之后所有字段都是这份快照里的一致数据，
// 回调在锁外调用（不在写侧锁内调用宿主代码，无死锁）。
// 快照不可变：读侧零锁、零互斥、零分配（除 shared_ptr 引用计数）。
struct 事件回调快照 {
    // 32 槽裸函数指针表（等待/图标询问/图标绘制等由对应线程直读的事件）。
    std::array<结果回调槽, 32> 裸槽{};
    // 10 个已接线的 std::function 槽（参数表照旧源事件方法；返回值语义透传）。
    // 包装 lambda 在**写侧**构造时就把（函数, 用户数据）按值捕获进去，
    // 因此读侧调用它时不再访问任何共享表 —— 撕裂配对在结构上不可能发生。
    std::function<std::int32_t(std::int32_t 指纹, std::string_view 搜索词)> 即将搜索回调;
    std::function<std::int32_t(std::int32_t 指纹, std::string_view 搜索词, std::size_t 当前索引,
                               std::int32_t ID)>
        搜索过程回调;
    std::function<void(std::int32_t 指纹, std::string_view 搜索词, bool 被丢弃)> 完成回调;
    std::function<void(std::int32_t 指纹, std::string_view 错误JSON)> 失败回调;
    std::function<void(std::int32_t 指纹, std::int32_t 新增数量, std::int32_t 累计数量,
                       std::int32_t 已扫描数, std::int32_t 候选总数)>
        增量回调;
    std::function<void(std::int32_t 指纹, std::int32_t ID, const char* 片段, std::size_t 片段长度,
                       std::size_t 关键词偏移, std::size_t 关键词长度, std::int32_t 行号)>
        片段回调;
    std::function<void(std::int32_t 指纹, std::int32_t 已扫描数, std::int32_t 候选总数,
                       std::int32_t 标记)>
        进度回调;
    std::function<std::int32_t(bool 是否重置表项)> 变化回调;
    std::function<std::int32_t(std::int32_t 指纹, std::int32_t ID, std::string_view 文件路径,
                               std::int64_t 文件大小)>
        即将读取文件内容回调;
    std::function<void(std::int32_t 指纹, std::int32_t ID, std::string_view 文件路径, int 状态,
                       std::int64_t 正文字节数, std::int64_t 耗时毫秒)>
        读取文件内容后回调;
};

class 搜索结果集 {
public:
    搜索结果集() = default;
    搜索结果集(const 搜索结果集 &) = delete;
    搜索结果集 &operator=(const 搜索结果集 &) = delete;

    // ── 事件回调快照的读侧入口（B3）──
    // 一次原子 load 拿到不可变快照；之后的字段读取与回调调用都在锁外。
    // 永远非空（构造时即装入全空快照），读侧不必判空指针。
    std::shared_ptr<const 事件回调快照> 取回调快照() const noexcept {
        return m_回调快照.load(std::memory_order_acquire);
    }
    // 存在性快速路径：一次原子 load、零锁零分配。宿主通常不注册这些事件，
    // 搜索热路径（每命中一行调一次 事件_搜索过程）绝大多数走这条。
    // 掩码在快照**之后**发布（写侧顺序），读侧看到「有」时快照必然已是新值。
    static constexpr std::uint32_t 掩码_即将搜索 = 1u << 0;
    static constexpr std::uint32_t 掩码_搜索过程 = 1u << 1;
    static constexpr std::uint32_t 掩码_完成 = 1u << 2;
    static constexpr std::uint32_t 掩码_失败 = 1u << 3;
    static constexpr std::uint32_t 掩码_增量 = 1u << 4;
    static constexpr std::uint32_t 掩码_片段 = 1u << 5;
    static constexpr std::uint32_t 掩码_进度 = 1u << 6;
    static constexpr std::uint32_t 掩码_变化 = 1u << 7;
    static constexpr std::uint32_t 掩码_读取前 = 1u << 8;
    static constexpr std::uint32_t 掩码_读取后 = 1u << 9;
    bool 有回调(std::uint32_t 掩码) const noexcept {
        return (m_回调掩码.load(std::memory_order_acquire) & 掩码) != 0;
    }
    bool 有进度回调() const noexcept { return 有回调(掩码_进度); }
    bool 有片段回调() const noexcept { return 有回调(掩码_片段); }
    bool 有即将读取文件内容回调() const noexcept { return 有回调(掩码_读取前); }
    bool 有读取文件内容后回调() const noexcept { return 有回调(掩码_读取后); }

    // ── 事件回调快照的写侧唯一入口（B3）──
    // 复制当前快照 → 由 修改器 按值改写 → 原子发布新快照 → 重算掩码。
    // 写侧自持 m_回调写锁（SetCallback 是宿主低频配置操作）；读侧永不碰这把锁。
    template <typename 修改器>
    void 更新回调快照(修改器 &&修改) {
        std::lock_guard<std::mutex> 锁(m_回调写锁);
        auto 新快照 = std::make_shared<事件回调快照>(
            *m_回调快照.load(std::memory_order_acquire));
        修改(*新快照);
        // 掩码在快照之后发布：读侧「先读掩码、再读快照」，看到「有」即必见新快照。
        std::uint32_t 掩码 = 0;
        if (新快照->即将搜索回调) 掩码 |= 掩码_即将搜索;
        if (新快照->搜索过程回调) 掩码 |= 掩码_搜索过程;
        if (新快照->完成回调) 掩码 |= 掩码_完成;
        if (新快照->失败回调) 掩码 |= 掩码_失败;
        if (新快照->增量回调) 掩码 |= 掩码_增量;
        if (新快照->片段回调) 掩码 |= 掩码_片段;
        if (新快照->进度回调) 掩码 |= 掩码_进度;
        if (新快照->变化回调) 掩码 |= 掩码_变化;
        if (新快照->即将读取文件内容回调) 掩码 |= 掩码_读取前;
        if (新快照->读取文件内容后回调) 掩码 |= 掩码_读取后;
        m_回调快照.store(std::shared_ptr<const 事件回调快照>(std::move(新快照)),
                         std::memory_order_release);
        m_回调掩码.store(掩码, std::memory_order_release);
    }

    // 执行进度：只报进度，不追加结果；标记位与公开头 XJS_RESULT_PROGRESS_* 同值
    // （内部不 include xunjieso.h，故在这里落一份常量，避免 SQL 热路径出现魔法数字 1）
    static constexpr std::int32_t 进度标记_读取文件内容 = 1;

    // 旧源 推送内容片段 的预算：片段总长上限（字节），默认 1024；宿主可经 result 组导出调整
    void 置内容片段上限(std::int32_t 字节) noexcept { m_内容片段上限.store(字节, std::memory_order_relaxed); }
    std::int32_t 取内容片段上限() const noexcept { return m_内容片段上限.load(std::memory_order_relaxed); }

    // ── 事件方法（旧源 :2397-2605）──
    std::int32_t 事件_触发即将搜索(std::int32_t 搜索指纹);
    std::int32_t 事件_搜索过程(std::int32_t 搜索指纹, std::string_view 搜索词,
                               std::size_t 当前索引, std::int32_t ID);
    std::int32_t 事件_即将读取文件内容(std::int32_t 搜索指纹, std::int32_t ID,
                                   std::string_view 文件路径, std::int64_t 文件大小) const;
    void 事件_读取文件内容后(std::int32_t 搜索指纹, std::int32_t ID, std::string_view 文件路径,
                           int 状态, std::int64_t 正文字节数, std::int64_t 耗时毫秒) const;
    // ID数组 交换进结果集（非直读默认态）；捕获SQL输出 空对象 → 复位聚合标志并清 SQL 读回区
    void 事件_搜索完成(std::vector<std::int32_t> &ID数组, std::int32_t 搜索指纹,
                       SQL::SQL输出列表 &捕获SQL输出);
    void 事件_搜索失败(std::int32_t 搜索指纹, std::string_view 错误JSON);
    void 事件_结果增量更新(std::int32_t 搜索指纹, std::int32_t 新增数量, std::int32_t 累计数量,
                           std::int32_t 已扫描数, std::int32_t 候选总数);
    void 事件_执行进度(std::int32_t 搜索指纹, std::int32_t 已扫描数, std::int32_t 候选总数,
                       std::int32_t 标记);
    void 事件_内容片段(std::int32_t 搜索指纹, std::int32_t ID, const char *片段,
                       std::size_t 片段长度, std::size_t 关键词偏移, std::size_t 关键词长度,
                       std::int32_t 行号);
    // 旧源 搜索结果:2626-2640：结果集增删后通知宿主；无效对象/无回调返回 0。
    std::int32_t 事件_文件发生变化(bool 是否重置表项 = true);
    // 旧源 搜索结果:2774-...：同步线程单文件变化入口。
    // 先由同步生产者在改库前调用 准备文件变化（重命名/修改需要旧键时），改库后调用 完成文件变化；
    // 新建则直接调用 完成文件变化。两者都只在结果对象内改数组，不触发宿主回调。
    // 兼容旧入口：删除变化类型=2 直接移除并挂待定事件；其它类型按“改库后直接评估”处理。
    void 尝试触发_文件发生变化(std::int32_t ID, int 变化类型, bool 重命名前是否在结果中 = false);
    // Q-022 单文件增量复评估器：查询线程在搜索完成后注入，结果对象不反向依赖引擎/搜索实现。
    void 置单文件评估器(std::shared_ptr<查询::单文件评估器> 评估器);
    void 清除单文件评估器();
    struct 文件变化前状态 {
        bool 改前在结果 = false;  // 改库前该 ID 是否在结果数组中
        bool 已移除 = false;      // 是否已从结果数组（及 SQL 输出行）移除
        bool 需要后置 = false;    // 改库后是否必须再评估（重命名/修改可能换键或换命中）
    };
    // 改库前预移除（写锁内、无宿主回调）；按结果当前排序/类型决定是否需要后置。
    文件变化前状态 准备文件变化(std::int32_t ID, int 变化类型);
    // 改库后单文件复评估并增删；返回是否改变了可见结果/需要重绘（调用方据 待变化通知 合并触发）。
    bool 完成文件变化(std::int32_t ID, int 变化类型);
    // 旧源 搜索结果:4463-4530 新增搜索结果：有序结果按当前排序键二分插入，直读默认只清选中位；
    // 乱序结果返回假（SQL/多重由 追加搜索结果 走末尾追加）。
    bool 新增搜索结果(std::int32_t ID);
    // 旧源 同步多重/SQL 端点：乱序结果追加到末尾，保持 m_数组 与 SQL 输出行一致。
    bool 追加搜索结果(std::int32_t ID);
    // 旧源 文件同步更新:1577-1596 两段口径：**写锁内只移除行**（批量、无宿主回调，
    // 原版 删除_结果移除 阶段），宿主变化回调推迟到锁释放后经 触发待定变化事件() 统一触发。
    // 行移除对齐原版 删除ID数组EX：位图 O(1) 成员判断 + 单遍原地压实 + SQL 批量删除索引成员
    // （不做哈希集+整表重建+全列重建——那是 20ms/删除事件的来源）；直读默认态只清选中位。
    // 把 ~25ms 的宿主回调留在写锁内会让 GUI 的优先读者整场进不来（实机 852 次删除 ≈ 21 秒）。
    // 返回实际移除的行数。
    std::size_t 批量移除文件ID(const std::vector<std::int32_t> &ID数组,
                               const std::uint64_t *ID位图, std::size_t 位图字节数);
    // 有待定变化事件时触发一次宿主变化回调（原版 文件变化事件，锁外/读锁内调用）。
    // 返回是否触发。
    bool 触发待定变化事件();

    // ── 增量提交（旧源 :2720 追加部分结果）──
    // 假 = 未提交（直读默认态 / 指纹已换代）。调用方必须按扫描升序逐段提交：
    // 已追加内容恒为最终结果的前缀，[搜索完成]整体换入时已显示的行不会移位。
    bool 追加部分结果(const std::vector<std::int32_t> &ID数组, std::int32_t 搜索指纹,
                      std::int32_t 已扫描数, std::int32_t 候选总数);

    // 旧源 :2626? 是否需要停止搜索（指纹换代或已完成 → 停）
    bool 是否需要停止搜索(std::int32_t 搜索指纹) const {
        return m_用户输入.是否搜索完成(搜索指纹);
    }

    // ── 结果数组与清空 ──
    // 旧源 xjs_result_Clear：清空结果数组/SQL 读回区/错误区间/聚合位/乱序位/直读视图/选中位/Lua 统计列；
    // 查询顺序（排序字段/方向）不清，由排序接口自己重建。释放内存=真时收缩数组容量。
    // SQL 输出整表容量不参与下一轮复用，无论真假都在这里归还（见 cpp 注释）。
    bool 清空搜索结果(bool 释放内存 = false);
    // 旧源 搜索结果:3805-3826「物化结果数组」：直读默认时把库默认查询序复制为私有
    // m_数组（不改变集合/顺序）并复位直读标记；非直读原样保留。返回真=已物化。
    // -4 Lua 执行的 即将搜索 走这里（脚本 res.* 据此读上一轮结果），不进 清空搜索结果。
    bool 物化结果数组();
    // 旧源 搜索结果:3788-3802「结果直读默认」属性写：
    // 置真=进入零拷贝视图，先在 m_互斥锁 内把私有 m_数组 收缩到 0 容量（真正释放上一轮结果内存），
    // 再置标记；置假=只复位标记。空词+筛选全部+排序匹配库默认时由 搜索函数 调用。
    void 置结果直读默认(bool 值);
    std::vector<std::int32_t> 取ID数组() const;  // 锁内拷贝（测试/展示用；热路径用交换）
    // 旧源 搜索结果:1250-1298 / :1373-1425：
    // 删除搜索ID：按文件 ID 语义移除（不是下标），同步 SQL 列式行与选中位；聚合结果不动（m_数组 是分组键）。
    std::size_t 删除搜索ID(const std::int32_t* ID数组, std::size_t 成员数);
    // 重置搜索ID：清空 SQL 读回/错误/选中，改为传入 ID 列表（去重、非法负值丢弃），并置乱序标记。
    std::size_t 重置搜索ID(const std::int32_t* ID数组, std::size_t 成员数);
    std::size_t 取结果数量() const;
    // Q-022 回归：SQL 列式输出必须与 m_数组 行对齐；字段值数组为空时返回 0。
    std::size_t SQL输出行数() const;
    // D-314：当前物化数组是否为空（不含“直读默认序”的虚拟视图）。
    // SetSortField 用它区分“真的没有可见行”与“直读默认序但未物化”，避免空结果也重建整库候选。
    bool 当前结果数组为空() const;
    // 诊断/回归用：当前私有 m_数组 容量；直读默认置真后必须为 0（原版收缩释放大页）。
    std::size_t 当前结果数组容量() const;

    // 8-B result 数组读回（旧源 :4659-4875 / :5885-5917）：全部锁内直读，不整表拷贝。
    // 直读默认（结果直读默认=真）时经下方回调读库默认查询序（零拷贝，原版 rg_QuChaXunIDShuZu 口径）。
    std::int32_t 取文件ID(int 索引) const;              // 越界 -1
    std::int32_t 取文件ID索引(std::int32_t ID) const;   // 未找到 -1（本层按当前数组线性查）
    int 复制全部ID(int* 缓冲, int 容量) const;          // min(容量, 结果数)
    int 复制范围ID(int 起始索引, int* 缓冲, int 容量) const;

    // ── 直读默认视图回调（旧源 rg_JieGuoZhiDouMoRen：空词+匹配默认序+全类型选中 → 结果
    //    零拷贝直读库默认查询序，删行零成本；原版 vpkg_文件搜索.cpp:1400 同条件置位）──
    // 引擎注入；各回调内部自行持引擎读锁（可重入安全，与提交默认序的写锁互斥）。
    std::function<std::size_t()> 直读默认数量;                      // 库默认查询序成员数
    std::function<std::int32_t(std::size_t)> 直读默认取ID;          // 按下标取 ID（越界 -1）
    std::function<std::int32_t(std::int32_t)> 直读默认ID索引;       // ID→下标线性扫（-1）
    std::function<std::size_t(std::int32_t *, std::size_t)> 直读默认复制ID;  // 复制 min(容量,成员数)
    // D-232：范围批量复制（单次读锁 memcpy N 个下标；旧 复制范围ID 逐下标回调 = 2000 次锁操作/千行）
    std::function<std::size_t(std::size_t, std::int32_t *, std::size_t)> 直读默认复制范围ID;
    // F-4：数据库有效性钩子（引擎注入；重置搜索ID 按旧源 :1404-1414 过滤）——
    // 槽数界定位图容量 + 数据库_ID是否有效 丢垃圾 ID（越界/已释放行不入结果数组，
    // 位图不再按宿主传入的最大 ID 分配）。空回调 = 未注入（测试环境）退回旧行为。
    std::function<std::size_t()> 数据库槽数;
    std::function<bool(std::int32_t)> 数据库行有效;

    // 8-B result 排序回显（旧源 :5453-5493 / :5845-5882）
    std::string 取排序字段名() const;  // Lua 列排序时回显列名，否则回显当前字段名
    // 旧源 API:5393-5451：只认内建 26 字段；非法名返回 false 且不改排序状态。
    // 未知字段的重定向（→文件名）在 API 层 xjs_result_SetSortField 做，本类保持严格判定。
    bool 置排序字段(std::string_view 名称, bool 从小到大);
    // 宿主从未显式设置排序（新结果对象 / 重建索引后常见）：空查询前对齐库默认序，
    // 让“是否匹配默认查询”成立、零拷贝直读默认序；刻意不置 m_排序显式设置。
    void 对齐默认排序(std::int32_t 字段, bool 从小到大);
    bool 已显式设置排序() const { return m_排序显式设置; }
    // SetSortField 同字段同方向检测（用户指正：原版语义重复设置应无视，避免无意义的
    // 整库候选重建——非默认字段的 构建排序候选 要拼数百万条完整路径，宿主启动恢复排序
    // 每次都走一遍就是启动卡顿）。名称非内建字段返回假（调用方继续走拒绝路径）。
    bool 排序状态相同(std::string_view 名称, bool 从小到大) const;
    // 旧源 搜索结果:2347-2379 / :2381-2395：筛选标题 JSON 数组（兼容单个分类名）→ 选中类型位图。
    bool 置筛选标题(std::string_view 选中标题);
    std::string 取筛选标题() const;
    bool 取排序方向() const;           // 真=升序；Lua 列排序时取列方向

    // ── SQL 读回区（旧源 :1030-1033 + :1015-1017）──
    bool SQL_设置错误信息(std::string_view 错误信息);
    bool SQL_设置错误位置(std::int32_t 错误位置, std::int32_t 错误长度);
    // 原子设置整套 SQL 错误（信息 + 位置/长度），避免分两次调用期间被并发读到半套值。
    bool SQL_设置错误(std::string_view 错误信息, std::int32_t 错误位置, std::int32_t 错误长度);
    // 新一轮搜索开始时复位上一轮的 SQL 错误区间（完成事件不再清，避免执行期错误被吞）。
    void SQL_复位错误();
    std::string SQL_取错误信息() const;
    std::int32_t SQL_取错误位置() const;
    std::int32_t SQL_取错误长度() const;
    void SQL_设置是否聚合查询(bool 值) { m_SQL是否聚合查询 = 值; }
    bool SQL_取是否聚合查询() const { return m_SQL是否聚合查询; }
    // 宿主分组视图：只要每组一行字段值，避免把每个成员展开进列式 SQL 输出（5M 成员 × 多列会吃数百 MB）。
    // 这是查询期开关，必须在发起下一次搜索前置好；默认假，不影响原有 SQL/Lua/插件语义。
    void SQL_设置紧凑聚合输出(bool 值) { m_SQL紧凑聚合输出.store(值, std::memory_order_relaxed); }
    bool SQL_取紧凑聚合输出() const { return m_SQL紧凑聚合输出.load(std::memory_order_relaxed); }
    // 宿主已声明不读投影列：紧凑模式下连字段数组也不物化，字段数/行数归零；
    // 只保留分组键/计数/求和/极值与成员接口。必须在下次查询前置好，默认假。
    void SQL_设置紧凑无投影(bool 值) { m_SQL紧凑无投影.store(值, std::memory_order_relaxed); }
    bool SQL_取紧凑无投影() const { return m_SQL紧凑无投影.load(std::memory_order_relaxed); }
    // 宿主分组视图收口后释放投影列（保留组/成员）；空输出或不带分组返回假。
    bool SQL_释放字段值() {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (m_SQL输出.分组数组.empty()) return false;
        m_SQL输出.释放字段值();
        return true;
    }
    // 目录树建完后组键文本已无用，释放每组完整路径字符串。
    bool SQL_释放分组键文本() {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (m_SQL输出.分组数组.empty()) return false;
        m_SQL输出.释放分组键文本();
        return true;
    }
    // 流式建树按批归还组键/成员；计数/求和/极值保留，图表仍可读。
    bool SQL_释放分组明细(int 起始, int 数量) {
        if (起始 < 0 || 数量 <= 0) return false;
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (m_SQL输出.分组数组.empty()) return false;
        const std::size_t 起 = static_cast<std::size_t>(起始);
        if (起 >= m_SQL输出.分组数组.size()) return false;
        const std::size_t 止 = 起 + static_cast<std::size_t>(数量);
        m_SQL输出.释放分组明细(起, 止);
        return true;
    }
    // 路径树已把成员 ID 搬进树：整块释放分组数组（每组 22 项统计容器是最大常驻项）。
    bool SQL_释放分组() {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (m_SQL输出.是否为空对象()) return false;
        m_SQL输出.释放分组();
        return true;
    }
    // 旧源 :5171 SQL排序_设置排序信息（ORDER BY 列名 + 倒序标志，供 UI 表头箭头）
    void SQL排序_设置排序信息(const std::vector<std::string> &列名,
                              const std::vector<bool> &倒序) {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        m_SQL排序列名 = 列名;
        m_SQL排序倒序 = 倒序;
    }
    void SQL排序_取排序信息(std::vector<std::string> &列名, std::vector<bool> &倒序) const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        列名 = m_SQL排序列名;
        倒序 = m_SQL排序倒序;
    }

    // Lua sql 表（仅 -4）只读出口：锁内直读上一次 SQL 搜索输出，回调返回后引用即失效。
    // 旧源 Lua搜索 sql 表：fields/count/type/get/row/sort/error/group* 全从这份输出换算。
    template <typename 访问器>
    void SQL_只读输出(访问器 &&访问) const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        访问(m_SQL输出);
    }

    // SQL ORDER BY 排序列信息同一把锁读（8-B SQL 排序字段接口）
    template <typename 访问器>
    void SQL_只读排序信息(访问器 &&访问) const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        访问(m_SQL排序列名, m_SQL排序倒序);
    }

    // ── Lua output 统计列（旧源 src/搜索结果:5309-5414）──
    // 建列/清空走本对象写锁；并行评估期的置/取/加由列内原子访问，不再拿这把锁。
    int Lua_建输出列(std::string_view 主键, std::int32_t 列类型, std::size_t 槽数);
    int Lua_取列类型(int 列索引) const;
    bool Lua_置统计值(int 列索引, std::int64_t ID, std::int64_t 统计值);
    bool Lua_取统计值(int 列索引, std::int64_t ID, std::int64_t &统计值) const;
    bool Lua_加统计值(int 列索引, std::int64_t ID, std::int64_t 增量, std::int64_t &新值);
    int Lua_取列索引(std::string_view 列名) const;
    bool Lua_是否列写过(std::string_view 列名, std::int64_t ID) const;
    std::size_t Lua_取列数() const { return m_Lua统计列.取列数(); }
    std::string_view Lua_取列名(int 列索引) const { return m_Lua统计列.取列名(列索引); }
    std::int64_t Lua_文本入号(std::string_view 文本) { return m_Lua统计列.文本入号(文本); }
    bool Lua_取文本(std::int64_t 号, std::string &文本) const { return m_Lua统计列.取文本(号, 文本); }
    // 8-B 宿主出口专用：在同一把结果对象锁内遍历列，避免 清空统计列 把列结构拆掉后悬垂。
    template <typename 访问器>
    void Lua_只读统计列(访问器 &&访问) const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        访问(m_Lua统计列);
    }
    // -4 每轮开始单独清列（旧源 Lua_清空统计列）：清空搜索结果也会连列一起清
    void Lua_清空统计列();

    // 7-7 旧源 src/搜索结果:5471-5558 Lua_按列排序：
    //   列名现解析（本轮没建这列=原序不动），未写过的行按 0 参与排序；
    //   平局决胜用调用方给的组合键（目录位<<32 | 文件名排序号），无回调时按 ID 稳定兜底。
    //   真=已重排；列不存在/结果为空=假。成功即置 是否乱序/是否列排序。
    using Lua列排序平局键 = std::function<std::uint64_t(std::int32_t ID)>;
    bool Lua_按列排序(std::string_view 列名, bool 从小到大,
                      const Lua列排序平局键 &取平局键 = {});
    // 多重搜索阶段用：对阶段输出 ID 数组现排序（列由本结果对象的 Lua 统计列提供）。
    bool Lua_按列排序数组(std::string_view 列名, bool 从小到大,
                          std::vector<std::int32_t> &ID数组);
    std::string Lua_取列排序名() const;
    bool Lua_取列排序方式() const;  // 真=升序

    // ── 用户自定义 Lua C 函数（结果对象级；旧源 src/搜索结果:1041-1042 / :5625-5660）──
    bool Lua_注册用户函数(const char *类名, const char *方法名, Lua脚本::用户函数地址 函数);
    bool Lua_注销用户函数(const char *类名, const char *方法名);
    std::size_t Lua_取用户函数数量() const { return m_Lua用户函数.取数量(); }
    template <typename 访问器>
    void Lua_遍历用户函数(访问器 &&访问) const { m_Lua用户函数.遍历(std::forward<访问器>(访问)); }

    // ── 选中集（旧源 src/搜索结果:3852-3985）──
    // 按文件 ID 存集合，与列表索引/排序无关；清空搜索结果、文件删除时同步清理。
    bool 选中_添加(std::int32_t ID);
    bool 选中_删除(std::int32_t ID);
    void 选中_清空();
    bool 选中_是否选中(std::int32_t ID) const;
    bool 选中_表项是否选中(int 索引) const;
    std::int32_t 选中_取数量() const;
    int 选中_复制ID(int* 缓冲, int 容量) const;  // 按当前结果数组顺序
    bool 选中_全选();

    // ── 状态位（旧源各散落成员）──
    std::atomic<bool> 是否有效{true};   // 假=待销毁（任务是否被放弃 的第一道）
    std::atomic<bool> 是否正在搜索{false};
    std::atomic<bool> 同步文件变化{true};  // 旧源 :6055 默认真
    // 旧源 搜索结果:1029：重置搜索ID后用户自设ID，搜索词未知，创建文件/目录不评估不入集；
    // 新一轮搜索开始 / 清空结果时复位假。只在结果锁内读写。
    std::atomic<bool> 禁用创建更新{false};
    std::atomic<bool> 待变化通知{false};  // 批量移除命中过行：宿主变化回调待触发（锁外统一触发）
    // 批量合并后事件需要重置表项吗？任一条变化为真则真（原版 事件_文件发生变化(真)）；
    // 只有“修改且仍在结果中”的纯刷新才为假。用位图存，避免多次事件互相覆盖。
    std::atomic<unsigned> 待变化重置位{0};  // bit0=1 → 触发时 是否重置表项=true
    std::atomic<void*> 用户值{nullptr};    // 旧源 Get/SetUserValue
    std::atomic<std::int64_t> 搜索耗时{0};  // 旧源 m_搜索耗时；事件_触发即将搜索 起表，完成/失败 停表
    std::atomic<std::int64_t> 搜索开始时刻{0};  // steady_clock 毫秒；0=未起表
    bool 结果直读默认 = false;          // 真=结果零拷贝直读数据库默认序（不持自有副本）
                                           // 外部置真必须走 置结果直读默认()：原版 setter 会收缩 m_数组；直接写 bool 会留下旧容量
    bool 是否乱序 = false;              // SQL ORDER BY/聚合/Lua 脚本序 → 真强制线性维护
    // 旧源 Lua_是否列排序：本轮已由 Lua_按列排序 在脚本执行完当场定序，
    // 之后的评分加分重排不得把列序抹掉（读侧 运行时评分排序器 的守卫）
    bool Lua_是否列排序 = false;
    查询::搜索类型 用户输入类型 = 查询::搜索类型::通配符;
    void 置同音容错兜底趟(bool 值) { m_搜索设置.同音容错兜底趟 = 值; }

    用户输入管理器 m_用户输入;  // 同命名空间（结果）
    运行时评分排序器 m_评分排序;  // 旧源 m_评分排序：AddBoostPath/AddBoostExt 规则登记
    查询::搜索设置 m_搜索设置;
    const 筛选器::文件筛选器* 筛选配置 = nullptr;  // 引擎筛选配置；Create 时绑定，供名称/类型映射
    查询::类型筛选 m_筛选器选中类型;  // 默认=全部（位 0 是"全部"标记，构造时全选）
    // Q-022：查询线程构造单文件评估器时取一份类型筛选快照（与搜索发起时同口径）。
    查询::类型筛选 取类型筛选副本() const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        return m_筛选器选中类型;
    }
    // Q-022 观测点：查询线程收口后是否给本结果注入了单文件评估器（测试/诊断用）。
    bool 有单文件评估器() const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        return m_单文件评估器 != nullptr;
    }

    // 旧源 搜索结果 m_查询顺序.刷新查询顺序：批量改库后让下次 Query 重新取默认序；
    // 当前结果数组不动（旧源注释：当前结果不动，重搜生效）。
    // 用户追加（2026-12-10）：这里必须释放容量而不是 clear()——候选数组按 5M 行约 19MB，
    // 切回默认排序/重建作废后若只 clear，容量会一直挂在该结果对象上（内存报表“查询顺序”
    // 永远不回落，而默认直读根本不用它）。swap 空 vector 的代价只是下一次建候选重新分配。
    void 刷新查询顺序() { std::vector<std::int32_t>().swap(m_等待查询ID); }
    // 旧源 搜索结果 是否匹配默认查询：注入回调给出库默认序字段/方向，判定本结果是否直读默认序。
    bool 是否匹配默认查询() const {
        return 是否匹配默认查询回调 ? 是否匹配默认查询回调(m_当前排序字段, m_排序_从小到大) : false;
    }
    // 诊断用：结果对象两块大数组的实际容量（m_数组 + 自有候选序），不含位图/统计列等小件。
    std::size_t 调试数组字节() const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        return (m_数组.capacity() + m_等待查询ID.capacity()) * sizeof(std::int32_t);
    }
    // 内存明细（D-238）：结果对象各大件容量字节，供 内存明细 逐对象列出。
    struct 结果内存明细 {
        std::size_t ID数组 = 0;
        std::size_t 查询顺序 = 0;
        std::size_t SQL输出 = 0;
        std::size_t 统计列 = 0;
        std::size_t 合计() const noexcept { return ID数组 + 查询顺序 + SQL输出 + 统计列; }
    };
    结果内存明细 取内存明细() const {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        结果内存明细 d;
        d.ID数组 = m_数组.capacity() * sizeof(std::int32_t);
        d.查询顺序 = m_等待查询ID.capacity() * sizeof(std::int32_t);
        d.SQL输出 = m_SQL输出.内存占用字节();
        d.统计列 = m_Lua统计列.内存占用字节();
        return d;
    }

    // ── P0-18 评分变更联动（旧源 API:2441-2496 的局部重定位三段）──
    // 前于(甲,乙) 必须按「当前排序字段/方向」给出严格弱序；调用方保证改库前后各传一次，
    // 且本结果 m_数组 处于按该键有序的状态（乱序/直读默认态不做重定位）。
    using 前于函数 = std::function<bool(std::int32_t, std::int32_t)>;
    // 旧源 预定位移除结果位置：按旧键二分定位后摘除；返回真=原本在结果集里，改库后需重插。
    bool 预定位移除结果位置(std::int32_t ID, const 前于函数 &前于);
    // 旧源 移动结果位置_重插：按新键二分插回（改库后调用）。
    bool 移动结果位置_重插(std::int32_t ID, const 前于函数 &前于);
    // 旧源 删除查询ID / 添加查询顺序ID：自有候选序副本的局部摘除与按新键插入。
    void 删除查询ID_按比较(std::int32_t ID, const 前于函数 &前于);
    void 添加查询顺序ID_按比较(std::int32_t ID, const 前于函数 &前于);
    // SetSortField 重建候选序后整表换入；调用方已持引擎读锁或已完成搜索。
    void 置排序候选(std::vector<std::int32_t>&& ID数组) {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        m_等待查询ID.swap(ID数组);
        是否乱序 = true;  // 当前结果 m_数组 仍是旧字段序，二分/增量维护走线性
    }
    // 用户要求：设置排序后当前列表立即按新序显示，而不是等宿主重新 Query。
    // 候选序是整库有序 ID；按它过滤当前可见 m_数组，保持同一批结果、只换顺序。
    // 实现放 搜索结果集.cpp（要用 单文件评估器 的完整类型，头文件里只有前置声明）。
    void 按候选序重排当前数组(const std::vector<std::int32_t>& 候选);
    // 小结果快路径：结果数组不超过 最大行数 且已有单文件评估器时，按当前排序键直接原地排序，
    // 不扫全库构建候选序；候选序保持为空，下一次 Query 按既有“候选为空”分支按需重建。
    bool 小结果直接排序(std::size_t 最大行数);

    // 查询顺序（旧源 :199-470 搜索结果排序顺序 的容器切片；锁序铁律由调用方遵守）
    std::vector<std::int32_t> m_等待查询ID;  // 自有副本态的候选序（直读默认态保持空）
    std::int32_t m_当前排序字段 = 0;         // 排序类型.类型_文件评分
    bool m_排序_从小到大 = false;
    // 真=调用方显式 SetSortField 过（含 API 层“未知字段→文件名”的重定向）；
    // 假=默认值，空查询前由引擎对齐库默认序（否则重建后永远停在“文件评分”候选序）。
    bool m_排序显式设置 = false;
    // 匹配默认查询：直读默认序的判定注入（数据库默认序字段/方式由回调给出）
    std::function<bool(std::int32_t 字段, bool 从小到大)> 是否匹配默认查询回调;

private:
    mutable std::mutex m_互斥锁;
    // B3：回调表快照。读侧只做原子 load（零锁）；写侧经 更新回调快照 在锁内替换。
    // 构造时即装入一份全空快照，保证 取回调快照() 永远非空。
    // 不可变快照的原子发布点：MSVC/GCC12+ 用原生 atomic<shared_ptr>（读侧无锁）；
    // GCC11（Linux 测试机）libstdc++ 未实现该特化，包装内部退化为 shared_ptr+互斥量。
    迅捷搜::工具::原子共享指针<const 事件回调快照> m_回调快照{
        std::make_shared<const 事件回调快照>()};
    std::atomic<std::uint32_t> m_回调掩码{0};
    std::mutex m_回调写锁;
    std::atomic<std::int32_t> m_内容片段上限{1024};  // 旧源 m_内容片段上限 默认 1024 字节
    std::vector<std::int32_t> m_数组;
    // Q-022：搜索完成时由查询线程注入；同步线程只读 shared_ptr 快照。所有读写都在 m_互斥锁 内。
    std::shared_ptr<查询::单文件评估器> m_单文件评估器;
    // 单个同步事件“改库前 → 改库后”的上下文；同步线程逐条处理，查询线程不会写它。
    std::int32_t m_待处理变化ID = -1;
    int m_待处理变化类型 = 0;
    文件变化前状态 m_待处理变化状态;
    [[nodiscard]] std::size_t 取ID索引_无锁(std::int32_t ID, bool 线性兜底) const;
    [[nodiscard]] bool 移除ID_无锁(std::int32_t ID, bool 用排序键);
    [[nodiscard]] bool 单文件评估器过期() const;
    void 挂待变化通知(bool 是否重置表项);
    // 结果数组容量收缩（2026-12-14）：搜索产出的 ID 数组常带 1.5~2 倍增长留下的容量尾巴，
    // 实测 292 万命中的 capacity 会停在 512 万（白占 8.8MB）。换入后收一次，
    // 只在 cap > size×1.25 时动手（拷贝 4B×命中数，百万级约 1~2ms）。
    // 必须在 m_互斥锁 内调用；只换 capacity，元素顺序与内容一字不动。
    void 收缩数组容量_无锁();
    // 单条插入（同步新增命中文件）前的容量准备：满容量时按 size/16 精确增长，
    // 不用 vector 默认的 1.5 倍——后者会把 292 万条的数组一次撑到 438 万（多 5.6MB 空槽，
    // 而这条路径插完没人再收缩）。必须在 m_互斥锁 内调用。
    void 预留一条插入位_无锁();
    // D-226：选中集用位图（旧源 m_选中ID数组 的"按 ID 存"语义不变）：
    // unordered_set<int32> 全选 470 万行 ≈ 190MB（节点 16B + 桶 8B/项），位图只要 1bit/ID ≈ 0.6MB，
    // 且 含/置/清 都是 O(1)。成员数按"已出现过的最大 ID+1"惰性扩容（保留已有位）。
    算法::位图 m_选中位;
    std::size_t m_选中数量 = 0;
    [[nodiscard]] bool 选中含(std::int32_t ID) const noexcept {
        return ID >= 0 && m_选中位.索引有效(static_cast<std::size_t>(ID)) &&
               m_选中位.取位(static_cast<std::size_t>(ID));
    }
    bool 选中加(std::int32_t ID) {
        if (ID < 0) {
            return false;
        }
        const std::size_t 位 = static_cast<std::size_t>(ID);
        if (!m_选中位.索引有效(位)) {
            m_选中位.重置(位 + 1, false, true);  // 扩容保留已有位
        }
        if (m_选中位.取位(位)) {
            return false;
        }
        m_选中位.置位(位);
        ++m_选中数量;
        return true;
    }
    bool 选中删(std::int32_t ID) {
        if (!选中含(ID)) {
            return false;
        }
        m_选中位.置位(static_cast<std::size_t>(ID), false);
        if (m_选中数量 > 0) {
            --m_选中数量;
        }
        return true;
    }
    void 选中清() {
        m_选中位.清空();  // shrink_to_fit：清全选后 0.6MB 立即还系统
        m_选中数量 = 0;
    }
    Lua统计列集合 m_Lua统计列;  // output 表列集合（随结果对象生命周期，清空搜索结果连列清）
    Lua脚本::用户函数注册表 m_Lua用户函数;  // 结果对象级用户 C 函数（xjs_result_LuaRegisterFunction 写入）
    SQL::SQL输出列表 m_SQL输出;
    std::string m_SQL错误信息;
    std::int32_t m_SQL错误位置 = -1;
    std::int32_t m_SQL错误长度 = 0;
    bool m_SQL是否聚合查询 = false;
    std::atomic<bool> m_SQL紧凑聚合输出{false};
    std::atomic<bool> m_SQL紧凑无投影{false};
    std::vector<std::string> m_SQL排序列名;
    std::vector<bool> m_SQL排序倒序;
    std::string m_LUA排序列名;        // 旧源 m_LUA排序列名：本轮生效的 output 列名
    bool m_LUA排序升序 = false;       // 旧源 m_LUA排序升序
};

}  // namespace 迅捷搜::结果
