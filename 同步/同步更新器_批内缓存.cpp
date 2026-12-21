// 同步/同步更新器_批内缓存.cpp
// 批内查同父同名、路径定位与缓存失效。
#include "同步更新器.h"
#include "../存储/文件属性压缩.h"
#include "../索引/文件路径索引.h"
#include "../索引/路径拼接.h"
#include "../平台/平台.h"
#include "../工具/时间戳.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::同步 {
namespace {

}  // namespace

std::int32_t 同步更新器::查同父同名(std::int32_t 父ID, std::string_view 文件名) {
    const std::int32_t 名字索引 = m_名字.查找文本(文件名);
    if (名字索引 < 0) {
        return -1;  // 名字池里没有这个名字，库里不可能有行
    }
    return 查同父同名_按槽(父ID, 名字索引);
}

std::int32_t 同步更新器::查同父同名_按槽(std::int32_t 父ID, std::int32_t 名字索引) {
    if (父ID < 0 || 名字索引 < 0) {
        return -1;
    }
    校准批内缓存代际();
    m_批内活动时刻 = std::chrono::steady_clock::now();  // D-227：跨批保留的空闲淘汰计时
    // 键编码保证非 0（平铺表以键 0 为空槽）：目录状态 = 父ID+1；条目 = (父ID, 名字索引+1)
    const std::uint64_t 目录键 = static_cast<std::uint32_t>(父ID + 1);
    const std::int32_t* 状态 = m_批内目录状态->查找(目录键);
    const std::int32_t 状态值 = 状态 != nullptr ? *状态 : 0;
    const bool 已访问 = (状态值 & 1) != 0;
    const bool 全量 = (状态值 & 2) != 0;
    const std::uint64_t 条目键 = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(父ID)) << 32) |
                                 static_cast<std::uint32_t>(名字索引 + 1);
    if (已访问) {
        const std::int32_t* 命中 = m_批内查表->查找(条目键);
        if (命中 != nullptr) {
            const std::int32_t 行ID = *命中;
            if (行ID < 0) {
                return -1;  // 未命中负缓存
            }
            // 命中校验：行有效且 父索引/名字索引 与键一致——增删改/行ID复用的陈旧命中在此自愈
            if (m_内存.取有效行地址(行ID) != nullptr &&
                m_内存.取父索引(行ID) == 父ID &&
                m_内存.取文件名索引(行ID) == 名字索引) {
                return 行ID;
            }
            // 校验失败 → 落到走链重查（走完刷新缓存）
        } else if (全量) {
            return -1;  // 全量建表后无此条目 = 真不存在（新增行经 批内缓存插入 已入表）
        }
    }
    std::int32_t 结果 = -1;
    std::uint64_t 扫过 = 0;
    // 环兜底：正常链长 < 槽数；链被损坏成环时走满上限即停，否则本循环永不退出。
    const std::size_t 上限 = m_索引.子链().走链上限();
    for (std::int32_t 子 = m_索引.子链().取首子ID(父ID); 子 >= 0 && 扫过 < 上限;
         子 = m_索引.子链().取下一兄弟(子)) {
        ++扫过;
        if (m_内存.取有效行地址(子) == nullptr) {
            continue;  // 删除未摘链的僵尸条目：父索引校验兜底
        }
        const std::int32_t 子名索引 = m_内存.取文件名索引(子);
        if (已访问 && 子名索引 >= 0) {
            // 全量建表：同名保留链首（与逐条比较语义一致）
            const std::uint64_t 子键 = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(父ID)) << 32) |
                                       static_cast<std::uint32_t>(子名索引 + 1);
            m_批内查表->插入若不存在(子键, 子);
        }
        if (子名索引 == 名字索引 && 结果 < 0) {
            结果 = 子;
            // 首次访问只为“查这个已存在的名字”：命中即可停，不必把上千个兄弟全塞进缓存。
            // 只有首次未命中（说明可能是新条目）才在第二次访问时全量建表；语义仍是链首优先。
            if (!已访问) {
                break;
            }
        }
    }
    m_批内查表->插入(条目键, 结果);  // 本次答案入缓存（含未命中 -1）
    m_批内目录状态->插入(目录键, 已访问 ? 3 : 1);  // 第二次遍历→全量；首次→已访问
    return 结果;
}

std::int32_t 同步更新器::批内路径定位(std::string_view 完整路径) {
    // 镜像 索引::取文件路径ID 的区分大小写下降（文件路径索引.cpp 路径定位主流程），
    // 但每层经 查同父同名_按槽 走批内子项缓存；根段扫描根表（条目极少）。
    if (完整路径.empty()) {
        return -1;
    }
    thread_local std::vector<std::string_view> 段数组;
    段数组.clear();
    {
        std::size_t 起 = 0;
        for (std::size_t i = 0; i <= 完整路径.size(); ++i) {
            if (i == 完整路径.size() || 迅捷搜::平台::是路径分隔符(完整路径[i])) {
                if (i > 起) {
                    段数组.push_back(完整路径.substr(起, i - 起));
                }
                起 = i + 1;
            }
        }
    }
    if (段数组.empty()) {
        return -1;
    }
    // POSIX 绝对路径以 "/" 开头：根名固定 "/"，段从第 0 层起；Windows 以首段 "C:" 作根。
    const bool POSIX绝对 = 完整路径.size() > 1 && 完整路径.front() == '/' &&
                           完整路径.find(':') == std::string_view::npos;
    std::string_view 根名;
    std::size_t 起始层 = 1;
    if (POSIX绝对) {
        根名 = "/";
        起始层 = 0;
    } else {
        根名 = 段数组[0];
    }
    // 根入口：盘符根名唯一，扫根表取第一个命中（行有效 + 父索引为根 + 名字相等）
    std::int32_t 当前ID = -1;
    for (const std::int32_t 根ID : m_索引.根表().数组()) {
        if (根ID < 0 || static_cast<std::size_t>(根ID) >= m_内存.槽数() ||
            m_内存.取有效行地址(根ID) == nullptr) {
            continue;
        }
        const std::int32_t 父 = m_内存.取父索引(根ID);
        if (父 != -1) {
            continue;  // 盘符根父索引必须是 -1，不接受自指
        }
        const std::int32_t 名槽 = m_内存.取文件名索引(根ID);
        if (名槽 < 0 || !m_名字.是否有效(static_cast<std::size_t>(名槽))) {
            continue;
        }
        if (m_名字.取文本(static_cast<std::size_t>(名槽)) == 根名) {
            当前ID = 根ID;
            break;
        }
    }
    if (当前ID == -1) {
        return -1;
    }
    for (std::size_t 层 = 起始层; 层 < 段数组.size(); ++层) {
        const std::int32_t 名槽 = m_名字.查找文本(段数组[层]);
        if (名槽 < 0) {
            return -1;  // 任一层名字池无此名 → 路径必不存在（旧源 :6048 同款早期退出）
        }
        当前ID = 查同父同名_按槽(当前ID, 名槽);
        if (当前ID < 0) {
            return -1;
        }
    }
    return 当前ID;
}

void 同步更新器::批内缓存插入(std::int32_t 父ID, std::int32_t 名字索引, std::int32_t 行ID) {
    if (父ID < 0 || 名字索引 < 0 || 行ID < 0) {
        return;
    }
    校准批内缓存代际();
    m_批内活动时刻 = std::chrono::steady_clock::now();
    // 目录未进过批内缓存：跳过（下次查询自然走链，无需建表）
    const std::uint64_t 目录键 = static_cast<std::uint32_t>(父ID + 1);
    if (m_批内目录状态->查找(目录键) == nullptr) {
        return;
    }
    const std::uint64_t 条目键 = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(父ID)) << 32) |
                                 static_cast<std::uint32_t>(名字索引 + 1);
    m_批内查表->插入(条目键, 行ID);  // 覆盖过期负缓存/陈旧行
}

void 同步更新器::批结束() {
    // D-227：不再"每批整体释放"。批内缓存的价值是"同一目录只建一次表"，
    // 而同步事件常常每条一批（系统自身每秒几条文件活动）——每批重置等于**每个事件**
    // 都把父目录子链全扫一遍：实测 5.67M 行库中一条新增耗时 96~117ms（目录全量建表走链），
    // 一条新增就吃掉一个核的 5~10%，即用户看到的"闲时/复制文件时 CPU 高，原版一直是 0"。
    // 改为跨批保留 + 双重淘汰：条目/目录数超预算即整块归还系统（内存有界）；
    // 空闲 5 秒无变动也整块归还（空闲态仍零常驻，D-215 约束不破）。
    constexpr std::size_t 条目预算 = 1u << 18;  // 键 8B + 值 4B ≈ 3MB
    constexpr std::size_t 目录预算 = 1u << 16;  // ≈ 0.8MB
    const auto 现在 = std::chrono::steady_clock::now();
    const bool 有缓存 = m_批内查表->成员数() != 0 || m_批内目录状态->成员数() != 0;
    if (!有缓存) {
        m_批内父路径.clear();
        return;
    }
    if (m_批内查表->成员数() >= 条目预算 || m_批内目录状态->成员数() >= 目录预算 ||
        现在 - m_批内活动时刻 >= std::chrono::seconds(5)) {
        m_批内查表->重置();
        m_批内目录状态->重置();
        m_批内父路径.clear();
    }
}

bool 同步更新器::空闲收缩() {
    bool 变化 = m_名字.空闲收缩容量();
    变化 = m_索引.空闲收缩容量() || 变化;
    // 2026-12-14：默认查询序的分段容量也归这里收（512 万行实测空余 193 万条 ≈ 6.7MB）。
    // 段插入/分裂的 capacity 冗余只能靠这里还，加载与同步都不会自己缩。
    if (m_默认序 != nullptr) {
        变化 = m_默认序->空闲收缩分段() || 变化;
    }
    return 变化;
}

void 同步更新器::校准批内缓存代际() {
    if (!m_缓存代际) {
        return;
    }
    const std::uint64_t 当前代际 = m_缓存代际->load(std::memory_order_acquire);
    if (当前代际 == m_已同步代际) {
        return;
    }
    m_批内查表->重置();
    m_批内目录状态->重置();
    m_批内父路径.clear();
    m_已同步代际 = 当前代际;
}

void 同步更新器::递增批内缓存代际() {
    校准批内缓存代际();
    if (!m_缓存代际) {
        return;
    }
    const std::uint64_t 新代际 =
        m_缓存代际->fetch_add(1, std::memory_order_acq_rel) + 1;
    m_已同步代际 = 新代际;
}

void 同步更新器::失效批内缓存() {
    校准批内缓存代际();
    m_批内查表->重置();
    m_批内目录状态->重置();
    m_批内父路径.clear();
}

std::int32_t 同步更新器::按路径找ID(std::string_view 完整路径) {
    // 先走批内缓存版下降（API 事件每条都按路径定位，逐层走链 O(兄弟数) 是其热点）；
    // 未命中再回退索引层原实现（含 Windows 大小写不敏感档），语义与改动前一致。
    std::int32_t 命中 = 批内路径定位(完整路径);
    // Windows 文件系统路径默认大小写不敏感；API 通知里的盘符/目录大小写可能与扫描入库时不同，
    // 例如用户从资源管理器进入 `C:\Users\Admin`，库中保存的是 `C:\Users\admin`。
    // 精确查找未命中时再走原版 `数据库_取文件路径ID_忽略大小写` 的逐层折大小写比较。
    if (命中 < 0) {
        if (迅捷搜::平台::默认路径大小写不敏感()) {
            return 迅捷搜::索引::取文件路径ID_忽略大小写(
                m_内存, m_名字, m_索引.根表(), m_索引.子链(), 完整路径);
        }
        命中 = 迅捷搜::索引::取文件路径ID(m_内存, m_名字, m_索引.根表(), m_索引.子链(), 完整路径);
    }
    return 命中;
}

}  // namespace 迅捷搜::同步
