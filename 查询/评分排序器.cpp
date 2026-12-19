// 查询/评分排序器.cpp
// 旧源：src/搜索结果:481-850 `类 运行时评分排序器`（逐段照搬，含 :644/:801 的 -1 映射防御）
#include "评分排序器.h"

#include <algorithm>
#include <numeric>
#include <unordered_map>

namespace 迅捷搜::查询 {
namespace {

// 按排序下标在原地重排：new[i] = old[下标[i]]（下标须是 0..N-1 的排列）。
// 沿环循环置换，省掉 结果数×4B 的临时数组与一次整表搬移。
template <class 下标向量>
void 按排序下标原地重排(std::vector<std::int32_t> &数据, 下标向量 &下标) {
    const std::size_t 总数 = 数据.size();
    for (std::size_t 起 = 0; 起 < 总数; ++起) {
        if (static_cast<std::size_t>(下标[起]) == 起) {
            continue;  // 原位不动，或本环之前已处理（下标已复位成自身）
        }
        const std::int32_t 暂存 = 数据[起];
        std::size_t 位 = 起;
        while (true) {
            const std::size_t 源位 = static_cast<std::size_t>(下标[位]);
            下标[位] = static_cast<std::int32_t>(位);  // 环内已处理标记，外层不再重复置换
            if (源位 == 起) {
                break;
            }
            数据[位] = 数据[源位];
            位 = 源位;
        }
        数据[位] = 暂存;
    }
}

// 后缀比较：ASCII 折大小写（配置里写 "jpg" 也能命中 "IMG.JPG"）
bool 后缀相等(std::string_view 甲, std::string_view 乙) noexcept {
    if (甲.size() != 乙.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 甲.size(); ++i) {
        char 左 = 甲[i];
        char 右 = 乙[i];
        if (左 >= 'A' && 左 <= 'Z') {
            左 = static_cast<char>(左 + 32);
        }
        if (右 >= 'A' && 右 <= 'Z') {
            右 = static_cast<char>(右 + 32);
        }
        if (左 != 右) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool 取名字后缀(std::string_view 名字, std::string_view &后缀) noexcept {
    // 从尾部找第一个 '.'：点自身不算后缀，点在末尾或没有点都返回假
    std::size_t 位置 = 名字.size();
    while (位置 > 0) {
        --位置;
        if (名字[位置] == '.') {
            if (位置 + 1 >= 名字.size()) {
                return false;
            }
            后缀 = 名字.substr(位置 + 1);
            return true;
        }
    }
    return false;
}

std::int32_t 运行时评分排序器::添加路径(std::string_view 路径, std::int16_t 分数) {
    评分规则项 项;
    项.匹配值 = std::string(路径);
    项.增减分数 = 分数;
    项.ID = m_ID.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_路径数组.push_back(项);
    return m_路径数组.back().ID;
}

std::int32_t 运行时评分排序器::添加后缀(std::string_view 后缀文本, std::int16_t 分数) {
    评分规则项 项;
    项.匹配值 = std::string(后缀文本);
    项.增减分数 = 分数;
    项.ID = m_ID.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_后缀数组.push_back(项);
    return m_后缀数组.back().ID;
}

bool 运行时评分排序器::是否需要二次排序() const noexcept {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return !m_路径数组.empty() || !m_后缀数组.empty();
}

std::size_t 运行时评分排序器::路径规则数() const noexcept {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_路径数组.size();
}

std::size_t 运行时评分排序器::后缀规则数() const noexcept {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_后缀数组.size();
}

void 运行时评分排序器::清空() {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_路径数组.clear();
    m_后缀数组.clear();
}

bool 运行时评分排序器::排序(const 评分来源 &来源, const 评分排序条件 &条件,
                           std::vector<std::int32_t> &ID数组, 平台::线程池 &池,
                           平台::任务组 &组) const {
    // 旧源 :535-558 守卫链（顺序照旧）
    if (!是否需要二次排序()) {
        return false;
    }
    if (条件.用户输入是SQL语句) {
        return false;
    }
    if (ID数组.empty()) {
        return false;
    }
    if (条件.Lua列排序) {
        return false;
    }
    if (条件.当前排序字段 != 0) {  // 0 = 排序字段::文件评分
        return false;
    }
    if (!来源.文件评分字段存在()) {
        return false;
    }
    if (组.是否已取消()) {
        return false;
    }

    const std::size_t 结果数量 = ID数组.size();

    // 名次表惰性建表必须在并行区外单线程完成：否则下方平局并行循环里多 worker 同时
    // 见 m_映射.empty() → 并发 assign 同一 vector = UB（或读到半建表）。
    来源.预建排序序号();

    // 旧源 :573-584 ID → 结果数组下标映射 + 提取原始分数（两条都是并行）
    // D-226：只有登记了路径规则才需要 ID→下标 映射（18MB@470万槽，纯后缀规则时不再白占）
    std::vector<std::int16_t> 分数数组(结果数量, 0);
    std::vector<std::int32_t> ID到索引;
    // 规则快照：m_路径数组/m_后缀数组 受 m_互斥锁 保护，读取必须在锁内完成；
    // 原实现在并行区前无锁读 empty() = 数据竞争（写线程持锁 push_back 可能搬迁缓冲）。
    // 快照后整段加分/排序不再持锁，路径子树 BFS 也不会长时间阻塞宿主添加规则。
    std::vector<评分规则项> 路径规则;
    std::vector<评分规则项> 后缀规则;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        路径规则 = m_路径数组;
        后缀规则 = m_后缀数组;
    }
    const bool 有路径规则 = !路径规则.empty();
    if (有路径规则) {
        ID到索引.assign(来源.取槽数(), -1);
    }
    平台::并行循环(池, 组, 0, 结果数量, [&](std::size_t 索引) {
        const std::int32_t 当前ID = ID数组[索引];
        if (有路径规则 && 当前ID >= 0 && static_cast<std::size_t>(当前ID) < ID到索引.size()) {
            ID到索引[static_cast<std::size_t>(当前ID)] = static_cast<std::int32_t>(索引);
        }
        分数数组[索引] = 来源.取文件评分(当前ID);
    });

    std::int32_t 数量 = 0;
    {
        // 旧源 :589-593 _增加目录评分
        if (!路径规则.empty()) {
            for (const 评分规则项 &项 : 路径规则) {
                const std::int32_t 目录ID = 来源.取文件路径ID(项.匹配值);
                if (目录ID == -1) {
                    continue;  // 没有找到这个目录
                }
                const std::int32_t 索引 = (static_cast<std::size_t>(目录ID) < ID到索引.size())
                                             ? ID到索引[static_cast<std::size_t>(目录ID)]
                                             : -1;
                if (索引 != -1) {  // 这个 ID 在搜索结果里面
                    分数数组[static_cast<std::size_t>(索引)] =
                        评分加分(分数数组[static_cast<std::size_t>(索引)], 项.增减分数);
                }
                // 子链 BFS 回调遍历整棵子树（O(子树行数)），边走边加分不取中间数组
                const std::int16_t 增加分数 = 项.增减分数;
                来源.遍历子树(目录ID, [&分数数组, &ID到索引, 增加分数](std::int32_t 子ID) -> std::int32_t {
                    if (子ID < 0 || static_cast<std::size_t>(子ID) >= ID到索引.size()) {
                        return 0;
                    }
                    const std::int32_t 子索引 = ID到索引[static_cast<std::size_t>(子ID)];
                    if (子索引 == -1) {  // 它不在搜索结果里
                        return 0;
                    }
                    const std::size_t 位 = static_cast<std::size_t>(子索引);
                    if (分数数组[位] == 32767) {  // 已经到达最大分数
                        return 0;
                    }
                    分数数组[位] = 评分加分(分数数组[位], 增加分数);
                    return 0;
                });
                数量 += 1;
            }
        }

        // 旧源 :594-598 _增加扩展名评分
        if (!后缀规则.empty()) {
            // D-232：缓存按结果规模建（unordered_map<名槽,分数>），不再按名字池槽数
            // 整表定容——4.7M 槽 × (2B+1B) ≈ 14MB 瞬时，而结果行通常只有几千。
            std::unordered_map<std::int32_t, std::int16_t> 扩展名分数;
            扩展名分数.reserve(std::min<std::size_t>(结果数量 + 1, 65536));
            for (std::size_t 行 = 0; 行 < 结果数量; ++行) {
                const std::int32_t ID = ID数组[行];
                const std::int32_t 文件名索引 = 来源.取文件名索引(ID);
                if (文件名索引 < 0) {
                    continue;
                }
                auto 缓存位 = 扩展名分数.find(文件名索引);
                if (缓存位 == 扩展名分数.end()) {
                    // 同一后缀只拆一次、只累加一次：缓存「扩展名分数已获取」标记（旧源 :774/:795）
                    std::int16_t 累计 = 0;
                    std::string_view 后缀;
                    if (取名字后缀(来源.取文件名字文本(文件名索引), 后缀)) {
                        for (const 评分规则项 &项 : 后缀规则) {
                            if (后缀相等(项.匹配值, 后缀)) {
                                累计 = 评分加分(累计, 项.增减分数);
                            }
                        }
                    }
                    缓存位 = 扩展名分数.emplace(文件名索引, 累计).first;
                }
                // 本循环按行遍历，行号即结果数组下标（旧源经 ID到索引 反查，值相同）
                const std::size_t 索引 = 行;
                const std::int16_t 增减分数 = 缓存位->second;
                if (增减分数 != 0) {
                    分数数组[索引] = 评分加分(分数数组[索引], 增减分数);
                    数量 += 1;
                }
            }
        }
    }

    // 旧源 :602-605 数量 > 0 才排序
    if (数量 <= 0) {
        return false;
    }

    // 旧源 :609-700 开始排序：分数相等才比「目录权重<<32 | 文件名排序序号」
    std::vector<std::uint64_t> 平局(结果数量);
    平台::并行循环(池, 组, 0, 结果数量, [&](std::size_t 行) {
        const std::int32_t ID = ID数组[行];
        const std::uint64_t 目录权重 = 来源.是否目录(ID) ? 1u : 0u;
        const std::int32_t 名索引 = 来源.取文件名索引(ID);
        const std::int32_t 排序序号 = 来源.取文件名排序序号(名索引);
        const std::uint64_t 序号 = (排序序号 >= 0) ? static_cast<std::uint64_t>(排序序号) : 0u;
        平局[行] = (目录权重 << 32) | 序号;
    });

    const bool 从小到大 = 条件.从小到大;
    std::vector<int> 下标(结果数量);
    std::iota(下标.begin(), 下标.end(), 0);
    // D-232：全平局必须按 ID 兜底——parallel_sort 不保证稳定，同名同分（不同目录的
    // 同名文件共享名次槽 → 平局键相同）的行序随调度漂移，正是 结果导出测试
    // 「a.txt 居首」断言 3 跑 1 红的抖动根因（D-226 待观察项）。与 搜索结果集
    // Lua_按列排序、构建排序候选 的 ID 兜底口径对齐。
    平台::并行排序索引(池, 组, 下标,
                       [&分数数组, &平局, &ID数组, 从小到大, &组](int 甲, int 乙) {
        if (组.是否已取消()) {
            return 甲 < 乙;  // 取消后保持稳定顺序，避免无谓比较
        }
        const std::size_t 甲位 = static_cast<std::size_t>(甲);
        const std::size_t 乙位 = static_cast<std::size_t>(乙);
        if (分数数组[甲位] != 分数数组[乙位]) {
            return 从小到大 ? (分数数组[甲位] < 分数数组[乙位])
                            : (分数数组[甲位] > 分数数组[乙位]);
        }
        if (平局[甲位] != 平局[乙位]) {
            return 从小到大 ? (平局[甲位] < 平局[乙位]) : (平局[甲位] > 平局[乙位]);
        }
        return ID数组[甲位] < ID数组[乙位];  // 全平局：按 ID 稳定兜底
    });

    if (组.是否已取消()) {
        return false;
    }
    按排序下标原地重排(ID数组, 下标);
    return true;
}

}  // namespace 迅捷搜::查询
