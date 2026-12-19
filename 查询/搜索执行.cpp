// 查询/搜索执行.cpp
#include "搜索执行.h"

#include "../算法/位图.h"

#include <oneapi/tbb/task_arena.h>

#include <algorithm>

namespace 迅捷搜::查询 {

bool 走稀疏直查(std::size_t 查询数, std::size_t 槽数) noexcept {
    return 查询数 < (槽数 >> 6);  // 旧源 :10237 位右移(m_槽数, 6)
}

template <class 顺序源>
std::size_t 多线程扫描(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                        const 顺序源 &查询ID数组,
                        std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数) {
    const std::size_t 查询数 = 查询ID数组.size();
    返回ID数组.assign(查询数, -1);  // 旧源 :10218 重置数组(最大数量, 假, -1)
    if (查询数 == 0) {
        return 0;  // 旧源 :10199-10206
    }

    // 旧源 :10303-10326 稀疏直查主循环
    平台::并行循环(池, 组, 0, 查询数, [&](std::size_t 序) {
        const std::int32_t ID = 查询ID数组[序];
        if (ID < 0) {
            return;  // 旧源 :10315 ID >= 0
        }
        if (static_cast<std::size_t>(ID) >= 内存.槽数()) {
            return;  // 旧源 :10315 ID < m_槽数（槽外 ID 无行可查）
        }
        if (内存.取有效行地址(ID) == nullptr) {
            return;  // 旧源 :10317-10318 空行哨兵 -2 / 区块未分配
        }
        // 旧源 :10312 取线程索引：任务体所在的竞技场槽位
        const int 线程序号 = tbb::this_task_arena::current_thread_index();
        const std::int32_t 结果 = 查询函数(内存, ID, 序, 线程序号);
        if (结果 == 1) {
            返回ID数组[序] = ID;  // 旧源 :10321-10326 命中按查询序号写回
        } else if (结果 == -1) {
            组.停止执行();  // 旧源 :2354 约定 -1 = 停止：取消整个任务组
        }
    });

    // 旧源 :10566-10572 删除指定值成员(-1) 后取成员数：输出压缩为「按查询数组顺序的命中序列」。
    // 此前只计数不压缩——命中数对但数组带 -1 哨兵，多重搜索链把哨兵当命中消费（本轮测试抓到）。
    auto 尾 = std::remove(返回ID数组.begin(), 返回ID数组.end(), -1);
    返回ID数组.erase(尾, 返回ID数组.end());
    return 返回ID数组.size();
}

std::size_t 多线程扫描全库(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                           std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数) {
    const std::size_t 槽数 = 内存.槽数();
    返回ID数组.clear();
    if (槽数 == 0) {
        return 0;
    }
    constexpr std::size_t 区块行数 = 1u << 17;
    const std::size_t 区块数 = (槽数 + 区块行数 - 1) / 区块行数;
    std::vector<std::vector<std::int32_t>> 区块命中(区块数);
    平台::并行循环(池, 组, 0, 区块数, [&](std::size_t 区块号) {
        const std::size_t 起 = 区块号 * 区块行数;
        const std::size_t 止 = std::min(起 + 区块行数, 槽数);
        auto &命中 = 区块命中[区块号];
        命中.reserve(64);
        const int 线程序号 = tbb::this_task_arena::current_thread_index();
        for (std::size_t ID = 起; ID < 止; ++ID) {
            if (内存.取有效行地址(static_cast<std::int32_t>(ID)) == nullptr) {
                continue;
            }
            const std::int32_t 结果 =
                查询函数(内存, static_cast<std::int32_t>(ID), ID, 线程序号);
            if (结果 == 1) {
                命中.push_back(static_cast<std::int32_t>(ID));
            } else if (结果 == -1) {
                组.停止执行();
                break;
            }
        }
    });
    std::size_t 总数 = 0;
    for (const auto &块 : 区块命中) 总数 += 块.size();
    返回ID数组.reserve(总数);
    for (const auto &块 : 区块命中) {
        返回ID数组.insert(返回ID数组.end(), 块.begin(), 块.end());
    }
    return 总数;
}

bool 走位图(std::size_t 查询数, std::size_t 槽数, std::size_t 空闲数) noexcept {
    const std::size_t 有效行数 = (槽数 > 空闲数) ? (槽数 - 空闲数) : 0;
    // 旧源 :835-836
    const bool 是否密集 = 查询数 >= 有效行数;
    const bool 中密度 = 查询数 >= (槽数 / 64);
    return 是否密集 || 中密度;
}

template <class 顺序源>
std::size_t 多线程扫描_位图(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                            const 顺序源 &查询ID数组,
                            std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数) {
    const std::size_t 查询数 = 查询ID数组.size();
    返回ID数组.clear();
    if (查询数 == 0) {
        return 0;
    }
    const std::size_t 槽数 = 内存.槽数();
    if (槽数 == 0) {
        return 0;
    }
    // 成员位图：64 位字粒度，一次判 64 个位（算法/位图.h，旧源 算法:5116 比特数组类）
    算法::位图 成员位图(槽数);

    // ① 串行建成员位图（旧源 :10262-10273：置位是读-或-写，按查询数组并行会同行写冲突）
    // 用 逐段访问 而不是逐项 operator[]：默认序源下后者每行都要 原子版本读 + 跨 TU 调用，
    // 512 万行实测把一次搜索从 44ms 拖到 83ms（见 同步空闲实测与修复单 第十七节）。
    顺序源逐段(查询ID数组, [&](const std::int32_t *数据, std::size_t 条数) {
        for (std::size_t i = 0; i < 条数; ++i) {
            const std::int32_t ID = 数据[i];
            if (ID >= 0 && static_cast<std::size_t>(ID) < 槽数) {
                成员位图.置位(static_cast<std::size_t>(ID));
            }
        }
    });

    // ② 按区块并行顺序扫行（旧源 :10192 块模式；块内直走行内存，避免随机寻址）
    //    位图内部按字推进：整字为 0 跳过 64 个槽，有成员时取最低置位再清位。
    //    （旧源 算法:5193 比特数组类.查找首成员 同思路：64 位块扫描 + BitScanForward）
    算法::位图 命中位图(槽数);
    constexpr std::size_t 区块行数 = 1u << 17;  // 旧源 区块行数
    const std::size_t 区块数 = (槽数 + 区块行数 - 1) / 区块行数;
    平台::并行循环(池, 组, 0, 区块数, [&](std::size_t 块) {
        const std::size_t 起 = 块 * 区块行数;
        const std::size_t 止 = ((起 + 区块行数) < 槽数) ? (起 + 区块行数) : 槽数;
        // 区块内不同线程不碰同一字（区块行数是 64 的倍数），命中写回无冲突
        成员位图.遍历置位区间(起, 止 - 1, [&](std::size_t ID) {
            if (内存.取有效行地址(static_cast<std::int32_t>(ID)) == nullptr) {
                return true;  // 空行哨兵 -2 / 区块未分配，继续下一个置位
            }
            // 位图路径下扫描顺序与查询顺序无关，序号参数传行 ID（旧源 :10193 注释同口径）；
            // 线程索引必须传当前竞技场槽位，不能用 0：正则装配参数按线程槽复用 PCRE2 结果，
            // 全传 0 会让多个 TBB 线程并发写同一槽。
            const int 线程序号 = tbb::this_task_arena::current_thread_index();
            const std::int32_t 结果 = 查询函数(内存, static_cast<std::int32_t>(ID), ID, 线程序号);
            if (结果 == 1) {
                命中位图.置位(ID);
                return true;
            }
            if (结果 == -1) {
                组.停止执行();  // 旧源 :2354 约定 -1 = 停止：取消整个任务组
                return false;
            }
            return true;
        });
    });

    // ③ 按查询数组序回填（旧源 :10256 位图回填：结果数组只被顺序写）。
    // 段拼接顺序 = 查询序，所以 逐段访问 直接给出与「逐项查询数组」完全相同的写入次序。
    // 命中数直接取位图 popcount（按字顺序读），不再按候选总数预留——命中少时省下
    // 候选数×4B 的过度预留及事后的收缩拷贝。
    返回ID数组.reserve(命中位图.统计置位());
    std::size_t 命中 = 0;
    顺序源逐段(查询ID数组, [&](const std::int32_t *数据, std::size_t 条数) {
        for (std::size_t i = 0; i < 条数; ++i) {
            const std::int32_t ID = 数据[i];
            if (ID >= 0 && static_cast<std::size_t>(ID) < 槽数 &&
                命中位图.取位(static_cast<std::size_t>(ID))) {
                返回ID数组.push_back(ID);
                ++命中;
            }
        }
    });
    return 命中;
}

template <class 顺序源>
std::size_t 多线程扫描_自动(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                            const 顺序源 &查询ID数组,
                            std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数) {
    if (走位图(查询ID数组.size(), 内存.槽数(), 内存.空闲ID数())) {
        return 多线程扫描_位图(内存, 池, 组, 查询ID数组, 返回ID数组, 查询函数);
    }
    return 多线程扫描(内存, 池, 组, 查询ID数组, 返回ID数组, 查询函数);
}

// 显式实例化：三种顺序源（vector 供现有调用点，另两种供不物化扁平视图的搜索链）
template std::size_t 多线程扫描<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const std::vector<std::int32_t> &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描<数组顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 数组顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描<默认序顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 默认序顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

template std::size_t 多线程扫描_位图<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const std::vector<std::int32_t> &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描_位图<数组顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 数组顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描_位图<默认序顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 默认序顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

template std::size_t 多线程扫描_自动<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const std::vector<std::int32_t> &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描_自动<数组顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 数组顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描_自动<默认序顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 默认序顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

template std::size_t 多线程扫描<阶段顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 阶段顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描_位图<阶段顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 阶段顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
template std::size_t 多线程扫描_自动<阶段顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 阶段顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

}  // namespace 迅捷搜::查询
