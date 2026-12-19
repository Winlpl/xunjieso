// 工具/内存缓存.h
// 旧源 多线程:4125-4424 `w_内存缓存对象` 的 C++ 版：
//   - 默认 1800 秒过期、2000 个缓存桶；
//   - 分桶加锁，读写互不阻塞不同桶；
//   - `取字节集(主键, 续期)` 一步完成“取值 + 续期”；
//   - 置入失败不覆盖旧值，取不到返回空；
//   - 专用清理线程每 1 秒主动清理超时缓存（与原版一致）。
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::工具 {

class 内存缓存对象 {
public:
    explicit 内存缓存对象(int 过期秒 = 1800, std::size_t 分桶数 = 2000,
                         std::size_t 最大条目 = 0);
    ~内存缓存对象();
    内存缓存对象(const 内存缓存对象&) = delete;
    内存缓存对象& operator=(const 内存缓存对象&) = delete;

    bool 置字节集(std::string_view 主键, const std::vector<unsigned char>& 数据,
                  bool 是否续期 = false);
    bool 置字节集(std::string_view 主键, std::vector<unsigned char>&& 数据,
                  bool 是否续期 = false);
    bool 取字节集(std::string_view 主键, std::vector<unsigned char>& 数据,
                  bool 是否续期 = true);
    bool 是否存在(std::string_view 主键);
    bool 删除(std::string_view 主键);
    std::size_t 清空缓存();
    std::size_t 取数量() const;
    std::size_t 取内存占用() const;
    std::size_t 主动清理超时缓存();

private:
    struct 节点 {
        std::vector<unsigned char> 数据;
        std::chrono::steady_clock::time_point 到期时间;
    };
    struct 桶 {
        mutable std::mutex 锁;
        std::unordered_map<std::string, 节点> 表;
    };

    桶& 取桶(std::string_view 主键) noexcept;
    static std::uint64_t 计算哈希(std::string_view 文本) noexcept;
    void 清理线程体();

    std::vector<桶> m_桶;
    int m_过期秒 = 1800;
    std::thread m_清理线程;
    std::atomic<bool> m_停止{false};
    // 0 = 不限；图标缓存必须有上限，否则宿主滚一遍列表就把成千上万张 PNG 永久留在内存。
    std::size_t m_最大条目 = 0;
    std::atomic<std::size_t> m_条目数{0};
    std::mutex m_清理等待锁;
    std::condition_variable m_清理条件;
};

}  // namespace 迅捷搜::工具
