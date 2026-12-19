// 平台/Windows/USN读数线程_Windows.h
// 旧源：MFT:1280-1589（USN 监控循环：读批 → 逐条事件 → 覆盖/重建处理）+ MFT:418-440（旧名判定）
//
// 每盘一个线程：读批 → USN批处理器（解析+分派）→ 队列；旧名配对表按盘独立（旧名只会在同盘配对）。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "../../同步/USN分派器.h"
#include "../../同步/USN批处理器.h"
#include "../../同步/同步队列.h"

namespace 迅捷搜::平台::Windows {

class USN读数线程 {
public:
    explicit USN读数线程(char 盘符字母, 同步::同步队列& 队列, std::int64_t 旧名超时秒 = 200,
                         std::int64_t 会话编号 = 0, std::int64_t 起点编号 = 0,
                         std::function<void(std::int64_t, std::int64_t)> 进度回调 = {},
                         bool 补录 = false, std::int64_t 补录起始 = 0,
                         std::function<bool()> 背压豁免 = {},
                         std::function<int(int)> 读错误处理 = {},
                         const std::atomic<bool>* 全局停止 = nullptr);
    ~USN读数线程();

    USN读数线程(const USN读数线程&) = delete;
    USN读数线程& operator=(const USN读数线程&) = delete;

    void 启动();
    void 停止();
    bool 运行中() const noexcept { return m_运行.load(); }
    bool 是否已打开() const noexcept { return m_已打开.load(); }
    // 启动时保存的 USN 会话/编号已被 journal 重建或覆盖：库索引需要重扫，调用方应检查本标志。
    bool 需要重建() const noexcept { return m_需要重建.load(); }
    // 0=线程尚未执行到打开 1=已打开 2=打开失败
    int 取打开状态() const noexcept { return m_打开状态.load(); }

    struct 累计 {
        std::size_t 批数 = 0;
        std::size_t 记录数 = 0;
        std::size_t 已压入 = 0;
        std::size_t 未压入 = 0;
        std::size_t 解析失败 = 0;
        std::size_t 日志重建 = 0;
        std::size_t 读错误 = 0;
        std::size_t 超额丢弃 = 0;  // 安全阀：队列长期超硬上限时丢弃的记录数（非 0 需排查暂停是否卡住）
        std::size_t 停止超时 = 0;  // 停止() 的 1 秒取消窗口用尽后线程仍未退出的次数（非 0 = 读线程卡在内核等待里）
        std::int64_t 起点编号 = 0;
        // 补录游标：实际读到哪了（未追平时 < 补录终点）。起点编号 是断点安全水位，
        // 会被待配对旧名压住一个旧名超时窗口，判断"补录追平没有"要看这个游标。
        std::int64_t 补录游标 = 0;
        // 模式与退出取证（D-326）：打开=1 无法区分「USN 直读」与「API 目录回退」，
        // 退出也无任何原因码，导致引擎内 运行=0/批=0 无法归因。以下字段专为定位。
        int 模式 = 0;        // 0=未定 1=USN 直读 2=API 目录回退
        int 退出原因 = 0;    // 0=仍在运行 1=正常停止 2=日志重建/覆盖交上层 3=全局停止 4=读错误
        int 退出错误码 = 0;
        bool 需要重建 = false;
        std::int64_t 启动会话 = 0;
        std::int64_t 启动起点 = 0;
        std::int64_t 补录终点 = 0;
        std::int64_t 实时起点 = 0;
        // 读线程内部的耗时分解（纳秒），回答"每秒到底花在哪"：
        //   读批 = 查询日志 + FSCTL_READ_USN_JOURNAL 两次内核往返；
        //   解析 = 批处理器.处理（逐条 USN 记录 → 事件，含名字转换与筛除）；
        //   回调 = 进度写回（盘符状态_更新，会深拷贝盘符数组）。
        // 与消费侧的 同步统计表 互补：那边只统计"事件落到库"的耗时。
        std::int64_t 读批纳秒 = 0;
        std::int64_t 解析纳秒 = 0;
        std::int64_t 回调纳秒 = 0;
    };
    累计 取累计() const;

private:
    void 循环();
    // 取证口（D-326）：模式切换 / 退出原因 / 启动游标，全部写进 累计，随 取累计 输出。
    void 记诊断(int 模式, int 退出原因, int 退出错误码 = 0);
    void 记启动(int 模式, std::int64_t 会话, std::int64_t 起点,
                std::int64_t 补录终点, std::int64_t 实时起点);

    char m_字母;
    同步::同步队列& m_队列;
    同步::USN分派器 m_分派器;
    std::int64_t m_旧名超时秒;
    std::int64_t m_会话编号;
    std::int64_t m_起点编号;
    bool m_补录 = false;
    std::int64_t m_补录起始 = 0;
    std::function<void(std::int64_t, std::int64_t)> m_进度回调;
    // 背压豁免：暂停同步/扫描建库期间不等待队列回落（旧源 :1759）。
    std::function<bool()> m_背压豁免;
    // 通用读错误处理（旧源 :1920-1936）：返回 1 = 结束本盘读线程（盘消失/库退出/管理员重扫）。
    std::function<int(int)> m_读错误处理;
    // DOM-3：引擎级全局停止（旧源 同步运行/全部停止监视语义）——置位后本线程随循环退出。
    const std::atomic<bool>* m_全局停止 = nullptr;
    std::thread m_线程;
    std::atomic<bool> m_运行{false};
    std::atomic<bool> m_停止{true};
    // D-455：API 回退分支空闲时阻塞在条件变量上（0 次唤醒），停止() 唤醒。
    std::mutex m_停止等待锁;
    std::condition_variable m_停止等待;
    std::atomic<bool> m_已打开{false};
    std::atomic<bool> m_需要重建{false};
    std::atomic<int> m_打开状态{0};
    mutable std::mutex m_统计锁;
    累计 m_累计{};
};

}  // namespace 迅捷搜::平台::Windows
