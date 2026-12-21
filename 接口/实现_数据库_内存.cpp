// 接口/实现_数据库_内存.cpp
// 从 实现_数据库.cpp 拆出：引擎内存总量与内存明细报告。
#include "../xunjieso.h"
#include "../结果/结果对象.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "../引擎/引擎对象.h"
#include "../存储/数据库内存.h"
#include "../平台/平台.h"
#include "../公共/空文本.h"
#include "../工具/线程错误码.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "数据库行读守卫.h"

using namespace 迅捷搜::接口::数据库内部;
using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::接口::置文本;

namespace {

// B 诊断：空行成页率 —— 空行散在"半空页"里回收不了，只有整页全空才值得 MEM_DECOMMIT。
// 页口径 4KB；行可跨页（行宽 30B 时约 136.5 行一页），跨页的活行把两页都算"有活行"。
// 末块超出 槽数 的尾部槽属于整块已提交内存（报告里算"剩余"），这里同样计为全空页。
struct 空行成页统计 {
    std::size_t 空行数 = 0;
    std::size_t 空行字节 = 0;
    std::size_t 表字节 = 0;
    std::size_t 总页数 = 0;
    std::size_t 全空页 = 0;
};

空行成页统计 统计空行成页(const 迅捷搜::存储::数据库内存& 库) {
    空行成页统计 结果;
    const std::size_t 槽数 = 库.槽数();
    const std::size_t 行宽 = 库.行宽();
    const std::size_t 块数 = 库.区块数();
    if (槽数 == 0 || 行宽 == 0 || 块数 == 0) {
        return 结果;
    }
    constexpr std::size_t 页字节 = 4096;
    constexpr std::size_t 块行数 = static_cast<std::size_t>(1) << 17;  // 数据库内存：块号 = ID >> 17
    const std::size_t 每块页数 = (块行数 * 行宽 + 页字节 - 1) / 页字节;
    结果.表字节 = 槽数 * 行宽;
    结果.总页数 = 块数 * 每块页数;
    std::vector<std::uint16_t> 页活行(结果.总页数, 0);  // 一次性诊断缓冲（本库约 77KB）
    for (std::size_t ID = 0; ID < 槽数; ++ID) {
        if (库.取有效行地址(static_cast<std::int32_t>(ID)) == nullptr) {
            ++结果.空行数;
            continue;
        }
        const std::size_t 块号 = ID >> 17;
        const std::size_t 块内行 = ID & (块行数 - 1);
        const std::size_t 起页 = (块内行 * 行宽) / 页字节;
        const std::size_t 止页 = (块内行 * 行宽 + 行宽 - 1) / 页字节;
        const std::size_t 页基 = 块号 * 每块页数;
        ++页活行[页基 + 起页];
        if (止页 != 起页) {
            ++页活行[页基 + 止页];
        }
    }
    for (const std::uint16_t 活行 : 页活行) {
        if (活行 == 0) {
            ++结果.全空页;
        }
    }
    结果.空行字节 = 结果.空行数 * 行宽;
    return 结果;
}

}  // namespace

// 引擎自报索引内存：数据库数据表 + 名字池 + 文件编号索引 + 默认查询序 + 别名 + 其它引擎结构。
// D-238：口径改全 —— 原先只算 数据表(账面)/文件名池/别名旁表，漏掉索引三段、默认查询序、
// 区块尾块等常驻大件，导致 324MB 的自报对上 466MB 的进程工作集（差额无从解释）。
// 现在每项都按容器容量计，并由 GetMemorySizeString 附带进程实际与未归类差额。
XJS_API long long XJS_CALL xjs_db_GetMemorySize(xjs_engine* engine) {
    if (engine == nullptr || engine->数据库 == nullptr) return 0;
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    const auto 分项 = 迅捷搜::引擎::统计引擎内存(engine);
    return static_cast<long long>(分项.合计());
}

XJS_API const char* XJS_CALL xjs_db_GetMemorySizeString(xjs_engine* engine) {
    if (engine == nullptr || engine->数据库 == nullptr) return 空文本;
    if (拦截遍历中(engine)) {
        return 空文本;
    }
    if (!engine->锁.加读锁(0)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return 空文本;
    }
    const auto 分项 = 迅捷搜::引擎::统计引擎内存(engine);
    // 索引三段分项（只读诊断）：父目录子链 / 目录编号 / 根表。持读锁期间取，锁外只格式化。
    const std::size_t 子链索引字节 = engine->索引 != nullptr ? engine->索引->子链().内存占用大小() : 0;
    const std::size_t 目录索引字节 = engine->索引 != nullptr ? engine->索引->目录索引().内存占用字节() : 0;
    const std::size_t 根表字节 = engine->索引 != nullptr ? engine->索引->根表().内存占用字节() : 0;
    std::size_t 自定义字段数 = 0;
    std::size_t 自定义字段条目数 = 0;
    for (const auto& 字段 : engine->自定义字段.全部字段()) {
        ++自定义字段数;
        自定义字段条目数 += 字段->条目数();
    }
    // B 诊断：空行成页率（读锁内扫一遍行哨兵，5M 槽约几十毫秒；锁外只格式化）
    const auto 空行扫描起 = std::chrono::steady_clock::now();
    const 空行成页统计 空行页 = engine->数据库 != nullptr ? 统计空行成页(*engine->数据库) : 空行成页统计{};
    const long long 空行扫描毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - 空行扫描起).count();
    const 迅捷搜::平台::进程内存 进程 = 迅捷搜::平台::取进程内存占用();
    // 下面格式化用的引擎数据一律在读锁内快照：锁外再碰 数据库/默认查询序 指针或 默认查询序 的分段容器，
    // 会与写锁内的 确认归并/段插入/重建搜索资源（整体替换指针）撞车。
    const long long 记录数量 = engine->数据库 != nullptr ? engine->数据库->记录数量() : 0;
    const std::size_t 数据表区块容量 =
        engine->数据库 != nullptr ? engine->数据库->区块容量字节() : 0;
    const std::size_t 已归还字节 = engine->数据库 != nullptr ? engine->数据库->已归还字节() : 0;
    const std::size_t 已归还页数 = engine->数据库 != nullptr ? engine->数据库->已归还页数() : 0;
    std::size_t 默认序主数组空闲容量 = 0;
    std::size_t 默认序暂存容量 = 0;
    std::size_t 默认序视图字节 = 0;
    std::size_t 默认序分段字节 = 0;
    std::size_t 默认序索引字节 = 0;
    std::size_t 默认序段数 = 0;
    std::size_t 默认序分段空余 = 0;
    if (engine->默认查询序 != nullptr) {
        const auto *序 = engine->默认查询序.get();
        默认序主数组空闲容量 = 序->主数组空闲容量();
        默认序暂存容量 = 序->暂存容量();
        默认序视图字节 = 序->视图容量字节();
        默认序分段字节 = 序->分段容量字节();
        默认序索引字节 = 序->索引容量字节();
        默认序段数 = 序->段数();
        默认序分段空余 = 序->分段空余条数();
    }
    // 逐结果对象明细：登记锁内拷贝各件容量，锁外格式化（避免持锁拼接字符串）。
    struct 结果行 {
        std::size_t ID数组 = 0, 查询顺序 = 0, SQL输出 = 0, 统计列 = 0;
    };
    std::vector<结果行> 结果明细;
    std::size_t 结果ID合计 = 0, 查询顺序合计 = 0, SQL输出合计 = 0, 统计列合计 = 0;
    {
        std::lock_guard<std::mutex> 登记锁(engine->结果登记锁);
        结果明细.reserve(engine->结果登记.size());
        for (xjs_result *句柄 : engine->结果登记) {
            if (句柄 == nullptr) continue;
            const auto d = 句柄->对象.取内存明细();
            结果ID合计 += d.ID数组;
            查询顺序合计 += d.查询顺序;
            SQL输出合计 += d.SQL输出;
            统计列合计 += d.统计列;
            结果明细.push_back(结果行{d.ID数组, d.查询顺序, d.SQL输出, d.统计列});
        }
    }
    engine->锁.解读锁();

    auto 大小 = [](std::size_t 字节) {
        char 缓冲[64];
        if (字节 < 1024) std::snprintf(缓冲, sizeof(缓冲), "%zu Byte", 字节);
        else if (字节 < 1024 * 1024) std::snprintf(缓冲, sizeof(缓冲), "%.2f KB", static_cast<double>(字节) / 1024.0);
        else if (字节 < 1024ull * 1024 * 1024) std::snprintf(缓冲, sizeof(缓冲), "%.2f MB", static_cast<double>(字节) / (1024.0 * 1024.0));
        else std::snprintf(缓冲, sizeof(缓冲), "%.2f GB", static_cast<double>(字节) / (1024.0 * 1024.0 * 1024.0));
        return std::string(缓冲);
    };
    // 数据表"剩余"= 区块容量（含整块尾块）+ 空ID队列 − 账面(槽数×行宽 + 空ID×4)。
    // 不能用 实块 − 账面：实块口径已扣掉整页归还，会把尾块剩余吞掉显示成 0。
    const std::size_t 数据表剩余 =
        数据表区块容量 + 分项.空ID字节 > 分项.数据表账面
            ? 数据表区块容量 + 分项.空ID字节 - 分项.数据表账面
            : 0;
    // 默认查询序的“剩余”只算主数组自己的空闲容量。分项.默认查询序 还包含 m_暂存
    // （归并乒乓缓冲，已计入总占用）；用“分项 − 成员×4”会把这份暂存同时报成剩余，
    // 总剩余也随之虚高一份约 19MB，故必须从主数组 capacity−size 单独取。
    const std::size_t 默认序剩余 = 默认序主数组空闲容量 * sizeof(std::int32_t);
    const std::size_t 名字池其余 = 分项.文件名池 > 分项.名字池槽表 + 分项.名字池特征 + 分项.名字池排序表
                                       ? 分项.文件名池 - 分项.名字池槽表 - 分项.名字池特征 - 分项.名字池排序表
                                       : 0;

    const 迅捷搜::平台::内存::统计 分配 = 迅捷搜::平台::内存::取统计();

    std::string 报告;
    报告 += "[迅捷搜.文件数据库内存占用信息]\n";
    报告 += "[文件/目录] 数量: " + std::to_string(记录数量) + "\n";
    报告 += "[平台位数]: " + std::to_string(sizeof(void *) * 8) + "位\n";
    // D-325/D-326：统一内存层的原子计数。块数按“真实块”（段 + 直块 + 大块）报，
    // 小对象只在段内切槽，不再一对象一块。
    报告 += "[内存统计]: 内存块 " + std::to_string(分配.在用块数) + " 块 (段 " +
            std::to_string(分配.段数) + " / 直块 " + std::to_string(分配.直块数) + " / 大块 " +
            std::to_string(分配.大块数) + ") / 申请 " + std::to_string(分配.申请次数) +
            " 次 (小对象 " + std::to_string(分配.小对象申请次数) + " / 直块 " +
            std::to_string(分配.直块申请次数) + " / 大块 " + std::to_string(分配.大块申请次数) +
            ") / 释放 " + std::to_string(分配.释放次数) + " 次 / 活动请求 " +
            std::to_string(分配.活动申请数) + " 个 / 峰值 " + std::to_string(分配.峰值块数) +
            " 块 / 累计申请 " + 大小(static_cast<std::size_t>(分配.累计申请字节)) + "\n";
    // D-327 细账：段提交字节只增不减；槽占用按存活对象×尺寸档，两者之比即段利用率。
    const std::uint64_t 段提交 = 分配.段提交字节;
    const std::uint64_t 段利用率 = 段提交 > 0 ? 分配.小对象槽字节 * 100 / 段提交 : 0;
    报告 += "[内存细账]: 段提交 " + 大小(static_cast<std::size_t>(段提交)) + " / 槽占用 " +
            大小(static_cast<std::size_t>(分配.小对象槽字节)) + " (活动 " +
            std::to_string(分配.小对象活动数) + " 个, 利用率 " + std::to_string(段利用率) +
            "%) / 直块 " + 大小(static_cast<std::size_t>(分配.直块活动字节)) + " / 大块 " +
            大小(static_cast<std::size_t>(分配.大块活动字节)) + "\n\n";
    报告 += "[数据库]:\n";
    报告 += "     数据表占用: " + 大小(分项.数据表) + "  /  剩余: " + 大小(数据表剩余) + "\n";
    报告 += "     别名占用: " + 大小(分项.别名) + "\n";
    报告 += "     自定义字段占用: " + 大小(分项.自定义字段) + "  (字段数 " +
            std::to_string(自定义字段数) + ", 条目数 " + std::to_string(自定义字段条目数) + ")\n";
    const std::size_t 默认序暂存字节 = 默认序暂存容量 * sizeof(std::int32_t);
    报告 += "     默认查询顺序: " + 大小(分项.默认查询序) + " / 剩余: " + 大小(默认序剩余) +
            " / 暂存: " + 大小(默认序暂存字节) +
            "  (成员 " + std::to_string(分项.默认序成员数) + ", 待归并 " +
            std::to_string(分项.默认序待归并) + ")\n";
    if (默认序段数 != 0 || 默认序视图字节 != 0) {
        报告 += "       分项: 视图 " + 大小(默认序视图字节) + " / 分段 " +
                大小(默认序分段字节) + " (" + std::to_string(默认序段数) + " 段, 空余 " +
                std::to_string(默认序分段空余) + " 条) / 段号索引 " +
                大小(默认序索引字节) + "\n";
    }
    报告 += "     父目录子链+编号+根表索引: " + 大小(分项.文件编号索引) + "\n";
    报告 += "       目录编号索引: " + 大小(目录索引字节) + " / 父目录子链: " + 大小(子链索引字节) +
            " / 根表: " + 大小(根表字节) + "\n";
    报告 += "     空ID复用队列: " + 大小(分项.空ID字节) + " / 数量: " + std::to_string(分项.空ID数量) + "\n";
    {
        // B 诊断：空行成页率 —— 只有"全空页"能整页归还系统；全空页=0 说明空行全散在活页里。
        // 可回收 = 全空页 × 4KB；待回收 = 可回收 − 已归还（保护性让页会一直留在这里）。
        const std::size_t 可回收字节 = 空行页.全空页 * 4096;
        const std::size_t 待回收字节 = 可回收字节 > 已归还字节 ? 可回收字节 - 已归还字节 : 0;
        char 空行占比[32];
        std::snprintf(空行占比, sizeof(空行占比), "%.1f%%",
                      空行页.表字节 != 0
                          ? 100.0 * static_cast<double>(空行页.空行字节) / static_cast<double>(空行页.表字节)
                          : 0.0);
        报告 += "     空行成页: 空行 " + std::to_string(空行页.空行数) + " (" + 大小(空行页.空行字节) +
                ", 占表 " + 空行占比 + ") / 全空页 " + std::to_string(空行页.全空页) + " (可回收 " +
                大小(可回收字节) + ") / 已归还 " +
                std::to_string(已归还页数) + " (" +
                大小(已归还字节) + ") / 待回收 " + 大小(待回收字节) +
                " / 总页 " + std::to_string(空行页.总页数) + " / 扫描 " +
                std::to_string(空行扫描毫秒) + " ms\n";
    }
    报告 += "[文件名]:\n";
    报告 += "     文件名内存对象(blob等): " + 大小(名字池其余) + "\n";
    报告 += "     文件名槽表: " + 大小(分项.名字池槽表) + "\n";
    报告 += "     文件名特征表: " + 大小(分项.名字池特征) + "\n";
    报告 += "     文件名排序表: " + 大小(分项.名字池排序表) + "\n";
    报告 += "     名字池合计: " + 大小(分项.文件名池) + "  (成员 " + std::to_string(分项.名字池成员数) + ")\n";
    报告 += "[搜索结果]:\n";
    报告 += "     结果对象数: " + std::to_string(结果明细.size()) + "\n";
    报告 += "     结果ID数组: " + 大小(结果ID合计) + "\n";
    报告 += "     查询顺序数组: " + 大小(查询顺序合计) + "\n";
    报告 += "     SQL输出: " + 大小(SQL输出合计) + "\n";
    报告 += "     Lua统计列: " + 大小(统计列合计) + "\n";
    for (std::size_t i = 0; i < 结果明细.size(); ++i) {
        const auto &r = 结果明细[i];
        报告 += "     [结果对象#" + std::to_string(i) + "] ID数组 " + 大小(r.ID数组) + " / 查询顺序 " +
                大小(r.查询顺序) + " / SQL输出 " + 大小(r.SQL输出) + " / 统计列 " + 大小(r.统计列) +
                " / 合计 " + 大小(r.ID数组 + r.查询顺序 + r.SQL输出 + r.统计列) + "\n";
    }
    报告 += "[文件同步]:\n";
    报告 += "     同步队列积压文件数: " + std::to_string(分项.同步积压) + "\n";
    报告 += "     同步队列占用: " + 大小(分项.同步字节) + "\n";
    报告 += "[缓存]:\n";
    报告 += "     图标缓存: " + 大小(分项.图标字节) + " / 待处理: " + std::to_string(分项.图标待处理) + "\n";
    报告 += "[其它]:\n";
    报告 += "     字段表: " + 大小(分项.字段表) + "\n";
    报告 += "     排除目录+监控盘: " + 大小(分项.排除目录) + "\n";
    报告 += "     路径别名配置: " + 大小(分项.路径别名) + "\n";
    报告 += "     附加数据(属性表): " + 大小(分项.附加数据) + "\n";
    报告 += "     引擎结构+结果登记: " + 大小(分项.引擎结构) + "\n";
    // 总剩余只含数据表空闲 + 默认序主数组空闲。默认序的 m_暂存 已计入总占用，
    // 不是可分配余量，不能再并进“总剩余”。
    报告 += "总占用: " + 大小(分项.合计()) + " / 总剩余: " + 大小(数据表剩余 + 默认序剩余) + "\n";
    if (进程.专用字节 != 0 || 进程.工作集字节 != 0) {
        报告 += "进程实际: 专用 " + 大小(进程.专用字节) + " / 工作集 " + 大小(进程.工作集字节) + "\n";
        const long long 差额 = static_cast<long long>(进程.专用字节) - static_cast<long long>(分项.合计());
        报告 += "未归类(分配器段/线程栈/宿主): " + std::to_string(差额) + " 字节\n";
    }
    return 置文本(报告);
}
