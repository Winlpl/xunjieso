// 同步/USN批处理器.cpp
#include "USN批处理器.h"

#include <chrono>
#include <cstring>
#include <thread>

#include "USN记录.h"

namespace 迅捷搜::同步 {

USN批处理器::USN批处理器(USN分派器& 分派器) : m_分派器(分派器) {}

void USN批处理器::设置补录(bool 启用, std::int64_t 起始时间戳) {
    m_补录 = 启用;
    m_补录起始 = 起始时间戳;
}

void USN批处理器::设置背压(std::size_t 上限, std::function<bool()> 应停止,
                            std::function<bool()> 豁免,
                            std::function<std::size_t()> 动态上限) {
    m_背压上限.store(上限, std::memory_order_relaxed);
    m_应停止 = std::move(应停止);
    m_豁免 = std::move(豁免);
    m_动态上限 = std::move(动态上限);
}

bool USN批处理器::等待队列回落(bool& 超额) {
    超额 = false;
    // 动态上限优先：宿主运行期调 xjs_SetValue 后立即生效，不必重启读线程。
    const std::size_t 上限 = m_动态上限 ? m_动态上限()
                                        : m_背压上限.load(std::memory_order_relaxed);
    if (上限 == 0) {
        return true;
    }
    // 安全阀：即使处于暂停/扫描豁免态，也不能让队列无界增长。
    // 原版靠「journal 容量有限」自然有界，但暂停若长期不恢复，实时游标会持续读到
    // journal 新记录 → 内存仍会爆（用户现场 1500 万条 / 9GB）。这里设硬天花板，
    // 超限丢弃本批剩余并计数：宁可丢变化（恢复后重建可补齐），也不能拖垮进程。
    const std::size_t 硬上限 = 上限 * 16;
    if (m_分派器.队列数量() > 硬上限) {
        超额 = true;
        return false;
    }
    std::size_t 自旋 = 0;
    while (m_分派器.队列数量() > 上限) {
        if (m_应停止 && m_应停止()) {
            return false;  // 线程要退出：剩余变化可以丢（旧源 返回(0)）
        }
        if (m_豁免 && m_豁免()) {
            return true;  // 暂停/扫描建库：继续入队，避免监听停摆导致 journal 回绕
        }
        // Windows 上 sleep_for(1ms) 实测可能睡到 15.6ms；先让出调度，
        // 连续多轮仍未回落才小睡兜底，避免背压把吞吐压成几十条/秒。
        if (++自旋 < 64) {
            std::this_thread::yield();
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(300));
            自旋 = 0;
        }
    }
    return true;
}

void USN批处理器::关闭补录() {
    m_补录 = false;
}

namespace {
inline std::uint16_t 读原16(const std::uint8_t* 数据) {
    std::uint16_t 值 = 0;
    std::memcpy(&值, 数据, sizeof(值));
    return 值;
}
inline std::uint32_t 读原32(const std::uint8_t* 数据) {
    std::uint32_t 值 = 0;
    std::memcpy(&值, 数据, sizeof(值));
    return 值;
}
inline std::int64_t 读原64(const std::uint8_t* 数据) {
    std::int64_t 值 = 0;
    std::memcpy(&值, 数据, sizeof(值));
    return 值;
}

// 补录预筛：只读记录头的 长度/主版本/时间戳/原因，不做名字的 UTF-16→UTF-8 转换。
// journal 回放动辄百万条，绝大多数会被补录规则丢弃；先筛能省掉每条一次
// std::string 堆分配 + 宽串转换（这是启动后单核空转的主因）。
bool 补录只看头部(const std::uint8_t* 数据, std::size_t 剩余, std::uint32_t& 原因,
                  std::int64_t& 时间戳, std::size_t& 记录长) {
    if (数据 == nullptr || 剩余 < 8) return false;
    记录长 = 读原32(数据);
    const std::uint16_t 主版本 = 读原16(数据 + 4);
    const std::size_t 头长 = (主版本 >= 3) ? 76 : 60;
    if (记录长 < 头长 || 记录长 > 剩余) return false;
    时间戳 = 读原64(数据 + (主版本 >= 3 ? 48 : 32));
    原因 = 读原32(数据 + (主版本 >= 3 ? 56 : 40));
    return true;
}
}  // namespace

批统计 USN批处理器::处理(std::string_view 盘符, const std::uint8_t* 缓冲, std::size_t 有效字节) {
    批统计 统计;
    if (缓冲 == nullptr || 有效字节 <= 8) {
        return 统计;  // 只有「下一 USN」头，本批没有记录
    }
    std::size_t 偏移 = 8;  // 跳过缓冲首的下一 USN 编号
    // 记录缓冲提升到循环外：名字容量跨记录复用（解析USN记录 原地 clear+重填），
    // journal 回放百万条时不再每条一次名字分配；名字 move 进事件后由下一条重填。
    USN记录 记录;
    while (偏移 + 8 <= 有效字节) {
        std::size_t 消耗 = 0;
        if (m_补录) {
            // 先只读头部按 原因/时间戳 筛一遍，被丢弃的记录不付名字转换成本。
            std::uint32_t 原因 = 0;
            std::int64_t 时间戳 = 0;
            if (!补录只看头部(缓冲 + 偏移, 有效字节 - 偏移, 原因, 时间戳, 消耗)) {
                ++统计.解析失败;
                break;  // 记录链断了，后面的不可信
            }
            ++统计.记录数;
            const bool 太旧 = 时间戳 != 0 && 时间戳 < m_补录起始;
            const bool 删除 = (原因 & USN原因::文件删除) != 0;
            const bool 新增 = (原因 & (USN原因::文件创建 | USN原因::重命名新名)) != 0;
            const bool 旧名 = (原因 & USN原因::重命名旧名) != 0;
            // 补录是从 journal 回放停机期间的状态变化，必须保留删除和重命名旧名：
            // 否则停机期间删除的文件会永久留在库中（用户实测：Explorer 已没有
            // `新建... RTF 格式 (3).rtf`，重构版仍能按路径搜到），重命名也会
            // 只加新名、不摘旧名。修改类事件仍可跳过，补录只追结构变化。
            if (太旧 || (!删除 && !新增 && !旧名)) {
                ++统计.未压入;
                偏移 += 消耗;
                continue;
            }
        }
        // 复用循环外的 记录 缓冲（见上方注释）；解析成功会覆盖全部字段、名字原地重填。
        if (!解析USN记录(缓冲 + 偏移, 有效字节 - 偏移, 记录, 消耗) || 消耗 == 0) {
            ++统计.解析失败;
            break;  // 记录链断了，后面的不可信
        }
        if (!m_补录) ++统计.记录数;  // 补录路径已在头部预筛时计过
        // 队列背压：超上限时在本读线程内等待消费（旧源 文件同步更新:1746）。
        // 队列因此有界，不会出现「压入跑赢消费 → 千万条积压 / 9GB 内存」。
        bool 超额 = false;
        if (!等待队列回落(超额)) {
            if (超额) ++统计.超额丢弃;
            return 统计;  // 线程退出 / 安全阀：本批剩余记录丢弃
        }
        const 文件变化类型 类型 = m_分派器.处理(盘符, 记录);
        if (类型 == 文件变化类型::未知) {
            ++统计.未压入;
        } else {
            ++统计.已压入;
        }
        偏移 += 消耗;
    }
    return 统计;
}

}  // namespace 迅捷搜::同步
