// 工具/原子共享指针.h
// std::atomic<std::shared_ptr<T>>（P0019，C++20）的可移植包装。
//
// 背景：
//   - MSVC（/std:c++20）原生提供 std::atomic<std::shared_ptr<T>>，读侧无锁；
//   - libstdc++ 直到 GCC 12 才实现该特化，GCC 11（Linux 测试机）直接 static_assert
//     失败（“std::atomic requires a trivially copyable type”）。
//
// 包装语义与原子特化一致：store 发布新 shared_ptr（release），load 取一份引用（acquire）。
// 没有原生特化时退化为「shared_ptr + 互斥量」：语义等价，代价是读侧多一次短锁。
// 只在旧编译器上走这条路径，MSVC/GCC12+ 仍走原生无锁实现。
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <utility>

namespace 迅捷搜::工具 {

template <class T>
class 原子共享指针 {
public:
    原子共享指针() = default;

    explicit 原子共享指针(std::shared_ptr<T> 初值) {
#if defined(__cpp_lib_atomic_shared_ptr)
        m_原子.store(std::move(初值), std::memory_order_release);
#else
        m_值 = std::move(初值);
#endif
    }

    原子共享指针(const 原子共享指针 &) = delete;
    原子共享指针 &operator=(const 原子共享指针 &) = delete;

    std::shared_ptr<T> load(std::memory_order 序 = std::memory_order_acquire) const {
#if defined(__cpp_lib_atomic_shared_ptr)
        (void)序;
        return m_原子.load(std::memory_order_acquire);
#else
        (void)序;
        std::lock_guard<std::mutex> 锁(m_锁);
        return m_值;
#endif
    }

    void store(std::shared_ptr<T> 新值, std::memory_order 序 = std::memory_order_release) {
#if defined(__cpp_lib_atomic_shared_ptr)
        (void)序;
        m_原子.store(std::move(新值), std::memory_order_release);
#else
        (void)序;
        std::lock_guard<std::mutex> 锁(m_锁);
        m_值.swap(新值);
#endif
    }

private:
#if defined(__cpp_lib_atomic_shared_ptr)
    std::atomic<std::shared_ptr<T>> m_原子;
#else
    mutable std::mutex m_锁;
    std::shared_ptr<T> m_值;
#endif
};

}  // namespace 迅捷搜::工具
