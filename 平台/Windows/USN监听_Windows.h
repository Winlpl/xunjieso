// 平台/Windows/USN监听_Windows.h
// 旧源：MFT:1280-1589（USN文件监控日志类：创建/删除/查询/是否被覆盖/是否被重建/开始监听）
//
// 只做卷句柄与 USN journal 的底层读取；事件解析与入队由 同步/ 层负责。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace 迅捷搜::平台::Windows {

class USN监听 {
public:
    USN监听() = default;
    ~USN监听();
    USN监听(const USN监听&) = delete;
    USN监听& operator=(const USN监听&) = delete;

    bool 打开(char 盘符字母);          // 打开 \\.\X:
    void 关闭();
    bool 是否已打开() const noexcept;

    bool 创建USN日志();
    bool 删除USN日志(bool 等待删除完成);
    std::int64_t 取会话编号() const;   // UsnJournalID；未开启返回 0
    std::int64_t 取起点编号() const;   // FirstUsn
    std::int64_t 取终点编号() const;   // NextUsn
    bool USN是否被覆盖(std::int64_t 编号) const;   // 编号 < FirstUsn
    bool USN是否被重建(std::int64_t 会话编号) const;  // 会话号变化

    struct 读批结果 {
        bool 成功 = false;
        bool 空闲 = true;
        std::size_t 有效字节 = 0;      // 含缓冲首 8 字节的「下一 USN」
        std::int64_t 下一编号 = 0;     // 缓冲首 8 字节
        std::uint32_t 记录数 = 0;      // 本批 USN 记录条数
        std::uint32_t 错误码 = 0;
    };
    // 同步读一批；起点 0 表示用 journal FirstUsn。
    // **绝不在内核里阻塞**（BytesToWaitFor=0）：实测该 ioctl 忽略 Timeout，阻塞读只能靠
    //   CancelSynchronousIo 打断，而拔出的卷可能取消失效。空闲节奏由调用方的条件变量等待控制。
    // 原因掩码 0 = 只收 关心原因（实时路径）；补录拉积压传 全部原因 —— 内核按掩码过滤，
    //   尾部只剩被滤掉的记录时读线程会睡死在里面（实测 F 盘卡在 补录剩余 6 万字节），
    //   全原因下内核总有记录可回，批处理器自己按 原因/时间戳 预筛丢弃。
    读批结果 读一批(std::int64_t 起点编号, std::vector<std::uint8_t>& 缓冲,
                    std::uint32_t 原因掩码 = 0);
    // 全部原因掩码（补录拉积压用）。
    static constexpr std::uint32_t 全部原因 = 0xFFFFFFFFu;

    static std::size_t 建议缓冲字节() noexcept { return 64u * 1024u; }

private:
    void* m_句柄 = nullptr;  // HANDLE
    char m_盘符 = 0;
};

}  // namespace 迅捷搜::平台::Windows
