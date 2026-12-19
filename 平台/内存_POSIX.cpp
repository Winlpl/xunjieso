// 平台/内存_POSIX.cpp
// 统一内存分配层的 POSIX 平台原语（Linux 与 macOS 共用；声明与语义见 平台/内存原语.h）。
// 2026-12-17 自 平台/内存.cpp 的平台条件编译块原样下沉。
#include "内存原语.h"

#include <cstdlib>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__linux__)
#include <malloc.h>
#endif
#if defined(__APPLE__)
#include <malloc/malloc.h>
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON  // macOS SDK 只保证 MAP_ANON
#endif
#endif

namespace 迅捷搜::平台::内存原语 {

namespace {

constexpr std::size_t 对齐上(std::size_t 值, std::size_t 对齐) noexcept {
    return (值 + 对齐 - 1) & ~(对齐 - 1);
}

}  // namespace

std::uintptr_t 保留段空间(std::size_t 保留字节, std::size_t 对齐粒度,
                          std::size_t& 可用字节) noexcept {
    int 映射标志 = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_NORESERVE)
    映射标志 |= MAP_NORESERVE;
#endif
    void* 指针 = ::mmap(nullptr, 保留字节 + 对齐粒度, PROT_NONE, 映射标志, -1, 0);
    if (指针 == MAP_FAILED) {
        return 0;
    }
    const std::uintptr_t 原始 = reinterpret_cast<std::uintptr_t>(指针);
    // 基址必须按页表粒度对齐，页表才能用位移索引
    可用字节 = 保留字节;
    return 对齐上(原始, 对齐粒度);
}

bool 提交段页(void* 地址, std::size_t 字节) noexcept {
    return ::mprotect(地址, 字节, PROT_READ | PROT_WRITE) == 0;
}

bool 解除段页(void* 地址, std::size_t 字节) noexcept {
#if defined(__APPLE__)
    // macOS 的 MADV_DONTNEED 不保证清零/立即回收：回收暂不启用
    (void)地址;
    (void)字节;
    return false;
#else
    return ::madvise(地址, 字节, MADV_DONTNEED) == 0;
#endif
}

void* 对齐分配(std::size_t 总字节, std::size_t 最小对齐) noexcept {
    void* 原始 = nullptr;
    if (posix_memalign(&原始, 最小对齐, 总字节) != 0) {
        原始 = nullptr;
    }
    return 原始;
}

void 对齐释放(void* 原始) noexcept {
    std::free(原始);  // posix_memalign 的内存用 free 归还
}

void* 申请大块映射(std::size_t 字节, bool 允许大页) noexcept {
    void* 指针 = ::mmap(nullptr, 字节, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (指针 == MAP_FAILED) {
        return nullptr;
    }
#if defined(MADV_HUGEPAGE)
    if (允许大页) {
        ::madvise(指针, 字节, MADV_HUGEPAGE);
    }
#else
    (void)允许大页;
#endif
    return 指针;
}

void 释放大块映射(void* 指针, std::size_t 字节) noexcept {
    if (字节 == 0) {
        return;  // munmap 必须带映射长度
    }
    ::munmap(指针, 字节);
}

bool 解除大块页(void* 指针, std::size_t 字节) noexcept {
#if defined(__APPLE__)
    // macOS 的 MADV_DONTNEED 语义弱（不保证清零、也不保证立即回收物理页），
    // 上层"重新提交后按零填页重写哨兵"的前提不成立 —— 明确不支持。
    (void)指针;
    (void)字节;
    return false;
#else
    return ::madvise(指针, 字节, MADV_DONTNEED) == 0;
#endif
}

bool 提交大块页(void* 指针, std::size_t 字节) noexcept {
    // POSIX：MADV_DONTNEED 后地址仍在映射内，访问即零填页，没有单独的"再提交"动作。
    (void)指针;
    (void)字节;
    return true;
}

void 归还libc空闲() noexcept {
#if defined(__linux__) && defined(__GLIBC__)
    ::malloc_trim(0);  // 直块走 libc 堆的部分可归还
#elif defined(__APPLE__)
    ::malloc_zone_pressure_relief(nullptr, 0);
#endif
}

}  // namespace 迅捷搜::平台::内存原语