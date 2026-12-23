// 引擎/引擎对象.cpp
#include "引擎对象.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <ctime>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <string_view>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "../xunjieso.h"
#include "../结果/结果对象.h"
#include "../索引/文件路径索引.h"
#include "../同步/排除目录匹配.h"
#include "../工具/线程错误码.h"  // DOM-3：置错误码(XJS_ERROR_DB_LOAD_FAILED)
#include "../工具/线程类型.h"
#include "../工具/时间戳.h"

namespace {

// 旧源 数据库:4429-4522 默认排序行源：把 数据库内存/名字池/字段表 接到
// 存储::默认查询顺序 的行源接口上。名字排序序号惰性建一次映射，避免逐行线性查。
class 引擎默认排序源 final : public 迅捷搜::存储::默认排序行源 {
public:
    引擎默认排序源(const 迅捷搜::存储::数据库内存& 库, const 迅捷搜::存储::名字池& 池,
                    const 迅捷搜::存储::字段表& 表)
        : m_库(库), m_池(池), m_表(表) {}

    std::size_t 槽数() const override { return m_库.槽数(); }
    bool 行有效(std::int32_t ID) const override {
        return ID >= 0 && static_cast<std::size_t>(ID) < m_库.槽数() &&
               m_库.取有效行地址(ID) != nullptr;
    }
    bool 有评分字段() const override { return m_表.取(迅捷搜::存储::字段_文件评分) != nullptr; }
    std::int32_t 取评分(std::int32_t ID) const override {
        return static_cast<std::int32_t>(m_库.取文件评分(ID));  // 缓存偏移直读，免每行字符串哈希查表
    }
    bool 是目录(std::int32_t ID) const override { return m_库.是否目录(ID); }
    std::int64_t 文件名排序序号(std::int32_t ID) const override {
        const std::int32_t 槽 = m_库.取文件名索引(ID);
        if (槽 < 0) {
            return 0;
        }
        // D-227：由名字池按排序序列二分求名次。旧实现缓存"槽→名次"整表（5.6M 项、≈45MB），
        // 且每条新增都会让缓存失效 → 每事件重建一次 5.6M 循环（≈5ms）叠加整体重排（≈400ms）。
        return m_池.取名次(static_cast<std::size_t>(槽));
    }
    // D-227②：默认序平局比较直接用名字文本（名字池内文本唯一，文本序 == 名次序），
    // 这样同步期新增事件不必再触碰排序表/名次表。
    std::string_view 取文件名文本(std::int32_t ID) const override {
        const std::int32_t 槽 = m_库.取文件名索引(ID);
        if (槽 < 0) {
            return {};
        }
        return m_池.取文本(static_cast<std::size_t>(槽));
    }
    // 顺序扫行建立有效位图：6M 行连续读约 20~40ms，替代逐 ID 随机寻址（约 500ms）。
    void 建立有效位图(std::vector<std::uint8_t> &位图) const override {
        const std::size_t 数量 = m_库.槽数();
        位图.assign((数量 + 7u) >> 3, 0);
        for (std::size_t i = 0; i < 数量; ++i) {
            if (m_库.取有效行地址(static_cast<std::int32_t>(i)) != nullptr) {
                位图[i >> 3] |= static_cast<std::uint8_t>(1u << (i & 7u));
            }
        }
    }
    // 批量刷新默认序前建一次 名字槽→名次 表（约 12MB 临时，刷新结束即释放）；
    // 逐行取键不再对 3M 名字二分（每行约 22 次随机文本比较）。
    void 建立临时名次表(std::vector<std::int32_t> &表) const override {
        const std::size_t 槽数 = m_池.成员数();
        表.assign(槽数, -1);
        if (槽数 > 0) {
            m_池.构建名次表(表);
        }
    }
    bool 取排序行信息(std::int32_t ID, const std::vector<std::int32_t> &表, bool &是目录,
                       std::int64_t &排序序号, std::int32_t &评分, bool 需要评分) const override {
        (void)需要评分;  // 目录位/名字槽/评分同在一次行定位里读出，无额外寻址
        bool 目录本地 = false;
        std::int32_t 槽 = -1;
        std::int32_t 分 = 0;
        if (!m_库.取默认序行信息(ID, 目录本地, 槽, 分)) {
            return false;
        }
        是目录 = 目录本地;
        评分 = 分;
        if (槽 >= 0 && static_cast<std::size_t>(槽) < 表.size()) {
            const std::int32_t 名次 = 表[static_cast<std::size_t>(槽)];
            if (名次 >= 0) {
                排序序号 = 名次;
                return true;
            }
        }
        排序序号 = (槽 >= 0) ? m_池.取名次(static_cast<std::size_t>(槽)) : 0;
        return true;
    }

private:
    const 迅捷搜::存储::数据库内存& m_库;
    const 迅捷搜::存储::名字池& m_池;
    const 迅捷搜::存储::字段表& m_表;
};

}  // namespace


// 旧源 文件搜索 搜索结果_删除：引擎内部异步删除线程。
// Destroy 只负责摘登记/置无效/入队；本线程回收图标队列并 join 图标线程后 delete。
void xjs_engine::结果删除线程主循环() {
    while (true) {
        xjs_result* 结果 = nullptr;
        {
            std::unique_lock<std::mutex> 队列锁(结果删除锁);
            结果删除条件.wait(队列锁, [this] {
                return 结果删除线程停止.load(std::memory_order_relaxed) || !待删除结果.empty();
            });
            if (待删除结果.empty()) {
                if (结果删除线程停止.load(std::memory_order_relaxed)) {
                    break;
                }
                continue;
            }
            结果 = 待删除结果.front();
            待删除结果.pop_front();
        }
        if (结果 == nullptr) {
            continue;
        }
        {
            std::lock_guard<std::mutex> 图标锁(结果->图标任务.队列锁);
            结果->图标任务.线程停止.store(true, std::memory_order_relaxed);
            if (!结果->图标任务.队列.empty() && 结果->引擎 != nullptr) {
                结果->引擎->图标待处理数.fetch_sub(
                    static_cast<int>(结果->图标任务.队列.size()), std::memory_order_relaxed);
            }
            结果->图标任务.队列.clear();
        }
        if (结果->图标任务.线程.joinable()) {
            结果->图标任务.线程.join();
        }
        // 通知结果变化回调 的锁外触发段可能还持有本对象的快照指针；
        // 在飞通知 >0 时让路（短暂 sleep 等待），避免删除落在遍历中途。
        while (结果通知进行中.load(std::memory_order_acquire) > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // P1-13 旧源 文件搜索:1027：delete 前触发 XJS_EVENT_RESULT_DELETE(21)，
        // 一律在内部异步删除线程触发（与 xunjieso.h:171-172 契约一致）。
        if (结果->引擎 != nullptr) {
            using 销毁回调 = void (*)(void*, xjs_engine*, xjs_result*);
            const auto 回调 = reinterpret_cast<销毁回调>(const_cast<void*>(结果->引擎->回调函数[XJS_EVENT_RESULT_DELETE]));
            if (回调 != nullptr) {
                回调(结果->引擎->回调用户数据[XJS_EVENT_RESULT_DELETE],
                     结果->引擎, 结果);
            }
        }
        delete 结果;
    }
}

xjs_engine::xjs_engine() {
    using namespace 迅捷搜::存储;
    // 旧源 数据库:1664-1667 数据库_创建：必建 4 字段固定在前，文件名索引必须第一。
    // 可选字段（1669-1698）只在 xjs_db_AddField 注册后才进字段表，未注册不占行宽；
    // 这与旧源 m_数据库字段 的按需添加一致，避免默认 schema 每行白背 20 字节。
    数据库字段表.添加(std::string(字段_文件名索引), 字段数据类型::整数, 4);
    数据库字段表.添加(std::string(字段_文件类型), 字段数据类型::字节, 1);
    数据库字段表.添加(std::string(字段_父索引), 字段数据类型::整数, 父索引宽度);
    数据库字段表.添加(std::string(字段_文件编号), 字段数据类型::长整数, 8);
    数据库 = std::make_unique<数据库内存>(数据库字段表);
    默认排序源 = std::make_unique<引擎默认排序源>(*数据库, 文件名池, 数据库字段表);
    默认查询序 = std::make_unique<默认查询顺序>(默认排序源.get());
    索引 = std::make_unique<迅捷搜::索引::索引集合>(*数据库);
    // P1-1 旧源 同步队列:610-640：队列判重要查库。回调在队列锁外取引擎读锁，
    // 遍历/加载期间立即失败（按“库内无”退化），绝不阻塞监听线程。
    同步事件队列.设置数据库查询(
        [this]() -> bool {
            if (正在遍历.load(std::memory_order_acquire) ||
                加载中.load(std::memory_order_acquire)) {
                return false;
            }
            return 锁.加读锁(0);
        },
        [this](std::string_view 路径) -> bool {
            if (数据库 == nullptr || 索引 == nullptr) {
                return false;
            }
            return 迅捷搜::索引::取文件路径ID_忽略大小写(
                       *数据库, 文件名池, 索引->根表(), 索引->子链(), 路径) >= 0;
        },
        [this]() { 锁.解读锁(); });
    // 合并闸门：消费暂停 / 正在遍历 / 加载中时，库内状态与事件流不同步（遍历线程仍在写库，
    // 可能已按事件发生后的状态建行），API 事件一律原样入队，禁止依赖库内状态的合并。
    同步事件队列.设置合并闸门([this]() -> bool {
        return 同步暂停.load(std::memory_order_acquire) ||
               正在遍历.load(std::memory_order_acquire) ||
               加载中.load(std::memory_order_acquire);
    });
    // 丢弃通知：队列达硬上限 / 内核缓冲溢出 / USN 硬天花板等"无法避免的丢弃"发生时，
    // 由队列（内部按 1 秒节流）回调这里，转成通用错误回调 XJS_EVENT_SYNC_ERROR(19)。
    // 触发线程 = 目录监听线程 / USN 读数线程；回调内禁止写库/等待引擎锁（头文件已注明）。
    同步事件队列.设置丢弃通知([this](const std::string& 目标键, const std::string& 文本) {
        迅捷搜::引擎::同步事件_错误(this, 目标键, XJS_ERROR_SYNC_EVENT_DROPPED, 文本);
    });
    // 旧源 枚举_评分 文件评分类：建库/同步共用一份（同进程只枚举一次已关联后缀）。
    // 2026-12-01 平台评分方案：构造即用本平台默认目录与规则（Windows=SystemRoot/ProgramFiles…，
    // Linux=HOME/XDG_*，macOS=HOME/~/Library）；已关联后缀也按平台取（Windows 读注册表，
    // POSIX 用本平台内置表）。不再在这里堆 #ifdef 目录注入。
    文件评分器 = std::make_unique<迅捷搜::评分::文件评分器>();
    文件评分器->置已关联后缀(迅捷搜::评分::枚举平台已关联后缀());

    // 旧源 数据库:12683-12734 加载保存统计阶段树：唯一根是构造时建的「加载保存」，
    // 加载_总耗时/保存_总耗时 都挂到根下；原来的分割符号不是阶段，不再登记。
    加载保存.加载_总耗时 = 加载保存统计表.添加统计名称("加载_总耗时", -1);
    加载保存.加载_文件载入 =
        加载保存统计表.添加统计名称("加载_文件载入", 加载保存.加载_总耗时);
    加载保存.加载_导入文件名 =
        加载保存统计表.添加统计名称("加载_导入文件名", 加载保存.加载_总耗时);
    加载保存.加载_默认查询顺序 =
        加载保存统计表.添加统计名称("加载_默认查询顺序", 加载保存.加载_总耗时);
    加载保存.加载_重置默认查询 =
        加载保存统计表.添加统计名称("加载_重置默认查询", 加载保存.加载_总耗时);
    加载保存.加载_文件编号排序 =
        加载保存统计表.添加统计名称("加载_文件编号排序", 加载保存.加载_总耗时);
    加载保存.加载_文件编号索引 =
        加载保存统计表.添加统计名称("加载_文件编号索引", 加载保存.加载_总耗时);
    加载保存.加载_排除目录恢复 =
        加载保存统计表.添加统计名称("加载_排除目录恢复", 加载保存.加载_总耗时);
    加载保存.加载_刷新字段索引 =
        加载保存统计表.添加统计名称("加载_刷新字段索引", 加载保存.加载_总耗时);
    加载保存.保存_总耗时 = 加载保存统计表.添加统计名称("保存_总耗时", -1);
    加载保存.保存_等待写锁 =
        加载保存统计表.添加统计名称("保存_等待写锁", 加载保存.保存_总耗时);
    加载保存.保存_属性表镜像 =
        加载保存统计表.添加统计名称("保存_属性表镜像", 加载保存.保存_总耗时);
    加载保存.保存_整理文件名 =
        加载保存统计表.添加统计名称("保存_整理文件名", 加载保存.保存_总耗时);
    加载保存.保存_行区写出 =
        加载保存统计表.添加统计名称("保存_行区写出", 加载保存.保存_总耗时);
    加载保存.保存_文件名blob =
        加载保存统计表.添加统计名称("保存_文件名blob", 加载保存.保存_总耗时);
    加载保存.保存_默认查询顺序 =
        加载保存统计表.添加统计名称("保存_默认查询顺序", 加载保存.保存_总耗时);
    加载保存.保存_文件编号索引 =
        加载保存统计表.添加统计名称("保存_文件编号索引", 加载保存.保存_总耗时);
    加载保存.保存_落盘 =
        加载保存统计表.添加统计名称("保存_落盘", 加载保存.保存_总耗时);
    const int 枚举NTFS = 遍历统计表.添加统计名称("枚举_NTFS", -1);
    遍历统计_枚举NTFS = 枚举NTFS;
    const int MFT扫描 = 遍历统计表.添加统计名称("MFT扫描", 枚举NTFS);
    遍历统计表.添加统计名称("回调_文件名转换", MFT扫描);
    遍历统计表.添加统计名称("回调_后缀与大小", MFT扫描);
    遍历统计表.添加统计名称("回调_取时间", MFT扫描);
    const int 入库 = 遍历统计表.添加统计名称("入库_添加文件", MFT扫描);
    for (const auto 名 : {"查重", "文件名池", "行插入", "父编号登记", "映射表"}) {
        遍历统计表.添加统计名称(名, 入库);
    }
    const int 枚举后处理 = 遍历统计表.添加统计名称("枚举后处理", 枚举NTFS);
    for (const auto 名 : {"父目录ID与目录大小", "刷新评分", "Desktop别名", "路径别名", "EXE别名", "lnk别名"}) {
        遍历统计表.添加统计名称(名, 枚举后处理);
    }
    遍历统计表.添加统计名称("枚举_U盘", -1);
    遍历统计表.添加统计名称("USN监听添加", -1);
    const int 枚举收尾 = 遍历统计表.添加统计名称("枚举收尾", -1);
    for (const auto 名 : {"文件名映射排序", "文件编号排序", "排除目录重删", "默认查询顺序"}) {
        遍历统计表.添加统计名称(名, 枚举收尾);
    }
    遍历统计表.添加统计名称("结果顺序重建", -1);

    // 同步性能统计的固定阶段名（未发生阶段次数保持 0）。
    // 先父后子登记（层数 = 父层数+1）：同步处理下挂 定位查找/落库改库/别名刷新 子阶段，
    // 落库改库下挂 添加/修改/删除/重命名/重算目录大小；评分计算是 添加/重命名 的嵌套子阶段，
    // 必须挂各自父节点——挂 落库改库 会与父阶段重复计时，子项合计超过父项。
    for (const auto 名 : {"取文件ID", "取父目录ID", "取文件路径(查库)", "属性查询(磁盘I/O)", "等待读锁",
                          "等待写锁", "同步处理", "同步后回调", "事件总耗时"}) {
        // 保存热路径要用的索引；消费者按这些索引埋点（此前重构版只有名字没有计时）。
        const int 统计索引 = 同步统计表.添加统计名称(名, -1);
        const std::string_view 名称(名);
        if (名称 == "属性查询(磁盘I/O)") 同步统计索引.属性查询 = 统计索引;
        else if (名称 == "同步处理") 同步统计索引.同步处理 = 统计索引;
        else if (名称 == "事件总耗时") 同步统计索引.事件总耗时 = 统计索引;
        else if (名称 == "同步后回调") 同步统计索引.同步后回调 = 统计索引;
        else if (名称 == "等待读锁") 同步统计索引.等待读锁 = 统计索引;
        else if (名称 == "等待写锁") 同步统计索引.等待写锁 = 统计索引;
    }
    const int 父_同步处理 = 同步统计索引.同步处理;
    const int 定位查找 = 同步统计表.添加统计名称("定位查找(找目录ID/查同父同名)", 父_同步处理);
    const int 落库改库 = 同步统计表.添加统计名称("落库改库(添加/修改/删除/重命名)", 父_同步处理);
    同步统计索引.别名刷新 = 同步统计表.添加统计名称("别名刷新(实时/desktop.ini)", 父_同步处理);
    // 落库内部分解：添加/修改/删除子树/重命名/重算目录大小
    同步统计索引.添加 = 同步统计表.添加统计名称("添加", 落库改库);
    同步统计索引.修改 = 同步统计表.添加统计名称("修改", 落库改库);
    同步统计索引.删除子树 = 同步统计表.添加统计名称("删除子树", 落库改库);
    同步统计索引.重命名 = 同步统计表.添加统计名称("重命名", 落库改库);
    同步统计索引.重算大小 = 同步统计表.添加统计名称("重算目录大小", 落库改库);
    同步统计索引.评分计算添加 =
        同步统计表.添加统计名称("评分计算(添加: 组路径+取文件评分)", 同步统计索引.添加);
    同步统计索引.评分计算重命名 =
        同步统计表.添加统计名称("评分计算(重命名: 组路径+取文件评分)", 同步统计索引.重命名);
    // 结果对象那两段（改库前准备 / 改库后完成）单列，用来区分"写库"与"通知结果单"。
    // 父节点必须是 同步处理 而不是 落库改库：两段都在落库计时区间之外，
    // 挂在落库下会让子项合计超过父项、把"占父"百分比算花。
    同步统计索引.结果前 = 同步统计表.添加统计名称("结果变化前(准备)", 父_同步处理);
    // 批末收尾分段：每批一次，不挂 同步处理 子树（那是逐事件计时，挂进去会与父阶段重复）。
    同步统计索引.批末提交默认序 = 同步统计表.添加统计名称("批末:提交默认序", -1);
    同步统计索引.批末名字池 = 同步统计表.添加统计名称("批末:名字池清理/归并/压实", -1);
    同步统计索引.批末归还暂存 = 同步统计表.添加统计名称("批末:默认序归还暂存", -1);
    同步统计索引.批末批结束 = 同步统计表.添加统计名称("批末:批结束(释放批内缓存)", -1);
    同步统计索引.批末待重扫 = 同步统计表.添加统计名称("批末:待重扫投递", -1);
    同步统计索引.结果变化通知 = 同步统计表.添加统计名称("批末:结果变化通知(宿主回调)", -1);
    // 空闲分支分段：消费线程每次空转（每盘约 2 秒一拍）的固定开销按段拆开，
    // 用来解释"消费线程 171ms 里 71ms 未归因"——逐事件 23ms + 批末归并 78ms 之外的部分。
    同步统计索引.空闲提交默认序 = 同步统计表.添加统计名称("空闲:提交默认序", -1);
    同步统计索引.空闲归还暂存 = 同步统计表.添加统计名称("空闲:归还暂存", -1);
    同步统计索引.空闲收缩 = 同步统计表.添加统计名称("空闲:扩容收缩", -1);
    同步统计索引.空闲检查 = 同步统计表.添加统计名称("空闲:分区检查+盘变化派发", -1);
    同步统计索引.结果后 = 同步统计表.添加统计名称("结果变化后(完成)", 父_同步处理);
    同步统计索引.定位查找 = 定位查找;
    同步统计索引.落库改库 = 落库改库;
    // 旧源 文件搜索 搜索结果_删除：内部异步删除线程随引擎生命周期起停。
    结果删除线程 = std::thread([this] {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_RESULT_DELETE);
        结果删除线程主循环();
    });
}

xjs_engine::~xjs_engine() {
    // 旧源 文件搜索 遍历线程收口：先置停止，再 join 后台扫描，避免销毁后线程仍访问数据库。
    停止遍历请求.store(true, std::memory_order_relaxed);
    if (扫描线程.joinable()) {
        if (扫描线程.get_id() == std::this_thread::get_id()) {
            扫描线程.detach();  // 扫描线程内销毁自身引擎：不能 join 自己（与结果删除同口径）
        } else {
            扫描线程.join();
        }
    }
    // 异步 Load 后台线程持有引擎与旧数据库引用，必须先收口再拆内存。
    if (加载线程.joinable()) {
        if (加载线程.get_id() == std::this_thread::get_id()) {
            加载线程.detach();
        } else {
            加载线程.join();
        }
    }
    // 旧源 文件搜索 搜索线程收口：先停任务组再 join，避免销毁后线程仍访问数据库。
    // 延迟同步线程：必须赶在销毁数据库/同步对象之前收口，它醒来后会直接调 自动恢复同步。
    延迟同步停止.store(true, std::memory_order_relaxed);
    if (延迟同步线程.joinable()) {
        if (延迟同步线程.get_id() == std::this_thread::get_id()) {
            延迟同步线程.detach();
        } else {
            延迟同步线程.join();
        }
    }
    迅捷搜::引擎::停止同步线程(this);
    迅捷搜::引擎::停止当前搜索(this);
    // 引擎析构：登记表里仍未 Destroy 的结果一并交给删除线程回收，避免泄漏。
    {
        std::lock_guard<std::mutex> 登记锁(结果登记锁);
        std::lock_guard<std::mutex> 删除锁(结果删除锁);
        for (xjs_result* 结果 : 结果登记) {
            if (结果 != nullptr) {
                结果->对象.是否有效.store(false, std::memory_order_relaxed);
                待删除结果.push_back(结果);
            }
        }
        结果登记.clear();
    }
    // 结果删除线程：先置停止再 join；线程退出前会把队列里剩余结果全部回收。
    结果删除线程停止.store(true, std::memory_order_relaxed);
    结果删除条件.notify_all();
    if (结果删除线程.joinable()) {
        if (结果删除线程.get_id() == std::this_thread::get_id()) {
            结果删除线程.detach();
        } else {
            结果删除线程.join();
        }
    }
    搜索线程池.销毁();
}

namespace 迅捷搜::引擎 {
namespace {

std::mutex 默认引擎互斥;
xjs_engine* 默认引擎槽 = nullptr;

}  // namespace

xjs_engine* 创建引擎() {
    auto* 引擎 = new (std::nothrow) xjs_engine{};
    if (引擎 == nullptr) {
        return nullptr;
    }
    引擎->数据库状态 = XJS_DB_STATE_IDLE;
    引擎->活动评分器 = 迅捷搜::平台::创建用户活动评分器();
    return 引擎;
}

namespace {

// 由引擎自己的后台线程调用时不能销毁引擎。
// 析构里的 detach 只是"不能 join 自己"的权宜：detach 之后线程继续访问已 delete 的 this
// = use-after-free。这里在入口直接拦掉（与 xjs_result_Destroy「回调内销毁自身 → 拒绝」
// 同口径），宿主应把销毁挪到回调之外。
bool 是引擎后台线程(const xjs_engine* 引擎) {
    // D-474：引擎内部线程（TLS 类型非 EXTERNAL/MAIN）一律拒绝，含搜索并行工作线程
    // 与各监听/同步/图标线程；下面按线程 id 兜底覆盖未打 TLS 标记的入口。
    const int 线程类型 = 迅捷搜::工具::线程类型::取当前线程类型();
    if (线程类型 != XJS_THREAD_EXTERNAL && 线程类型 != XJS_THREAD_MAIN) {
        return true;
    }
    const std::thread::id 本线程 = std::this_thread::get_id();
    return (引擎->扫描线程.joinable() && 引擎->扫描线程.get_id() == 本线程) ||
           (引擎->加载线程.joinable() && 引擎->加载线程.get_id() == 本线程) ||
           (引擎->延迟同步线程.joinable() && 引擎->延迟同步线程.get_id() == 本线程) ||
           (引擎->结果删除线程.joinable() && 引擎->结果删除线程.get_id() == 本线程) ||
           // 搜索线程也会在事件回调里调用宿主代码；宿主在回调内销毁引擎会让本线程
           // 继续访问已 delete 的 engine/数据库（B-21 同类 UAF）。入口一并拒绝。
           (引擎->搜索线程.joinable() && 引擎->搜索线程.get_id() == 本线程);
}

}  // namespace

void 销毁引擎(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return;
    }
    if (是引擎后台线程(引擎)) {
        // 拒绝销毁：引擎保持存活（宿主仍持有句柄，可稍后在回调之外重试）。
        迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return;
    }
    // D-475：宿主回调持引擎读/写锁期间禁止销毁（delete 会把正在使用的锁/引擎一起释放，
    // 析构里的 join 也可能与外层锁互等）；显式拒绝并保持引擎存活，宿主可在回调外再销毁。
    if (引擎->锁.当前线程持读锁() || 引擎->锁.当前线程持写锁()) {
        迅捷搜::工具::置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return;
    }
    {
        std::lock_guard<std::mutex> 锁(默认引擎互斥);
        if (默认引擎槽 == 引擎) {
            默认引擎槽 = nullptr;
        }
    }
    delete 引擎;
}

void 设置默认引擎(xjs_engine* 引擎) {
    std::lock_guard<std::mutex> 锁(默认引擎互斥);
    默认引擎槽 = 引擎;
}

xjs_engine* 取默认引擎() {
    std::lock_guard<std::mutex> 锁(默认引擎互斥);
    return 默认引擎槽;
}

bool 是合法引擎事件(int 事件类型) {
    return (事件类型 >= 1 && 事件类型 <= 8) ||
           (事件类型 >= 10 && 事件类型 <= 21);
}


namespace {

// P0-18 键口径对齐 查询/评分排序器（旧源 组合键 (是否目录<<32)|名字排序序号）：
// 评分优先，平局再按目录权重+名次，最后 ID 兜底保证严格弱序。
struct 评分键比较 {
    const xjs_engine* 引擎;
    bool 从小到大;

    std::uint64_t 取平局键(std::int32_t ID) const {
        const bool 是目录 = 引擎->数据库->是否目录(ID);
        const std::int32_t 槽 = 引擎->数据库->取文件名索引(ID);
        const std::int64_t 名次 = 槽 >= 0 ? 引擎->文件名池.取名次(static_cast<std::size_t>(槽)) : 0;
        return (static_cast<std::uint64_t>(是目录 ? 1u : 0u) << 32) |
               static_cast<std::uint32_t>(static_cast<std::uint64_t>(名次) & 0xFFFFFFFFu);
    }

    bool operator()(std::int32_t 甲, std::int32_t 乙) const {
        // 缓存偏移直读：比较器 O(n log n) 调用，旧实现每次比较做 2 次 读字段(名) 字符串哈希查表。
        const std::int64_t 甲分 = 引擎->数据库->取文件评分(甲);
        const std::int64_t 乙分 = 引擎->数据库->取文件评分(乙);
        if (甲分 != 乙分) {
            return 从小到大 ? (甲分 < 乙分) : (甲分 > 乙分);
        }
        const std::uint64_t 甲键 = 取平局键(甲);
        const std::uint64_t 乙键 = 取平局键(乙);
        if (甲键 != 乙键) {
            return 从小到大 ? (甲键 < 乙键) : (甲键 > 乙键);
        }
        return 甲 < 乙;
    }
};

}  // namespace

void 取库内盘符(xjs_engine* 引擎, std::vector<std::string>& 盘符列表) {
    盘符列表.clear();
    if (引擎 == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    const auto* 值 = 引擎->附加数据.取("盘符数组");
    if (值 == nullptr || 值->种类 != 迅捷搜::存储::值类型::子表数组) {
        return;
    }
    for (const auto& 项 : 值->数组项) {
        const auto 迭代 = 项.find("盘符");
        if (迭代 != 项.end() && 迭代->second.种类 == 迅捷搜::存储::值类型::文本 &&
            !迭代->second.文本值.empty()) {
            盘符列表.push_back(迭代->second.文本值);
        }
    }
    std::sort(盘符列表.begin(), 盘符列表.end());  // 原版盘符数组按盘符升序
}

 // P1-4：同步文件事件拦截（旧源 文件同步更新 拦截回调链：返回非0则取消本次同步）。
bool 同步事件_询问(xjs_engine* 引擎, int 事件, const std::string& 路径,
                   const std::string& 新路径) {
    if (引擎 == nullptr || 事件 < 0 || 事件 >= 32) return false;
    if (引擎->回调函数[事件] == nullptr) return false;
    using 文件回调 = int (*)(void*, xjs_engine*, const char*);
    using 移动回调 = int (*)(void*, xjs_engine*, const char*, const char*);
    if (事件 == XJS_EVENT_SYNC_MOVE) {
        const auto 回调 = reinterpret_cast<移动回调>(const_cast<void*>(引擎->回调函数[事件]));
        return 回调(引擎->回调用户数据[事件], 引擎, 路径.c_str(), 新路径.c_str()) != 0;
    }
    const auto 回调 = reinterpret_cast<文件回调>(const_cast<void*>(引擎->回调函数[事件]));
    return 回调(引擎->回调用户数据[事件], 引擎, 路径.c_str()) != 0;
}

void 同步事件_触发(xjs_engine* 引擎, int 事件) {
    if (引擎 == nullptr) return;
    using 生命周期回调 = void (*)(void*, xjs_engine*);
    const auto 回调 = reinterpret_cast<生命周期回调>(const_cast<void*>(引擎->回调函数[事件]));
    if (回调 != nullptr) {
        回调(引擎->回调用户数据[事件], 引擎);
    }
}


void 同步事件_后(xjs_engine* 引擎, const std::string& JSON) {
    if (引擎 == nullptr) return;
    using 后回调 = int (*)(void*, xjs_engine*, const char*);
    const auto 回调 = reinterpret_cast<后回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_SYNC_AFTER]));
    if (回调 != nullptr) {
        回调(引擎->回调用户数据[XJS_EVENT_SYNC_AFTER], 引擎, JSON.c_str());
    }
}

void 同步事件_错误(xjs_engine* 引擎, const std::string& 目标键, int 错误码,
                   const std::string& 错误文本) {
    if (引擎 == nullptr) return;
    using 错误回调 = void (*)(void*, xjs_engine*, const char*, int, const char*);
    const auto 回调 = reinterpret_cast<错误回调>(
        const_cast<void*>(引擎->回调函数[XJS_EVENT_SYNC_ERROR]));
    if (回调 != nullptr) {
        回调(引擎->回调用户数据[XJS_EVENT_SYNC_ERROR], 引擎, 目标键.c_str(), 错误码,
             错误文本.c_str());
    }
}

std::string 取最近SQL错误(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        return {};
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    const xjs_result* 当前 = 引擎->正在搜索结果对象.load(std::memory_order_acquire);
    if (当前 != nullptr) {
        const std::string 详情 = 当前->对象.SQL_取错误信息();
        if (!详情.empty()) {
            return 详情;
        }
    }
    for (xjs_result* 结果 : 引擎->结果登记) {
        if (结果 == nullptr) {
            continue;
        }
        const std::string 详情 = 结果->对象.SQL_取错误信息();
        if (!详情.empty()) {
            return 详情;
        }
    }
    return {};
}

void 通知评分变更_前(xjs_engine* 引擎, std::int32_t ID,
                     std::vector<xjs_result*>& 待补候选, std::vector<xjs_result*>& 待重插结果) {
    if (引擎 == nullptr || ID < 0) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    // F-16：前/后两段之间夹着改库动作，快照指针跨段存活——在飞计数在 登记锁 内抬起，
    // 让删除线程（查 在飞==0 通过即 delete）在整个 前段~后段 序列让路，闭合
    // check-then-use UAF 窗（原版由引擎写锁跨全程天然互斥，结构上不可能）。
    引擎->结果通知进行中.fetch_add(1, std::memory_order_acq_rel);
    for (xjs_result* 结果 : 引擎->结果登记) {
        if (结果 == nullptr || !结果->对象.是否有效.load(std::memory_order_acquire)) {
            continue;
        }
        auto& 对象 = 结果->对象;
        if (对象.m_当前排序字段 != 0) {  // 0 = 排序类型.类型_文件评分（默认查询顺序.cpp:46 同口径）
            continue;
        }
        const 评分键比较 前于{引擎, 对象.m_排序_从小到大};
        if (!对象.是否匹配默认查询()) {
            对象.删除查询ID_按比较(ID, 前于);
            待补候选.push_back(结果);
        }
        if (对象.预定位移除结果位置(ID, 前于)) {
            待重插结果.push_back(结果);
        }
    }
}

void 通知评分变更_后(xjs_engine* 引擎, std::int32_t ID,
                     const std::vector<xjs_result*>& 待补候选,
                     const std::vector<xjs_result*>& 待重插结果) {
    if (引擎 == nullptr || ID < 0) {
        return;
    }
    std::lock_guard<std::mutex> 锁(引擎->结果登记锁);
    for (xjs_result* 结果 : 待补候选) {
        if (结果 == nullptr || !结果->对象.是否有效.load(std::memory_order_acquire)) {
            continue;
        }
        const 评分键比较 前于{引擎, 结果->对象.m_排序_从小到大};
        结果->对象.添加查询顺序ID_按比较(ID, 前于);
    }
    for (xjs_result* 结果 : 待重插结果) {
        if (结果 == nullptr || !结果->对象.是否有效.load(std::memory_order_acquire)) {
            continue;
        }
        const 评分键比较 前于{引擎, 结果->对象.m_排序_从小到大};
        结果->对象.移动结果位置_重插(ID, 前于);
    }
    // F-16：与 通知评分变更_前 的在飞抬升配对（前段 登记锁 内 fetch_add，此处闭环）。
    引擎->结果通知进行中.fetch_sub(1, std::memory_order_acq_rel);
}

void 重建搜索资源(xjs_engine* 引擎) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr) {
        return;
    }
    // Load 会换掉 数据库 unique_ptr；旧 默认排序源 持的是旧库引用，必须整体重建。
    引擎->默认排序源 =
        std::make_unique<引擎默认排序源>(*引擎->数据库, 引擎->文件名池, 引擎->数据库字段表);
    引擎->默认查询序 = std::make_unique<迅捷搜::存储::默认查询顺序>(引擎->默认排序源.get());
    引擎->索引 = std::make_unique<迅捷搜::索引::索引集合>(*引擎->数据库);
    引擎->索引已重建 = false;
    // 整库重建=ID 空间与默认序全换：各已登记结果的候选序（旧库快照）一并作废，
    // 否则非默认排序的窗口下次 Query 仍拿旧候选扫描，新库的行对它不可见。
    作废结果候选查询序(引擎);
}

bool 字段布局匹配注册(const xjs_engine* 引擎) {
    using namespace 迅捷搜::存储;
    if (引擎 == nullptr) return true;
    // 必建 4 字段恒定存在且长度固定（旧源 数据库:1664-1667）；活动字段数必须正好
    // 等于 4 + 注册可选字段数，且每个注册字段都能在活动表里找到，才能证明行宽/偏移一致。
    if (引擎->数据库字段表.字段数() != 4 + 引擎->可选字段注册.size()) {
        return false;
    }
    const std::pair<std::string_view, std::uint32_t> 必建长度[] = {
        {字段_文件名索引, 4}, {字段_文件类型, 1}, {字段_父索引, 4}, {字段_文件编号, 8}};
    for (const auto& [名, 长度] : 必建长度) {
        const 字段* 项 = 引擎->数据库字段表.取(名);
        if (项 == nullptr || 项->长度 != 长度) return false;
    }
    for (const auto& 名 : 引擎->可选字段注册) {
        if (引擎->数据库字段表.取(名) == nullptr) return false;
    }
    return true;
}

void 按注册字段重建数据库(xjs_engine* 引擎) {
    if (引擎 == nullptr) return;
    using namespace 迅捷搜::存储;
    字段表 表;
    // 旧源 数据库:1664-1667：必建 4 字段的顺序与长度固定。
    表.添加(std::string(字段_文件名索引), 字段数据类型::整数, 4);
    表.添加(std::string(字段_文件类型), 字段数据类型::字节, 1);
    表.添加(std::string(字段_父索引), 字段数据类型::整数, 父索引宽度);
    表.添加(std::string(字段_文件编号), 字段数据类型::长整数, 8);
    // 旧源 数据库:1669-1698：按注册顺序追加可选字段，未注册不占行宽。
    for (const auto& 名 : 引擎->可选字段注册) {
        if (名 == 字段_文件评分) {
            表.添加(名, 字段数据类型::短整数, 2);
        } else if (名 == 字段_文件大小) {
            表.添加(名, 字段数据类型::长整数, 6);
        } else if (名 == 字段_修改时间) {
            表.添加(名, 字段数据类型::时间, 5);
        } else if (名 == 字段_文件属性) {
            表.添加(名, 字段数据类型::短整数, 2);
        } else if (名 == 字段_创建时间) {
            表.添加(名, 字段数据类型::时间, 5);
        } else if (名 == 字段_访问时间) {
            表.添加(名, 字段数据类型::时间, 5);
        }
    }
    引擎->数据库字段表 = std::move(表);
    引擎->数据库 = std::make_unique<数据库内存>(引擎->数据库字段表);
    重建搜索资源(引擎);
}

bool 按筛选配置重算文件类型(xjs_engine* 引擎) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr) {
        return false;
    }
    using namespace 迅捷搜::存储;
    const std::size_t 槽数 = 引擎->数据库->槽数();
    // 每行只读名字池/筛选配置并写自己的文件类型字段：按 ID 区间并行，行互不重叠。
    std::atomic<bool> 有变化{false};
    tbb::parallel_for(tbb::blocked_range<std::size_t>(0, 槽数, 32768),
                      [&](const tbb::blocked_range<std::size_t>& 范围) {
                          bool 局部变化 = false;
                          for (std::size_t 序号 = 范围.begin(); 序号 < 范围.end(); ++序号) {
                              const std::int32_t ID = static_cast<std::int32_t>(序号);
                              if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
                              std::uint8_t 新类型 = 255;  // 目录/DIR
                              if (!引擎->数据库->是否目录(ID)) {
                                  std::string_view 文件名;
                                  const std::int32_t 名字槽 = 引擎->数据库->取文件名索引(ID);
                                  if (名字槽 >= 0) {
                                      文件名 = 引擎->文件名池.取文本(static_cast<std::size_t>(名字槽));
                                  }
                                  std::string_view 后缀;
                                  const std::size_t 点 = 文件名.find_last_of('.');
                                  if (点 != std::string_view::npos && 点 + 1 < 文件名.size()) {
                                      后缀 = 文件名.substr(点 + 1);
                                  }
                                  新类型 = 引擎->筛选配置.取后缀类型(后缀);
                              }
                              if (引擎->数据库->取文件类型(ID) != static_cast<std::int32_t>(新类型)) {
                                  引擎->数据库->写字段(ID, 字段_文件类型, static_cast<std::int64_t>(新类型));
                                  局部变化 = true;
                              }
                          }
                          if (局部变化) 有变化.store(true, std::memory_order_relaxed);
                      });
    return 有变化.load(std::memory_order_relaxed);
}

void 重建默认数据库(xjs_engine* 引擎) {
    if (引擎 == nullptr) return;
    引擎->可选字段注册.clear();
    按注册字段重建数据库(引擎);
    // 同步更新器引用旧数据库，Clear 时通常已停；若仍在运行则按原运行态重启由调用方处理。
}

}  // namespace 迅捷搜::引擎
