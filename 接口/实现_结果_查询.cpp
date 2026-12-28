// 接口/实现_结果_查询.cpp
// result 导出面的搜索控制族：Query（起搜索）/ CancelSearch（停搜索）/ SetCallback（事件回调登记）。
//
// 单独成 TU 的理由：Query 是唯一会碰引擎搜索线程/任务组/默认查询序的导出，SetCallback 是
// 唯一会写 result->回调表的导出；两者都与「查询生命周期」绑定，与行数据/选择/设置无关。
#include "../xunjieso.h"

#include "../查询/多重搜索解析.h"
#include "../查询/搜索函数.h"
#include "../查询/单文件评估.h"
#include "../存储/默认查询顺序.h"
#include "../索引/文件路径索引.h"
#include "../引擎/引擎对象.h"
#include "../引擎/排序候选.h"
#include "../平台/平台.h"
#include "../平台/线程池.h"  // 搜索线程池 / 任务组
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "../结果/排序类型.h"
#include "../结果/结果对象.h"
#include "结果_内部.h"
#include "接口公共.h"
#include "线程门禁.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::接口::结果可用;
using 迅捷搜::引擎::构建排序候选;

}  // namespace

// 旧源 API:4558-4610 xjs_result_Query → 文件搜索:781-850 搜索结果_置搜索词。
// 8-A 接线：把 索引集合/默认查询顺序/线程池/任务组 挂到 搜索环境，搜索在独立线程跑；
// 指纹由结果对象 用户输入.写内容 自增，waitComplete 真时 join（主线程拒绝，旧源错误码 71）。
XJS_API int XJS_CALL xjs_result_Query(xjs_result* result, const char* keyword, int keywordType,
                                      const char* SearchFilterConfig, BOOL waitComplete) {
    using namespace 迅捷搜;
    if (result == nullptr) {
        return -1;  // 无引擎句柄可写错误码
    }
    if (!结果可用(result)) {
        置错误码(XJS_ERROR_RESULT_INVALID);
        return -1;
    }
    auto* engine = result->引擎;
    // D-474：搜索并行工作线程内禁止重入 Query（会与新搜索线程互等/自锁死）。
    if (engine != nullptr && 迅捷搜::接口::线程门禁::拒搜索工作线程(engine)) {
        return -1;
    }
    if (engine == nullptr || engine->数据库 == nullptr ||
        !xjs_ResultIsExist(engine, result)) {
        置错误码(XJS_ERROR_RESULT_INVALID);
        return -1;
    }
    // D-475：宿主回调持引擎锁期间禁止会导致等待搜索线程的 Query：
    // - 读/写锁回调里 waitComplete=TRUE 会 join 搜索线程（它还要拿读锁/等外层锁）→ 互等；
    // - 写锁回调里即使 waitComplete=FALSE，停止旧搜索也会无条件 join 可 join 的旧线程
    //   （旧线程可能正停在读锁等待上）→ 写锁上下文一律拒绝所有 Query。
    // 只读锁回调的 Query(FALSE) 仍放行，保留 D-217/D-223 的同步刷新语义；一律显式置 73。
    if (迅捷搜::接口::线程门禁::持引擎锁(engine) &&
        (waitComplete != FALSE || engine->锁.当前线程持写锁())) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return -1;
    }
    if (keyword == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return -1;
    }
    if (waitComplete != FALSE && std::this_thread::get_id() == engine->创建线程ID) {
        置错误码(XJS_ERROR_MAIN_THREAD_WAIT);  // 旧源 是否为主线程 && 等待搜索完成
        return -1;
    }
    // D-474：引擎内部线程内 waitComplete=TRUE 重入会等自己 join 自锁（搜索本体回调须用 FALSE 重入）。
    if (waitComplete != FALSE && 迅捷搜::接口::线程门禁::是引擎内部线程()) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return -1;
    }
    if (engine->正在遍历.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_SCANNING);
        return -1;
    }
    if (engine->数据库状态 == XJS_DB_STATE_SCANNING) {
        置错误码(XJS_ERROR_SCANNING);
        return -1;
    }
    if (engine->数据库状态 == XJS_DB_STATE_LOADING || engine->数据库状态 == XJS_DB_STATE_SAVING) {
        置错误码(XJS_ERROR_DB_BUSY);
        return -1;
    }

    查询::搜索类型 类型 = static_cast<查询::搜索类型>(keywordType);
    switch (类型) {
        case 查询::搜索类型::Lua执行:
        case 查询::搜索类型::Lua过滤:
        case 查询::搜索类型::多重搜索:
        case 查询::搜索类型::通配符:
        case 查询::搜索类型::正则:
        case 查询::搜索类型::SQL语句:
            break;
        default:
            类型 = 查询::搜索类型::通配符;  // 旧源 非法/未知类型回退通配符
            break;
    }

    std::string 搜索内容(keyword);
    const std::string 搜索筛选JSON =
        SearchFilterConfig != nullptr ? std::string(SearchFilterConfig) : std::string();

    const std::int32_t 搜索指纹 =
        result->对象.m_用户输入.写内容(搜索内容, 类型, 搜索筛选JSON);
    if (搜索指纹 == 0) {
        // 筛选配置 JSON 非法（整体替换语义下不会被静默吞掉）：按参数无效整趟拒绝，
        // 不启新搜索也不动旧结果（旧搜索继续跑完，与"参数无效"的既有 ABI 口径一致）
        置错误码(XJS_ERROR_INVALID_ARG);
        return -1;
    }
    std::uint64_t 本轮代次 = 0;  // 换代后在下方赋值；waitComplete 段还要用它判断是否被新一代覆盖
    // 重建（扫描收尾）/删除路径把默认序 重置()（m_已构建=false）后没有其他重建入口：
    // 空查询会退化成“每次全库重排候选”，同步新增行还会按候选键（默认评分）插到列表最前。
    // 这里惰性构建一次（与加载路径同源；只在未构建时发生一次，不是每查询），
    // 之后空查询回到零拷贝直读默认序。有搜索在跑时不先等：搜索线程全程持读锁，
    // 等满 3 秒也未必拿得到，下面停掉当前搜索后读锁已释放，再补构建一次。
    if (!engine->正在搜索.load(std::memory_order_relaxed)) {
        (void)引擎::确保默认查询序已构建(engine, 3000);
    }
    {
    // P2-23：搜索线程锁只保护“停旧搜索+起新线程”，等待段不持锁，宿主 WAIT 回调内可重入 Query。
    std::lock_guard<std::mutex> 搜索锁(engine->搜索线程锁);
    迅捷搜::引擎::停止当前搜索_持锁(engine);  // 旧源 任务组停止 → 新搜索换代
    // 上面“有搜索在跑就跳过”的分支在这里补构建：旧搜索已停、读锁已释放（正常 UI 查询
    // 必走这里建一次，600ms 一次性成本）；搜索回调里重入 Query 时本线程仍持读锁，
    // helper 会跳过并交给之后正常查询。不补的话 3 秒拿不到锁的路径会继续按“未构建”
    // 退化：空查询走评分候选、同步新增行又插到最前——重建后顺序错乱的原路径。
    (void)引擎::确保默认查询序已构建(engine, 10000);

    // 索引惰性重建：旧源 文件编号_排序 全量重建（目录索引/子链/根表三段）。
    // 统一走 确保索引已重建（写锁内重建；本线程只持读锁时 helper 跳过，不抢写锁）。
    (void)引擎::确保索引已重建(engine, 10000);
    if (!engine->搜索线程池.已启动()) {
        engine->搜索线程池.启动(-1, 1);
    }
    // B2 补：本轮使用独立的任务控制 / 任务组（见 引擎对象.h）。停止旧搜索时旧线程
    // 手里那份已置放弃、任务组已取消；这里绝不能再对同一份 重置()/已放弃=false，
    // 否则旧线程会在回调返回后继续扫全库，且 reset 对仍在跑的 TBB 任务组是未定义行为。
    auto 本轮任务 = std::make_shared<迅捷搜::查询::搜索任务控制>();
    auto 本轮任务组 = std::make_shared<迅捷搜::平台::任务组>();
    engine->搜索任务组 = 本轮任务组;
    engine->当前搜索任务 = 本轮任务;

    // 旧源 :2469 匹配默认查询 → 默认查询序；其余排序用结果对象候选数组。
    // 旧源 搜索结果:227-230 是否匹配默认查询：字段/方向必须和数据库当前默认查询序一致，
    // 不能写死“评分降序”——无评分字段的库默认是文件名升序，写死会把直读优化判错。
    result->对象.是否匹配默认查询回调 = [engine](std::int32_t 字段, bool 从小到大) {
        if (engine == nullptr) {
            return false;
        }
        // 读锁可重入（搜索线程/读锁回调里调用直接放行）；清库/同步恢复会在写锁内替换默认查询序。
        engine->锁.加读锁(0);
        const bool 命中 = engine->默认查询序 != nullptr && engine->默认查询序->已构建() &&
                          字段 == engine->默认查询序->取默认排序字段() &&
                          从小到大 == engine->默认查询序->取默认排序方式();
        engine->锁.解读锁();
        return 命中;
    };
    // 宿主从未显式 SetSortField（新结果对象 / 重建索引后常见）：对齐库默认序，
    // 让下面的“是否匹配默认查询”成立，空查询零拷贝直读默认序。
    bool 对齐默认排序成功 = false;
    std::int32_t 默认排序字段 = 0;
    bool 默认排序从小到大 = false;
    engine->锁.加读锁(0);
    if (engine->默认查询序 != nullptr && engine->默认查询序->已构建() &&
        !result->对象.已显式设置排序()) {
        默认排序字段 = engine->默认查询序->取默认排序字段();
        默认排序从小到大 = engine->默认查询序->取默认排序方式();
        对齐默认排序成功 = true;
    }
    engine->锁.解读锁();
    if (对齐默认排序成功) {
        result->对象.对齐默认排序(默认排序字段, 默认排序从小到大);
    }
    if (result->对象.m_等待查询ID.empty() &&
        !result->对象.是否匹配默认查询回调(result->对象.m_当前排序字段,
                                           result->对象.m_排序_从小到大)) {
        // 非默认排序且候选为空：必须按当前字段/方向重建候选。
        // 旧实现这里直接灌默认查询序（评分降序），会让“文件大小/评分升序”等
        // 第一次查询仍按评分降序返回；只有默认序才能零拷贝直读。
        // SORT-001：候选重建要扫全库（5M 行秒级），同步写锁正在跑时不能 0 超时直接跳过 ——
        // 跳过会静默退回默认评分序，而 GetSortField 仍报用户选的列，列表与排序态分叉。
        // 给 500ms 让路窗口，拿不到才退默认序（下一次 Query 再补）。
        if (engine->锁.加读锁(500)) {
            auto 候选 = 构建排序候选(
                engine, static_cast<迅捷搜::结果::排序字段>(result->对象.m_当前排序字段),
                result->对象.m_排序_从小到大);
            engine->锁.解读锁();
            result->对象.置排序候选(std::move(候选));
        }
    }

    // 旧源 :2461 拷贝搜索条件：范围路径 → 父ID 必须在读锁内解析；结果挂进搜索环境。
    查询::搜索筛选条件 筛选条件;
    {
        const auto 筛选快照 = result->对象.m_用户输入.取搜索筛选副本();
        筛选条件.内容包含 = 筛选快照.内容包含;
        // 声明条数先记账：下面解析失败的条目会被跳过，全部失败时本轮必须全拒（不能退化全库）
        筛选条件.置声明范围条数(筛选快照.搜索范围.size());
        engine->锁.加读锁(0);
        for (const auto& 条目 : 筛选快照.搜索范围) {
            const std::int32_t 范围ID =
                迅捷搜::索引::取文件路径ID(*engine->数据库, engine->文件名池,
                                            engine->索引->根表(), engine->索引->子链(), 条目.路径);
            if (范围ID >= 0) {
                筛选条件.添加搜索父ID(范围ID, 条目.递归子目录);
            }
        }
        engine->锁.解读锁();
    }

    // 旧源 搜索结果:481-540：AddBoostPath/AddBoostExt 规则随搜索注入运行时评分器。
    auto 评分器 = std::make_unique<查询::运行时评分排序器>();
    for (const auto& 规则 : result->对象.m_评分排序.取路径规则()) {
        评分器->添加路径(规则.匹配值, 规则.增减分数);
    }
    for (const auto& 规则 : result->对象.m_评分排序.取后缀规则()) {
        评分器->添加后缀(规则.匹配值, 规则.增减分数);
    }

    result->对象.是否正在搜索.store(true, std::memory_order_relaxed);
    result->对象.搜索开始时刻.store(0, std::memory_order_relaxed);
    engine->正在搜索.store(true, std::memory_order_relaxed);
    engine->当前搜索对象 = result;
    迅捷搜::引擎::置正在搜索结果(engine, result);
    // B2：本轮代次 = 换代后的新值；收尾只在自己那一代复位状态。
    本轮代次 = engine->搜索代次.fetch_add(1, std::memory_order_acq_rel) + 1;

    engine->搜索线程 = std::thread([engine, result, 搜索指纹, 搜索内容 = std::move(搜索内容),
                                     本轮代次, 本轮任务, 本轮任务组,
                                     筛选条件 = std::move(筛选条件),
                                     评分器 = std::move(评分器)]() mutable {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_SEARCH);
        // 分段容器 → 扁平视图物化（2026-12-14）：写路径只改段，视图要在这里补齐。
        // 必须在加读锁**之前**做（它写 m_ID，与持读锁的读者互斥）；无变更时只读一次原子标志。
        // 这样"搜索看到的一定是最新默认序"，也顺带把新文件可见性从"等归并水位"变成"搜索即最新"。
        // 默认查询序 指针也在写锁内读：清库/同步恢复会在写锁内整体替换它（之前无锁读 + 下面
        // 等写锁的 50ms 窗口内被替换，环境里就留了悬垂指针）。
        if (engine->锁.加写锁(50)) {  // 拿不到就跳过：退化成"上一批的快照"，不影响正确性
            if (engine->默认查询序) {
                engine->默认查询序->同步视图();
            }
            engine->锁.解写锁();
        }
        engine->锁.加读锁(0);  // 旧源 全程引擎读锁
        // 引擎内全部共享指针在持读锁后捕获：重建搜索资源（清库/同步恢复/字段重建）在写锁内
        // 整体替换 数据库/默认查询序/索引，读锁内拿到的这一套直到搜索结束都保活且不变。
        查询::搜索环境 环境;
        环境.库 = engine->数据库.get();
        环境.名字池 = &engine->文件名池;
        环境.别名表 = &engine->别名索引;  // ID → 名字池槽；别名回退零文本拷贝
        环境.读取限制 = &engine->读取限制配置;
        环境.筛选器 = &engine->筛选配置;
        环境.自定义字段 = &engine->自定义字段;
        环境.默认查询序 = engine->默认查询序.get();
        环境.根表 = &engine->索引->根表();
        环境.子链 = &engine->索引->子链();
        环境.池 = &engine->搜索线程池;
        环境.组 = 本轮任务组.get();
        环境.结果 = &result->对象;
        环境.设置 = &result->对象.m_搜索设置;
        环境.筛选条件 = &筛选条件;
        环境.任务 = 本轮任务.get();
        环境.评分器 = 评分器.get();
        环境.线程数 = static_cast<std::size_t>(
            std::max(1, engine->搜索线程池.取线程数()));
        环境.文件评分字段开启 =
            engine->数据库字段表.取(迅捷搜::存储::字段_文件评分) != nullptr;
        环境.别名功能开启 = engine->别名字段开启;  // P2-40：用发起查询时的快照，不受后续开关变动
        环境.别名功能开启指针 = &engine->别名字段开启;  // Q-022：单文件评估每事件刷新
        const bool 搜索成功 = 查询::搜索函数(环境, 搜索内容, 搜索指纹);
        // Q-022：搜索已把结果数组/检索口径收口；给同步线程注入同一轮的单文件评估器。
        // 必须在释放引擎读锁前完成构造：构造会读库/名字池，不能在读锁外碰活库。
        if (搜索成功 && result->对象.用户输入类型 != 查询::搜索类型::Lua执行) {
            result->对象.置单文件评估器(std::make_shared<查询::单文件评估器>(
                环境, 搜索内容, result->对象.用户输入类型,
                result->对象.取类型筛选副本(), result->对象.m_搜索设置,
                筛选条件, result->对象.m_用户输入.取Lua时间预算毫秒(),
                搜索指纹));
        } else {
            result->对象.清除单文件评估器();
        }
        engine->锁.解读锁();

        // 测试钩子：把旧线程确定性地卡在收尾前（默认 nullptr，Release 下只多一次空指针判断）。
        if (engine->搜索收尾前钩子 != nullptr) {
            engine->搜索收尾前钩子(engine->搜索收尾前钩子用户数据,
                                   static_cast<int>(本轮代次));
        }

        // B2 代次守卫：收尾只在自己那一代生效。宿主在事件回调里重入 Query 时，
        // 新一代已把 正在搜索 / 当前搜索结果 置成自己的值；旧线程从这里返回后
        // 若无条件复位，会把新一代的状态清掉（xjs_IsSearching 假、CancelSearch 失效、
        // GetCurrentSearchObject 空）。代次不等即说明已换代，直接跳过复位。
        if (engine->搜索代次.load(std::memory_order_acquire) == 本轮代次) {
            result->对象.是否正在搜索.store(false, std::memory_order_relaxed);
            engine->正在搜索.store(false, std::memory_order_relaxed);
            迅捷搜::引擎::置正在搜索结果(engine, nullptr);
            if (!搜索成功) {
                // 搜索函数在失败分支已触发 [搜索失败] 并置完成指纹；这里只兜底复位。
                result->对象.是否正在搜索.store(false, std::memory_order_relaxed);
            }
        }
    });

    }  // P2-23：搜索线程锁在此释放，以下等待段不持锁

    if (waitComplete != FALSE) {
        if (engine->搜索线程.joinable()) {
            // 旧源 XJS_RESULT_EVENT_WAIT：只在 waitComplete 真时由调用线程触发；
            // 返回 XJS_SEARCH_WAIT_STOP（历史口径 1）只停止等待，搜索线程继续跑。
            // B3：裸槽从不可变快照里一次原子读出（函数与用户数据必然是同一次登记的一对）。
            const auto 回调快照 = result->对象.取回调快照();
            const auto 等待回调 = 回调快照->裸槽[XJS_RESULT_EVENT_WAIT];
            bool 停止等待 = false;
            const auto 等待开始 = std::chrono::steady_clock::now();
            bool 已回调 = false;
            while (!已回调 || result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
                if (!result->对象.是否有效.load(std::memory_order_relaxed)) {
                    停止等待 = true;  // 旧源 事件_搜索等待：对象无效 → -1 停止等待
                    break;
                }
                if (等待回调.函数 != nullptr) {
                    const auto 毫秒 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - 等待开始)
                                           .count();
                    const int 动作 = reinterpret_cast<int (*)(void*, xjs_engine*, xjs_result*, int)>(
                        const_cast<void*>(等待回调.函数))(const_cast<void*>(等待回调.用户数据), engine, result,
                        static_cast<int>(std::min<std::int64_t>(毫秒, 0x7fffffff)));
                    if (动作 == XJS_SEARCH_WAIT_STOP || 动作 == 1) {
                        停止等待 = true;
                        break;
                    }
                }
                已回调 = true;
                if (!result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (停止等待) {
                return 搜索指纹;
            }
        }
        // 持搜索线程锁复查 joinable 再 join + 收尾：CancelSearch 可能已在锁内 join 完同一
        // 线程，无锁直接 join 会对已 join 线程抛 std::system_error 穿越 C ABI → terminate，
        // 或与 CancelSearch 并发 join 同一 std::thread 对象（UB）。等待循环仍不持锁（P2-23
        // WAIT 回调重入）；搜索线程 lambda 只取引擎读锁、不取搜索线程锁，持锁 join 不死锁。
        std::lock_guard<std::mutex> 搜索锁(engine->搜索线程锁);
        // B2 补：waitComplete 的收尾同样只归自己那一代。WAIT 回调里重入 Query 后，
        // engine->搜索线程 已是新一代的；旧调用方再 join/清状态会等错线程、并把
        // 新一代的 当前搜索对象 / 正在搜索 清掉。换代后自己的线程已由新 Query 的
        // 停止路径 join（或自线程 detach），这里不能再碰引擎级状态。
        if (engine->搜索代次.load(std::memory_order_acquire) == 本轮代次) {
            if (engine->搜索线程.joinable()) {
                engine->搜索线程.join();
            }
            engine->当前搜索对象 = nullptr;
            迅捷搜::引擎::置正在搜索结果(engine, nullptr);
            engine->正在搜索.store(false, std::memory_order_relaxed);
        }
    }
    return 搜索指纹;
}

// 旧源 API:4873-4905 xjs_result_CancelSearch：检查正在搜索 + 指纹未完成 → 任务组停止；
// waitStop 真时在非搜索线程内轮询到搜索结束（本层 join）。
XJS_API BOOL XJS_CALL xjs_result_CancelSearch(xjs_result* result, int searchFingerprint,
                                              BOOL waitStop) {
    if (result == nullptr) {
        return FALSE;
    }
    auto* engine = result->引擎;
    if (engine != nullptr) {
        // D-474：搜索并行工作线程内禁止取消/等待（waitStop 会 join 自己所在的搜索任务）；
        // 引擎内部线程内 waitStop=TRUE 会 join 自己/自锁，直接拒绝；搜索线程本体保留"跳过 join"语义。
        if (迅捷搜::接口::线程门禁::拒搜索工作线程(engine)) {
            return FALSE;
        }
        if (waitStop != FALSE && 迅捷搜::接口::线程门禁::是引擎内部线程() &&
            !迅捷搜::接口::线程门禁::是搜索线程本体(engine)) {
            置错误码(XJS_ERROR_THREAD_FORBIDDEN);
            return FALSE;
        }
        // D-475：宿主回调持引擎读/写锁期间禁止取消（无论 waitStop）；搜索线程本体保留
        // “跳过 join”语义，不拦。即使 waitStop=FALSE 只置停止标志，也会先抢 搜索线程锁；
        // 若另一线程正持该锁 join 等待读锁的旧搜索线程，持锁回调再等它就会成环互等。
        if (迅捷搜::接口::线程门禁::持引擎锁(engine) &&
            !迅捷搜::接口::线程门禁::是搜索线程本体(engine)) {
            置错误码(XJS_ERROR_THREAD_FORBIDDEN);
            return FALSE;
        }
    }
    if (!result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_STOP_SEARCH_FAILED);
        return FALSE;
    }
    if (result->对象.m_用户输入.是否搜索完成(searchFingerprint)) {
        置错误码(XJS_ERROR_STOP_SEARCH_FAILED);
        return FALSE;
    }
    if (engine == nullptr) {
        return FALSE;
    }
    std::lock_guard<std::mutex> 搜索锁(engine->搜索线程锁);
    if (engine->当前搜索对象 != result) {
        置错误码(XJS_ERROR_STOP_SEARCH_FAILED);
        return FALSE;
    }
    if (engine->当前搜索任务) {
        engine->当前搜索任务->已放弃.store(true, std::memory_order_relaxed);
    }
    if (engine->搜索任务组) {
        engine->搜索任务组->停止执行();
    }
    if (waitStop != FALSE && engine->搜索线程.joinable() &&
        engine->搜索线程.get_id() != std::this_thread::get_id()) {
        engine->搜索线程.join();
        engine->当前搜索对象 = nullptr;
        迅捷搜::引擎::置正在搜索结果(engine, nullptr);
        engine->正在搜索.store(false, std::memory_order_relaxed);
    }
    return TRUE;
}

// 8-B result 第六批：结果级事件回调登记（旧源 API:4483-4499 / 搜索结果:2641-2703）

namespace {

using 即将搜索函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, const char *);
using 搜索过程函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, const char *);
using 搜索完成函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, const char *, BOOL);
using 搜索失败函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, const char *);
using 结果增量函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, int, int, int, int);
using 结果进度函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, int, int, int);
using 内容片段函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, int, const char *,
                                     int, int, int, int);
using 结果变化函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, BOOL);
using 即将读取文件内容函数 = int (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, int,
                                           const char *, long long);
using 读取文件内容后函数 = void (XJS_CALL *)(void *, xjs_engine *, xjs_result *, int, int,
                                          const char *, int, long long, long long);

}  // namespace

// P2-22 / 搜索结果:2641-2703：只有枚举内已定义的结果事件才落槽，未知事件干净拒绝。
static bool 是合法结果事件(int 事件) {
    switch (事件) {
        case XJS_RESULT_EVENT_BEFORE:
        case XJS_RESULT_EVENT_PROCESS:
        case XJS_RESULT_EVENT_WAIT:
        case XJS_RESULT_EVENT_COMPLETE:
        case XJS_RESULT_EVENT_CHANGE:
        case XJS_RESULT_EVENT_DRAW_ICON:
        case XJS_RESULT_EVENT_FAILED:
        case XJS_RESULT_EVENT_ICON_ASK:
        case XJS_RESULT_EVENT_PARTIAL:
        case XJS_RESULT_EVENT_PROGRESS:
        case XJS_RESULT_EVENT_SNIPPET:
        case XJS_RESULT_EVENT_BEFORE_READ_CONTENT:
        case XJS_RESULT_EVENT_AFTER_READ_CONTENT:
            return true;
        default:
            return false;
    }
}

XJS_API BOOL XJS_CALL xjs_result_SetCallback(xjs_result *result, int eventType, const void *callback,
                                             const void *userData) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (!是合法结果事件(eventType)) {
        置错误码(XJS_ERROR_UNKNOWN_CALLBACK);  // 10；且不写回调表，避免污染槽
        return FALSE;
    }

    // B3：写侧唯一入口 —— 复制当前快照、原地改写、原子发布。
    // 裸槽与 8 个 std::function 槽在**同一次发布**里更新，读侧一次原子 load 拿到的
    // 必然是同一次 SetCallback 的完整结果（不再出现「函数来自甲、用户数据来自乙」）。
    // 包装 lambda 在这里按值捕获（函数, 用户数据），读侧调用它时不再访问任何共享表。
    result->对象.更新回调快照([&](迅捷搜::结果::事件回调快照 &快照) {
        快照.裸槽[static_cast<std::size_t>(eventType)] = {callback, userData};

        // 已接线事件：把裸函数指针包成结果集内部的 std::function 槽；callback=nullptr 即注销。
        switch (eventType) {
            case XJS_RESULT_EVENT_BEFORE:
                快照.即将搜索回调 = nullptr;
                if (callback != nullptr) {
                    快照.即将搜索回调 = [result, 函数 = reinterpret_cast<即将搜索函数>(
                                                    const_cast<void *>(callback)),
                                          用户数据 = userData](std::int32_t 指纹,
                                                               std::string_view 搜索词) {
                        const std::string 词(搜索词);
                        return 函数(const_cast<void *>(用户数据), result->引擎, result, 指纹,
                                    词.c_str());
                    };
                }
                return;
            case XJS_RESULT_EVENT_PROCESS:
                快照.搜索过程回调 = nullptr;
                if (callback != nullptr) {
                    快照.搜索过程回调 =
                        [result, 函数 = reinterpret_cast<搜索过程函数>(const_cast<void *>(callback)),
                         用户数据 = userData](std::int32_t, std::string_view 搜索词, std::size_t,
                                              std::int32_t) {
                            const std::string 词(搜索词);
                            return 函数(const_cast<void *>(用户数据), result->引擎, result,
                                        词.c_str());
                        };
                }
                return;
            case XJS_RESULT_EVENT_COMPLETE:
                快照.完成回调 = nullptr;
                if (callback != nullptr) {
                    快照.完成回调 = [result, 函数 = reinterpret_cast<搜索完成函数>(
                                                  const_cast<void *>(callback)),
                                        用户数据 = userData](std::int32_t 指纹,
                                                             std::string_view 搜索词, bool 被丢弃) {
                        const std::string 词(搜索词);
                        函数(const_cast<void *>(用户数据), result->引擎, result, 指纹, 词.c_str(),
                             被丢弃 ? TRUE : FALSE);
                    };
                }
                return;
            case XJS_RESULT_EVENT_FAILED:
                快照.失败回调 = nullptr;
                if (callback != nullptr) {
                    快照.失败回调 = [result, 函数 = reinterpret_cast<搜索失败函数>(
                                                 const_cast<void *>(callback)),
                                       用户数据 = userData](std::int32_t 指纹,
                                                            std::string_view 错误JSON) {
                        const std::string JSON(错误JSON);
                        函数(const_cast<void *>(用户数据), result->引擎, result, 指纹, JSON.c_str());
                    };
                }
                return;
            case XJS_RESULT_EVENT_PARTIAL:
                快照.增量回调 = nullptr;
                if (callback != nullptr) {
                    快照.增量回调 = [result, 函数 = reinterpret_cast<结果增量函数>(
                                                  const_cast<void *>(callback)),
                                        用户数据 = userData](std::int32_t 指纹, std::int32_t 新增,
                                                             std::int32_t 累计, std::int32_t 已扫描,
                                                             std::int32_t 候选) {
                        函数(const_cast<void *>(用户数据), result->引擎, result, 指纹, 新增, 累计,
                             已扫描, 候选);
                    };
                }
                return;
            case XJS_RESULT_EVENT_PROGRESS:
                快照.进度回调 = nullptr;
                if (callback != nullptr) {
                    快照.进度回调 = [result, 函数 = reinterpret_cast<结果进度函数>(
                                                  const_cast<void *>(callback)),
                                        用户数据 = userData](std::int32_t 指纹, std::int32_t 已扫描,
                                                             std::int32_t 候选, std::int32_t 标记) {
                        函数(const_cast<void *>(用户数据), result->引擎, result, 指纹, 已扫描, 候选,
                             标记);
                    };
                }
                return;
            case XJS_RESULT_EVENT_SNIPPET:
                快照.片段回调 = nullptr;
                if (callback != nullptr) {
                    快照.片段回调 = [result, 函数 = reinterpret_cast<内容片段函数>(
                                                  const_cast<void *>(callback)),
                                        用户数据 = userData](std::int32_t 指纹, std::int32_t ID,
                                                             const char *片段, std::size_t 片段长度,
                                                             std::size_t 关键词偏移,
                                                             std::size_t 关键词长度,
                                                             std::int32_t 行号) {
                        函数(const_cast<void *>(用户数据), result->引擎, result, 指纹, ID, 片段,
                             static_cast<int>(片段长度), static_cast<int>(关键词偏移),
                             static_cast<int>(关键词长度), 行号);
                    };
                }
                return;
            case XJS_RESULT_EVENT_CHANGE:
                快照.变化回调 = nullptr;
                if (callback != nullptr) {
                    快照.变化回调 = [result, 函数 = reinterpret_cast<结果变化函数>(
                                                  const_cast<void *>(callback)),
                                        用户数据 = userData](bool 是否重置表项) {
                        return 函数(const_cast<void *>(用户数据), result->引擎, result,
                                    是否重置表项 ? TRUE : FALSE);
                    };
                }
                return;
            case XJS_RESULT_EVENT_BEFORE_READ_CONTENT:
                快照.即将读取文件内容回调 = nullptr;
                if (callback != nullptr) {
                    快照.即将读取文件内容回调 =
                        [result, 函数 = reinterpret_cast<即将读取文件内容函数>(
                                     const_cast<void *>(callback)),
                         用户数据 = userData](std::int32_t 指纹, std::int32_t ID,
                                             std::string_view 文件路径, std::int64_t 文件大小) {
                            const std::string 路径文本(文件路径);
                            return 函数(const_cast<void *>(用户数据), result->引擎, result, 指纹,
                                        ID, 路径文本.c_str(), static_cast<long long>(文件大小));
                        };
                }
                return;
            case XJS_RESULT_EVENT_AFTER_READ_CONTENT:
                快照.读取文件内容后回调 = nullptr;
                if (callback != nullptr) {
                    快照.读取文件内容后回调 =
                        [result, 函数 = reinterpret_cast<读取文件内容后函数>(
                                     const_cast<void *>(callback)),
                         用户数据 = userData](std::int32_t 指纹, std::int32_t ID,
                                             std::string_view 文件路径, int 状态,
                                             std::int64_t 正文字节数, std::int64_t 耗时毫秒) {
                            const std::string 路径文本(文件路径);
                            函数(const_cast<void *>(用户数据), result->引擎, result, 指纹, ID,
                                路径文本.c_str(), 状态, static_cast<long long>(正文字节数),
                                static_cast<long long>(耗时毫秒));
                        };
                }
                return;
            // 等待/图标绘制/询问继续 属于搜索调度与图标线程；只登记裸函数指针，
            // 不建 std::function 槽（对应线程从快照里直读裸槽）。
            case XJS_RESULT_EVENT_WAIT:
            case XJS_RESULT_EVENT_DRAW_ICON:
            case XJS_RESULT_EVENT_ICON_ASK:
                return;
            default:
                return;
        }
    });
    return TRUE;
}

