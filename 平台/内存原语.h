// 平台/内存原语.h
// 统一内存分配层的平台原语接缝（2026-12-17 自 平台/内存.cpp 拆出）。
//
// 这里只放「操作系统/CRT 各平台不同」的底层动作；段切分、尺寸类、统计与
// operator new/delete 转发全部留在 平台/内存.cpp（全平台同一份实现）。
// 实现按平台分文件：
//   平台/Windows/平台_Windows_内存.cpp —— VirtualAlloc/VirtualFree/_aligned_* 等
//   平台/Unix/平台_POSIX_内存.cpp      —— mmap/mprotect/madvise/posix_memalign 等
// 新增平台只补一份实现，不改 内存.cpp。
#pragma once

#include <cstddef>
#include <cstdint>

namespace 迅捷搜::平台::内存原语 {

// 一次性保留 保留字节 的虚拟地址空间（只保留不提交），成功返回基址、失败返回 0。
// 基址保证按 对齐粒度 对齐；可用字节 写回实际保留到的大小（Windows 逐级折半可能小于请求值）。
std::uintptr_t 保留段空间(std::size_t 保留字节, std::size_t 对齐粒度,
                          std::size_t& 可用字节) noexcept;

// 提交段内 [基+偏移, 基+偏移+字节) 为可读写（调用方保证不越界且页对齐）。
bool 提交段页(void* 地址, std::size_t 字节) noexcept;

// 归还/再提交段内已提交页（段内整页回收用；平台语义见 内存.h 的 释放空闲页）。
bool 解除段页(void* 地址, std::size_t 字节) noexcept;

// 按 最小对齐 申请/释放对齐块（内存.cpp 的 申请对齐/释放对齐 只负责切头与记账）。
void* 对齐分配(std::size_t 总字节, std::size_t 最小对齐) noexcept;
void 对齐释放(void* 原始) noexcept;

// 页粒度大块：申请（允许大页=真 时先试大页，失败回退普通提交）、释放、块内页归还/再提交。
void* 申请大块映射(std::size_t 字节, bool 允许大页) noexcept;
void 释放大块映射(void* 指针, std::size_t 字节) noexcept;
bool 解除大块页(void* 指针, std::size_t 字节) noexcept;
bool 提交大块页(void* 指针, std::size_t 字节) noexcept;

// 把 libc 堆的空闲页尽量还给系统（平台不支持时为空操作）。
void 归还libc空闲() noexcept;

}  // namespace 迅捷搜::平台::内存原语