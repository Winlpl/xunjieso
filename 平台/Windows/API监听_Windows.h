// 平台/Windows/API监听_Windows.h
// 旧源：src/文件同步更新（API 文件监视类：ReadDirectoryChangesW → 事件 → 压入普通监听事件）
//       文件同步/同步队列:582-770（压入普通监听事件，API 四种路径关系判重）
//
// 用 OVERLAPPED + 事件对象做可中断阻塞读（停止时 CancelIoEx），避免线程卡在 ReadDirectoryChangesW 里。
// D-229：等待改为「变更事件 + 停止事件」双等 INFINITE，不再 50ms 轮询 + CancelIoEx 重挂；
//         修改通知批内按路径去重、不再逐条 stat（目录标志由消费者的属性预读给出）。
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>

#include "../../同步/同步队列.h"

namespace 迅捷搜::平台::Windows {

class API监听线程 {
public:
    // 目录路径：完整路径（如 E:\  或 E:\某目录）；盘符从首字母推。
    // 溢出回调：仅文件夹根监听注入；缓冲被内核丢弃时投递根路径，由引擎排队重扫。
    // 回调在监听线程执行，只允许短操作（入队/置标志），禁止在回调里扫盘。
    // 卷根 USN 回退监听不注入，避免一次溢出触发整卷递归对账。
    using 溢出回调 = std::function<void(const std::string& 根路径)>;
    explicit API监听线程(std::wstring 目录路径, 同步::同步队列& 队列,
                         溢出回调 溢出 = {});
    ~API监听线程();

    API监听线程(const API监听线程&) = delete;
    API监听线程& operator=(const API监听线程&) = delete;

    void 启动();
    void 停止();
    bool 运行中() const noexcept { return m_运行.load(); }
    int 取打开状态() const noexcept { return m_打开状态.load(); }  // 0=未执行 1=已打开 2=失败

    struct 累计 {
        std::size_t 批次 = 0;
        std::size_t 通知 = 0;
        std::size_t 压入 = 0;
        std::size_t 溢出 = 0;   // 缓冲被覆盖（ERROR_NOTIFY_ENUM_DIR）
        std::size_t 读错误 = 0;
    };
    累计 取累计() const;

private:
    void 循环();
    void 处理缓冲(const std::uint8_t* 缓冲);
    // 把暂存的待定删除真正压入队列（事件顺序：删除先于后续通知）。返回是否入队。
    bool 冲刷待定删除();
    // 队列背压丢事件/内核缓冲溢出时投递根重扫（只入队，不在此线程扫盘）。
    void 请求溢出重扫();
    // 内核缓冲溢出（ERROR_NOTIFY_ENUM_DIR）：该段变化已被系统丢弃，无法逐条补。
    // 上报给引擎转成通用错误回调（与队列硬上限丢弃同一口径）；卷根回退监听同样上报。
    void 通知内核溢出();

    std::wstring m_目录路径;
    // 跨 completion 包的重命名/伪删除配对状态（见 API监听_Windows.cpp 处理缓冲 注释）：
    // 仅大小写改名时系统先单独投一条 REMOVED(旧名) 再投 RENAMED_OLD(旧名)+RENAMED_NEW(新名)，
    // 待定删除等到下一条通知（或短超时）才能判定是伪删除还是真删除。
    std::wstring m_待定删除路径;
    std::wstring m_旧全路径;
    std::wstring m_目录前缀;  // 监听目录 + 末尾 '\'（ReadDirectoryChangesW 返回相对此目录的路径）
    std::wstring m_盘符前缀;  // "E:\"
    std::size_t m_盘符索引 = 0;
    同步::同步队列& m_队列;
    溢出回调 m_溢出回调;
    std::thread m_线程;
    std::atomic<bool> m_运行{false};
    std::atomic<bool> m_停止{true};
    std::atomic<int> m_打开状态{0};
    // 停止唤醒事件（手动重置）：把「停止位 + 变更事件」双等改成无轮询；
    // 句柄由 启动 创建、停止 join 后关闭，循环内只 SetEvent 不 CloseHandle。
    void* m_停止事件 = nullptr;
    // 当前缓冲内已压入过的修改路径（批内去重；clear 复用桶，不逐批重建）
    std::unordered_set<std::string> m_本批修改;
    mutable std::mutex m_统计锁;
    累计 m_累计{};
};

}  // namespace 迅捷搜::平台::Windows
