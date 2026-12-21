// 同步/USN批处理器.h
// 旧源：MFT:1280-1589（读一批返回缓冲，首 8 字节为「下一 USN」，其后逐条 USN_RECORD）
//       与 src/文件同步更新:1769-1923（逐条转事件入队）
//
// 把「一块原始缓冲」变成「队列事件」：跨平台，便于单测；Windows 线程只负责读批与调度。
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

#include "USN分派器.h"

namespace 迅捷搜::同步 {

struct 批统计 {
    std::size_t 记录数 = 0;
    std::size_t 已压入 = 0;   // 真正产生了队列事件（含配对后的重命名）
    std::size_t 未压入 = 0;   // 旧名暂存、单发 CLOSE 等
    std::size_t 解析失败 = 0;
    std::size_t 超额丢弃 = 0;  // 安全阀触发：队列超过硬上限，丢弃本批剩余
};

class USN批处理器 {
public:
    explicit USN批处理器(USN分派器& 分派器);

    // 补偿回放：只把时间戳 >= 起始时间戳的“新增/重命名新名/重命名旧名/删除”
    // 记录入队，忽略修改类；必须回放删除与旧名，否则停机期间删掉的文件会永久
    // 留在库中，重命名也只加新名、不摘旧名。关闭后恢复正常语义。
    void 设置补录(bool 启用, std::int64_t 起始时间戳);
    void 关闭补录();

    // 启动瞬间 journal 终点：之后的记录按“实时”优先出队，不跳过任何补录记录。
    void 设置实时起点(std::int64_t 编号) { m_分派器.设置实时起点(编号); }

    // 缓冲：读一批 返回的原始块（有效字节含首 8 字节「下一 USN」）
    批统计 处理(std::string_view 盘符, const std::uint8_t* 缓冲, std::size_t 有效字节);

    // 队列背压（旧源 文件同步更新:408 USN队列文件上限=3000 + :1746 判断循环）。
    // 队列超过上限时在读线程内等待消费，保证队列有界——否则压入跑赢消费会无界增长
    // （用户现场：133 万积压 / 1500 万事件 / 9GB 内存）。上限 0 = 关闭（单测）。
    // 应停止：线程退出时丢弃剩余记录；豁免：暂停/扫描建库期间不等待（否则全部
    // USN 监视线程停摆整个重扫周期，journal 回绕后静默丢更新）。
    // 动态上限：给了就每次现取（宿主运行期调 xjs_SetValue 立即生效），不给则用固定上限。
    void 设置背压(std::size_t 上限, std::function<bool()> 应停止, std::function<bool()> 豁免,
                std::function<std::size_t()> 动态上限 = {});

private:
    // 队列满时等待；返回 false 表示应放弃本批剩余记录（线程退出或触发安全阀）。
    // 超额 输出：false 是因为超过硬上限（安全阀），而非线程退出。
    bool 等待队列回落(bool& 超额);

    USN分派器& m_分派器;
    bool m_补录 = false;
    std::int64_t m_补录起始 = 0;
    std::atomic<std::size_t> m_背压上限{0};
    std::function<std::size_t()> m_动态上限;
    std::function<bool()> m_应停止;
    std::function<bool()> m_豁免;
};

}  // namespace 迅捷搜::同步
