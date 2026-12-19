// 查询/搜索执行.h
// 旧源：数据库:10178-10326 `方法 查询自定义_按数组_多线程`
//   :10237 稀疏门控：查询数 < 槽数/64 时走「稀疏直查」（逐 ID 查行，比全库块扫描+映射表便宜）
//   :10303-10326 稀疏直查主循环：逐序取 ID → 取有效行地址 → 调查询函数 → 返回值 1 时按序号写回
//   :10192 块模式执行（真=块号并行，假=按 ID 逐槽并行）
//   :10193 回调需查询序号（真=建 ID→序号 映射表，假=位图回填）
//
// 回调口径沿旧源 :10184-10187：
//   返回 0 = 不匹配 / 1 = 命中 / -1 = 停止查询
//   参数 查询序号 = 该行在 查询ID数组 中的下标；线程序号 = 当前执行线程在竞技场内的槽位。
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "../平台/线程池.h"
#include "../存储/数据库内存.h"
#include "顺序源.h"

namespace 迅捷搜::查询 {

using 行查询函数 = std::function<std::int32_t(const 存储::数据库内存 &内存, std::int32_t ID,
                                              std::size_t 查询序号, int 线程序号)>;

// 旧源 :10237 稀疏门限（位右移(m_槽数, 6) = 槽数 / 64）
bool 走稀疏直查(std::size_t 查询数, std::size_t 槽数) noexcept;

// 旧源 :10303-10326 稀疏直查：查询数组里每个 ID 单独查行，命中按查询序号写回原位。
// 返回ID数组 先按查询数重置为 -1，命中位置写 ID，收尾按 旧源 :10564-10572「删除指定值成员(-1)」
// 压缩成「按查询数组顺序的命中序列」（不带哨兵）——多重搜索链直接把本数组当下一阶段扫描源。
// 返回命中数（= 压缩后的数组长度）。
// 顺序源模板：std::vector<std::int32_t> 与 数组顺序源 / 默认序顺序源 都满足 size() + operator[]，
// 现有调用点无需改动；定义在 .cpp，末尾显式实例化三种源。
template <class 顺序源>
std::size_t 多线程扫描(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                        const 顺序源 &查询ID数组,
                        std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数);

// 全库候选（0..槽数-1）直接按区块并行扫描，不建 4.7M ID 数组。
// 旧源稠密路径本来就是块扫行内存；这里去掉「成员位图/查询数组」，用于顶层 SQL 的 FROM alltable。
// 回调的查询序号参数传行 ID；返回按行 ID 升序（区块顺序合并）。
std::size_t 多线程扫描全库(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                           std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数);

// 旧源 数据库:10244-10326 位图回填路径（稠密时走这条）：
//   ① 串行建「成员位图」（置位是读-或-写，并行会同行写冲突；450 万槽 ≈ 563KB，全在 L2）
//   ② 按区块并行顺序扫行内存（免逐 ID 取有效行地址的随机访问），命中置「命中位图」
//   ③ 按查询数组序回填结果（结果数组只被顺序写），同样压缩掉 -1
// 相比建 ID→序号 的 4B/槽 映射（450 万槽 ≈ 18MB 分配 + 清零 + 随机读），这里只要 2 bit/槽。
// 回调的「查询序号」参数在位图路径下不成立（扫描顺序与查询顺序无关），传的是行 ID。
// 顺序源模板同 多线程扫描（①③ 各按序源读一遍，可走分段）。
template <class 顺序源>
std::size_t 多线程扫描_位图(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                            const 顺序源 &查询ID数组,
                            std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数);

// 旧源 :835-836 密度判定：
//   是否密集 = 查询数 >= 槽数 - 空闲ID数（近满覆盖）
//   是否走位图 = 是否密集 || 查询数 >= 槽数/64（中密度以上才整库建位图，小查询逐行现配）
bool 走位图(std::size_t 查询数, std::size_t 槽数, std::size_t 空闲数) noexcept;

// 自动按密度选路径（旧源 文件名_单趟 v3 的同一套判据）
template <class 顺序源>
std::size_t 多线程扫描_自动(const 存储::数据库内存 &内存, 平台::线程池 &池, 平台::任务组 &组,
                            const 顺序源 &查询ID数组,
                            std::vector<std::int32_t> &返回ID数组, const 行查询函数 &查询函数);

// 定义在 搜索执行.cpp，显式实例化三种源（其余源类型不支持，避免误用）
extern template std::size_t 多线程扫描<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const std::vector<std::int32_t> &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描<数组顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 数组顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描<默认序顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 默认序顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

extern template std::size_t 多线程扫描_位图<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const std::vector<std::int32_t> &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描_位图<数组顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 数组顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描_位图<默认序顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 默认序顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

extern template std::size_t 多线程扫描_自动<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const std::vector<std::int32_t> &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描_自动<数组顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 数组顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描_自动<默认序顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 默认序顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

extern template std::size_t 多线程扫描<阶段顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 阶段顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描_位图<阶段顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 阶段顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);
extern template std::size_t 多线程扫描_自动<阶段顺序源>(
    const 存储::数据库内存 &, 平台::线程池 &, 平台::任务组 &, const 阶段顺序源 &,
    std::vector<std::int32_t> &, const 行查询函数 &);

}  // namespace 迅捷搜::查询
