// 接口/实现_结果_生命周期与Lua.cpp
// 结果句柄生命周期（创建/销毁/有效/所属引擎）与结果级 Lua 注册、统计列展示出口。
#include "../xunjieso.h"

#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../公共/JSON读取.h"
#include "../查询/多重搜索解析.h"
#include "../查询/搜索函数.h"
#include "../存储/默认查询顺序.h"
#include "../匹配/通配内核.h"
#include "../匹配/条件匹配器.h"
#include "../匹配/正则引擎.h"
#include "../SQL/高亮.h"
#include "../索引/文件路径索引.h"
#include "../引擎/引擎对象.h"
#include "../平台/平台.h"
#include "../平台/线程池.h"
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "../结果/排序类型.h"
#include "../结果/结果对象.h"
#include "接口公共.h"
#include "../查询/文本高亮.h"
#include "结果_内部.h"
#include "线程门禁.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;
using 迅捷搜::接口::结果可用;

}  // namespace

XJS_API xjs_result* XJS_CALL xjs_result_Create(xjs_engine* engine) {
    if (engine == nullptr) {
        return nullptr;  // 旧源：引擎为空直接返回 0
    }
    // P1-12 xunjieso.h:1182：正在遍历→60；加载中→35，都不阻塞调用线程。
    // 不再"加读锁后立刻解读锁"：那对锁之间什么都没做，纯形式化探测（每次创建结果
    // 白付一次 mutex + 条件变量检查）；加载中这一项已经表达了"引擎正忙"。
    if (engine->正在遍历) {
        置错误码(XJS_ERROR_SCANNING);
        return nullptr;
    }
    if (engine->加载中.load(std::memory_order_acquire)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return nullptr;
    }
    auto* 句柄 = new (std::nothrow) xjs_result{};
    if (句柄 == nullptr) {
        return nullptr;
    }
    句柄->引擎 = engine;
    句柄->对象.筛选配置 = &engine->筛选配置;
    // 直读默认视图回调（旧源 rg_JieGuoZhiDouMoRen：空词+默认序+全类型 → 零拷贝直读库默认
    // 查询序）。各回调持引擎读锁（可重入安全；读锁与提交默认序的写锁互斥，指针不悬垂）。
    句柄->对象.直读默认数量 = [engine]() -> std::size_t {
        engine->锁.加读锁(0);
        // 直读分段而不是扁平视图：视图只是"按行号 O(1)"的加速副本，
        // 空闲会被释放（-22MB 常驻），分段才是事实源。
        const std::size_t 数量 = engine->默认查询序->条目总数();
        engine->锁.解读锁();
        return 数量;
    };
    // F-4：数据库有效性钩子（重置搜索ID 按旧源 :1404-1414 过滤：位图按槽数建、
    // 数据库_ID是否有效 为假直接丢弃）——回调持引擎读锁（与其他直读回调同口径）。
    句柄->对象.数据库槽数 = [engine]() -> std::size_t {
        engine->锁.加读锁(0);
        const std::size_t 槽数 = engine->数据库 != nullptr ? engine->数据库->槽数() : 0;
        engine->锁.解读锁();
        return 槽数;
    };
    句柄->对象.数据库行有效 = [engine](std::int32_t ID) -> bool {
        engine->锁.加读锁(0);
        const bool 有效 = engine->数据库 != nullptr && ID >= 0 &&
                          engine->数据库->取有效行地址(ID) != nullptr;
        engine->锁.解读锁();
        return 有效;
    };
    // 诊断计数：默认序数组里的悬空行（ID 无效 / 库行已释放）。应恒为 0；
    // 非 0 = 默认序与库行状态不一致，要排查而不是在直读回调里悄悄跳行掩盖。
    static std::atomic<std::uint64_t> 默认序悬空行数{0};
    句柄->对象.直读默认取ID = [engine](std::size_t 下标) -> std::int32_t {
        engine->锁.加读锁(0);
        std::int32_t ID = engine->默认查询序->按行号取(下标);
        if (下标 < engine->默认查询序->条目总数()) {
            // 不做"悬空行向后取下一个有效行"：那会让第 i 行返回第 i+1 行的 ID，
            // 宿主虚拟列表的行号与实际内容错位（而 直读默认数量 返回总条数，
            // 含悬空行 —— 末尾几行会拿到 -1）。悬空行原样返回、行号严格对齐，
            // 宿主按无效 ID 处理；不一致本身由 默认序悬空行数 暴露。
            if (ID < 0 || engine->数据库->取有效行地址(ID) == nullptr) {
                默认序悬空行数.fetch_add(1, std::memory_order_relaxed);
            }
        }
        engine->锁.解读锁();
        return ID;
    };
    句柄->对象.直读默认ID索引 = [engine](std::int32_t ID) -> std::int32_t {
        engine->锁.加读锁(0);
        // D-447：排序键二分 + 等键邻域比对（O(log N)）。原实现每次调用线性扫 500 万元素
        // （实测 400µs/次，每条同步事件问两次 → C 盘稳态空闲 1.4% 单核），是空闲 CPU 大头。
        const std::size_t 下标 = engine->默认查询序->查找下标(ID);
        engine->锁.解读锁();
        return 下标 == static_cast<std::size_t>(-1) ? -1 : static_cast<std::int32_t>(下标);
    };
    句柄->对象.直读默认复制ID = [engine](std::int32_t *缓冲, std::size_t 容量) -> std::size_t {
        engine->锁.加读锁(0);
        const std::size_t 数量 = engine->默认查询序->复制范围(0, 缓冲, 容量);
        engine->锁.解读锁();
        return 数量;
    };
    // D-232：范围批量复制——单次读锁内取一段；悬空行向后防御与 直读默认取ID 同口径
    句柄->对象.直读默认复制范围ID = [engine](std::size_t 起始, std::int32_t *缓冲,
                                             std::size_t 容量) -> std::size_t {
        engine->锁.加读锁(0);
        const std::size_t 写 = engine->默认查询序->复制范围(起始, 缓冲, 容量);
        // 诊断计数（与 直读默认取ID 同口径）：范围拷贝本身在存储层做，不查库，
        // 这里补一遍有效性统计。一屏几十行，纳秒级。
        for (std::size_t i = 0; i < 写; ++i) {
            const std::int32_t ID = 缓冲[i];
            if (ID < 0 || engine->数据库->取有效行地址(ID) == nullptr) {
                默认序悬空行数.fetch_add(1, std::memory_order_relaxed);
            }
        }
        engine->锁.解读锁();
        return 写;
    };
    // 旧源 API:4435-4444 → 引擎.搜索结果_创建()：创建即登记，ResultIsExist/IsEffective 靠它判定
    迅捷搜::引擎::登记结果(engine, 句柄);
    // 旧源 文件搜索:850-883：登记后同步触发 XJS_EVENT_RESULT_CREATE
    迅捷搜::引擎::触发结果已创建(engine, 句柄);
    return 句柄;
}

XJS_API BOOL XJS_CALL xjs_result_Destroy(xjs_result* result) {
    if (result == nullptr) {
        return FALSE;
    }
    // D-474：搜索线程（本体 + 并行工作线程）内销毁会 join 自己/互等锁死，直接拒绝；
    // 其余引擎内部线程的 CHANGE 回调仍按 D-217/D-223 允许 Create/Destroy/Query 重入。
    if (迅捷搜::接口::线程门禁::拒搜索线程()) {
        return FALSE;
    }
    // D-474：结果删除线程自身回调内再销毁结果会重复入待删除队列（double-free），直接拒绝。
    if (迅捷搜::工具::线程类型::取当前线程类型() == XJS_THREAD_RESULT_DELETE) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return FALSE;
    }
    // 旧源 API:4497-4506 → 引擎.搜索结果_删除()：先摘登记/清正在搜索槽，再失效并释放。
    if (result->引擎 != nullptr) {
        auto* engine = result->引擎;
        // 旧源头注释：遍历枚举中拒绝销毁（错误码=XJS_ERROR_SCANNING），避免遍历线程仍持有结果。
        if (engine->正在遍历.load(std::memory_order_relaxed) ||
            engine->数据库状态 == XJS_DB_STATE_SCANNING) {
            置错误码(XJS_ERROR_SCANNING);
            return FALSE;
        }
        // D-475：宿主回调持引擎写锁期间销毁任意结果都会经 停止结果搜索 取 搜索线程锁；
        // 另一线程若正持该锁 join 等读锁的搜索线程，会与外层写锁成环互等，故写锁上下文
        // 一律拒绝并置 73。只读锁回调内销毁正在搜索的结果会 join 搜索线程（它可能正等
        // 这把锁），同样拒绝；未在搜索中的普通结果在只读锁回调内仍按 D-217/D-223 放行。
        if (迅捷搜::接口::线程门禁::持引擎锁(engine) &&
            (engine->锁.当前线程持写锁() ||
             result->对象.是否正在搜索.load(std::memory_order_relaxed))) {
            置错误码(XJS_ERROR_THREAD_FORBIDDEN);
            return FALSE;
        }
        // 8-A：搜索线程可能仍在用 result 指针；删除前仅针对本结果停止并 join。
        if (!迅捷搜::引擎::停止结果搜索(engine, result)) {
            return FALSE;  // 搜索线程回调内销毁自身：拒绝，避免 use-after-free
        }
        // 图标线程同样可能在回调里持有 result；回调内销毁自身直接拒绝。
        if (result->图标任务.线程.joinable() &&
            result->图标任务.线程.get_id() == std::this_thread::get_id()) {
            置错误码(XJS_ERROR_THREAD_FORBIDDEN);  // D-474：显式给出拒绝错误码，不再静默 FALSE
            return FALSE;  // 图标回调内销毁自身：不能 join 自己
        }
        // 先置停止并清队列，真正 join 交给引擎删除线程。
        {
            std::lock_guard<std::mutex> 锁(result->图标任务.队列锁);
            result->图标任务.线程停止.store(true, std::memory_order_relaxed);
            if (!result->图标任务.队列.empty()) {
                engine->图标待处理数.fetch_sub(
                    static_cast<int>(result->图标任务.队列.size()), std::memory_order_relaxed);
            }
            result->图标任务.队列.clear();
        }
        // 结果即将销毁：把这份图标的记账从引擎总量里扣掉（真正 free 由删除线程 delete）。
        {
            std::lock_guard<std::mutex> 锁(result->图标任务.结果锁);
            // 同锁内置无效：图标线程入账前会在本锁内复查有效（见图标线程），二者由此锁同步——
            // 要么图标先入账（下方汇总扣减含它），要么先置无效（图标复查后跳过入账），不漏扣。
            result->对象.是否有效.store(false, std::memory_order_relaxed);
            std::size_t 图标字节 = 0;
            for (const auto& 项 : result->图标任务.结果缓存) {
                图标字节 += 项.second.size();
            }
            if (图标字节 != 0) {
                engine->图标缓存字节.fetch_sub(图标字节, std::memory_order_relaxed);
            }
            result->图标任务.结果缓存.clear();
            result->图标任务.已就绪未消费.clear();
        }
        迅捷搜::引擎::注销结果(engine, result);
        result->对象.是否有效.store(false, std::memory_order_relaxed);
        // ABI 头承诺：Destroy 一律由引擎内部异步删除线程执行 delete。
        {
            std::lock_guard<std::mutex> 锁(engine->结果删除锁);
            engine->待删除结果.push_back(result);
        }
        engine->结果删除条件.notify_one();
        return TRUE;
    }
    result->对象.是否有效.store(false, std::memory_order_relaxed);
    delete result;
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_result_IsEffective(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    // 旧源 API:4446-4480：有效性 = 引擎登记表中仍存在（不只看对象自身标志）
    return xjs_ResultIsExist(result->引擎, result) ? TRUE : FALSE;
}

XJS_API xjs_engine* XJS_CALL xjs_result_GetXjsEngine(xjs_result* result) {
    return result == nullptr ? nullptr : result->引擎;
}

XJS_API BOOL XJS_CALL xjs_result_LuaRegisterFunction(xjs_result* result, const char* class_name,
                                                     const char* method_name, xjs_lua_CFunction func) {
    if (!结果可用(result)) {
        return FALSE;  // 无引擎句柄可写错误码，旧源同款
    }
    if (class_name == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (method_name == nullptr || func == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    const bool 成功 = result->对象.Lua_注册用户函数(
        class_name, method_name,
        reinterpret_cast<迅捷搜::Lua脚本::用户函数地址>(func));
    if (!成功) {
        置错误码(XJS_ERROR_INVALID_ARG);
    }
    return 成功 ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_LuaUnregisterFunction(xjs_result* result, const char* class_name,
                                                       const char* method_name) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (class_name == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    const bool 成功 = result->对象.Lua_注销用户函数(class_name, method_name);
    // P2-27 / API:4288-4326：“从不清零”原则——成功不写错误码，保留调用前值。
    if (!成功) {
        置错误码(XJS_ERROR_INVALID_ARG);
    }
    return 成功 ? TRUE : FALSE;
}

XJS_API const char* XJS_CALL xjs_result_GetLuaKeyArray(xjs_result* result) {
    if (!结果可用(result)) {
        return "[]";
    }
    std::string JSON = "[";
    bool 首列 = true;
    result->对象.Lua_只读统计列([&](const 迅捷搜::结果::Lua统计列集合& 列集合) {
        for (std::size_t i = 0; i < 列集合.取列数(); ++i) {
            if (!首列) {
                JSON += ",";
            }
            首列 = false;
            const std::string_view 主键 = 列集合.取列名(static_cast<int>(i));
            JSON += "{\"主键\":\"";
            JSON += JSON转义(主键);
            JSON += "\",\"类型\":\"";
            JSON += 列集合.取列类型(static_cast<int>(i)) == 迅捷搜::结果::Lua统计列集合::列_文本
                         ? "文本"
                         : "数值";
            JSON += "\"}";
        }
    });
    JSON += "]";
    return 置文本(JSON);
}

XJS_API const char* XJS_CALL xjs_result_GetLuaStats(xjs_result* result, int fileId) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    std::string 结果文本;
    result->对象.Lua_只读统计列([&](const 迅捷搜::结果::Lua统计列集合& 列集合) {
        for (std::size_t i = 0; i < 列集合.取列数(); ++i) {
            std::int64_t 值 = 0;
            if (!列集合.取统计值(static_cast<int>(i), static_cast<std::int64_t>(fileId), 值)) {
                continue;  // 没写过的列不编 0 显示
            }
            if (!结果文本.empty()) {
                结果文本 += " ";
            }
            结果文本 += 列集合.取列名(static_cast<int>(i));
            结果文本 += ":";
            if (列集合.取列类型(static_cast<int>(i)) == 迅捷搜::结果::Lua统计列集合::列_文本) {
                std::string 文本值;
                列集合.取文本(值, 文本值);
                结果文本 += 文本值;
            } else {
                结果文本 += std::to_string(值);
            }
        }
    });
    return 置文本(结果文本);
}

XJS_API int64_t XJS_CALL xjs_result_GetLuaNumber(xjs_result* result, const char* key, int fileId) {
    if (!结果可用(result) || key == nullptr) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.Lua_只读统计列([&](const 迅捷搜::结果::Lua统计列集合& 列集合) {
        const int 列索引 = 列集合.取主键索引(key);
        if (列索引 == -1 || 列集合.取列类型(列索引) != 迅捷搜::结果::Lua统计列集合::列_数值) {
            return;  // 类型不匹配一律回默认值
        }
        列集合.取统计值(列索引, static_cast<std::int64_t>(fileId), 值);
    });
    return 值;
}

XJS_API const char* XJS_CALL xjs_result_GetLuaText(xjs_result* result, const char* key, int fileId) {
    if (!结果可用(result) || key == nullptr) {
        return 迅捷搜::公共::空文本;
    }
    std::string 文本值;
    result->对象.Lua_只读统计列([&](const 迅捷搜::结果::Lua统计列集合& 列集合) {
        const int 列索引 = 列集合.取主键索引(key);
        if (列索引 == -1 || 列集合.取列类型(列索引) != 迅捷搜::结果::Lua统计列集合::列_文本) {
            return;
        }
        std::int64_t 号 = 0;
        if (列集合.取统计值(列索引, static_cast<std::int64_t>(fileId), 号)) {
            列集合.取文本(号, 文本值);
        }
    });
    return 置文本(文本值);
}

XJS_API BOOL XJS_CALL xjs_result_IsLuaValueWritten(xjs_result* result, const char* key, int fileId) {
    if (!结果可用(result) || key == nullptr) {
        return FALSE;
    }
    bool 写过 = false;
    result->对象.Lua_只读统计列([&](const 迅捷搜::结果::Lua统计列集合& 列集合) {
        const int 列索引 = 列集合.取主键索引(key);
        if (列索引 == -1) {
            return;
        }
        std::int64_t 值 = 0;
        写过 = 列集合.取统计值(列索引, static_cast<std::int64_t>(fileId), 值);
    });
    return 写过 ? TRUE : FALSE;
}
