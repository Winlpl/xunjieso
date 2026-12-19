// 平台/线程池.h
// 重建自 蜗牛模块\并行计算：:558 类 TBB任务组（task_group_context*）、
//        :642 类 TBB线程池（task_arena*，注释「基于 task_arena 的独立隔离线程池」）；
//        :512 起 并行计算TBB 的 开始并行循环 / 取循环索引 / 并行排序 / 返回比较结果
// 库来源：oneTBB（依赖/TBB，由 蜗牛模块\TBB\x64 原样拷入；Windows 静态库 tbb12.lib）。
//
// 说明：旧源用火山宏 + 「取循环索引」模拟闭包，C++ 直接传 lambda，语义一致：
//   旧 开始并行循环(池,组,起,止,,线程数,假){ ... 取循环索引() ... }
//   新 平台::并行循环(池, 组, 起, 止, [&](std::size_t 行){ ... });
#pragma once

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_group.h>

#include <cstddef>
#include <utility>
#include <vector>

#include "../工具/线程类型.h"

namespace 迅捷搜::平台 {

// 复刻 旧源 类 TBB线程池（task_arena 独立隔离线程池）
class 线程池 {
public:
    ~线程池();
    线程池();
    线程池(const 线程池 &) = delete;
    线程池 &operator=(const 线程池 &) = delete;

    // 旧源 启动线程池：最大核心数 -1 自动；优先级 0=低 1=普通 2=高
    void 启动(int 最大核心数 = -1, int 优先级 = 1);
    void 销毁();
    bool 已启动() const { return m_竞技场 != nullptr; }
    int 取线程数() const;
    tbb::task_arena *原生() const { return m_竞技场; }

    // 在竞技场内执行一段工作（阻塞到完成）；未启动时降级为当前线程直跑
    template <typename F>
    void 执行(F &&任务) {
        if (m_竞技场 != nullptr) {
            m_竞技场->execute(std::forward<F>(任务));
        } else {
            任务();
        }
    }

private:
    tbb::task_arena *m_竞技场 = nullptr;
};

// 复刻 旧源 类 TBB任务组（task_group_context）
class 任务组 {
public:
    ~任务组();
    任务组();
    任务组(const 任务组 &) = delete;
    任务组 &operator=(const 任务组 &) = delete;

    bool 是否为空() const { return m_上下文 == nullptr; }
    // 旧源 停止执行：立即通知组内所有线程停止工作
    void 停止执行();
    // 旧源 重置任务组：被停止过必须重置后才能发起下一次搜索
    void 重置();
    // 旧源 是否已取消：是有取消信号，不是已经退出循环
    bool 是否已取消() const;
    // oneTBB 的 task_group_context 没有 exception_pending()（旧源那行属于 task_group），
    // 这里如实返回 false：异常由任务体自己 try/catch 记录，不臆造查询能力。
    bool 是否有异常() const { return false; }
    tbb::task_group_context *原生() const { return m_上下文; }

private:
    tbb::task_group_context *m_上下文 = nullptr;
};

// 复刻 旧源 并行计算TBB.开始并行循环 + 取循环索引
template <typename F>
void 并行循环(线程池 &池, 任务组 &组, std::size_t 起, std::size_t 止, F &&体) {
    if (起 >= 止) {
        return;
    }
    池.执行([&] {
        tbb::parallel_for(tbb::blocked_range<std::size_t>(起, 止),
                          [&](const tbb::blocked_range<std::size_t> &区间) {
                              // 按执行任务的物理线程标记：搜索线程本体与 TBB 工作线程统一为“搜索线程”。
                              迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_SEARCH);
                              for (std::size_t 行 = 区间.begin(); 行 != 区间.end(); ++行) {
                                  体(行);
                              }
                          },
                          tbb::auto_partitioner(), *组.原生());
    });
}

// 复刻 旧源 并行计算TBB.并行排序（索引数组原地排序，比较器返回 true 表示 a 应在 b 前）
// 注意：oneTBB 的 parallel_sort 没有 task_group_context 重载（只有 begin/end/comp 三参，
// 且元素数 < 500 时退化为 std::sort），所以取消必须由比较器自己查 组.是否已取消() 决定，
// 不能用 cancel_group_execution 直接掐断排序本身。
template <typename 比较>
void 并行排序索引(线程池 &池, 任务组 &组, std::vector<int> &索引, 比较 &&比) {
    (void)组;  // 取消语义由比较器自查（见上注），形参保留与旧源签名对齐
    池.执行([&] { tbb::parallel_sort(索引.begin(), 索引.end(), 比); });
}

}  // namespace 迅捷搜::平台
