// 接口/实现_引擎.cpp
// 旧文件: API（xjs_* 导出实现层）+ src/文件搜索（引擎主类）
// 阶段0 已实现：生命周期、默认引擎槽、用户值、TLS 错误码回显、读写锁、回调登记、状态查询。
// 其余引擎侧语义（重建线程/搜索调度/ExecuteLua）随阶段3~5 落地。
#include "../xunjieso.h"
#include <stdlib.h>
#include <string>
#include <thread>
#include <vector>

#include "../引擎/引擎对象.h"
#include "../入口/入口_main.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "../平台/内存.h"
#include "实现_数据库_内部.h"

namespace {
using 迅捷搜::工具::置错误码;
using 迅捷搜::工具::取错误码;
using 迅捷搜::工具::取错误文本;

// ARCH-001：引擎层只持有函数指针，导出实现在本层。这里把“指定盘根路径”转成
// xjs_db_ScanPath 需要的 JSON 数组，保持原先 "C:\\" 的根文本不变。
// D-474：USN 读数线程（内部线程）经此重扫，必须走不做线程门禁的内部入口，不能调公开 xjs_db_ScanPath。
bool 指定盘重扫桥(void* 上下文, const char* 根路径, bool 异步) {
    if (上下文 == nullptr || 根路径 == nullptr || *根路径 == '\0') return false;
    std::string 参数JSON;
    参数JSON.reserve(16);
    参数JSON += "[\"";
    for (const char* 字符 = 根路径; *字符 != '\0'; ++字符) {
        if (*字符 == '\\' || *字符 == '"') 参数JSON += '\\';
        参数JSON += *字符;
    }
    参数JSON += "\"]";
    return 迅捷搜::接口::数据库内部::扫描路径_入口(static_cast<xjs_engine*>(上下文), 参数JSON.c_str(),
                                                  异步 ? TRUE : FALSE);
}

// D-475：宿主手工锁层数按线程记录。引擎已持锁的宿主回调里（TraverseChildrenIds 读锁、
// 宿主线程上的删除路径结果变化写锁等）再调 xjs_Lock/xjs_Unlock 会升级滞留 / 提前释放外层锁；
// 只有本线程通过 xjs_Lock 自己加的层才允许继续加/解，形成与回调锁的隔离。
struct 手工锁记录 {
    const xjs_engine* 引擎 = nullptr;
    int 读层数 = 0;
    int 写层数 = 0;
};

thread_local std::vector<手工锁记录> 手工锁表;

手工锁记录* 找手工锁记录(const xjs_engine* 引擎, bool 创建) {
    for (auto& 项 : 手工锁表) {
        if (项.引擎 == 引擎) {
            return &项;
        }
    }
    if (!创建) {
        return nullptr;
    }
    手工锁表.push_back(手工锁记录{引擎, 0, 0});
    return &手工锁表.back();
}

bool 线程持手工锁(const xjs_engine* 引擎) {
    const auto* 项 = 找手工锁记录(引擎, false);
    return 项 != nullptr && (项->读层数 > 0 || 项->写层数 > 0);
}

void 记手工加锁(const xjs_engine* 引擎, bool 读锁) {
    auto* 项 = 找手工锁记录(引擎, true);
    if (项 == nullptr) {
        return;
    }
    if (读锁) {
        ++项->读层数;
    } else {
        ++项->写层数;
    }
}

void 记手工解锁(const xjs_engine* 引擎, bool 读锁) {
    auto* 项 = 找手工锁记录(引擎, false);
    if (项 == nullptr) {
        return;
    }
    if (读锁) {
        if (项->读层数 > 0) {
            --项->读层数;
        }
    } else if (项->写层数 > 0) {
        --项->写层数;
    }
    if (项->读层数 == 0 && 项->写层数 == 0) {
        for (auto 迭代 = 手工锁表.begin(); 迭代 != 手工锁表.end(); ++迭代) {
            if (迭代->引擎 == 引擎) {
                手工锁表.erase(迭代);
                break;
            }
        }
    }
}

}  // namespace

XJS_API xjs_engine* XJS_CALL xjs_Create(void) {
    xjs_engine* 引擎 = 迅捷搜::引擎::创建引擎();
    // 原版 文件搜索:95 m_文件锁.绑定UI线程(G_主线程ID)：宿主主线程（创建引擎的
    // 线程）在引擎锁上优先排队，GUI 搜索/绘制不被同步写锁长时间压住。
    if (引擎 != nullptr) {
        引擎->锁.绑定优先线程(std::this_thread::get_id());
        // ARCH-001：引擎层不直接引 xjs_db_ScanPath，由接口层在创建时注入。
        引擎->指定盘重扫 = &指定盘重扫桥;
        引擎->指定盘重扫上下文 = 引擎;
    }
    // 内存分配失败没有对应错误码；阶段8 按 API 实际口径对齐
    return 引擎;
}

XJS_API void XJS_CALL xjs_Destroy(xjs_engine* engine) {
    迅捷搜::引擎::销毁引擎(engine);
    迅捷搜::平台::内存::归还空闲内存();
}

XJS_API void XJS_CALL xjs_SetDefaultEngine(xjs_engine* engine) {
    迅捷搜::引擎::设置默认引擎(engine);
}

XJS_API xjs_engine* XJS_CALL xjs_GetDefaultEngine(void) {
    return 迅捷搜::引擎::取默认引擎();
}

XJS_API const char* XJS_CALL xjs_GetVersion(void) {
    return 迅捷搜::入口::取版本文本();
}

XJS_API int XJS_CALL xjs_GetLastError(xjs_engine* engine) {
    (void)engine;  // ABI：错误码线程独立，与引擎句柄无关
    return 取错误码();
}

XJS_API const char* XJS_CALL xjs_GetLastErrorMsg(xjs_engine* engine) {
    const int 码 = 取错误码();
    // P1-5：码 20 先取引擎侧 SQL 错误详情，非空即返回，否则回退通用文案。
    if (码 == XJS_ERROR_SQL_COMPILE) {
        static thread_local std::string 详情;
        详情 = 迅捷搜::引擎::取最近SQL错误(engine);
        if (!详情.empty()) {
            return 详情.c_str();
        }
    }
    return 取错误文本(码);
}

XJS_API void XJS_CALL xjs_ClearLastError(xjs_engine* engine) {
    (void)engine;  // 错误码按线程存储，与引擎句柄无关；保留参数只为 ABI 一致
    置错误码(0);
}

XJS_API BOOL XJS_CALL xjs_SetCallback(xjs_engine* engine, int eventType, const void* callback, void* userData) {
    if (engine == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    // D-474：引擎内部线程内禁止改回调登记（会在 加写锁(0) 上自锁死；头文件早有"搜索线程内返回 FALSE"契约）。
    // D-475：宿主回调持引擎锁期间同样拒绝（读锁回调内 加写锁(0) 自锁；外层写锁回调内改回调破坏事件派发）。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (!迅捷搜::引擎::是合法引擎事件(eventType)) {
        置错误码(XJS_ERROR_UNKNOWN_CALLBACK);
        return FALSE;
    }
    // P2-22 / xunjieso.h:611：遍历/加载中拒绝改回调；正常路径在引擎写锁内写槽，
    // 避免与同步线程/搜索线程读回调表竞态。
    if (engine->正在遍历) {
        置错误码(XJS_ERROR_SCANNING);
        return FALSE;
    }
    if (engine->加载中) {
        置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    const bool 已持写锁 = engine->锁.当前线程持写锁();
    if (!已持写锁 && !engine->锁.加写锁(0)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    engine->回调函数[eventType] = callback;
    engine->回调用户数据[eventType] = userData;
    if (!已持写锁) engine->锁.解写锁();
    return TRUE;
}

XJS_API void* XJS_CALL xjs_GetUserValue(xjs_engine* engine) {
    return engine == nullptr ? nullptr : engine->用户值;
}

XJS_API void XJS_CALL xjs_SetUserValue(xjs_engine* engine, void* userData) {
    if (engine != nullptr) {
        engine->用户值 = userData;
    }
}

XJS_API BOOL XJS_CALL xjs_IsReadLock(xjs_engine* engine) {
    if (engine == nullptr) {
        return FALSE;
    }
    return engine->锁.当前线程持读锁() ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_IsWriteLock(xjs_engine* engine) {
    if (engine == nullptr) {
        return FALSE;
    }
    return engine->锁.当前线程持写锁() ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_Lock(xjs_engine* engine, BOOL isReadOnly) {
    if (engine == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    // D-474：任何引擎内部线程（搜索本体/并行工作线程/加载/扫描/同步/图标...）都不允许手动加锁，
    // 显式拒绝并置专码——旧实现漏了并行工作线程，它会进 加写锁(0) 永久死锁。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // F-12① / API:591-638 数据库_遍历或加载中：遍历=60、加载中=35（重构旧做法恒 60）。
    // 遍历/加载期间写锁被重建线程全程持有：需要锁的接口立即失败，不得阻塞（提示词第十一节）。
    if (engine->正在遍历 || engine->数据库状态 == XJS_DB_STATE_SCANNING) {
        置错误码(XJS_ERROR_SCANNING);
        return FALSE;
    }
    if (engine->数据库状态 == XJS_DB_STATE_LOADING) {
        置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    // D-475：宿主回调已持引擎锁时，禁止在回调内再手工加锁
    // （读锁回调里 Lock(FALSE) 升级会把外层读锁替成写锁并滞留；写锁回调里加读层会在外层解写后泄漏）。
    const bool 当前已持锁 = engine->锁.当前线程持读锁() || engine->锁.当前线程持写锁();
    if (当前已持锁 && !线程持手工锁(engine)) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return FALSE;
    }
    // P2-21 / rg_HuChiSuoChaoShi=0：0 = 无限等待（旧源 xjs_Lock 不设超时），不是立即失败。
    bool 成功 = false;
    if (isReadOnly) {
        成功 = engine->锁.加读锁(0);
    } else if (engine->锁.当前线程持读锁()) {
        // ABI 有意偏离（头文件文档化）：重构支持读锁升级写锁；原版此处拒绝（参数无效 30）。
        成功 = engine->锁.升级为写锁(0);
    } else {
        成功 = engine->锁.加写锁(0);
    }
    if (!成功) {
        置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    记手工加锁(engine, isReadOnly != FALSE);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_Unlock(xjs_engine* engine, BOOL isReadOnly) {
    if (engine == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    // D-474：引擎内部线程不得动宿主持有的锁（搜索回调里 解读锁() 会提前释放引擎读锁）。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // D-475：宿主回调持引擎锁期间禁止直接解锁（会提前释放回调外层的读/写锁，导致后续崩溃/死锁）；
    // 只有本线程通过 xjs_Lock 配对加的层才放行。
    const bool 当前已持锁 = engine->锁.当前线程持读锁() || engine->锁.当前线程持写锁();
    if (当前已持锁 && !线程持手工锁(engine)) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return FALSE;
    }
    if (isReadOnly) {
        // P2-21 / vpkg_API.cpp:1417-1493：解锁类型必须与加锁配对，未持锁解则 30 + FALSE。
        if (!engine->锁.当前线程持读锁() && !engine->锁.当前线程持写锁()) {
            置错误码(XJS_ERROR_INVALID_ARG);
            return FALSE;
        }
        engine->锁.解读锁();
    } else {
        if (!engine->锁.当前线程持写锁()) {
            置错误码(XJS_ERROR_INVALID_ARG);
            return FALSE;
        }
        engine->锁.解写锁();
    }
    记手工解锁(engine, isReadOnly != FALSE);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_ResultIsExist(xjs_engine* engine, xjs_result* result) {
    // 旧源 API:770-802：引擎空/遍历加载中直接假；否则读锁内查结果登记表。
    if (engine == nullptr || result == nullptr) {
        return FALSE;
    }
    if (engine->正在遍历) {
        return FALSE;
    }
    const bool 需读锁 = !engine->锁.当前线程持读锁() && !engine->锁.当前线程持写锁();
    if (需读锁 && !engine->锁.加读锁(0)) {
        return FALSE;
    }
    const bool 存在 = 迅捷搜::引擎::结果已登记(engine, result);
    if (需读锁) {
        engine->锁.解读锁();
    }
    return 存在 ? TRUE : FALSE;
}

XJS_API xjs_result* XJS_CALL xjs_GetCurrentSearchObject(xjs_engine* engine) {
    // 旧源 API:757-768：无锁直读原子槽；返回的裸指针只可作身份比较。
    return 迅捷搜::引擎::取正在搜索结果(engine);
}

XJS_API BOOL XJS_CALL xjs_IsSearching(xjs_engine* engine) {
    if (engine == nullptr) {
        return FALSE;
    }
    return engine->正在搜索 ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_GetCurrentThreadType(xjs_engine* engine) {
    // 引擎内部线程入口/搜索并行任务体已用 TLS 标记为实际物理线程类型; 未标记的宿主线程按调用线程区分 MAIN/EXTERNAL.
    const int 类型 = 迅捷搜::工具::线程类型::取当前线程类型();
    if (类型 != XJS_THREAD_EXTERNAL) {
        return 类型;
    }
    if (engine != nullptr && engine->创建线程ID == std::this_thread::get_id()) {
        return XJS_THREAD_MAIN;
    }
    return XJS_THREAD_EXTERNAL;
}
