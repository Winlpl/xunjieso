// 平台/Windows/USN读数线程_Windows.cpp
#include "USN读数线程_Windows.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "API监听_Windows.h"
#include "USN监听_Windows.h"
#include "../../工具/线程类型.h"

namespace 迅捷搜::平台::Windows {
namespace {

// 旧源 文件同步更新:408 USN队列文件上限 = 3000：现由 同步队列::取USN队列软上限 提供
// （默认同为 3000，宿主可用 xjs_SetValue 运行期调整），本文件不再持有常量。

// 旧源 :1178/:1179 —— 日志被删除/重建：自动重建并从头读
bool 需要重建日志(std::uint32_t 错误码) { return 错误码 == 1178u || 错误码 == 1179u; }

}  // namespace

USN读数线程::USN读数线程(char 盘符字母, 同步::同步队列& 队列, std::int64_t 旧名超时秒,
                         std::int64_t 会话编号, std::int64_t 起点编号,
                         std::function<void(std::int64_t, std::int64_t)> 进度回调,
                         bool 补录, std::int64_t 补录起始,
                         std::function<bool()> 背压豁免,
                         std::function<int(int)> 读错误处理,
                         const std::atomic<bool>* 全局停止)
    : m_字母(盘符字母), m_队列(队列), m_分派器(队列), m_旧名超时秒(旧名超时秒),
      m_会话编号(会话编号), m_起点编号(起点编号),
      m_补录(补录), m_补录起始(补录起始), m_进度回调(std::move(进度回调)),
      m_背压豁免(std::move(背压豁免)), m_读错误处理(std::move(读错误处理)),
      m_全局停止(全局停止) {}

USN读数线程::~USN读数线程() { 停止(); }

void USN读数线程::启动() {
    if (m_运行.load()) {
        return;
    }
    m_停止.store(false);
    m_运行.store(true);
    // 线程函数退出即视为不再运行：让 添加指定盘监听 能识别「已退出的残壳」并安全替换
    m_线程 = std::thread([this] {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_USN_READER);
        循环();
        m_运行.store(false, std::memory_order_release);
    });
}

void USN读数线程::停止() {
    m_停止.store(true);
    {
        // D-455：空闲时两条分支都阻塞在 m_停止等待 上（API 回退分支整段等；USN 直读分支
        // 追平后等 1s/5s），必须显式唤醒。
        std::lock_guard<std::mutex> 锁(m_停止等待锁);
    }
    m_停止等待.notify_all();
    if (m_线程.joinable()) {
        // 读线程空闲时睡在条件变量上，notify_all 已把它叫醒；空闲等待上限 5 秒是兜底。
        // 读已改成不在内核里阻塞（BytesToWaitFor=0），所以这里不再依赖 CancelSynchronousIo；
        // 保留它只是万一有别的同步 I/O 落在本线程上时的加速。
        const HANDLE 线程句柄 = static_cast<HANDLE>(m_线程.native_handle());
        bool 已退出 = false;
        for (int 等 = 0; 等 < 100 && !已退出; ++等) {
            已退出 = ::WaitForSingleObject(线程句柄, 10) == WAIT_OBJECT_0;
            if (!已退出) (void)::CancelSynchronousIo(线程句柄);
        }
        if (!已退出) {
            // 1 秒内没退出：记一笔取证后继续 join。绝不能 detach —— 线程函数还引用 this，
            // detach 等于把 UAF 交给运气。正常路径走不到这里。
            std::lock_guard<std::mutex> 锁(m_统计锁);
            ++m_累计.停止超时;
        }
        m_线程.join();
    }
    m_运行.store(false);
}

USN读数线程::累计 USN读数线程::取累计() const {
    std::lock_guard<std::mutex> 锁(m_统计锁);
    return m_累计;
}

void USN读数线程::记诊断(int 模式, int 退出原因, int 退出错误码) {
    std::lock_guard<std::mutex> 锁(m_统计锁);
    if (模式 != 0) m_累计.模式 = 模式;
    if (退出原因 != 0) { m_累计.退出原因 = 退出原因; m_累计.退出错误码 = 退出错误码; }
    m_累计.需要重建 = m_需要重建.load(std::memory_order_acquire);
}

void USN读数线程::记启动(int 模式, std::int64_t 会话, std::int64_t 起点,
                          std::int64_t 补录终点, std::int64_t 实时起点) {
    std::lock_guard<std::mutex> 锁(m_统计锁);
    m_累计.模式 = 模式;
    m_累计.启动会话 = 会话;
    m_累计.启动起点 = 起点;
    m_累计.补录终点 = 补录终点;
    m_累计.实时起点 = 实时起点;
}

void USN读数线程::循环() {
    USN监听 监听;
    if (!监听.打开(m_字母)) {
        // 原版同口径：USN 不可用（非管理员 / FAT / 卷句柄被拒）时，退回整盘 API 目录监听。
        // 否则线程直接退出，新建文件永远不会进库 —— 这正是“新建 RTF 搜不到”的根因。
        m_打开状态.store(2);
        记诊断(2, 0);
        API监听线程 回退监听(std::wstring(1, m_字母) + L":\\", m_队列);
        回退监听.启动();
        for (int 等 = 0; 等 < 500 && 回退监听.取打开状态() == 0; ++等) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const int 回退状态 = 回退监听.取打开状态();
        m_打开状态.store(回退状态 == 1 ? 1 : 2);
        while (!m_停止.load()) {
            // D-455：这里只等停止旗标，事件本身由 回退监听 的 ReadDirectoryChangesW 阻塞接收。
            // 原来 100ms 睡一次是纯空转：4 盘 = 40 次/秒唤醒、40 次/秒上下文切换（控制台实测
            // 66 次/秒里的主要来源）。改成条件变量阻塞后，空闲 0 唤醒；停止时 100ms 延迟也没了。
            std::unique_lock<std::mutex> 锁(m_停止等待锁);
            m_停止等待.wait(锁, [this] { return m_停止.load(); });
        }
        回退监听.停止();
        m_已打开.store(false);
        记诊断(0, 1);
        m_运行.store(false);
        return;
    }
    m_已打开.store(true);
    m_打开状态.store(1);
    记诊断(1, 0);

    std::vector<std::uint8_t> 缓冲(USN监听::建议缓冲字节());
    同步::USN批处理器 批处理器(m_分派器);
    // 队列背压（旧源 :1746）：超上限（默认 3000 条，宿主可用 xjs_SetValue 运行期调整）
    // 即等待消费，避免无界增长。线程停止时丢弃剩余；暂停同步/扫描建库时豁免。
    // 动态上限每次现取：改完立即生效，不必重启读线程。
    批处理器.设置背压(m_队列.取USN队列软上限(), [this] { return m_停止.load(); }, m_背压豁免,
                      [this] { return m_队列.取USN队列软上限(); });
    const std::string 盘符文本 = std::string(1, m_字母) + ":";

    // 旧源 置开始USN：会话/起点为 0 时取当前 journal 的会话号与终点号；
    // 已保存的起点必须校验 journal 是否被重建/覆盖，否则从终点继续并标记需要重建。
    // 补录模式：老库第一次启动没有 USN 断点，从 FirstUsn 回放，只收最近的新增事件。
    bool 补录中 = m_补录;
    std::int64_t 补录终点 = 0;
    std::int64_t 会话编号 = (m_会话编号 == 0) ? 监听.取会话编号() : m_会话编号;
    // 启动瞬间只取一次 journal 终点：补录终点与实时起点必须同一点。
    // 分两次查询时，两次之间到达的记录落在 (补录终点, 实时起点) 区间里——
    // 补录按旧终点停、实时从新起点读，中间几条事件会被整段跳过。
    const std::int64_t 启动终点 = 监听.取终点编号();
    std::int64_t 起点 = 0;
    if (补录中) {
        // 原版置开始USN：补录从“保存的断点”开始，不是 FirstUsn。只有断点缺失/被
        // 覆盖时才退回 journal 起点；否则每次启动都把整段 journal 重放一遍，新文件
        // 事件会排在几百万条历史后面（用户现场）。
        if (m_起点编号 != 0 && !监听.USN是否被重建(m_会话编号) &&
            !监听.USN是否被覆盖(m_起点编号)) {
            起点 = m_起点编号;
        } else {
            起点 = 监听.取起点编号();
        }
        补录终点 = 启动终点;
        批处理器.设置补录(true, m_补录起始);
        // 原版启动补录必须从保存断点覆盖到当前终点；不能因为断层大就跳过。
        // 跳过会把应用启动前新建的文件夹/文件永久留到下一次全量重建（用户现场：
        // 18:05 新建文件夹/RTF，18:06 启动程序，全都搜不到）。
    } else {
        起点 = (m_起点编号 == 0) ? 启动终点 : m_起点编号;
        if (m_起点编号 != 0 && (监听.USN是否被重建(m_会话编号) || 监听.USN是否被覆盖(m_起点编号))) {
            // DOM-3 旧源 文件同步更新:102-108：置开始 USN 失败（journal 被重建/覆盖）
            // → 停止 + 移除监听 + 返回「USN被覆盖」；文件搜索:1838-1846 收到非成功
            // → 数据库_清空 + 同步恢复失败 + 错误码。不再静默从新 journal 终点续读。
            m_需要重建.store(true, std::memory_order_release);
            bool 交上层处置 = false;
            if (m_读错误处理 && m_读错误处理(-100) == 1) {  // -100 = USN被覆盖或重建（旧源 USN错误原因）
                交上层处置 = true;
            }
            if (交上层处置 || (m_全局停止 != nullptr && m_全局停止->load(std::memory_order_acquire))) {
                m_已打开.store(false);
                记诊断(0, 交上层处置 ? 2 : 3, -100);
                m_运行.store(false, std::memory_order_release);
                监听.关闭();
                return;
            }
            起点 = 启动终点;
        }
    }
    // 启动瞬间的 journal 终点是“实时”与“旧断点补录”的分界：此前记录仍全部
    // 按原顺序入队消费，此后记录优先出队，避免实时新建被几百万条历史压在队尾。
    // 补录模式从补录终点（=启动终点）接续实时，避免两终点之间的记录丢失。
    const std::int64_t 实时起点 = 补录中 ? 补录终点 : 启动终点;
    // 启动断点已追平（含保存断点恰好等于 journal 终点）：补录模式必须立刻关闭，
    // 否则批处理器会一直按补录规则丢掉实时修改事件（一直等不到“完成”那一刻）。
    if (补录中 && 起点 >= 补录终点) {
        批处理器.关闭补录();
        补录中 = false;
    }
    批处理器.设置实时起点(实时起点);
    记启动(1, 会话编号, 起点, 补录终点, 实时起点);
    if (m_进度回调) m_进度回调(会话编号, 起点);
    std::int64_t 上次检查秒 = 同步::记录时间秒();
    std::int64_t 实时游标 = 实时起点;
    auto 累计统计 = [this](const 同步::批统计& 统计) {
        std::lock_guard<std::mutex> 锁(m_统计锁);
        ++m_累计.批数;
        m_累计.记录数 += 统计.记录数;
        m_累计.已压入 += 统计.已压入;
        m_累计.未压入 += 统计.未压入;
        m_累计.解析失败 += 统计.解析失败;
        m_累计.超额丢弃 += 统计.超额丢弃;
    };

    // 停止中（本线程停止 / 引擎全局停止）。读错误分支必须先问它：停止() 用
    // CancelSynchronousIo 打断内核等待会让本次读返回错误，若照常交上层处置，管理员下
    // 会触发「指定盘增量重扫」——一次正常退出被放大成全盘重扫。
    const auto 停止中 = [this] {
        return m_停止.load() ||
               (m_全局停止 != nullptr && m_全局停止->load(std::memory_order_acquire));
    };

    // D-232：进度回调去重的上一次值（空闲期编号不变则不回调，见循环内注释）
    std::int64_t 上次回调会话 = -1;
    std::int64_t 上次回调编号 = -1;
    // DOM-3：引擎级「同步恢复失败」/全部停止后，各盘读线程随循环退出（旧源 全部停止监视）。
    while (!m_停止.load() &&
           (m_全局停止 == nullptr || !m_全局停止->load(std::memory_order_acquire))) {
        bool 空闲 = true;
        bool 本轮读错 = false;  // 读失败但未致命：本轮回完睡一下，避免错误态忙等
        const std::int64_t 本轮起点 = 起点;
        // 本轮耗时分解（纳秒），循环末尾一次性并入 累计（一次锁，不拖慢每条记录）。
        std::int64_t 本轮读批纳秒 = 0;
        std::int64_t 本轮解析纳秒 = 0;
        std::int64_t 本轮回调纳秒 = 0;
        const auto 计时起点 = [] { return std::chrono::steady_clock::now(); };
        const auto 计时纳秒 = [](const std::chrono::steady_clock::time_point& 起) {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - 起)
                .count();
        };

        // 补录游标：从保存断点顺序追到启动终点，一条不跳。
        if (起点 < 补录终点) {
            // 读用「全部原因」掩码：内核按 ReasonMask 过滤，若尾部只剩被滤掉的记录，读线程会
            // 睡死在里面（F 盘实测卡在 补录剩余 6 万字节，直到该盘有新活动才被顶醒）。
            // 全原因下内核总有记录可回，批处理器自己按 原因/时间戳 预筛丢弃（补录只看头部，
            // 不付名字转换成本）。
            const auto 读起 = 计时起点();
            auto 读 = 监听.读一批(起点, 缓冲, USN监听::全部原因);
            本轮读批纳秒 += 计时纳秒(读起);
            if (读.成功 && 读.记录数 > 0) {
                空闲 = false;
                const auto 解起 = 计时起点();
                const auto 统计 = 批处理器.处理(盘符文本, 缓冲.data(), 读.有效字节);
                本轮解析纳秒 += 计时纳秒(解起);
                累计统计(统计);
                if (统计.超额丢弃 > 0) {
                    // 安全阀丢弃无法避免：上报给引擎转成通用错误回调（宿主据此决定重扫/告警）。
                    m_队列.通知丢弃(盘符文本,
                                    "USN 事件队列超过硬天花板，本批剩余记录被丢弃（需重扫补齐）");
                }
                起点 = (读.下一编号 < 补录终点) ? 读.下一编号 : 补录终点;
                if (补录中 && 起点 >= 补录终点) {
                    批处理器.关闭补录();
                    补录中 = false;
                }
            } else if (!读.成功) {
                if (停止中()) break;
                if (需要重建日志(读.错误码)) {
                    监听.创建USN日志();
                    起点 = 0;
                    m_需要重建.store(true, std::memory_order_release);
                    会话编号 = 监听.取会话编号();
                    {
                        std::lock_guard<std::mutex> 锁(m_统计锁);
                        ++m_累计.日志重建;
                    }
                    // P2-14：日志被重建/覆盖不能静默续读——交上层处置（1=停止本盘线程）。
                    if (m_读错误处理 && m_读错误处理(读.错误码) == 1) {
                        记诊断(0, 4, 读.错误码);
                        break;
                    }
                } else {
                    {
                        std::lock_guard<std::mutex> 锁(m_统计锁);
                        ++m_累计.读错误;
                    }
                    本轮读错 = true;
                    // P2-13：通用读错误交上层判定；返回 1 = 盘消失/库退出/需重扫 → 结束本盘线程
                    if (m_读错误处理 && m_读错误处理(读.错误码) == 1) {
                        记诊断(0, 4, 读.错误码);
                        break;
                    }
                }
            } else if (读.下一编号 > 起点) {
                起点 = (读.下一编号 < 补录终点) ? 读.下一编号 : 补录终点;
                if (补录中 && 起点 >= 补录终点) {
                    批处理器.关闭补录();
                    补录中 = false;
                }
            }
        }

        // 实时游标：同一 USN 句柄、另一读取位置，从启动终点紧跟新记录。
        // 与补录共用队列；实时事件由分派器标记后优先出队，不等补录读完。
        std::size_t 实时本批记录 = 0;
        {
            // 实时读同样不阻塞（BytesToWaitFor=0）：空闲节奏交给循环末尾的条件变量等待，
            // 停止() 能立刻唤醒，不再依赖 CancelSynchronousIo。
            const auto 实时读起 = 计时起点();
            auto 读 = 监听.读一批(实时游标, 缓冲);
            本轮读批纳秒 += 计时纳秒(实时读起);
            if (读.成功) {
                if (读.记录数 > 0) {
                    空闲 = false;
                    实时本批记录 = 读.记录数;
                    const auto 解起 = 计时起点();
                    const auto 统计 = 批处理器.处理(盘符文本, 缓冲.data(), 读.有效字节);
                    本轮解析纳秒 += 计时纳秒(解起);
                    累计统计(统计);
                    if (统计.超额丢弃 > 0) {
                        m_队列.通知丢弃(盘符文本,
                                        "USN 事件队列超过硬天花板，本批剩余记录被丢弃（需重扫补齐）");
                    }
                }
                if (读.下一编号 > 实时游标) 实时游标 = 读.下一编号;
            } else if (需要重建日志(读.错误码)) {
                if (停止中()) break;
                监听.创建USN日志();
                实时游标 = 监听.取终点编号();
                起点 = 0;
                补录终点 = 0;
                m_需要重建.store(true, std::memory_order_release);
                会话编号 = 监听.取会话编号();
                {
                    std::lock_guard<std::mutex> 锁(m_统计锁);
                    ++m_累计.日志重建;
                }
                // P2-14：同上，日志被重建/覆盖交上层，不静默续读。
                if (m_读错误处理 && m_读错误处理(读.错误码) == 1) {
                    记诊断(0, 4, 读.错误码);
                    break;
                }
            } else {
                if (停止中()) break;
                {
                    std::lock_guard<std::mutex> 锁(m_统计锁);
                    ++m_累计.读错误;
                }
                本轮读错 = true;
                if (m_读错误处理 && m_读错误处理(读.错误码) == 1) {
                    记诊断(0, 4, 读.错误码);
                    break;  // P2-13：同上
                }
            }
        }

        // 补录未追平却这一轮没推进（journal 末端异常/被回绕）→ 睡 5ms 再试。
        // 补录期实时读是"立即返回"的，没有这道闸就会空转成 100% 单核。
        if (起点 < 补录终点 && 起点 == 本轮起点 && !本轮读错) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        const std::int64_t 进度编号 = (起点 >= 补录终点) ? 实时游标 : 起点;
        // 断点安全水位（外部实现 NtfsIndexer.cpp:251-256 safePosition 同口径）：
        // 待配对旧名的 USN 之前不得落断点。进程若在「旧名已读、新名未到」之间退出，
        // 重启会从新名之后续读 → 旧名记录永久丢失：旧行成孤儿、新名走「补建」再插一行，
        // 同一文件两条行（一条旧名一条新名，都搜得到）。
        // 代价：最多回放一个旧名超时窗口（默认 3 秒）内的记录，且回放幂等
        // （新建同父同名 → -2 跳过、删除不存在 → 跳过、修改重写），不额外占内存。
        const std::int64_t 待配对水位 = m_分派器.最小待配对USN();
        const std::int64_t 落盘编号 =
            (待配对水位 > 0 && 待配对水位 < 进度编号) ? 待配对水位 : 进度编号;
        {
            std::lock_guard<std::mutex> 锁(m_统计锁);
            m_累计.起点编号 = 落盘编号;
            m_累计.读批纳秒 += 本轮读批纳秒;
            m_累计.解析纳秒 += 本轮解析纳秒;
            m_累计.回调纳秒 += 本轮回调纳秒;
            // 补录游标是"实际读到哪了"；起点编号是断点安全水位（会被待配对旧名压住），
            // 两者不能混用——拿起点判断"补录追平没有"会在旧名等待期一直显示未追平。
            m_累计.补录游标 = 起点;
        }
        // D-232：编号未变化不回调——空闲时每盘仍 10 次/秒回调，下游 盘符状态_确保
        // 每次都全量深拷贝 盘符数组 再写回，4 盘空闲 = 40 次/秒纯堆拷贝，值根本没变。
        if (m_进度回调 && (会话编号 != 上次回调会话 || 落盘编号 != 上次回调编号)) {
            const auto 调起 = 计时起点();
            m_进度回调(会话编号, 落盘编号);
            本轮回调纳秒 += 计时纳秒(调起);
            上次回调会话 = 会话编号;
            上次回调编号 = 落盘编号;
        }
        // 空闲节流：读已改成不阻塞（BytesToWaitFor=0），节奏在这里给。
        //   补录未追平 → 不睡（上面已有"没推进睡 5ms"的空转闸），连续拉积压；
        //   追平后 → 1 秒上限。
        // 为什么从 5 秒改回 1 秒：CPU 由"事件条数"决定，不是"唤醒次数"。4 盘各多醒 4 次/秒，
        // 每次是一对空 ioctl（约 60µs），合计不到 0.03% 单核；而 5 秒意味着用户刚建的文件
        // 最多 5 秒搜不到（实测新建 4.6–4.8 秒、删除 5.0 秒），是可感知的功能退化。
        // 真正要做到"0 CPU + 亚秒"应让等待被目录变化事件唤醒（ReadDirectoryChangesW），
        // 而不是把周期越拉越长——拉长只会把延迟换成一点点 CPU。
        // 用条件变量等待：停止() 的 notify_all 立刻唤醒，退出不再押在 CancelSynchronousIo 上
        // （实测该 ioctl 忽略 Timeout，阻塞读只能靠取消打断，而拔出的卷可能取消失效）。
        // 读失败但未致命：错误态直接重试会忙等，睡 50ms。
        if (本轮读错) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        } else if (空闲 && 起点 >= 补录终点) {
            std::unique_lock<std::mutex> 锁(m_停止等待锁);
            m_停止等待.wait_for(锁, std::chrono::milliseconds(1000),
                               [this] { return m_停止.load(); });
        }
        (void)实时本批记录;

        // 旧名超时检查（每秒一次）：等不到新名的旧名按删除，避免库内孤儿。
        // 时钟必须与 分派器.压入秒（记录.时间戳/1e7，自 1601 起秒）同尺度，
        // 用 steady_clock（开机以来秒）会恒为负数、超时永不触发 —— 旧名永久驻留，
        // 且 最小待配对USN() 会把落盘断点永久钉住（重启补录区间越滚越长）。
        const std::int64_t 现在秒 = 同步::记录时间秒();
        if (现在秒 != 上次检查秒) {
            m_分派器.检查超时(现在秒, m_旧名超时秒);
            上次检查秒 = 现在秒;
        }
    }

    // 退出前把剩余旧名全部按删除处理（旧源线程退出语义）
    m_分派器.清空待配对();
    监听.关闭();
    记诊断(0, 1);
}

}  // namespace 迅捷搜::平台::Windows

