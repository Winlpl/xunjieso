// 引擎/引擎对象_同步恢复.cpp
// 从 引擎对象_分区同步.cpp 拆出：断点预检、延迟安排与加载后自动恢复监视。
#include "引擎对象.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "../xunjieso.h"
#include "../同步/排除目录匹配.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "../工具/时间戳.h"

namespace 迅捷搜::引擎 {

// D-325：加载恢复监视的断点预检（原版 置开始USN，USN:742-762 的加载路径等价物）。
// 保存断点对 journal 重建/覆盖 → 失效。非固定盘（DOM-9 不监视）/卷打不开/
// 无断点（扫描建库、首启）：不算失效，交由后续监听路径处理。
bool 盘符断点有效(xjs_engine* 引擎, const std::string& 盘符) {
    if (盘符.empty()) return true;
    if (迅捷搜::平台::监控键是目录(盘符)) {
        return true;  // 文件夹监听没有 USN 断点概念，目录不存在由监听打开失败处理
    }
    const char 字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符.front())));
    if (迅捷搜::平台::取盘符卷类型(字母) !=
        static_cast<int>(迅捷搜::平台::卷类型::固定)) {
        return true;  // DOM-9：可移动盘不监视（POSIX 无盘符概念，恒走此分支返回 true）
    }
    std::int64_t 会话编号 = 0;
    std::int64_t 起点编号 = 0;
    盘符状态_取(引擎, 字母, 会话编号, 起点编号);
    if (起点编号 == 0) {
        return true;  // 无断点（扫描建库/首次启动）：从 journal 终点续读
    }
    return 迅捷搜::平台::卷USN断点有效(字母, 会话编号, 起点编号);
}

void 安排延迟自动恢复同步(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return;
    }
    if (引擎->延迟同步已安排.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    const int 延迟毫秒 = 迅捷搜::平台::自动恢复同步延迟毫秒();
    if (延迟毫秒 == 0) {
        (void)自动恢复同步(引擎, true);
        return;
    }
    引擎->延迟同步停止.store(false, std::memory_order_relaxed);
    引擎->延迟同步线程 = std::thread([引擎, 延迟毫秒] {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DELAY_SYNC);
        constexpr int 步进毫秒 = 50;
        for (int 已等 = 0; 已等 < 延迟毫秒; 已等 += 步进毫秒) {
            if (引擎->延迟同步停止.load(std::memory_order_relaxed)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(步进毫秒));
        }
        if (!引擎->延迟同步停止.load(std::memory_order_relaxed)) {
            (void)自动恢复同步(引擎, true);
        }
    });
}

bool 自动恢复同步(xjs_engine* 引擎, bool 数据库加载) {
    if (引擎 == nullptr) {
        return false;
    }
    // 宿主口径优先: 标准权限/仅文件夹索引时宿主在引擎创建后立即置假,
    // 此后任何"延迟恢复/扫描收尾自动恢复"都不得再起监听。
    if (!引擎->同步自动启动.load(std::memory_order_acquire)) {
        return false;
    }
    // 同步消费者按完整路径找父目录，依赖根ID表/父目录子链；扫描/加载后索引段
    // 可能还没重建（首查才惰性重建）。同步先于首查启动时，若不先建索引，
    // API 事件会被误判为“父目录不存在”而丢弃。这里在启动监视前补建一次。
    // D-232：重建收敛到引擎写锁内——本函数由异步加载完成线程调用，裸重建与
    // 宿主首查/同步消费（走链读索引）竞态。调用方已持写锁时按重入计数，安全；
    // 写锁 100ms 拿不到则跳过（首查惰性重建兜底，不丢能力只延后）。
    if (!引擎->索引已重建.load(std::memory_order_acquire) && 引擎->索引 != nullptr) {
        if (引擎->锁.加写锁(100)) {
            if (!引擎->索引已重建.load(std::memory_order_relaxed)) {
                引擎->索引->重建();
                引擎->索引已重建.store(true, std::memory_order_release);
            }
            引擎->锁.解写锁();
        }
    }
    // USN 事件的父目录只有“磁盘文件编号”，消费者必须靠目录编号索引反查父行。
    // 旧库/宿主快照里的目录索引可能落后于行区（D-201 只补了 API 权威父ID路径），
    // 结果 USN 新建事件因“父目录不存在”被丢弃。
    // 加载端：索引段可用则直接导入；段缺失只在 Load 标记惰性，首次映射访问时补建
    // （6.2M 行全表扫描约 400ms，不占 Load 回调）。索引已重建=true 时这里无需重扫。
    if (引擎->索引 != nullptr && !引擎->索引已重建.load(std::memory_order_acquire)) {
        (void)引擎->索引->目录索引().重建();
    }
    std::vector<std::string> 盘符列表;
    bool 盘符表有记录 = false;
    {
        std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
        for (const auto& 盘符 : 引擎->同步监控盘) {
            if (!盘符.empty()) 盘符列表.push_back(盘符);
        }
    }
    // 加载数据库（不是扫描完成）时必须走 USN 补录：原版加载后按保存断点回放 journal，
    // 把离线期间的删除/重命名/新建补齐；只从当前终点续读会把旧行永久留在库里
    // （用户现场：Explorer 已无 (2)/(3)，重构版仍能搜到）。扫描完成时行区刚重建，
    // 从当前终点开始即可，不能重放扫描期间的整段 journal。
    bool 需要补录 = false;
    if (盘符列表.empty()) {
        // 旧源 数据库:473-535：重启后从属性表的盘符数组恢复监视；
        // 宿主只调用 db_Load，不调用 sync_AddPath，所以这里必须自取。
        std::vector<迅捷搜::存储::键值表> 数组;
        {
            std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
            盘符数组_取(引擎, 数组);
        }
        for (const auto& 项 : 数组) {
            const auto 迭代 = 项.find("盘符");
            if (迭代 == 项.end() || 迭代->second.种类 != 迅捷搜::存储::值类型::文本) {
                continue;
            }
            const std::string& 文本 = 迭代->second.文本值;
            if (文本.empty()) continue;
            盘符表有记录 = true;
            const auto 自动同步项 = 项.find("自动同步");
            if (自动同步项 != 项.end() &&
                自动同步项->second.种类 == 迅捷搜::存储::值类型::整数 &&
                自动同步项->second.整数值 == 0) {
                continue;  // 用户在该盘设置里关闭了自动同步：保留记录/USN 断点，但本次不恢复监听
            }
            std::string 规范键;
            const 迅捷搜::平台::恢复监听键结果 判定 =
                迅捷搜::平台::恢复监听键判定(文本, 规范键);
            if (判定 == 迅捷搜::平台::恢复监听键结果::有效) {
                盘符列表.push_back(std::move(规范键));
            } else if (判定 == 迅捷搜::平台::恢复监听键结果::失效) {
                (void)盘符记录_删除(引擎, 文本);  // 目录已不存在：清掉失效记录，避免每次启动重试
            }
        }
    }
    // 补录由“本次是加载落盘库还是扫描建库”决定，与盘符列表来源无关：
    // 加载时数据库状态回退到保存点，必须回放离线期间的删除/重命名旧名（D-205）；
    // 扫描期由本次遍历快照直接建库，只从当前终点续读。
    if (数据库加载) {
        需要补录 = true;
    }
    // 数据库加载（不是扫描期登记盘符）：实时同步必须从 journal 终点/已保存断点续读。
    // 不能无条件从 FirstUsn 回放整个 journal：实测 4.7M 行库启动后，回放队列把新文件
    // 事件压在历史事件后面，新建文件十几秒都搜不到（用户现场）。原版 置开始USN 在
    // 会话/起点为 0 时取“当前终点”，不是 FirstUsn；历史断层由重建索引/定向扫描处理。
    if (盘符列表.empty()) {
        // 库内盘符表存在但全部被“自动同步=关”过滤掉：尊重用户选择，不能走下面的
        // “老库无盘符表”兜底把本机所有盘重新拉起来。
        if (盘符表有记录) {
            return false;
        }
        // 文件夹索引库（索引来源=路径）没有盘符数组是正常形态，绝不能按"老库"回退到整盘监听:
        // 那会把 C:/D: 整盘变更都收进队列，和"只索引指定文件夹"的产品口径相反。
        {
            std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
            const std::string 来源 = 引擎->附加数据.取文本("索引来源");
            if (来源 == "路径") {
                return false;
            }
        }
        // 老库可能没有盘符数组（扫描期尚未登记）：Windows 按本机固定/可移动盘恢复，
        // 只监听这些盘，不触碰网络盘/光驱；事件路径不在库内时消费者会自然忽略。
        if (!迅捷搜::平台::枚举自动监听盘(盘符列表)) {
            // POSIX 没有默认整盘监听语义，返回 false（需要实时同步请显式 AddPathEx）。
            return false;
        }
    }
    if (盘符列表.empty()) {
        return false;
    }
    for (const auto& 盘符 : 盘符列表) {
        if (!盘符.empty() && 迅捷搜::平台::监控键需要盘符断点(盘符)) {
            盘符状态_确保(引擎, 盘符.front(), 0, 0);
        }
    }
    std::vector<std::pair<std::string, std::string>> 冲突列表;
    {
        std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
        std::vector<std::string> 可恢复盘符;
        可恢复盘符.reserve(盘符列表.size());
        for (const auto& 盘符 : 盘符列表) {
            std::string 冲突键;
            if (同步监听键_冲突已持锁(引擎->同步监控盘, 盘符, 冲突键)) {
                冲突列表.emplace_back(冲突键, 盘符);
                continue;
            }
            引擎->同步监控盘.insert(盘符);
            可恢复盘符.push_back(盘符);
        }
        盘符列表.swap(可恢复盘符);
    }
    for (const auto& 冲突 : 冲突列表) {
        同步监听冲突_报告(引擎, 冲突.first, 冲突.second);
    }
    if (盘符列表.empty()) {
        return false;
    }
    // D-326（用户现场：启动后"一个文件都没有"）：断点失效**绝不能**清库。
    // 实测代价：只要某盘断点被 journal 回绕越过（很常见），就走了 同步恢复失败处置
    // → 整库清空 → 宿主改全盘重建 → 界面 0 项、要重扫几十分钟，用户看到的就是"全空了"。
    // 改为最小代价自愈：该盘断点清零（下次从 journal 起点按 24h 窗口补录），库与索引原样保留。
    // POSIX 无 USN 断点：盘符断点有效 恒 true，本段自然不触发。
    bool 断点已失效 = false;
    for (const auto& 盘符 : 盘符列表) {
        if (盘符.empty() || 盘符断点有效(引擎, 盘符)) continue;
        const char 字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符.front())));
        盘符状态_更新(引擎, 字母, 0, 0);
        断点已失效 = true;
    }
    if (断点已失效) {
        需要补录 = true;  // 让读线程回放（窗口由下面的 同步补录起始 = 保存时间前 24h 兜住）
    }
    if (需要补录) {
        double 保存时间 = 0.0;
        {
            std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
            保存时间 = 引擎->附加数据.取小数("保存时间", 0.0);
        }
        // P0-20：附加快照里的 保存时间 是 火山 取现行时间() 写入的 OLE 天数(double)，
        // 不是 1601 起的秒。旧实现直接 -86400 当秒用，起点落到 1969，24 小时补录窗口失效。
        const double 当前 = static_cast<double>(std::time(nullptr));  // Unix 秒
        std::int64_t 保存秒 = 0;
        if (保存时间 > 0.0) {
            保存秒 = 迅捷搜::工具::取时间戳_数据库(保存时间, 0) -
                     迅捷搜::工具::秒数_1601到1970;
        }
        if (保存秒 <= 0 || static_cast<double>(保存秒) > 当前 + 3600.0) {
            保存秒 = static_cast<std::int64_t>(当前);
        }
        // USN 时间戳 = 100ns（1601 起）；回放窗口 = 保存时间前 24 小时。
        const double 起始秒 = static_cast<double>(保存秒) - 86400.0;
        const double 起始戳 = (起始秒 + 11644473600.0) * 10000000.0;
        if (起始戳 > 0.0) {
            引擎->同步补录起始.store(static_cast<std::int64_t>(起始戳),
                                      std::memory_order_release);
        } else {
            引擎->同步补录起始.store(0, std::memory_order_release);
        }
    }
    // 同步死锁毒丸修复（D-325）：加载恢复监视的 journal 断点校验已在上面（补录窗口之前）
    // 完成，失效断点只做「清零 + 补录」，不再清库、不再让加载失败。
    引擎->同步补录.store(需要补录, std::memory_order_release);
    引擎->同步运行.store(true, std::memory_order_release);
    return 启动同步线程(引擎);
}

}  // namespace 迅捷搜::引擎
