// 结果/搜索结果集.cpp
// 旧源出处见头文件注释（src/搜索结果 事件方法与追加部分结果）
#include "搜索结果集.h"

#include "排序类型.h"
#include "../公共/JSON文本.h"

// 本文件：搜索事件与结果变更；Lua 统计/数组读取见 搜索结果集_Lua与查询.cpp；
// 按比较定位/筛选标题/选中集见 搜索结果集_顺序与选中.cpp。
#include "../公共/JSON读取.h"
#include "../查询/单文件评估.h"
#include "../平台/内存.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace 迅捷搜::结果 {

namespace {

using 迅捷搜::公共::JSON转义;

std::int64_t 当前毫秒() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
}  // namespace

std::int32_t 搜索结果集::事件_触发即将搜索(std::int32_t 搜索指纹) {
    // 旧源 :2397-2415：-4 Lua 执行 → 物化结果数组()（直读视图先复制为私有数组，
    // 脚本 res.* 读上一轮结果；非直读原样保留）；其余类型 → 清空搜索结果()（唯一清空入口）。
    // 复位 直读默认/乱序/搜索耗时。
    // 旧源 :2414：每次搜索前复位“禁用创建更新”，本轮结果由搜索词产生。
    禁用创建更新.store(false, std::memory_order_relaxed);
    if (m_用户输入.搜索类型() == 查询::搜索类型::Lua执行) {
        物化结果数组();
    } else {
        清空搜索结果();
    }
    结果直读默认 = false;
    是否乱序 = false;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        m_单文件评估器.reset();  // 新一轮搜索由查询线程在完成后重新注入
        m_待处理变化ID = -1;
        m_待处理变化状态 = {};
    }
    搜索耗时.store(0, std::memory_order_relaxed);
    搜索开始时刻.store(当前毫秒(), std::memory_order_relaxed);
    // B3：读侧一次原子 load 拿不可变快照，回调在锁外调用（快照已持有引用计数，
    // 期间写侧替换快照不会影响这里）。
    if (有回调(掩码_即将搜索)) {
        const auto 快照 = 取回调快照();
        if (快照->即将搜索回调) {
            return 快照->即将搜索回调(搜索指纹, m_用户输入.取内容());  // 返回值原样透传，1=拦截
        }
    }
    return 0;
}

void 搜索结果集::置单文件评估器(std::shared_ptr<查询::单文件评估器> 评估器) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_单文件评估器 = std::move(评估器);
}

void 搜索结果集::清除单文件评估器() {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_单文件评估器.reset();
    m_待处理变化ID = -1;
    m_待处理变化状态 = {};
}

std::int32_t 搜索结果集::事件_搜索过程(std::int32_t 搜索指纹, std::string_view 搜索词,
                                       std::size_t 当前索引, std::int32_t ID) {
    if (!是否有效.load(std::memory_order_relaxed)) {
        return -1;  // 对象无效 → 丢弃任务
    }
    // 旧源 :2487 每次过程事件都刷新已搜索耗时（xjs_result_GetSearchTime 搜索中可读）。
    const std::int64_t 起表 = 搜索开始时刻.load(std::memory_order_relaxed);
    if (起表 > 0) {
        搜索耗时.store(std::max<std::int64_t>(0, 当前毫秒() - 起表), std::memory_order_relaxed);
    }
    // B3：搜索热路径（每命中一行一次）。无回调时只有一次原子 load。
    if (有回调(掩码_搜索过程)) {
        const auto 快照 = 取回调快照();
        if (快照->搜索过程回调) {
            return 快照->搜索过程回调(搜索指纹, 搜索词, 当前索引, ID);  // 透传（-1=丢弃，0=继续）
        }
    }
    return 0;
}

void 搜索结果集::事件_搜索完成(std::vector<std::int32_t> &ID数组, std::int32_t 搜索指纹,
                               SQL::SQL输出列表 &捕获SQL输出) {
    // 旧源 :2436 任务是否被丢弃 = 取本次搜索指纹() != 搜索指纹
    const bool 任务是否被丢弃 = (m_用户输入.取本次搜索指纹() != 搜索指纹);
    if (!任务是否被丢弃) {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (!结果直读默认) {
            m_数组.swap(ID数组);  // 整表原子换入结果集
            收缩数组容量_无锁();
        }
        if (捕获SQL输出.是否为空对象()) {
            // 复位聚合标志并清空 SQL 读回区/排序列名/错误区间（错误区间随清空复位，
            // 否则 UI 按"位置≠-1即高亮"的契约会拿旧区间高亮新内容）
            m_SQL是否聚合查询 = false;
            m_SQL输出 = SQL::SQL输出列表{};
            m_SQL排序列名.clear();
            m_SQL排序倒序.clear();
            m_SQL错误信息.clear();
            m_SQL错误位置 = -1;
            m_SQL错误长度 = 0;
        } else {
            m_SQL输出.分组数组.swap(捕获SQL输出.分组数组);  // 整表原子换入
            m_SQL输出.字段数组.swap(捕获SQL输出.字段数组);
            m_SQL输出.字段类型.swap(捕获SQL输出.字段类型);
            m_SQL输出.字段值数组.swap(捕获SQL输出.字段值数组);
            // 无 GROUP BY 的纯聚合标记必须随输出一起换入；漏掉它会让内部汇总组
            // 被当成 1 个分组输出（SQL-006/007：MIN(Size) 变成伪分组、行消失）。
            m_SQL输出.纯聚合 = 捕获SQL输出.纯聚合;
        }
    }
    // B2 补：本轮状态复位同样只归当代次所有。被覆盖的旧任务仍要按契约发 [搜索完成]
    // （discarded=TRUE，见 xunjieso.h:1353），但它的 是否正在搜索/计时 属于上一代，
    // 不能在迟到收尾时把新一代（同结果对象上正在跑的那轮）的状态清掉。
    if (!任务是否被丢弃) {
        是否正在搜索.store(false, std::memory_order_relaxed);
        const std::int64_t 起表 = 搜索开始时刻.exchange(0, std::memory_order_relaxed);
        if (起表 > 0) {
            搜索耗时.store(std::max<std::int64_t>(0, 当前毫秒() - 起表), std::memory_order_relaxed);
        }
    }
    if (有回调(掩码_完成)) {
        const auto 快照 = 取回调快照();
        if (快照->完成回调) {
            快照->完成回调(搜索指纹, m_用户输入.取内容(), 任务是否被丢弃);
        }
    }
    // 大分组查询（如全盘 `@分组:路径` 57 万组）在收口瞬间会攒下上百万临时小对象，释放后
    // 段池仍把整页提交挂在那儿（一次 1GB）。回调跑完、临时对象都释放了，这里把整页空的
    // 段页还给系统 —— 否则任务管理器里的"提交大小"会一直停在峰值，用户会当成泄漏。
    ::迅捷搜::平台::内存::释放空闲页();
}

void 搜索结果集::收缩数组容量_无锁() {
    const std::size_t 成员 = m_数组.size();
    // 只在尾巴超过 1/4 时动手：搜索刚结束时命中数就是最终规模，尾巴纯属增长策略的副产物；
    // 但若紧接着的增量插入会立刻用上这块容量，收掉等于白搬一次。
    if (m_数组.capacity() <= 成员 + 成员 / 4) {
        return;
    }
    std::vector<std::int32_t> 收缩(成员);
    if (成员 > 0) {
        std::memcpy(收缩.data(), m_数组.data(), 成员 * sizeof(std::int32_t));
    }
    m_数组.swap(收缩);
}

void 搜索结果集::预留一条插入位_无锁() {
    // 满容量时按 size/16 精确增长（+6.25%），而不是 vector 默认的 1.5 倍：
    // 同步每新增一个命中文件就插一条，1.5 倍增长会一次多留 5.6MB 空槽（292 万 → 438 万），
    // 而这条路径插完不再经过搜索完成，没有任何收缩点。size/16 下一次扩容能容纳约 18 万次
    // 插入不再搬移，单次扩容拷贝 11.7MB ≈ 1~2ms，对同步线程可忽略。
    if (m_数组.size() < m_数组.capacity()) {
        return;
    }
    m_数组.reserve(m_数组.size() + m_数组.size() / 16 + 1);
}

void 搜索结果集::事件_搜索失败(std::int32_t 搜索指纹, std::string_view 错误JSON) {
    // B2 补：与 [搜索完成] 同口径——旧代失败事件迟到时不得复位新一代的搜索态。
    const bool 任务已过期 = (m_用户输入.取本次搜索指纹() != 搜索指纹);
    if (!任务已过期) {
        是否正在搜索.store(false, std::memory_order_relaxed);
        const std::int64_t 起表 = 搜索开始时刻.exchange(0, std::memory_order_relaxed);
        if (起表 > 0) {
            搜索耗时.store(std::max<std::int64_t>(0, 当前毫秒() - 起表), std::memory_order_relaxed);
        }
    }
    if (有回调(掩码_失败)) {
        const auto 快照 = 取回调快照();
        if (快照->失败回调) {
            快照->失败回调(搜索指纹, 错误JSON);
        }
    }
}

void 搜索结果集::事件_结果增量更新(std::int32_t 搜索指纹, std::int32_t 新增数量,
                                   std::int32_t 累计数量, std::int32_t 已扫描数,
                                   std::int32_t 候选总数) {
    if (!是否有效.load(std::memory_order_relaxed)) {
        return;  // 旧源 :2509 对象无效 → 0
    }
    if (有回调(掩码_增量)) {
        const auto 快照 = 取回调快照();
        if (快照->增量回调) {
            快照->增量回调(搜索指纹, 新增数量, 累计数量, 已扫描数, 候选总数);
        }
    }
}

void 搜索结果集::事件_执行进度(std::int32_t 搜索指纹, std::int32_t 已扫描数,
                               std::int32_t 候选总数, std::int32_t 标记) {
    if (!是否有效.load(std::memory_order_relaxed)) {
        return;
    }
    if (是否需要停止搜索(搜索指纹)) {
        return;  // 已换代/已完成：不再报进度（与片段回调同口径）
    }
    if (有回调(掩码_进度)) {
        const auto 快照 = 取回调快照();
        if (快照->进度回调) {
            快照->进度回调(搜索指纹, 已扫描数, 候选总数, 标记);
        }
    }
}

void 搜索结果集::事件_内容片段(std::int32_t 搜索指纹, std::int32_t ID, const char *片段,
                               std::size_t 片段长度, std::size_t 关键词偏移,
                               std::size_t 关键词长度, std::int32_t 行号) {
    if (是否需要停止搜索(搜索指纹)) {
        return;  // 已换代/已完成：不再推片段
    }
    if (有回调(掩码_片段)) {
        const auto 快照 = 取回调快照();
        if (快照->片段回调) {
            快照->片段回调(搜索指纹, ID, 片段, 片段长度, 关键词偏移, 关键词长度, 行号);
        }
    }
}

std::int32_t 搜索结果集::事件_即将读取文件内容(std::int32_t 搜索指纹, std::int32_t ID,
                                           std::string_view 文件路径, std::int64_t 文件大小) const {
    if (!是否有效.load(std::memory_order_relaxed)) {
        return 0;
    }
    if (是否需要停止搜索(搜索指纹)) {
        return 0;  // 已换代/已完成：旧搜索不再触发
    }
    if (!有回调(掩码_读取前)) {
        return 0;
    }
    const auto 快照 = 取回调快照();
    if (!快照->即将读取文件内容回调) {
        return 0;
    }
    const std::int32_t 动作 = 快照->即将读取文件内容回调(搜索指纹, ID, 文件路径, 文件大小);
    return (动作 >= 0 && 动作 <= 3) ? 动作 : 0;
}

void 搜索结果集::事件_读取文件内容后(std::int32_t 搜索指纹, std::int32_t ID,
                                   std::string_view 文件路径, int 状态,
                                   std::int64_t 正文字节数, std::int64_t 耗时毫秒) const {
    if (!是否有效.load(std::memory_order_relaxed)) {
        return;
    }
    if (是否需要停止搜索(搜索指纹)) {
        return;  // 已换代/已完成：旧搜索不再触发
    }
    if (!有回调(掩码_读取后)) {
        return;
    }
    const auto 快照 = 取回调快照();
    if (快照->读取文件内容后回调) {
        快照->读取文件内容后回调(搜索指纹, ID, 文件路径, 状态, 正文字节数, 耗时毫秒);
    }
}

std::int32_t 搜索结果集::事件_文件发生变化(bool 是否重置表项) {
    if (!是否有效.load(std::memory_order_relaxed)) {
        return 0;
    }
    if (有回调(掩码_变化)) {
        const auto 快照 = 取回调快照();
        if (快照->变化回调) {
            return 快照->变化回调(是否重置表项);
        }
    }
    return 0;
}

void 搜索结果集::挂待变化通知(bool 是否重置表项) {
    if (是否重置表项) {
        待变化重置位.fetch_or(1u, std::memory_order_release);
    }
    待变化通知.store(true, std::memory_order_release);
}

bool 搜索结果集::单文件评估器过期() const {
    if (!m_单文件评估器) {
        return false;
    }
    const std::int32_t 指纹 = m_单文件评估器->取搜索指纹();
    if (指纹 == 0) {
        return false;  // 测试/兼容构造：未绑定搜索代次
    }
    return m_用户输入.取本次搜索指纹() != 指纹 ||
           !m_用户输入.是否搜索完成(指纹);
}

std::size_t 搜索结果集::取ID索引_无锁(std::int32_t ID, bool 线性兜底) const {
    if (ID < 0 || m_数组.empty()) {
        return m_数组.size();
    }
    if (!线性兜底 && !是否乱序 && m_单文件评估器) {
        std::size_t 左 = 0;
        std::size_t 右 = m_数组.size();
        while (左 < 右) {
            const std::size_t 中 = 左 + (右 - 左) / 2;
            if (m_单文件评估器->前于(m_数组[中], ID)) {
                左 = 中 + 1;
            } else {
                右 = 中;
            }
        }
        if (左 < m_数组.size() && m_数组[左] == ID) {
            return 左;
        }
        return m_数组.size();
    }
    const auto 找到 = std::find(m_数组.begin(), m_数组.end(), ID);
    return 找到 == m_数组.end() ? m_数组.size()
                              : static_cast<std::size_t>(找到 - m_数组.begin());
}

bool 搜索结果集::移除ID_无锁(std::int32_t ID, bool 用排序键) {
    if (ID < 0) {
        return false;
    }
    if (结果直读默认) {
        const bool 在默认序 = 直读默认ID索引 && 直读默认ID索引(ID) >= 0;
        if (在默认序) {
            选中删(ID);
        }
        return 在默认序;
    }
    const std::size_t 索引 = 取ID索引_无锁(ID, !用排序键 || m_评分排序.是否需要二次排序());
    if (索引 >= m_数组.size()) {
        return false;
    }
    m_数组.erase(m_数组.begin() + static_cast<std::ptrdiff_t>(索引));
    if (!m_SQL输出.字段值数组.empty()) {
        m_SQL输出.删除成员(索引);
    }
    选中删(ID);
    return true;
}

搜索结果集::文件变化前状态 搜索结果集::准备文件变化(std::int32_t ID, int 变化类型) {
    文件变化前状态 状态;
    if (ID < 0 || !同步文件变化.load(std::memory_order_relaxed) ||
        !是否有效.load(std::memory_order_relaxed)) {
        return 状态;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (单文件评估器过期()) {
        return 状态;  // 旧代事件不碰新一代数组
    }
    m_待处理变化ID = ID;
    m_待处理变化类型 = 变化类型;
    m_待处理变化状态 = {};
    const bool 可直接评估 = m_单文件评估器 && m_单文件评估器->可单文件评估();
    状态.改前在结果 = 结果直读默认
                          ? (直读默认ID索引 && 直读默认ID索引(ID) >= 0)
                          : (取ID索引_无锁(ID, m_评分排序.是否需要二次排序()) < m_数组.size());
    if (变化类型 == 1) {  // 新建
        if (禁用创建更新.load(std::memory_order_relaxed)) {
            // 旧源 :2828 / :3021 / :3215 / :3373：重置搜索ID后自设ID不评估新建；
            // 修改 / 重命名 / 删除仍照常同步。
            m_待处理变化状态 = 状态;
            return 状态;
        }
        状态.需要后置 = 可直接评估;
        m_待处理变化状态 = 状态;
        return 状态;
    }
    if (变化类型 == 2) {  // 删除由批量移除处理，不在这里预移除
        m_待处理变化状态 = 状态;
        return 状态;
    }
    if (用户输入类型 == 查询::搜索类型::Lua执行 && 变化类型 != 4) {
        // Lua执行脚本无法按单文件增量复评估：新建/修改跳过；重命名仍由旧源
        // 数据库_重命名 在改库前无条件预定位移除（见下方 change==4 分支）。
        m_待处理变化状态 = 状态;
        return 状态;
    }
    if (!可直接评估 && 变化类型 != 4) {
        // 聚合 SQL / 含无法判定阶段的多重：修改不预移除，避免把行移掉后无法评估；
        // 重命名例外：旧源 数据库:3792-3917 在改库前无条件按旧键预定位移除，
        // 即使后续无法复评估，也必须先摘掉旧行（改后只发“变化(真)”剔除，不再插回）。
        m_待处理变化状态 = 状态;
        return 状态;
    }
    bool 需要移除 = false;
    bool 需要后置 = false;
    if (变化类型 == 4) {  // 重命名：键/名字/父索引都变，必须按旧键预移除
        需要移除 = true;
        需要后置 = true;
    } else if (变化类型 == 3) {  // 修改
        const auto 字段 = static_cast<排序字段>(m_当前排序字段);
        const bool 排序键受影响 = 字段 == 排序字段::创建时间 || 字段 == 排序字段::修改时间 ||
                                  字段 == 排序字段::访问时间 || 字段 == 排序字段::文件大小 ||
                                  字段 == 排序字段::文件属性;
        if (用户输入类型 == 查询::搜索类型::SQL语句 ||
            用户输入类型 == 查询::搜索类型::Lua过滤 ||
            用户输入类型 == 查询::搜索类型::多重搜索) {
            // SQL/Lua/多重可以因 WHERE/脚本/阶段条件在修改后“由不在结果变为命中”或反向，
            // 每次修改都必须改后复评估；只有排序键真的变了才需要改前预移除。
            需要移除 = 排序键受影响;
            需要后置 = true;
        } else {
            // 普通通配/正则只有在当前排序字段是修改会改值的字段时才需要重定位；
            // 其余修改位置不变，仍在结果中时只发“变化(假)”刷新显示值。
            if (排序键受影响) {
                需要移除 = true;  // 仅当原本在结果中；排序键变了要重插
            }
            需要后置 = 状态.改前在结果;
        }
    }
    if (需要移除 && 状态.改前在结果) {
        状态.已移除 = 移除ID_无锁(ID, true);
    }
    状态.需要后置 = 需要后置;
    m_待处理变化状态 = 状态;
    return 状态;
}

bool 搜索结果集::完成文件变化(std::int32_t ID, int 变化类型) {
    if (ID < 0 || !同步文件变化.load(std::memory_order_relaxed) ||
        !是否有效.load(std::memory_order_relaxed)) {
        return false;
    }
    bool 需要插入 = false;
    bool 需要追加 = false;
    bool 已移除 = false;
    bool 改前在结果 = false;
    bool 需要后置 = false;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (单文件评估器过期()) {
            return false;
        }
        if (m_待处理变化ID != ID || m_待处理变化类型 != 变化类型) {
            // 兼容旧入口（未走 准备文件变化）：按改库后的现场现取
            m_待处理变化ID = ID;
            m_待处理变化类型 = 变化类型;
            m_待处理变化状态 = {};
            m_待处理变化状态.改前在结果 =
                结果直读默认 ? (直读默认ID索引 && 直读默认ID索引(ID) >= 0)
                             : (取ID索引_无锁(ID, m_评分排序.是否需要二次排序()) <
                                m_数组.size());
            m_待处理变化状态.需要后置 = true;
        }
        const auto 状态 = m_待处理变化状态;
        已移除 = 状态.已移除;
        改前在结果 = 状态.改前在结果;
        需要后置 = 状态.需要后置;
        m_待处理变化ID = -1;
        m_待处理变化状态 = {};
        if (变化类型 == 1 && 禁用创建更新.load(std::memory_order_relaxed)) {
            return false;  // 旧源：自设 ID 结果不评估新建
        }
        if (用户输入类型 == 查询::搜索类型::Lua执行) {
            return false;
        }
        // 普通修改且仍在结果中，排序字段不变：只刷新显示值，不重新评估是否新命中。
        if (变化类型 == 3 && 用户输入类型 != 查询::搜索类型::SQL语句 &&
            用户输入类型 != 查询::搜索类型::Lua过滤 &&
            用户输入类型 != 查询::搜索类型::多重搜索 && !已移除) {
            if (改前在结果) {
                挂待变化通知(false);
                return true;
            }
            return false;
        }
        if (!需要后置 && 变化类型 == 3) {
            if (改前在结果) {
                挂待变化通知(false);
                return true;
            }
            return false;
        }
        if (!m_单文件评估器 || !m_单文件评估器->可单文件评估()) {
            if (已移除) {
                挂待变化通知(true);
                return true;
            }
            return false;
        }
        const auto 结论 = m_单文件评估器->评估(ID);
        if (结论 == 查询::单文件评估器::结论::不可判定) {
            if (已移除) {
                挂待变化通知(true);
                return true;
            }
            return false;
        }
        if (结论 == 查询::单文件评估器::结论::命中) {
            // SQL/Lua/多重（以及走到这里的普通分支）：修改后仍命中且没有预移除，
            // 只刷新显示值，不重复插入，也不把已有行误报成新增。
            if (变化类型 == 3 && 改前在结果 && !已移除) {
                挂待变化通知(false);
                return true;
            }
            需要插入 = true;
            需要追加 = (用户输入类型 == 查询::搜索类型::SQL语句 ||
                        用户输入类型 == 查询::搜索类型::多重搜索) &&
                       是否乱序;
        } else {
            // 未命中：若改前在结果（重命名/修改已预移除），需要通知宿主删旧行；
            // SQL/Lua/多重可能在未预移除的情况下因修改后不再满足条件，这里补一次实际移除。
            if (改前在结果 && !已移除) {
                已移除 = 移除ID_无锁(ID, true);
            }
            if (已移除) {
                挂待变化通知(true);
                return true;
            }
            return false;
        }
    }
    if (需要插入) {
        const bool 插入成功 = 需要追加 ? 追加搜索结果(ID) : 新增搜索结果(ID);
        if (!插入成功) {
            // 数组未实际变化（重复行/无序视图等）时不能给宿主发“变化(真)”，
            // 否则宿主会把一条并不存在的行当成新增行。
            return false;
        }
        挂待变化通知(true);
        return true;
    }
    return false;
}

void 搜索结果集::尝试触发_文件发生变化(std::int32_t ID, int 变化类型,
                                       bool /*重命名前是否在结果中*/) {
    if (ID < 0 || !同步文件变化.load(std::memory_order_relaxed) ||
        !是否有效.load(std::memory_order_relaxed)) {
        return;
    }
    if (用户输入类型 == 查询::搜索类型::Lua执行) {
        return;
    }
    if (变化类型 == 2) {
        bool 删除 = false;
        {
            std::lock_guard<std::mutex> 锁(m_互斥锁);
            删除 = 移除ID_无锁(ID, true);
        }
        if (删除) {
            挂待变化通知(true);
        }
        // 兼容入口是“同步改库 + 立即通知”的一步式语义：本对象自己把待定事件抛出。
        触发待定变化事件();
        return;
    }
    // 兼容旧入口：没有走“改库前预移除”，按改库后现场直接评估/插入。
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        m_待处理变化ID = ID;
        m_待处理变化类型 = 变化类型;
        m_待处理变化状态 = {};
        m_待处理变化状态.改前在结果 =
            结果直读默认 ? (直读默认ID索引 && 直读默认ID索引(ID) >= 0)
                         : (取ID索引_无锁(ID, m_评分排序.是否需要二次排序()) < m_数组.size());
        m_待处理变化状态.需要后置 = true;
    }
    (void)完成文件变化(ID, 变化类型);
    触发待定变化事件();
}

// SORT-001：SetSortField 重排当前数组。候选是那一刻的全库快照，同步新增/修改的行
// 可能不在里面；旧实现"数量不等就整表不动"会留下 是否乱序=true，导致新增行要么被
// 新增搜索结果 拒绝（列表里看不到）、要么按扫描序插到顶部。这里缺口按当前排序
// 评估器归并（无评估器则追加末尾），并一律放行；下一次 Query 重建候选后彻底纠正。
void 搜索结果集::按候选序重排当前数组(const std::vector<std::int32_t> &候选) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_数组.empty() || 候选.empty()) {
        return;
    }
    // D-226：可见集用位图（470 万行 m_数组 时 unordered_set ≈190MB 峰值 → 位图 ≈0.6MB）
    std::int32_t 最大ID = 0;
    for (const auto ID : m_数组) {
        if (ID > 最大ID) {
            最大ID = ID;
        }
    }
    算法::位图 可见(static_cast<std::size_t>(最大ID) + 1);
    for (const auto ID : m_数组) {
        if (ID >= 0) {
            可见.置位(static_cast<std::size_t>(ID));
        }
    }
    std::vector<std::int32_t> 新序;
    新序.reserve(m_数组.size());
    for (const auto ID : 候选) {
        if (ID >= 0 && ID <= 最大ID && 可见.取位(static_cast<std::size_t>(ID))) {
            可见.置位(static_cast<std::size_t>(ID), false);  // 去重：同一 ID 只收一次
            新序.push_back(ID);
        }
    }
    if (新序.size() < m_数组.size()) {
        std::vector<std::int32_t> 缺行;
        缺行.reserve(m_数组.size() - 新序.size());
        for (const auto ID : m_数组) {
            if (ID >= 0 && ID <= 最大ID && 可见.取位(static_cast<std::size_t>(ID))) {
                可见.置位(static_cast<std::size_t>(ID), false);
                缺行.push_back(ID);
            }
        }
        // 评估器只在 m_互斥锁 内读写；这里已持锁，取一份快照即可。
        const auto 评估 = m_单文件评估器;
        if (评估) {
            for (const auto ID : 缺行) {
                std::size_t 左 = 0;
                std::size_t 右 = 新序.size();
                while (左 < 右) {
                    const std::size_t 中 = 左 + (右 - 左) / 2;
                    if (评估->前于(ID, 新序[中])) {
                        右 = 中;
                    } else {
                        左 = 中 + 1;
                    }
                }
                新序.insert(新序.begin() + static_cast<std::ptrdiff_t>(左), ID);
            }
        } else {
            新序.insert(新序.end(), 缺行.begin(), 缺行.end());
        }
    }
    m_数组.swap(新序);
    是否乱序 = false;
}

bool 搜索结果集::小结果直接排序(std::size_t 最大行数) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_数组.empty() || m_数组.size() > 最大行数 || !m_单文件评估器) {
        return false;
    }
    if (结果直读默认 || 单文件评估器过期()) {
        return false;
    }
    // 前于 在 是否乱序/结果直读默认 时退回 ID 序；原地排序前先复位乱序标记，
    // 让评估器按当前排序字段/方向取真实排序键。排序完成后数组确实按当前键有序。
    是否乱序 = false;
    if (m_数组.size() > 1) {
        std::sort(m_数组.begin(), m_数组.end(), [this](std::int32_t 甲, std::int32_t 乙) {
            return m_单文件评估器->前于(甲, 乙);
        });
    }
    return true;
}

bool 搜索结果集::新增搜索结果(std::int32_t ID) {
    if (ID < 0 || !是否有效.load(std::memory_order_relaxed)) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (单文件评估器过期()) {
        return false;  // 新一轮搜索已开始/完成：旧代事件不能插进新一代数组
    }
    if (结果直读默认) {
        选中删(ID);
        return true;
    }
    if (!m_单文件评估器) {
        return false;
    }
    if (是否乱序) {
        // SORT-001：乱序态（字段刚切换、候选重排未完成）旧实现直接丢弃 —— 同步新增行
        // 在列表里永远看不到，直到用户重搜。改为降级插入：小集合线性定位到应插位置，
        // 大集合追加末尾并保持乱序，下一次 Query 重建候选时统一按名归位。
        if (m_数组.size() <= 50000) {
            if (std::find(m_数组.begin(), m_数组.end(), ID) != m_数组.end()) {
                return false;
            }
            std::size_t 插入 = 0;
            while (插入 < m_数组.size() && m_单文件评估器->前于(m_数组[插入], ID)) {
                ++插入;
            }
            预留一条插入位_无锁();
            m_数组.insert(m_数组.begin() + static_cast<std::ptrdiff_t>(插入), ID);
            if (!m_SQL输出.字段值数组.empty()) {
                m_SQL输出.插入成员(插入);
            }
            选中删(ID);
            return true;
        }
        if (std::find(m_数组.begin(), m_数组.end(), ID) != m_数组.end()) {
            return false;
        }
        预留一条插入位_无锁();
        m_数组.push_back(ID);
        if (!m_SQL输出.字段值数组.empty()) {
            m_SQL输出.插入成员(m_数组.size() - 1);
        }
        选中删(ID);
        return true;
    }
    std::size_t 左 = 0;
    std::size_t 右 = m_数组.size();
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (m_单文件评估器->前于(m_数组[中], ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    if (左 < m_数组.size() && m_数组[左] == ID) {
        return false;
    }
    if (m_评分排序.是否需要二次排序()) {
        // 旧源 搜索结果:4503-4511：评分动态序把数组按“基础分+加分”重排，
        // 按基础分二分可能 miss；此时必须线性查重，避免重复插入。
        const std::size_t 线性 = 取ID索引_无锁(ID, true);
        if (线性 < m_数组.size()) {
            return false;
        }
    }
    预留一条插入位_无锁();
    m_数组.insert(m_数组.begin() + static_cast<std::ptrdiff_t>(左), ID);
    if (!m_SQL输出.字段值数组.empty()) {
        m_SQL输出.插入成员(左);
    }
    选中删(ID);
    return true;
}

bool 搜索结果集::追加搜索结果(std::int32_t ID) {
    if (ID < 0 || !是否有效.load(std::memory_order_relaxed)) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (单文件评估器过期()) {
        return false;
    }
    if (结果直读默认) {
        选中删(ID);
        return true;
    }
    if (std::find(m_数组.begin(), m_数组.end(), ID) != m_数组.end()) {
        return false;
    }
    预留一条插入位_无锁();
    m_数组.push_back(ID);
    if (!m_SQL输出.字段值数组.empty()) {
        m_SQL输出.插入成员(m_数组.size() - 1);
    }
    选中删(ID);
    return true;
}

std::size_t 搜索结果集::批量移除文件ID(const std::vector<std::int32_t> &ID数组,
                                       const std::uint64_t *ID位图, std::size_t 位图字节数) {
    // 旧源 文件同步更新:1577-1596：写锁内只做结果行移除（删除_结果移除），
    // 宿主变化回调推迟到锁释放后 触发待定变化事件() 统一触发。
    // 行移除对齐原版 删除ID数组EX（vpkg_搜索结果.cpp:3738）：位图 O(1) 成员判断 +
    // 单遍原地压实 + SQL 批量删除索引成员；直读默认态只清选中位（零拷贝视图无需任何行操作）。
    if (ID数组.empty()) {
        return 0;
    }
    if (!同步文件变化.load(std::memory_order_relaxed) ||
        !是否有效.load(std::memory_order_relaxed)) {
        return 0;
    }
    if (用户输入类型 == 查询::搜索类型::Lua执行) {
        return 0;
    }
    const auto 位图测试 = [ID位图, 位图字节数](std::int32_t ID) -> bool {
        if (ID < 0 || ID位图 == nullptr) {
            return false;
        }
        const std::size_t 字节 = static_cast<std::size_t>(ID) / 8;
        if (字节 >= 位图字节数) {
            return false;
        }
        return (ID位图[字节 / 8] & (static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u))) != 0;
    };

    if (结果直读默认) {
        // 旧源 删除ID数组EX 直读默认分支：结果零拷贝直读库默认序（库侧行已移除，
        // 视图自动跟随），这里只清选中位——数组/SQL 无任何操作。
        // F-2：旧源 :3624-3637 直读分支的返回计数=ID列表条目数（恒>0，注释"仅用于>0
        // 判断"）→ 调用方恒触发 事件_文件发生变化；按"清掉的选中位"计数会让零选中
        // 的空词全库视图删文件后宿主收不到变化回调、视图已收缩而宿主停留旧行数。
        std::size_t 清除数 = 0;
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        for (const std::int32_t ID : ID数组) {
            if (位图测试(ID) && 选中删(ID)) {
                ++清除数;
            }
        }
        挂待变化通知(true);
        return ID数组.size();
    }

    std::size_t 移除数 = 0;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (m_SQL是否聚合查询) {
            return 0;
        }
        // 单遍原地压实（无临时向量/无哈希集）：位图 O(1) 判待删 + SQL 待删行号顺带收集
        const bool 收集SQL行号 = !m_SQL输出.字段值数组.empty();
        std::vector<std::size_t> 待删行号;
        if (收集SQL行号) {
            待删行号.reserve(ID数组.size());
        }
        std::size_t 写 = 0;
        for (std::size_t 读 = 0; 读 < m_数组.size(); ++读) {
            const std::int32_t ID = m_数组[读];
            if (位图测试(ID)) {
                ++移除数;
                选中删(ID);
                if (收集SQL行号) {
                    待删行号.push_back(读);
                }
                continue;
            }
            if (写 != 读) {
                m_数组[写] = ID;
            }
            ++写;
        }
        if (移除数 == 0) {
            return 0;
        }
        m_数组.resize(写);
        if (!m_SQL输出.字段值数组.empty() && !待删行号.empty()) {
            m_SQL输出.批量删除索引成员(待删行号);
        }
    }
    if (移除数 != 0) {
        挂待变化通知(true);
    }
    return 移除数;
}

bool 搜索结果集::触发待定变化事件() {
    // 原版 文件变化事件：锁外（原版持读锁）触发宿主变化回调；有待定时至多一次。
    if (!待变化通知.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }
    if (!是否有效.load(std::memory_order_relaxed)) {
        return false;
    }
    const bool 重置表项 = 待变化重置位.exchange(0u, std::memory_order_acq_rel) != 0;
    事件_文件发生变化(重置表项);
    return true;
}

bool 搜索结果集::追加部分结果(const std::vector<std::int32_t> &ID数组, std::int32_t 搜索指纹,
                              std::int32_t 已扫描数, std::int32_t 候选总数) {
    // 旧源 :2731 对象失效/直读默认态 → 拒绝
    if (!是否有效.load(std::memory_order_relaxed) || 结果直读默认) {
        return false;
    }
    // :2735 廉价短路：指纹已换代 → 新一轮搜索已在路上
    if (是否需要停止搜索(搜索指纹)) {
        return false;
    }
    std::size_t 新增 = 0;
    std::size_t 累计 = 0;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        // :2747 写锁内再复查一次指纹（指纹递增早于清空的竞态窗口：要么整批丢弃，要么丢在清空之前）
        if (是否需要停止搜索(搜索指纹)) {
            return false;
        }
        新增 = ID数组.size();
        m_数组.insert(m_数组.end(), ID数组.begin(), ID数组.end());
        累计 = m_数组.size();
    }
    // :2764 锁外触发增量事件（宿主按累计数量追加行，不要重排）
    事件_结果增量更新(搜索指纹, static_cast<std::int32_t>(新增),
                      static_cast<std::int32_t>(累计), 已扫描数, 候选总数);
    return true;
}

bool 搜索结果集::清空搜索结果(bool 释放内存) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_数组.clear();
    if (释放内存) {
        m_数组.shrink_to_fit();  // 旧源 :6016 释放大页；假=保留容量，下次搜索更快
        // D-232：SetSortField 灌入的整库候选序（4.7M×4B≈19MB）一并归还——
        // xjs_result_Clear(releaseMemory=true) 宣称释放内存，不能留 19MB 驻留；
        // 刷新查询顺序() 语义不变（下次排序重灌）。
        std::vector<std::int32_t>().swap(m_等待查询ID);
    }
    选中清();
    禁用创建更新.store(false, std::memory_order_relaxed);  // 旧源 :1164：结果集已空，保护无对象可保护
    m_Lua统计列.清空();  // 旧源 :1174 统计列隶属结果对象：清空结果连列名/值/文本字典一起清
    m_LUA排序列名.clear();  // 旧源 统计列_清空 :5360-5361：列排序回显随轮复位
    m_LUA排序升序 = false;
    Lua_是否列排序 = false;
    是否乱序 = false;
    结果直读默认 = false;
    // SQL 输出是上一轮查询的整表物化结果，不属于“下一轮可复用缓存”：新查询的捕获输出
    // 是独立的局部对象，执行完成后才 swap 进来，旧容量没有复用路径。GROUP BY 可达百万组，
    // 若跟随 释放内存=false 只 clear，上一轮峰值会一直钉在常驻内存里（空文本搜索开始时尤其明显）。
    // 故无论 释放内存 真假，这里都归还 SQL 输出容量；该参数只控制 ID 数组/候选序。
    m_SQL输出.清空(true);
    m_SQL排序列名.clear();
    m_SQL排序倒序.clear();
    m_SQL是否聚合查询 = false;
    // :1170-1172 错误区间随清空复位
    m_SQL错误信息.clear();
    m_SQL错误位置 = -1;
    m_SQL错误长度 = 0;
    return true;
}

void 搜索结果集::置结果直读默认(bool 值) {
    // 旧源 搜索结果:3788-3802：置真先在 m_互斥锁 内执行
    // m_数组.删除所有成员(真)，收缩到 0 容量并真正释放大页内存；置假只复位标记。
    // 不能只写 bool：事件_搜索完成 在直读态会跳过 m_数组.swap(ID数组)，
    // 若这里不收缩，上一轮搜索的整张结果数组会一直驻留，零拷贝优化只省了新拷贝、
    // 没省旧内存。vector::swap 是 C++ 侧保证释放容量的写法，等价于原版“删除所有成员(真)”。
    if (值) {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        std::vector<std::int32_t>().swap(m_数组);
    }
    结果直读默认 = 值;
}

bool 搜索结果集::物化结果数组() {
    // 旧源 搜索结果:3805-3826 物化结果数组：直读默认 → 库默认查询序复制为私有副本
    //（不改变集合/顺序）→ 结果直读默认=假；非直读原样保留返回假。
    // -4 即将搜索走本方法而非 清空搜索结果：脚本的 res.count/res.get/res.getall
    // 读到的必须是上一轮结果集，而不是空表。
    if (!结果直读默认) {
        return false;
    }
    std::vector<std::int32_t> 数组(直读默认数量 ? 直读默认数量() : 0);
    if (!数组.empty() && 直读默认复制ID) {
        // 直读回调内部自行持引擎读锁——与 复制全部ID 直读分支同款，不能在 m_互斥锁 内调用
        数组.resize(直读默认复制ID(数组.data(), 数组.size()));
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_数组.swap(数组);
    结果直读默认 = false;
    return true;
}

// ---------------------------------------------------------------------------
// Lua output 统计列薄壳（旧源 :5322-5414）

}  // namespace 迅捷搜::结果