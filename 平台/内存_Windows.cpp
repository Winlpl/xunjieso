// 平台/内存_Windows.cpp
// 统一内存分配层的 Windows 平台原语（声明与语义见 平台/内存原语.h）。
// 2026-12-17 自 平台/内存.cpp 的平台条件编译块原样下沉。
#include "内存原语.h"

#include <malloc.h>
#include <windows.h>

namespace 迅捷搜::平台::内存原语 {

namespace {

constexpr std::size_t 对齐上(std::size_t 值, std::size_t 对齐) noexcept {
    return (值 + 对齐 - 1) & ~(对齐 - 1);
}

}  // namespace

std::uintptr_t 保留段空间(std::size_t 保留字节, std::size_t 对齐粒度,
                          std::size_t& 可用字节) noexcept {
    (void)对齐粒度;  // VirtualAlloc 按分配粒度（64KB）对齐，天然满足 16KB 要求
    for (std::size_t 大小 = 保留字节; 大小 >= (64u << 20); 大小 /= 2) {
        void* 指针 = ::VirtualAlloc(nullptr, 大小, MEM_RESERVE, PAGE_NOACCESS);
        if (指针 != nullptr) {
            可用字节 = 大小;
            return reinterpret_cast<std::uintptr_t>(指针);
        }
    }
    return 0;
}

bool 提交段页(void* 地址, std::size_t 字节) noexcept {
    return ::VirtualAlloc(地址, 字节, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

bool 解除段页(void* 地址, std::size_t 字节) noexcept {
    return ::VirtualFree(地址, 字节, MEM_DECOMMIT) != FALSE;
}

void* 对齐分配(std::size_t 总字节, std::size_t 最小对齐) noexcept {
    return _aligned_malloc(总字节, 最小对齐);
}

void 对齐释放(void* 原始) noexcept { _aligned_free(原始); }

void* 申请大块映射(std::size_t 字节, bool 允许大页) noexcept {
    void* 指针 = nullptr;
    if (允许大页) {
        // 大页要求 2MB 对齐与 SeLockMemoryPrivilege；失败静默回退普通提交。
        指针 = ::VirtualAlloc(nullptr, 字节, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES,
                              PAGE_READWRITE);
    }
    if (指针 == nullptr) {
        指针 = ::VirtualAlloc(nullptr, 字节, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    return 指针;
}

void 释放大块映射(void* 指针, std::size_t 字节) noexcept {
    (void)字节;
    ::VirtualFree(指针, 0, MEM_RELEASE);  // Windows 按基址整体释放，忽略长度
}

bool 解除大块页(void* 指针, std::size_t 字节) noexcept {
    // MEM_DECOMMIT 要求区间已提交；MEM_LARGE_PAGES 分配的块不允许逐页收回（返回 false）。
    return ::VirtualFree(指针, 字节, MEM_DECOMMIT) != FALSE;
}

bool 提交大块页(void* 指针, std::size_t 字节) noexcept {
    return ::VirtualAlloc(指针, 字节, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

void 归还libc空闲() noexcept {
    // UCRT/段空间都不支持安全 trim：段内空闲槽留在段里供复用（高水位属正常）。
}

}  // namespace 迅捷搜::平台::内存原语