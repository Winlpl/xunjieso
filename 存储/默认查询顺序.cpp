// 存储/默认查询顺序.cpp
// 默认序的核心维护：刷新/重置、延迟插入缓冲与两阶段归并、空闲暂存归还、删除下标定位与比较键。
#include "默认查询顺序.h"
#include "默认查询顺序内部.h"

#include "名字池.h"  // D-227②：平局键直接按文件名文本序（与名字池排序表同一套比较）
#include "../平台/平台.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>

namespace 迅捷搜::存储 {
namespace {

// 把暂存容量收缩到保留条数（不是清空）。旧缓冲区随临时对象析构真正还给分配器，
// 新的 m_暂存 保留 k默认序暂存保留条数 的容量，下一次同步无需重新扩容 19MB。
void 收缩暂存到保留条数(std::vector<std::int32_t> &暂存) {
    std::vector<std::int32_t> 保留;
    保留.reserve(k默认序暂存保留条数);
    暂存.swap(保留);
}

}  // namespace

默认查询顺序::默认查询顺序(const 默认排序行源 *源) : m_源(源) {}

bool 默认查询顺序::已构建() const { return m_已构建; }

// D-238：内存明细口径 —— 全部 vector 按容量计（m_段 是写入侧真相，m_ID 是它的扁平视图，
// 两份都要如实计入；空闲期由 空闲归还暂存 收缩 m_暂存，本容器不再需要乒乓缓冲）。
std::size_t 默认查询顺序::内存占用字节() const noexcept {
    std::size_t 段字节 = 0;
    for (const auto &段 : m_段) {
        段字节 += 段.capacity() * sizeof(std::int32_t);
    }
    return sizeof(*this) +
           (m_ID.capacity() + m_暂存.capacity() + m_待插入.capacity() + m_待删除ID.capacity()) *
               sizeof(std::int32_t) +
           段字节 + m_ID段号窄.capacity() * sizeof(std::uint8_t) +
           m_ID段号宽.capacity() * sizeof(std::uint16_t);
}

std::int32_t 默认查询顺序::取默认排序字段() const {
    return (m_源 != nullptr && m_源->有评分字段()) ? 0  // 排序类型.类型_文件评分 = 0
                                                  : 1;  // 排序类型.类型_文件名 = 1
}

bool 默认查询顺序::取默认排序方式() const {
    return (m_源 != nullptr && !m_源->有评分字段());  // 文件名 → 从小到大；评分 → 从大到小
}

// 旧源 :4500 数据库_刷新默认查询顺序
void 默认查询顺序::刷新() {
    // D-244：先置假再清数组。反序列化 在"落盘字段/方式与推导不符"时会带着 m_已构建=真 调本函数，
    // 若先 clear 后置假，中间窗口里读者会看到 true 直读半清空的 m_ID。
    m_已构建.store(false, std::memory_order_release);
    m_ID.clear();
    {
        std::lock_guard 暂存守卫(m_暂存锁);
        m_暂存.clear();
        m_暂存有效.store(false, std::memory_order_release);
    }
    m_待插入.clear();
    m_待插入集.clear();
    m_待删除ID.clear();
    m_归并待办 = false;
    m_归并删除集.clear();
    m_压实待办 = false;
    ++m_缓冲版本;
    m_排序字段 = 取默认排序字段();
    m_排序方式 = 取默认排序方式();
    // D-244：m_已构建 只在数组真正填好后才置真。原先在清空后立刻置真，另一个读者会在
    // 本线程 clear/reserve/push 期间看到 true 而跳过 m_构建锁，直读半成品 m_ID。
    if (m_源 == nullptr) {
        m_已构建 = true;
        return;
    }
    const std::size_t 槽数 = m_源->槽数();
    if (槽数 == 0) {
        m_已构建 = true;
        return;
    }

    // 原版 数据库_导出排序ID数组 先把主键/平局键提取到数组，再交给 TBB 并行排序；
    // 旧重构是单线程 std::sort，比较器每次比较都要走 3 个虚函数（评分/目录/名字序号），
    // 4.7M 行会放大成数亿次虚调用。这里改成一趟取键 + 并行排序，语义与原版一致：
    //   评分模式：主键降序（或升序）→ 平局键同方向；文件名模式：平局键升序。
    // 键布局：[16位评分名次][33位平局键]，足够覆盖目录位与 32 位名字序号。
    const bool 评分模式 = (m_排序字段 == 0);
    const bool 升序 = m_排序方式;
    std::vector<std::uint64_t> 排序键(槽数, 0);
    // 批量取键准备：真实行源建一次 槽→名次 临时表（约 12MB），把逐行对 3M 名字的
    // 二分查找（约 22 次随机文本比较/行）降为 O(1) 查表；假源走默认空表不受影响。
    std::vector<std::int32_t> 临时名次表;
    m_源->建立临时名次表(临时名次表);
    // 取键（行有效 + 目录/名字序/评分）是 6M 行的并行瓶颈；分块并行后各块只写自己的
    // 块ID[块号] 与互不相交的 排序键[ID]，无竞争；按块序合并后 m_ID 仍是 ID 升序。
    const std::size_t 块大小 = std::max<std::size_t>(4096, 槽数 / 256);
    const std::size_t 块数 = (槽数 + 块大小 - 1) / 块大小;
    std::vector<std::vector<std::int32_t>> 块ID(块数);
    tbb::parallel_for(std::size_t(0), 块数, [&](std::size_t 块号) {
        const std::int32_t 起 = static_cast<std::int32_t>(块号 * 块大小);
        const std::int32_t 止 =
            static_cast<std::int32_t>(std::min(块号 * 块大小 + 块大小, 槽数));
        auto &本地 = 块ID[块号];
        本地.reserve(static_cast<std::size_t>(止 - 起));
        for (std::int32_t ID = 起; ID < 止; ++ID) {
            bool 是目录 = false;
            std::int64_t 排序序号 = 0;
            std::int32_t 原始评分 = 0;
            if (!m_源->取排序行信息(ID, 临时名次表, 是目录, 排序序号, 原始评分, 评分模式)) {
                continue;
            }
            const std::uint64_t 平局 = 平局键(是目录, 排序序号);
            // 原版平局键的方向跟随“从小到大”：评分默认降序时，同分目录/名字序号也降序。
            const std::uint64_t 平局位 = 升序 ? 平局 : (平局键上限 - 平局);
            std::uint64_t 键 = 平局位;
            if (评分模式) {
                const std::uint16_t 归一 =
                    static_cast<std::uint16_t>(static_cast<std::int16_t>(原始评分) + 32768);
                const std::uint16_t 名次 =
                    升序 ? 归一 : static_cast<std::uint16_t>(0xFFFF - 归一);
                键 = (static_cast<std::uint64_t>(名次) << 48) | 平局位;
            }
            排序键[static_cast<std::size_t>(ID)] = 键;
            本地.push_back(ID);
        }
    });
    std::vector<std::int32_t>().swap(临时名次表);  // 取键完成即还，排序期不再占 12MB
    m_ID.reserve(槽数);
    for (const auto &块 : 块ID) {
        m_ID.insert(m_ID.end(), 块.begin(), 块.end());
    }
    std::vector<std::vector<std::int32_t>>().swap(块ID);  // 已并入 m_ID，排序前释放副本

    const auto 比较 = [&排序键](std::int32_t 甲, std::int32_t 乙) {
        return 排序键[static_cast<std::size_t>(甲)] < 排序键[static_cast<std::size_t>(乙)];
    };
    if (m_ID.size() >= 100000) {
        tbb::parallel_sort(m_ID.begin(), m_ID.end(), 比较);
    } else {
        std::sort(m_ID.begin(), m_ID.end(), 比较);
    }
    std::vector<std::uint64_t>().swap(排序键);  // 排序完成，重建分段前释放 50MB
    重建分段();          // 分段容器以这次的全量排序结果为基准
    if (!m_视图启用) {
        // 2026-12-14：全量重排的结果已由分段承接，视图未启用就当场还内存
        //（切排序字段后最常见：这一步原来会留下 20MB 的 m_ID）。
        m_ID.clear();
        m_ID.shrink_to_fit();
        m_段脏.store(false, std::memory_order_release);
    }
    m_已构建 = true;  // 数组已完整填好，读者此后直读安全
}

// 旧源 :4513 数据库_重置默认查询顺序
void 默认查询顺序::重置() {
    m_已构建 = false;
    m_ID.clear();
    m_段.clear();
    m_ID段号窄.clear();
    m_ID段号宽.clear();
    m_段版本.fetch_add(1, std::memory_order_release);  // 段清空：按行号取的游标失效
    m_段脏.store(false, std::memory_order_release);
    m_归并待办 = false;
    m_归并删除集.clear();
    m_压实待办 = false;
    {
        std::lock_guard 暂存守卫(m_暂存锁);
        m_暂存.clear();
        m_暂存有效.store(false, std::memory_order_release);
    }
    m_待插入.clear();
    m_待插入集.clear();
    m_待删除ID.clear();
    ++m_缓冲版本;
    m_排序字段 = -1;
    m_排序方式 = false;
}

// 旧源 :4524 数据库_默认查询_添加ID
void 默认查询顺序::添加ID(std::int32_t ID) {
    if (ID < 0 || m_源 == nullptr || !m_已构建 ||
        ID >= static_cast<std::int32_t>(m_源->槽数())) {
        return;
    }
    // 延迟插入：只进缓冲（O(1)）。旧实现这里二分 + vector::insert，470 万元素中间插入
    // 要 memmove ~19MB，实测单条 4.4ms —— 同步吞吐被压在 200~400 条/秒的真正原因。
    // 缓冲内去重由 m_待插入集 做 O(1)（原先线性扫缓冲：C 盘同步风暴里缓冲上千条时，
    // 每条新增都要几千次比较，单条成本被放大到几十上百微秒）。
    // 批末由 提交插入() 一次性归并。
    if (!m_待插入集.insert(ID).second) {
        return;
    }
    m_待插入.push_back(ID);
    ++m_缓冲版本;
    m_暂存有效.store(false, std::memory_order_release);  // 缓冲已变：已准备的暂存快照作废
}

// m_待插入 与 m_待插入集 的唯一对账口：两者内容必须始终一致。
void 默认查询顺序::重建待插入集() {
    m_待插入集.clear();
    m_待插入集.reserve(m_待插入.size() * 2 + 16);
    for (const std::int32_t ID : m_待插入) {
        m_待插入集.insert(ID);
    }
}

void 默认查询顺序::提交插入() {
    准备归并();
    确认归并();
    // 一步版归并（测试 / 保存 / 写锁路径）：调用方期待"返回后 取数组() 就是最新"，
    // 所以这里补一次物化。同步热路径走 准备+确认 两段，不在这里付 19MB 拷贝。
    同步视图();
}

// ── 分段容器（2026-12-14）───────────────────────────────────────────────
// 诊断自检：置环境变量 XJS_ORDER_CHECK=1 时在每次归并/压实后校验四条不变量，
// 生产默认关闭（一次全表扫描 ≈1ms）。不变量：
//  ① 段内按默认键有序  ② 段间有序（前段尾 ≤ 后段首）  ③ 无重复 ID
//  ④ ID→段号索引与段内容一致
void 默认查询顺序::自检分段(const char *阶段) const {
    static const bool 开关 = [] {
        std::string 值;
        if (!迅捷搜::平台::读取环境变量("XJS_ORDER_CHECK", 值)) return false;
        return !值.empty() && 值[0] != '0';
    }();
    if (!开关) {
        return;
    }
    const std::size_t 槽数 = 槽位数();
    std::vector<std::uint64_t> 已见((槽数 + 63) / 64, 0);
    std::size_t 总条数 = 0;
    for (std::size_t 段号 = 0; 段号 < m_段.size(); ++段号) {
        const auto &段 = m_段[段号];
        总条数 += 段.size();
        for (std::size_t i = 0; i < 段.size(); ++i) {
            const std::int32_t ID = 段[i];
            if (i > 0 && 排在前(段[i], 段[i - 1])) {
                std::fprintf(stderr, "[自检:%s] 段内乱序 段=%zu 位=%zu\n", 阶段, 段号, i);
                return;
            }
            if (ID >= 0 && static_cast<std::size_t>(ID) < 槽数) {
                const std::size_t 位 = static_cast<std::size_t>(ID);
                const std::uint64_t 掩码 = std::uint64_t{1} << (位 & 63u);
                if ((已见[位 >> 6] & 掩码) != 0) {
                    std::fprintf(stderr, "[自检:%s] 重复 ID=%d 段=%zu 位=%zu\n", 阶段, ID,
                                 段号, i);
                    return;
                }
                已见[位 >> 6] |= 掩码;
                const std::uint16_t 索引值 = 取段号(ID);
                if (索引值 != static_cast<std::uint16_t>(段号)) {
                    std::fprintf(stderr, "[自检:%s] 索引不符 ID=%d 索引=%u 实际段=%zu\n", 阶段, ID,
                                 索引值, 段号);
                    return;
                }
            }
        }
        if (段号 > 0 && !m_段[段号 - 1].empty() && !段.empty() &&
            排在前(段.front(), m_段[段号 - 1].back())) {
            std::fprintf(stderr, "[自检:%s] 段间乱序 段=%zu 前尾=%d 本首=%d\n", 阶段, 段号,
                         m_段[段号 - 1].back(), 段.front());
            return;
        }
    }
    if (m_视图启用 && 总条数 != m_ID.size() &&
        !m_段脏.load(std::memory_order_acquire)) {
        std::fprintf(stderr, "[自检:%s] 段总数 %zu != 视图 %zu（视图未标脏却不同步）\n", 阶段, 总条数,
                     m_ID.size());
    }
}
void 默认查询顺序::同步视图() {
    if (!m_视图启用) {
        // 没有读者（取数组 从未被调用）：段变更只清脏标志，**不摊平**。
        // 2026-12-14：生产读路径（搜索顺序源 / 宿主直读 / Lua / 按序拾取）全部直读分段，
        // 扁平视图不再是必需品；这里早退就把 19.5MB 常驻换成了 0。
        m_段脏.store(false, std::memory_order_release);
        return;
    }
    if (!m_段脏.load(std::memory_order_acquire)) {
        return;  // 段没变：视图就是最新的，零成本（空闲期搜索打的就是这条）
    }
    std::size_t 总数 = 0;
    for (const auto &段 : m_段) {
        总数 += 段.size();
    }
    // 从分段把 ID 按默认序摊平写入目标缓冲（调用方保证容量足够）。
    const auto 摊平 = [this](std::int32_t *目标) {
        std::size_t 写 = 0;
        for (const auto &段 : m_段) {
            if (!段.empty()) {
                std::memcpy(目标 + 写, 段.data(), 段.size() * sizeof(std::int32_t));
                写 += 段.size();
            }
        }
    };
    // 容量远超需求时换一块紧凑的（删掉大目录 / 重建后行数骤减）。
    // 阈值 1.25 倍、目标 1.125 倍：既收回虚高容量，又留出 12.5% 增长空间 ——
    // 收缩到贴边会让下一次插入立刻重新扩容，变成"缩-扩"抖动。
    // 旧实现用 clear+shrink_to_fit+reserve 把容量压到 0 再长回来，等于多一次全量搬运。
    if (m_ID.capacity() > 总数 + 总数 / 4) {
        // 用 insert 逐段追加而不是 resize(大)+resize(小)：后者会先把整块缓冲 memset 一遍，
        // 紧接着又被摊平覆盖，等于白做 20MB 写入。
        std::vector<std::int32_t> 紧凑;
        紧凑.reserve(总数 + 总数 / 8);
        for (const auto &段 : m_段) {
            if (!段.empty()) {
                紧凑.insert(紧凑.end(), 段.begin(), 段.end());
            }
        }
        m_ID.swap(紧凑);  // 旧容量随 紧凑 析构归还分配器
    } else {
        m_ID.resize(总数);
        摊平(m_ID.data());
    }
    m_段脏.store(false, std::memory_order_release);
    m_上次物化毫秒.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count(),
                          std::memory_order_release);
    自检分段("同步视图");
}

std::size_t 默认查询顺序::条目总数() const noexcept {
    std::size_t 合计 = 0;
    for (const auto &段 : m_段) {
        合计 += 段.size();
    }
    return 合计;
}

std::int32_t 默认查询顺序::按行号取(std::size_t 行号) const noexcept {
    // 线程局部游标：顺序遍历（宿主取一屏、Lua 逐条推进）永远命中当前段 → O(1)；
    // 跨段时只多扫后半段。版本号不符（段被同步线程改过）就从头定位，
    // 所以竞争下也只会退化为慢一点，不会返回错行。
    static thread_local std::uint64_t 缓存版本 = 0;
    static thread_local std::size_t 缓存段号 = 0;
    static thread_local std::size_t 缓存首行 = 0;
    const std::uint64_t 版本 = m_段版本.load(std::memory_order_acquire);
    std::size_t 段号 = 0;
    std::size_t 首行 = 0;
    if (缓存版本 == 版本 && 行号 >= 缓存首行) {
        段号 = 缓存段号;
        首行 = 缓存首行;
    }
    for (; 段号 < m_段.size(); ++段号) {
        const std::size_t 长度 = m_段[段号].size();
        if (行号 < 首行 + 长度) {
            缓存版本 = 版本;
            缓存段号 = 段号;
            缓存首行 = 首行;
            return m_段[段号][行号 - 首行];
        }
        首行 += 长度;
    }
    return -1;
}

std::size_t 默认查询顺序::复制范围(std::size_t 起始, std::int32_t *缓冲,
                                 std::size_t 容量) const noexcept {
    if (缓冲 == nullptr || 容量 == 0) {
        return 0;
    }
    // 先跳过起始之前的段，再顺序拷贝 —— 宿主一次取一屏（几十行），
    // 常见情况是单段内命中，最多跨两段。
    std::size_t 写 = 0;
    for (const auto &段 : m_段) {
        if (起始 >= 段.size()) {
            起始 -= 段.size();
            continue;
        }
        for (std::size_t i = 起始; i < 段.size() && 写 < 容量; ++i) {
            缓冲[写++] = 段[i];
        }
        起始 = 0;
        if (写 >= 容量) {
            break;
        }
    }
    return 写;
}

bool 默认查询顺序::视图可释放(std::int64_t 空闲毫秒) const noexcept {
    if (m_ID.capacity() == 0) {
        return false;  // 本来就没占内存
    }
    if (空闲毫秒 <= 0) {
        return true;
    }
    const std::int64_t 现在 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
    const std::int64_t 上次 = m_上次物化毫秒.load(std::memory_order_acquire);
    // 刚物化过 = 可能正在搜索/翻页，别立刻扔掉再重建。
    return 上次 == 0 || 现在 - 上次 >= 空闲毫秒;
}

bool 默认查询顺序::空闲释放视图(std::int64_t 空闲毫秒) {
    if (m_ID.capacity() == 0) {
        return false;
    }
    // 写锁内二次判闲：调用方在锁外判过一次（省一次写锁），但判完到真正释放之间
    // 搜索线程可能刚好物化并即将读视图。物化在写锁内刷新 m_上次物化毫秒，
    // 与本函数同锁互斥，所以这里再判一次就能保证"不会把别人刚建好的视图扔掉"。
    if (!视图可释放(空闲毫秒)) {
        return false;
    }
    // 置脏表示"视图不再是最新的"，让下一次 同步视图() 按需重建。
    // 不置脏就释放 = 拿空数组当有效数据（搜索直接漏空）。
    m_段脏.store(true, std::memory_order_release);
    // 同时取消"启用"：2026-12-14 起 取数组() 靠 m_视图启用 决定要不要当场摊平，
    // 只清数组不清标志会让下一次 取数组() 直接返回空（遗留读者会静默拿到 0 行）。
    m_视图启用 = false;
    std::vector<std::int32_t>().swap(m_ID);
    return true;
}

bool 默认查询顺序::空闲收缩分段() {
    // 只在写锁内调用：改的是 m_段 里各 vector 的 capacity，段内容与段号一律不动，
    // 所以 ID→段号索引、按行号取的游标（记段号+首行）都不受影响。
    bool 变化 = false;
    for (auto &段 : m_段) {
        const std::size_t 余量 = std::max<std::size_t>(段.size() / 32, 1024);
        const std::size_t 目标 = 段.size() + 余量;
        // 冗余没超过目标的 1/4 就不动：避免每轮空闲都白搬一次（30 秒节流仍会反复付拷贝成本）
        if (段.capacity() <= 目标 + 目标 / 4) {
            continue;
        }
        std::vector<std::int32_t> 新段;
        try {
            新段.reserve(目标);
        } catch (...) {
            // 空闲收缩尽力而为：分配失败就停手（后面更大的段更没戏），
            // 但前面已收缩的段必须走到统一出口自增版本号——不能在这里 return。
            break;
        }
        新段.assign(段.begin(), 段.end());
        段.swap(新段);
        变化 = true;
    }
    if (变化) {
        // 段内容没变、只是容量变了：版本号仍要自增，让按行号取的线程局部游标重算首行
        // （游标缓存的是"段号 + 首行偏移"，容量变化不影响它对，但重算一次更保险）。
        m_段版本.fetch_add(1, std::memory_order_release);
    }
    return 变化;
}

void 默认查询顺序::重建ID段号() {
    const std::size_t 槽 = 槽位数();
    const std::size_t 段数 = m_段.size();
    if (段数 <= k段数上限窄) {
        // 窄表：段号 0..253 压进 1 字节，255 作无效（512 万行 4.89MB）
        if (!m_ID段号宽.empty()) {
            std::vector<std::uint16_t>().swap(m_ID段号宽);
        }
        m_ID段号窄.assign(槽, static_cast<std::uint8_t>(0xFF));
        for (std::size_t 段号 = 0; 段号 < 段数; ++段号) {
            for (const std::int32_t ID : m_段[段号]) {
                if (ID >= 0 && static_cast<std::size_t>(ID) < 槽) {
                    m_ID段号窄[static_cast<std::size_t>(ID)] = static_cast<std::uint8_t>(段号);
                }
            }
        }
        return;
    }
    // 宽表：段数超过 254（2000 万行 610 段）。段容量保持 32768，扩张只发生在索引宽度上。
    if (!m_ID段号窄.empty()) {
        std::vector<std::uint8_t>().swap(m_ID段号窄);
    }
    m_ID段号宽.assign(槽, k无效段号);
    for (std::size_t 段号 = 0; 段号 < 段数 && 段号 < k段数上限宽; ++段号) {
        for (const std::int32_t ID : m_段[段号]) {
            if (ID >= 0 && static_cast<std::size_t>(ID) < 槽) {
                m_ID段号宽[static_cast<std::size_t>(ID)] = static_cast<std::uint16_t>(段号);
            }
        }
    }
}

std::size_t 默认查询顺序::段内找ID(std::size_t 段号, std::int32_t ID) const {
    if (段号 >= m_段.size()) {
        return SIZE_MAX;
    }
    const auto &段 = m_段[段号];
    // 同键行聚在等键邻域里；从邻域起点顺扫，键一变即收工
    std::size_t 左 = 0;
    std::size_t 右 = 段.size();
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (排在前(段[中], ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    for (std::size_t i = 左; i < 段.size(); ++i) {
        if (段[i] == ID) {
            return i;
        }
        if (排在前(段[i], ID) || 排在前(ID, 段[i])) {
            break;
        }
    }
    return SIZE_MAX;
}

bool 默认查询顺序::段内摘除(std::int32_t ID) {
    const std::uint16_t 段号 = 取段号(ID);
    if (段号 == k无效段号 || 段号 >= m_段.size()) {
        return false;
    }
    auto &段 = m_段[段号];
    // **不能用键序二分找**：删除事件到来时那一行可能已经被释放，排在前() 读的是无效行，
    // 二分出来的位置不可信。这里按值线性找（128KB 顺序扫 ≈ 5~10µs），与行是否有效无关。
    std::size_t 位 = SIZE_MAX;
    for (std::size_t i = 0; i < 段.size(); ++i) {
        if (段[i] == ID) {
            位 = i;
            break;
        }
    }
    if (位 == SIZE_MAX) {
        // 索引说在这一段、段里却没有：索引与段不一致。不清索引 —— 清了就再也定位不到，
        // 那行会永久留在默认序里变成悬空行；交给调用方的整表兜底收掉。
        return false;
    }
    置ID段号(ID, k无效段号);
    段.erase(段.begin() + static_cast<std::ptrdiff_t>(位));
    return true;
}

void 默认查询顺序::重建分段() {
    m_段.clear();
    if (!m_ID.empty()) {
        // 段数不能超过宽表上限（65534 段 = 65534×32768 ≈ 21.47 亿行）：超了才翻倍段容量。
        // 254~65534 段之间不翻（索引换 uint16 即可），段容量恒定 32768 = 128KB/段，
        // 单条插入的 memmove 恒为 ~64KB（≈8µs）—— 2000 万行也保持这个成本。
        while ((m_ID.size() + m_段容量 - 1) / m_段容量 > k段数上限宽) {
            m_段容量 *= 2;
        }
        const std::size_t 段数 = (m_ID.size() + m_段容量 - 1) / m_段容量;
        m_段.resize(段数);
        for (std::size_t i = 0; i < 段数; ++i) {
            const std::size_t 起 = i * m_段容量;
            const std::size_t 止 = std::min(起 + m_段容量, m_ID.size());
            m_段[i].assign(m_ID.begin() + 起, m_ID.begin() + 止);
        }
    }
    重建ID段号();
    m_段版本.fetch_add(1, std::memory_order_release);
    m_段脏.store(false, std::memory_order_release);
}

void 默认查询顺序::段容量翻倍重建() {
    // 段拼接顺序就是默认序，所以先把段摊平成一条序列（临时借用 m_ID），再以它为准重切。
    std::size_t 总数 = 0;
    for (const auto &段 : m_段) {
        总数 += 段.size();
    }
    std::vector<std::int32_t> 全部;
    全部.reserve(总数);
    for (const auto &段 : m_段) {
        if (!段.empty()) {
            全部.insert(全部.end(), 段.begin(), 段.end());
        }
    }
    m_段容量 *= 2;
    m_ID.swap(全部);
    重建分段();
    if (!m_视图启用) {
        m_ID.clear();
        m_ID.shrink_to_fit();
    }
}

std::size_t 默认查询顺序::段定位(std::int32_t ID) const {
    std::size_t 左 = 0;
    std::size_t 右 = m_段.size();
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (排在前(m_段[中].back(), ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    return 左 < m_段.size() ? 左 : m_段.size() - 1;
}

void 默认查询顺序::段插入(std::int32_t ID) {
    if (m_段.empty()) {
        m_段.emplace_back();
        m_段.back().push_back(ID);
        // 空分段重新起第一段：索引必须同步建立，否则后续按索引删除会漏摘（悬空行）。
        置ID段号(ID, 0);
        m_段版本.fetch_add(1, std::memory_order_release);
        return;
    }
    const std::size_t 段号 = 段定位(ID);
    auto &段 = m_段[段号];
    std::size_t 左 = 0;
    std::size_t 右 = 段.size();
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (排在前(段[中], ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    // 等键邻域查重：同键行（同分同名，如成千上万个 desktop.ini）会聚成一段，
    // 且可能跨段边界 —— 本段落点之后 + 下一段开头都要看，否则同一 ID 会被插两次。
    for (std::size_t i = 左; i < 段.size(); ++i) {
        if (段[i] == ID) {
            置ID段号(ID, static_cast<std::uint16_t>(段号));  // 判重命中：顺手补齐索引，避免索引空着
            return;
        }
        if (排在前(段[i], ID) || 排在前(ID, 段[i])) {
            break;
        }
    }
    if (段号 + 1 < m_段.size()) {
        const auto &下段 = m_段[段号 + 1];
        for (std::size_t i = 0; i < 下段.size(); ++i) {
            if (下段[i] == ID) {
                置ID段号(ID, static_cast<std::uint16_t>(段号 + 1));
                return;
            }
            if (排在前(下段[i], ID) || 排在前(ID, 下段[i])) {
                break;
            }
        }
    }
    段.insert(段.begin() + static_cast<std::ptrdiff_t>(左), ID);
    if (段号 < k段数上限宽) {
        置ID段号(ID, static_cast<std::uint16_t>(段号));
    }
    m_段版本.fetch_add(1, std::memory_order_release);  // 段内容变了：按行号取的游标失效
    if (段.size() > m_段容量 * 2) {
        分裂段(段号);
    }
}

void 默认查询顺序::分裂段(std::size_t 段号) {
    auto &段 = m_段[段号];
    const std::size_t 半 = 段.size() / 2;
    std::vector<std::int32_t> 后半(段.begin() + static_cast<std::ptrdiff_t>(半), 段.end());
    段.resize(半);
    // 前半原本为容纳 2×容量 涨过容，分裂后立刻还回去（128KB/段，分裂本身很罕见）
    段.shrink_to_fit();
    const std::size_t 原段数 = m_段.size();
    const std::uint16_t 新段号 = static_cast<std::uint16_t>(段号 + 1);
    m_段.insert(m_段.begin() + static_cast<std::ptrdiff_t>(段号) + 1, std::move(后半));
    // 段号索引的维护口径：m_段.insert 会让"段号+1 及之后"的段整体后移一位。
    //  · 在末尾追加（段号+1 == 原段数）：只有新的后半段是新的，其余段号不变 → 只改这半段；
    //  · 在中间插入：后面每段的段号都要 +1，逐段改是 O(N)，只能整体重建。
    //    漏掉这一条 = 后半边所有行的索引少 1，删除时定位到错误段 → 摘不掉 → 悬空行。
    if (m_段.size() > k段数上限宽) {
        // 段数超过宽表上限（65534 段 = 21.47 亿行）：才翻倍段容量整体重切。
        段容量翻倍重建();
        return;
    }
    if (!用宽索引() && m_段.size() > k段数上限窄) {
        // 段数跨过 254：窄表（uint8）装不下，整表换成宽表（uint16），段容量不变。
        重建ID段号();
        return;
    }
    if (新段号 >= k无效段号) {
        重建ID段号();  // 理论上到不了这里（上一句已兜住），保留作极端规模的安全网
    } else if (段号 + 1 == 原段数) {
        for (const std::int32_t ID : m_段[段号 + 1]) {
            置ID段号(ID, 新段号);
        }
    } else {
        重建ID段号();
    }
}

void 默认查询顺序::段剔除(const std::unordered_set<std::int32_t> &删除集) {
    if (删除集.empty() || m_段.empty()) {
        return;
    }
    // 两条路：删除集小 → 按 ID 索引逐条段内摘除（每条 O(段容量)≈10µs）；
    // 删除集大到超过"段数"量级 → 单遍扫描全表更划算（O(N)≈1.2ms，与旧实现同价）。
    // 索引路径只要出现"索引指向的段里没有这个 ID"（= 索引不可信），立刻整体退回全扫，
    // 宁可多付一次 O(N) 也绝不留悬空行 —— 正确性不能建立在索引一定准确之上。
    const std::size_t 段数 = m_段.size();
    bool 需要整表 = 删除集.size() > 段数;
    bool 段变短 = false;
    if (!需要整表) {
        for (const std::int32_t ID : 删除集) {
            if (取段号(ID) == k无效段号) {
                continue;  // 本来就不在默认序里（幽灵 ID / 已删过）
            }
            if (!段内摘除(ID)) {
                需要整表 = true;  // 索引与段不一致：整表兜底
                break;
            }
            段变短 = true;
        }
    }
    if (需要整表) {
        std::vector<std::int32_t> 留存;
        for (auto &段 : m_段) {
            留存.clear();
            留存.reserve(段.size());
            for (const std::int32_t ID : 段) {
                if (删除集.find(ID) == 删除集.end()) {
                    留存.push_back(ID);
                } else {
                    置ID段号(ID, k无效段号);
                }
            }
            if (留存.size() != 段.size()) {
                段.swap(留存);  // 只有真删到东西的段才重写（多数段原样保留）
                段变短 = true;
            }
        }
    }
    if (!段变短) {
        return;
    }
    // 段变了就必须置脏：否则调用方紧跟的 同步视图() 会因"没脏"直接空转，
    // 扁平视图留着已删行 → 宿主直读拿到已释放行（实测就是这么漏的）。
    m_段脏.store(true, std::memory_order_release);
    m_段版本.fetch_add(1, std::memory_order_release);  // 按行号取的游标失效
    // 空段移除会让后面的段号整体 -1：直接重建索引（只在真出现空段时付一次 O(N)）
    const std::size_t 前段数 = m_段.size();
    m_段.erase(std::remove_if(m_段.begin(), m_段.end(),
                              [](const std::vector<std::int32_t> &段) { return 段.empty(); }),
               m_段.end());
    if (m_段.size() != 前段数) {
        重建ID段号();
    }
}

void 默认查询顺序::准备归并() {
    m_暂存有效.store(false, std::memory_order_release);
    if (m_待插入.empty() && m_待删除ID.empty()) {
        // 清掉上一次未确认的陈旧待办，避免之后误用旧删除集。
        m_归并待办 = false;
        m_归并删除集.clear();
        return;
    }
    if (!m_已构建) {
        m_待插入.clear();
        m_待插入集.clear();
        m_待删除ID.clear();
        m_归并待办 = false;
        m_归并删除集.clear();
        ++m_缓冲版本;
        return;
    }
    // 1) 待删除 ID 建集合（通常 < 1024 项）
    std::unordered_set<std::int32_t> 删除集;
    if (!m_待删除ID.empty()) {
        删除集.reserve(m_待删除ID.size() * 2);
        for (const std::int32_t ID : m_待删除ID) {
            删除集.insert(ID);
        }
    }
    // 2b) 待插入 ID 集合 = m_待插入集（O(1) 去重维护）；同一 ID 可能已在主数组里
    //     （重复添加 / 修改时间变化后重插）：旧实例的键已经变了，必须**先从段里摘掉**，
    //     否则 段插入 会在错误的老位置上判重跳过，默认序就按老键排着了。
    //     旧实现靠每批整表重建掩盖了这件事；分段版只在"这一批真有重插"时才付一次 O(N) 段剔除，
    //     纯新建文件的批次（同步的常态）完全不碰 19MB。
    for (const std::int32_t ID : m_待插入) {
        if (ID < 0) {
            continue;
        }
        if (删除集.find(ID) != 删除集.end()) {
            continue;  // 已在本批删除集里：段剔除 时一并摘掉，不必重复判断
        }
        if (取段号(ID) != k无效段号) {
            删除集.insert(ID);  // 老实例摘掉，稍后按当前键重新插入
        }
    }
    // 3) 缓冲按默认序键排序 —— 段插入要求缓冲键单调（同段内落点单调，memmove 才不来回折返）。
    std::sort(m_待插入.begin(), m_待插入.end(),
              [this](std::int32_t 甲, std::int32_t 乙) { return 排在前(甲, 乙); });
    重建待插入集();

    // 2026-12-14 分段有序容器：归并不再整表重建 19MB 暂存。
    // 准备阶段只做 O(M log M) 的"排序 + 建删除集"，真正的写入在 确认归并 里按段完成
    // （每段最多 memmove 128KB）。原实现每批都要把 470 万条整份拷进 m_暂存（≈3.2ms），
    // 空闲期每来 2~3 条事件就付一次，是同步线程 CPU 的绝对大头。
    m_归并删除集 = std::move(删除集);
    m_归并版本 = m_缓冲版本;
    m_归并待办 = true;
}

bool 默认查询顺序::确认归并() {
    if (!m_归并待办) {
        return false;
    }
    if (m_归并版本 != m_缓冲版本) {
        // 准备归并（读锁）与确认归并（写锁）之间另一写者改过缓冲：旧删除集已过期，
        // 直接作废并保留全部缓冲，由调用方重新准备 + 确认；绝不能拿旧删除集清空新缓冲。
        m_归并待办 = false;
        m_归并删除集.clear();
        return false;
    }
    m_归并待办 = false;
    if (!m_已构建) {
        m_待插入.clear();
        m_待插入集.clear();
        m_待删除ID.clear();
        m_归并删除集.clear();
        ++m_缓冲版本;
        return false;
    }
    // 顺序必须与旧整表重建一致：**先按删除集滤掉旧行，再插入新行**。
    // 反了就出 bug —— 同一批里"删了又加"的 ID 会在插入时被判重跳过，随后被剔除掉（实测丢行）。
    if (!m_归并删除集.empty()) {
        // 剔除是 O(N) 单遍扫描，只改真删到东西的段；纯新建文件的批次（同步的常态）走不到这里。
        段剔除(m_归并删除集);
    }
    // 新增：逐个按段二分插入（O(段容量)，不再 O(成员数)）
    for (const std::int32_t ID : m_待插入) {
        段插入(ID);
    }
    // 只要有插入就必须标脏 —— 不能指望 段剔除 一定置脏：
    // 删除集里全是"幽灵 ID"（行早没了）时 段剔除 会提前返回，此时若新行已插入却没人置脏，
    // 后面的 同步视图() 会以为"不用物化"而空转，视图就永远少这几行（实测少 1 条）。
    if (!m_待插入.empty()) {
        m_段脏.store(true, std::memory_order_release);
    }
    if (!m_归并删除集.empty()) {
        // 含删除（或含"键已变的老实例重插"）：立刻走一次 同步视图()。
        // 视图启用时它真物化；2026-12-14 起生产读路径（搜索顺序源 / 宿主直读 / Lua /
        // 按序拾取）全部直读分段，视图默认不启用，这里只清脏标志（成本接近 0）。
        // 保留这个调用的理由：一旦有读者启用视图（取数组 / 测试），删除必须立刻反映，
        // 不能让脏标志长期挂着 —— 那样每个读入口都要真付一次 2.5ms 重建
        // （实测 a65469e 109~218ms vs 延后物化 2468~4812ms）。
        同步视图();
    }
    m_归并删除集.clear();
    m_待插入.clear();
    m_待插入集.clear();
    m_待删除ID.clear();
    ++m_缓冲版本;
    m_最后提交时刻 = std::chrono::steady_clock::now();  // D-236：空闲归还判闲依据
    自检分段("确认归并");
    return true;
}

// D-236：空闲归还暂存容量（见 头文件注释）。风暴期恒返回假（容量继续复用）。
bool 默认查询顺序::空闲归还暂存(bool 队列已空) {
    // D-244：本方法由同步消费线程在**不持引擎锁**的空闲分支调用，必须与写锁路径的
    // 准备归并/准备压实/确认归并/确认压实 在 m_暂存锁 上互斥（否则 clear/swap 同一 vector）。
    std::lock_guard 暂存守卫(m_暂存锁);
    if (m_暂存.empty() && m_暂存.capacity() <= k默认序暂存保留条数) {
        return false;  // 已在保留水位内，无需归还
    }
    if (!m_暂存.empty() || m_暂存有效.load(std::memory_order_acquire)) {
        return false;  // 归并/压实进行中：容量正被复用
    }
    // 还有未归并的延迟变动时不能把暂存还掉：下一次准备归并仍需要这块缓冲。
    if (!m_待插入.empty() || !m_待删除ID.empty()) {
        return false;
    }
    // 消费队列已空 = 没有积压事件，直接归还；这是比“距上次提交 5 秒”更准的空闲信号。
    // 队列非空（含队首仍在时间窗口内）时仍走 5 秒判闲，风暴期保留容量复用。
    if (!队列已空 && m_最后提交时刻.time_since_epoch().count() != 0 &&
        std::chrono::steady_clock::now() - m_最后提交时刻 <
            std::chrono::seconds(5)) {
        return false;  // 风暴期：保留容量复用（D-224 设计）
    }
    // 不全部归还：保留 10000 条容量（40KB），下一次同步直接复用，不重新扩容。
    // 旧缓冲区由临时 vector 析构真正 delete 回分配器（shrink_to_fit 不保证归还）。
    收缩暂存到保留条数(m_暂存);
    return true;
}

bool 默认查询顺序::加载后归还暂存() {
    std::lock_guard 暂存守卫(m_暂存锁);
    if (m_暂存有效.load(std::memory_order_acquire) || !m_暂存.empty()) {
        return false;  // 归并/压实进行中：不能动
    }
    if (m_暂存.capacity() <= k默认序暂存保留条数) {
        return false;  // 已在保留水位内，无需归还
    }
    // 加载后也只收缩到保留水位，保留 10000 条供启动后的第一次同步复用。
    收缩暂存到保留条数(m_暂存);
    return true;
}

void 默认查询顺序::删除ID(std::int32_t ID) {
    if (ID < 0 || !m_已构建) {
        return;
    }
    // 新行还在延迟缓冲里没进主数组：直接从缓冲摘掉（添加后立刻删除的常见情形）。
    // 先在集合里 O(1) 判存在，再从缓冲里摘（这条路径罕见，向量内线性找可接受）。
    if (m_待插入集.erase(ID) > 0) {
        for (auto 迭代 = m_待插入.begin(); 迭代 != m_待插入.end(); ++迭代) {
            if (*迭代 == ID) {
                m_待插入.erase(迭代);
                break;
            }
        }
        m_暂存有效.store(false, std::memory_order_release);
        // 重复添加时该 ID 的旧实例仍在主数组里（添加缓冲去重只针对缓冲本身）。
        // 只摘缓冲、不记删除，本次删除会在默认序里留下一条已释放/已改键的旧条目
        //（实测：重复添加 + 删除后数组多出该 ID，搜索结果会重复/出现已删文件）。
        if (查找ID下标(ID) != SIZE_MAX) {
            m_待删除ID.push_back(ID);
        }
        ++m_缓冲版本;
        return;
    }
    m_待删除ID.push_back(ID);  // O(1)，批末归并时统一剔除
    ++m_缓冲版本;
    m_暂存有效.store(false, std::memory_order_release);  // 缓冲已变：已准备的暂存快照作废
}

// 旧源 :4590 数据库_默认查询_删除ID数组EX
void 默认查询顺序::删除ID数组(const std::vector<std::int32_t> &IDs) {
    for (std::int32_t ID : IDs) {
        删除ID(ID);
    }
}


std::size_t 默认查询顺序::查找ID下标(std::int32_t ID) const {
    if (m_源 == nullptr || !m_已构建 || m_段.empty()) {
        return SIZE_MAX;
    }
    // D-447 的分段版：先二分段号（≈log 段数 = 8 次比较），再累加前缀条数（≤段数 次加法），
    // 最后段内二分（≈log 段容量 = 15 次）。总比较量与原来的扁平二分（≈23 次）同量级，
    // 但读的是分段结构 —— 即使扁平视图还没物化，这里也一定是**最新**的默认序。
    std::size_t 左 = 0;
    std::size_t 右 = m_段.size();
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (排在前(m_段[中].back(), ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    if (左 >= m_段.size()) {
        return SIZE_MAX;  // 比最后一段的尾元素还靠后：不在默认序里
    }
    std::size_t 基 = 0;
    for (std::size_t i = 0; i < 左; ++i) {
        基 += m_段[i].size();
    }
    const auto &段 = m_段[左];
    std::size_t lo = 0;
    std::size_t hi = 段.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (排在前(段[mid], ID)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    // 等键邻域：键相同时 排在前 双向为假；键一变即邻域结束
    for (std::size_t i = lo; i < 段.size(); ++i) {
        if (段[i] == ID) {
            return 基 + i;
        }
        const std::int32_t 当前 = 段[i];
        if (排在前(当前, ID) || 排在前(ID, 当前)) {
            break;
        }
    }
    return SIZE_MAX;
}

bool 默认查询顺序::排在前(std::int32_t 甲, std::int32_t 乙) const noexcept {
    if (m_源 == nullptr) {
        return 甲 < 乙;
    }
    if (m_排序字段 == 0) {  // 评分模式：方向由 m_排序方式 决定（默认降序）
        const std::int32_t 分甲 = m_源->取评分(甲);
        const std::int32_t 分乙 = m_源->取评分(乙);
        if (分甲 != 分乙) {
            return m_排序方式 ? (分甲 < 分乙) : (分甲 > 分乙);
        }
    }
    // D-227②：平局键 = (目录权重, 文件名文本序)。名字池的文本唯一，名次序与文本序等价，
    // 所以这里直接比文本，不再读"槽→名次"表 —— 同步期每新增一个名字都要维护名次，
    // 那是每条事件一次 O(名字数) 的隐性开销（原版比较走的就是文本指针比较）。
    const std::uint64_t 目甲 = m_源->是目录(甲) ? 1u : 0u;
    const std::uint64_t 目乙 = m_源->是目录(乙) ? 1u : 0u;
    if (目甲 != 目乙) {
        return m_排序方式 ? (目甲 < 目乙) : (目甲 > 目乙);
    }
    const std::string_view 名甲 = m_源->取文件名文本(甲);
    const std::string_view 名乙 = m_源->取文件名文本(乙);
    if (名甲.empty() || 名乙.empty()) {
        // 行源没给文本（测试假源/异常行）：退回旧的名次口径
        const std::uint64_t 键甲 = 平局键(*m_源, 甲);
        const std::uint64_t 键乙 = 平局键(*m_源, 乙);
        if (键甲 == 键乙) {
            return false;
        }
        return m_排序方式 ? (键甲 < 键乙) : (键甲 > 键乙);
    }
    if (名甲 == 名乙) {
        return false;
    }
    // P0-3：名次口径与原版一致（名字池排序表降序 → 名次越小名字越大），方向跟随 从小到大：
    //   升序（m_排序方式=真）→ 名次小者前 = 名字大者前 = Z→A；
    //   降序（假）→ 名字小者前 = A→Z。
    return m_排序方式 ? 迅捷搜::存储::名字池::文件名排在前(名乙, 名甲) : 迅捷搜::存储::名字池::文件名排在前(名甲, 名乙);
}

}  // namespace 迅捷搜::存储
