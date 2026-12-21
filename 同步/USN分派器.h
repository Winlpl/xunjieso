// 同步/USN分派器.h
// 旧源：MFT:418-440（是否为旧文件名/是否为新文件名）、src/文件同步更新:1769-1923
//       （事件_修改文件/文件重命名/硬链接改变/文件被删除/超时错误 → 五类压入）
//
// 重命名在 USN 里是**两条记录**：先 RENAME_OLD_NAME（名字=旧名），后 RENAME_NEW_NAME（名字=新名），
// 且两条记录的文件编号相同。分派器负责把旧名暂存、与新名配对后压入一条重命名事件；
// 旧名长时间等不到新名（被覆盖/丢记录）则按删除处理（旧源 事件_超时错误）。
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include "USN记录.h"
#include "同步队列.h"
#include "同步类型.h"

namespace 迅捷搜::同步 {

// 「旧名超时」的时钟口径 —— DOM-10：原版 m_启动时间 = 入队时刻 取启动时间
// （USN:599-607），超时自入队起算（USN:1032），与记录自身时间戳无关。
// 旧实现拿 记录.时间戳/1e7 起算：journal 回放的历史记录时间戳可能早已超窗，
// 入队即被判超时；而实时记录的时间戳若滞后又可能永不超时。改为压入时记
// 「入队时刻（自 1601 起秒）」，检查超时用它；记录时间戳仍用于 变化时间/补录过滤。
// 记录时间秒 给出同一尺度（自 1601 起的秒）的「现在」，供 检查超时 使用。
inline std::int64_t 记录时间秒() {
    constexpr std::int64_t 秒差_1601到1970 = 11644473600LL;
    return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                         std::chrono::system_clock::now().time_since_epoch())
                                         .count()) +
           秒差_1601到1970;
}

class USN分派器 {
public:
    explicit USN分派器(同步队列& 队列);

    // 启动瞬间 journal 终点：USN 编号 >= 该值的记录是“实时事件”，
    // 优先出队；更早的记录仍是补录事件，按原顺序消费，不跳过。
    void 设置实时起点(std::int64_t 编号) noexcept { m_实时起点 = 编号; }

    // 处理一条 USN 记录；返回压入的类别（未知=未压入，例如旧名已暂存）。
    // 记录保持 const：同一记录对象可安全重复处理（数据来源既可复用缓冲也可复用记录值）。
    文件变化类型 处理(std::string_view 盘符, const USN记录& 记录);

    // 超时检查：旧名暂存超过 超时秒 仍未配对新名 → 按删除压入；返回处理条数
    std::size_t 检查超时(std::int64_t 当前秒, std::int64_t 超时秒);
    std::size_t 待配对数() const noexcept { return m_待配对.size(); }

    // 断点安全水位：所有待配对旧名里最小的 USN 编号（0=无待配对）。
    // 落盘断点不得越过它，否则「旧名已读、新名未到」之间退出进程时，重启从新名之后
    // 开始读 → 旧名记录永久丢失：旧行成孤儿、新名按「补建」再插一行（同文件两条行）。
    // 外部实现 NtfsIndexer.cpp:251 safePosition() 同口径。O(待配对数)，通常 0~2 项。
    std::int64_t 最小待配对USN() const;
    void 清空待配对() { m_待配对.clear(); }

    // 背压用：当前队列待处理条数（旧源 取队列数量）
    std::size_t 队列数量() const { return m_队列.数量(); }

    // 背压上限（队列侧原子值，宿主可用 xjs_SetValue 运行期调整；0 = 关闭背压）。
    std::size_t 取背压上限() const { return m_队列.取USN队列软上限(); }

private:
    struct 待配对项 {
        USN记录 记录;
        std::string 盘符;
        std::int64_t 压入秒 = 0;  // 入队时刻（记录时间秒，自 1601 起秒；DOM-10 超时起算点）
    };

    同步队列& m_队列;
    std::int64_t m_实时起点 = 0;
    std::unordered_map<std::int64_t, 待配对项> m_待配对;  // 文件编号 → 旧名记录
};

}  // namespace 迅捷搜::同步
