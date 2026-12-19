// 工具/线程缓冲.h
// 旧源：API:85-193（线程路径缓冲管理）、API:64-75（取文件名缓冲指针 的槽位约定）
// 口径：
//   - 每个线程独立一份缓冲，3 个固定槽位（0=路径缓冲 / 1=拷贝缓冲 / 2=小格式缓冲）；
//   - 槽位容量只增不减：要求长度 > 当前容量才释放重分配；
//   - 槽位 -1 = 递增轮转分配（索引 +1 后对 3 取模），用于临时串；
//   - 系统线程退出时释放（C++ 用 thread_local 析构）。
#pragma once

#include <array>
#include <cstddef>

namespace 迅捷搜::工具 {

class 线程缓冲 {
public:
    // 当前线程的实例（thread_local，首次调用时创建，线程退出时清理）
    static 线程缓冲& 当前线程() noexcept;

    // 固定槽位取缓冲：槽位 0/1/2；返回 nullptr = 槽位非法或分配失败。
    // 清零 = true 时把整块容量清零（旧实现行为）。
    void* 取固定(std::size_t 槽位, std::size_t 要求长度, bool 清零) noexcept;

    // 轮转分配：每次换下一个槽位（旧 自定义分配 语义）。
    void* 取轮转(std::size_t 要求长度, bool 清零) noexcept;

    void 清理() noexcept;

    线程缓冲() = default;
    ~线程缓冲();
    线程缓冲(const 线程缓冲&) = delete;
    线程缓冲& operator=(const 线程缓冲&) = delete;

private:
    static constexpr std::size_t 槽位数 = 3;
    struct 槽 {
        unsigned char* 地址 = nullptr;
        std::size_t 容量 = 0;
    };
    void* 取槽(槽& 目标, std::size_t 要求长度, bool 清零) noexcept;

    std::array<槽, 槽位数> m_槽位{};
    std::size_t m_轮转索引 = 0;
};

// 旧 API 的槽位语义（便于业务层复用同一套编号）
inline constexpr std::size_t 槽位_路径 = 0;
inline constexpr std::size_t 槽位_拷贝 = 1;
inline constexpr std::size_t 槽位_小格式 = 2;

}  // namespace 迅捷搜::工具
