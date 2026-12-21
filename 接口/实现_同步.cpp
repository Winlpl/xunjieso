// 接口/实现_同步.cpp
// 旧源：API 同步 API 段（AddPath/RemovePath/Start/Pause/AllStop/GetPendingCount/
//       IsRunning/GetMonitoredDrives/性能统计 12 个导出）。
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"
#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../工具/线程错误码.h"
#include "../工具/线程缓冲.h"
#include "接口公共.h"
#include "线程门禁.h"
#include "../平台/平台.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace {

using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;
using 迅捷搜::接口::线程门禁::拒持引擎锁;
using 迅捷搜::接口::线程门禁::拒内部线程;

bool 规范盘符(char 盘符, std::string& 输出) {
    return 迅捷搜::平台::规范盘符键(盘符, 输出);
}

// 完整路径版：POSIX 保留绝对目录（去掉尾部多余 '/'）；Windows 卷根规范成 "C:"，
// 文件夹根保留完整绝对路径（D-413 目录级 API 监听），两者共用 同步监控盘 键。
bool 规范监控路径(const char* 路径, std::string& 输出) {
    return 迅捷搜::平台::规范监控路径(路径, 输出);
}

bool 路径需要补齐(const std::string& 键) {
    return 迅捷搜::平台::路径需要补齐(键);
}

bool 添加监控键(xjs_engine* engine, const std::string& 键) {
    bool 模式冲突 = false;
    std::string 冲突键;
    {
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        if (迅捷搜::引擎::同步监听键_冲突已持锁(engine->同步监控盘, 键, 冲突键)) {
            模式冲突 = true;
        } else {
            engine->同步监控盘.insert(键);
        }
    }
    if (模式冲突) {
        迅捷搜::引擎::同步监听冲突_报告(engine, 冲突键, 键);
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_CONFLICT);
        return false;
    }
    if (!迅捷搜::引擎::添加指定盘监听(engine, 键)) {
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        engine->同步监控盘.erase(键);
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return false;
    }
    if (!迅捷搜::引擎::盘符记录_确保(engine, 键)) {
        (void)迅捷搜::引擎::删除指定盘监听(engine, 键);
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        engine->同步监控盘.erase(键);
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return false;
    }
    if (engine->同步运行.load(std::memory_order_acquire)) {
        迅捷搜::引擎::启动同步线程(engine);
    }
    return true;
}

bool 移除监控键(xjs_engine* engine, const std::string& 键) {
    // 关闭自动同步的盘没有活动监听，但仍有盘符记录；RemovePathEx 是“移除该路径/盘”，
    // 不能因为监听本来没开就拒绝删除记录，否则设置页的“移除索引”对已关闭盘无效。
    bool 原本有监听 = false;
    {
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        原本有监听 = engine->同步监控盘.find(键) != engine->同步监控盘.end();
    }
    const bool 监听已删 = 迅捷搜::引擎::删除指定盘监听(engine, 键);
    if (原本有监听 && !监听已删) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return false;   /* 停监听失败时不要删记录，避免线程还在跑却假装已移除 */
    }
    const bool 记录已删 = 迅捷搜::引擎::盘符记录_删除(engine, 键);
    if (!监听已删 && !记录已删) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return false;
    }
    {
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        engine->同步监控盘.erase(键);
    }
    engine->同步事件队列.删除指定盘(键);
    return true;
}

}  // namespace

// 旧源 API:3434-3449：添加指定盘监听；失败置 61 + 回滚登记集合返回 FALSE。
XJS_API BOOL XJS_CALL xjs_sync_AddPath(xjs_engine* engine, char driveLetter) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    std::string 盘符;
    if (!规范盘符(driveLetter, 盘符)) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    return 添加监控键(engine, 盘符) ? TRUE : FALSE;
}

// 旧源 API:3451-3467：删除监听（监视 + 盘符记录两步走）；失败置 61 返回 FALSE。
XJS_API BOOL XJS_CALL xjs_sync_RemovePath(xjs_engine* engine, char driveLetter) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    std::string 盘符;
    if (!规范盘符(driveLetter, 盘符)) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    return 移除监控键(engine, 盘符) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_sync_AddPathEx(xjs_engine* engine, const char* path) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    std::string 键;
    if (!规范监控路径(path, 键)) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    return 添加监控键(engine, 键) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_sync_RemovePathEx(xjs_engine* engine, const char* path) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    std::string 键;
    if (!规范监控路径(path, 键)) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    return 移除监控键(engine, 键) ? TRUE : FALSE;
}

// 旧源 API：启动监视；无防重入保护，重复调用幂等返回真。
XJS_API BOOL XJS_CALL xjs_sync_Start(xjs_engine* engine) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_THREAD_CREATE);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    engine->同步运行.store(true, std::memory_order_release);
    return 迅捷搜::引擎::启动同步线程(engine) ? TRUE : FALSE;
}

// 旧源 API：暂停只置状态，队列继续保留。
XJS_API void XJS_CALL xjs_sync_Pause(xjs_engine* engine, BOOL pause) {
    if (engine == nullptr) return;
    if (拒内部线程()) return;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程。
    if (拒持引擎锁(engine)) return;
    engine->同步暂停.store(pause != FALSE, std::memory_order_release);
}

// 旧源 API：全部停止并清空队列；waitQueueComplete 当前版本仍同步停止消费线程。
XJS_API void XJS_CALL xjs_sync_AllStop(xjs_engine* engine, BOOL waitQueueComplete) {
    (void)waitQueueComplete;
    if (engine == nullptr) return;
    if (拒内部线程()) return;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程。
    if (拒持引擎锁(engine)) return;
    engine->同步运行.store(false, std::memory_order_release);
    engine->同步暂停.store(false, std::memory_order_release);
    迅捷搜::引擎::停止同步线程(engine);
    {
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        engine->同步监控盘.clear();
        engine->同步卷根.clear();
    }
    engine->同步事件队列.清空();
}

// 旧源 API：同步队列积压数量（含去抖等待中的事件）。
XJS_API int XJS_CALL xjs_sync_GetPendingCount(xjs_engine* engine) {
    if (engine == nullptr) return 0;
    return static_cast<int>(engine->同步事件队列.数量());
}

// 旧源 API：已登记盘符（即使尚未 Start）也视为运行中。
XJS_API BOOL XJS_CALL xjs_sync_IsRunning(xjs_engine* engine) {
    if (engine == nullptr) return FALSE;
    std::lock_guard<std::mutex> 锁(engine->同步状态锁);
    return (!engine->同步监控盘.empty() ||
            engine->同步运行.load(std::memory_order_acquire)) ? TRUE : FALSE;
}

// P1-7：原版 API:3632-3651 — 数据源是库内盘符表（数据库.盘符_取盘符数组），
// 不是 AddPath 的登记集合；空引擎返回 JSON 空数组 "[]"（而非空串）。
XJS_API const char* XJS_CALL xjs_sync_GetMonitoredDrives(xjs_engine* engine) {
    std::vector<std::string> 盘符列表;
    if (engine != nullptr) {
        迅捷搜::引擎::取库内盘符(engine, 盘符列表);
    }
    std::string JSON = "[";
    for (std::size_t i = 0; i < 盘符列表.size(); ++i) {
        if (i != 0) JSON.push_back(',');
        JSON += "\"";
        JSON += JSON转义(盘符列表[i]);
        JSON += "\"";
    }
    JSON += "]";
    return 置文本(JSON);
}

XJS_API const char* XJS_CALL xjs_sync_GetActiveDrives(xjs_engine* engine) {
    std::vector<std::string> 列表;
    if (engine != nullptr) {
        std::lock_guard<std::mutex> 锁(engine->同步状态锁);
        列表.assign(engine->同步监控盘.begin(), engine->同步监控盘.end());
    }
    std::sort(列表.begin(), 列表.end());
    std::string JSON = "[";
    for (std::size_t i = 0; i < 列表.size(); ++i) {
        if (i != 0) JSON.push_back(',');
        JSON += "\"";
        JSON += JSON转义(列表[i]);
        JSON += "\"";
    }
    JSON += "]";
    return 置文本(JSON);
}

XJS_API BOOL XJS_CALL xjs_sync_GetDriveAutoSync(xjs_engine* engine, const char* path) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    std::string 键;
    if (!规范监控路径(path, 键)) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    bool 自动同步 = true;
    (void)迅捷搜::引擎::盘符自动同步_取(engine, 键, 自动同步);
    return 自动同步 ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_sync_SetDriveAutoSync(xjs_engine* engine, const char* path, BOOL enable) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    std::string 键;
    if (!规范监控路径(path, 键)) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    const bool 自动同步 = enable != FALSE;
    if (!迅捷搜::引擎::盘符自动同步_设置(engine, 键, 自动同步)) {
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    // 关闭后再打开：非 USN 盘没有 journal；固定盘的断点也可能因 journal 回绕失效，
    // 或本来就没建立断点。这些情况都标“待补齐”，由设置页“重扫”明确补洞，不静默续读。
    const int 断点 = 迅捷搜::引擎::盘符断点状态(engine, 键);
    if (路径需要补齐(键) || 断点 == 2 || 断点 == 3) {
        (void)迅捷搜::引擎::盘符待补齐_设置(engine, 键, true);
    }
    if (自动同步) {
        bool 已在监控 = false;
        {
            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
            已在监控 = engine->同步监控盘.find(键) != engine->同步监控盘.end();
        }
        if (!已在监控) {
            if (engine->同步运行.load(std::memory_order_acquire)) {
                // 断点已被 journal 回绕时先清零，避免 USN 读线程走“断点被覆盖”整库清空路径。
                if (!迅捷搜::引擎::盘符断点有效(engine, 键)) {
                    (void)迅捷搜::引擎::盘符断点清零(engine, 键);
                }
                if (!添加监控键(engine, 键)) {
                    const int 失败码 = 迅捷搜::工具::取错误码();
                    (void)迅捷搜::引擎::盘符自动同步_设置(engine, 键, false);
                    迅捷搜::工具::置错误码(失败码 == XJS_ERROR_SYNC_CONFLICT
                                                ? 失败码
                                                : XJS_ERROR_SYNC_ADD_FAILED);
                    return FALSE;
                }
            } else {
                bool 模式冲突 = false;
                std::string 冲突键;
                {
                    std::lock_guard<std::mutex> 锁(engine->同步状态锁);
                    if (迅捷搜::引擎::同步监听键_冲突已持锁(engine->同步监控盘, 键, 冲突键)) {
                        模式冲突 = true;
                    } else {
                        engine->同步监控盘.insert(键);
                    }
                }
                if (模式冲突) {
                    (void)迅捷搜::引擎::盘符自动同步_设置(engine, 键, false);
                    迅捷搜::引擎::同步监听冲突_报告(engine, 冲突键, 键);
                    迅捷搜::工具::置错误码(XJS_ERROR_SYNC_CONFLICT);
                    return FALSE;
                }
            }
        }
        // 同步线程此前被 AllStop/失败停掉时，用户重新打开某盘应把它拉起来；只在宿主
        // 允许自动同步时启动（标准权限/USN 不可用时宿主会置假，避免反复打不开卷）。
        if (!engine->同步运行.load(std::memory_order_acquire) &&
            engine->同步自动启动.load(std::memory_order_acquire)) {
            engine->同步暂停.store(false, std::memory_order_release);
            engine->同步运行.store(true, std::memory_order_release);
            if (!迅捷搜::引擎::启动同步线程(engine)) {
                engine->同步运行.store(false, std::memory_order_release);
                // 开关保留；状态 JSON 报“已开启未运行”，设置页提示重启/检查权限。
            }
        }
    } else {
        bool 已在监控 = false;
        {
            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
            已在监控 = engine->同步监控盘.find(键) != engine->同步监控盘.end();
        }
        if (已在监控) {
            // 只停监听、保留盘符记录与 USN 断点；不能用 删除指定盘监听（它会删记录）。
            迅捷搜::引擎::停止同步盘线程(engine, 键);
            {
                std::lock_guard<std::mutex> 锁(engine->同步状态锁);
                engine->同步监控盘.erase(键);
            }
            engine->同步事件队列.删除指定盘(键);
        }
        // 关闭期间没人读 USN：标「待补齐」，让状态与设置页明确显示"这盘有洞"。
        // 断点仍保留，重开时可以据此补录/提示重扫；不标就会静默跳过这段变更，
        // 用户看到的是"关一下开关，这期间新建的文件永远搜不到"。
        (void)迅捷搜::引擎::盘符待补齐_设置(engine, 键, true);
    }
    return TRUE;
}

XJS_API const char* XJS_CALL xjs_sync_GetDriveStatusJson(xjs_engine* engine) {
    std::vector<std::string> 盘符列表;
    if (engine != nullptr) {
        迅捷搜::引擎::取库内盘符(engine, 盘符列表);
    }

    const bool 当前管理员 = 迅捷搜::平台::进程是管理员();
    bool 索引管理员已知 = false;
    bool 索引管理员 = false;
    if (engine != nullptr) {
        const std::string 管理员标记 = xjs_db_GetMetaText(engine, "索引管理员");
        if (管理员标记 == "1" || 管理员标记 == "0") {
            索引管理员已知 = true;
            索引管理员 = (管理员标记 == "1");
        } else {
            const std::string 来源 = xjs_db_GetMetaText(engine, "索引来源");
            if (来源 == "MFT" || 来源 == "混合") {
                索引管理员已知 = true;
                索引管理员 = true;
            } else if (来源 == "路径") {
                索引管理员已知 = true;
                索引管理员 = false;
            }
        }
    }

    std::string JSON = "[";
    for (std::size_t i = 0; i < 盘符列表.size(); ++i) {
        const std::string& 键 = 盘符列表[i];
        const bool 目录 = 迅捷搜::平台::监控键是目录(键);
        // Windows：仅 "X:" 形态查卷类型（其它=0）；POSIX：恒 3（固定盘口径）。
        const int 盘类型 = 迅捷搜::平台::监听键卷类型(键);

        const auto 监听查询 = 迅捷搜::引擎::同步监听_查询(engine, 键, 目录, 盘类型);
        const bool 活动 = 监听查询.活动;
        const bool 运行 = 监听查询.运行;
        const int 监听 = 监听查询.监听;  // 0 无 / 1 USN / 2 目录监听 / 3 USN 回退目录监听

        const bool 权限不足 = 迅捷搜::引擎::同步盘权限不足判定(
            键, 目录, 盘类型, 监听, 活动, 运行, 当前管理员, 索引管理员);

        int 状态 = 0;
        if (权限不足) {
            状态 = 3;
        } else if (!活动) {
            状态 = 1;
        } else if (监听 == 0) {
            状态 = 4;
        } else if (!运行) {
            状态 = 2;
        }

        bool 待补齐 = false;
        (void)迅捷搜::引擎::盘符待补齐_取(engine, 键, 待补齐);
        const int 断点 = 迅捷搜::引擎::盘符断点状态(engine, 键);
        // 断点已失效/从未建立时，即使旧记录没有标记，也必须提示补洞。
        if (断点 == 2 || 断点 == 3) 待补齐 = true;
        int USN退出原因 = 0;
        int USN错误码 = 0;
        if (!目录 && 盘类型 == 3 && 键.size() >= 1 &&
            std::isalpha(static_cast<unsigned char>(键[0]))) {
            (void)迅捷搜::引擎::同步监听_取USN诊断(
                engine, 键, 待补齐, 运行, 断点, USN退出原因, USN错误码);
        }

        if (i != 0) JSON.push_back(',');
        JSON += "{";
        JSON += "\"盘符\":\"" + JSON转义(键) + "\",";
        JSON += "\"目录\":" + std::string(目录 ? "true" : "false") + ",";
        JSON += "\"盘类型\":" + std::to_string(盘类型) + ",";
        JSON += "\"监听\":" + std::to_string(监听) + ",";
        JSON += "\"活动\":" + std::string(活动 ? "true" : "false") + ",";
        JSON += "\"运行\":" + std::string(运行 ? "true" : "false") + ",";
        JSON += "\"USN\":" + std::string(监听 == 1 ? "true" : "false") + ",";
        JSON += "\"非USN\":" + std::string(监听 != 1 ? "true" : "false") + ",";
        JSON += "\"权限不足\":" + std::string(权限不足 ? "true" : "false") + ",";
        JSON += "\"索引管理员\":" + std::string(索引管理员 ? "true" : "false") + ",";
        JSON += "\"索引管理员已知\":" + std::string(索引管理员已知 ? "true" : "false") + ",";
        JSON += "\"当前管理员\":" + std::string(当前管理员 ? "true" : "false") + ",";
        JSON += "\"待补齐\":" + std::string(待补齐 ? "true" : "false") + ",";
        JSON += "\"断点\":" + std::to_string(断点) + ",";
        JSON += "\"USN退出原因\":" + std::to_string(USN退出原因) + ",";
        JSON += "\"USN错误码\":" + std::to_string(USN错误码) + ",";
        JSON += "\"状态\":" + std::to_string(状态);
        JSON += "}";
    }
    JSON += "]";
    return 置文本(JSON);
}

// 旧源 API：同步性能阶段文本；遍历/加载中返回空。
XJS_API const char* XJS_CALL xjs_sync_GetPerformanceText(xjs_engine* engine, int format) {
    if (engine == nullptr) return 迅捷搜::公共::空文本;
    if (engine->正在遍历 || engine->数据库状态 == XJS_DB_STATE_LOADING ||
        engine->数据库状态 == XJS_DB_STATE_SAVING) {
        return 迅捷搜::公共::空文本;
    }
    if (!engine->锁.加读锁(0)) {
        迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        return 迅捷搜::公共::空文本;
    }
    const bool 要JSON = format == XJS_PERF_FORMAT_JSON;
    // 文本模式：树文本后直接追加附注行（与旧版逐字节一致）；JSON 模式：同一批附注行进 "附注" 数组。
    std::string 文本 = 要JSON ? std::string() : engine->同步统计表.取耗时树文本();
    std::string 附注;
    std::string& 追加目标 = 要JSON ? 附注 : 文本;
    bool 全部追平 = true;   // 每盘 补录剩余 ≤ 0
    迅捷搜::引擎::追加同步监听性能文本(engine, 追加目标, 全部追平);
    // 附一行累计消费条数：配合 GetPendingCount 可直接算实际消费速率（诊断用）。
    if (engine->同步消费线程对象) {
        追加目标 += "\r\n已消费(累计): ";
        追加目标 += std::to_string(engine->同步消费线程对象->已处理条数());
    }
    // 同步完成 = 每盘补录都追平 且 队列无积压。单看"待同步=0"会误导：读线程卡死时它也是 0。
    追加目标 += "\r\n同步完成=" +
                std::to_string(全部追平 && engine->同步事件队列.数量() == 0 ? 1 : 0);
    if (要JSON) {
        文本 = engine->同步统计表.取耗时树JSON(附注);
    }
    engine->锁.解读锁();
    return 置文本(文本);
}

// 旧源 API：清零同步性能阶段。
XJS_API void XJS_CALL xjs_sync_ClearPerformanceText(xjs_engine* engine) {
    if (engine == nullptr) return;
    if (拒内部线程()) return;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程。
    if (拒持引擎锁(engine)) return;
    if (engine->正在遍历) return;
    if (!engine->锁.加写锁(0)) return;
    engine->同步统计表.清零();
    engine->锁.解写锁();
}

// 同步总闸: 假 = 引擎不再自动登记盘符/启动监听 (标准权限下没有 USN/卷句柄, 整盘 API 监听只会白烧 CPU)。
// 已在运行的监听由 停止同步线程 兜底停掉; 之后 自动恢复同步 直接返回, 不再回退整盘枚举。
XJS_API BOOL XJS_CALL xjs_sync_SetAutoStart(xjs_engine* engine, BOOL enable) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    engine->同步自动启动.store(enable != FALSE, std::memory_order_release);
    if (!enable) {
        // 调用方通常是启动早期（尚无监听）；这里兜底覆盖"运行中关闭"的情形。
        迅捷搜::引擎::停止同步线程(engine);
    }
    return TRUE;
}

// 盘变化监视开关（默认关）：只发事件不自动扫描；随同步域启停。
XJS_API BOOL XJS_CALL xjs_sync_SetDriveWatch(xjs_engine* engine, BOOL enable) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    if (!enable) {
        engine->盘变化.已启用.store(false, std::memory_order_release);
        迅捷搜::引擎::停止盘变化监视(engine);
        return TRUE;
    }
    engine->盘变化.已启用.store(true, std::memory_order_release);
    // 同步未运行时只记开关：xjs_sync_Start 成功后 启动同步线程 会拉起监视。
    if (engine->同步运行.load(std::memory_order_acquire) &&
        !迅捷搜::引擎::启动盘变化监视(engine)) {
        engine->盘变化.已启用.store(false, std::memory_order_release);
        迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
        return FALSE;
    }
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_sync_IsDriveWatch(xjs_engine* engine) {
    if (engine == nullptr) {
        return FALSE;
    }
    return engine->盘变化.已启用.load(std::memory_order_acquire) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_sync_SetPerformanceSwitch(xjs_engine* engine, BOOL enable) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (拒内部线程()) return FALSE;
    // D-475：宿主回调持引擎读/写锁期间禁止改同步状态/启停线程（读锁回调内停线程 join/等锁会互等）。
    if (拒持引擎锁(engine)) return FALSE;
    if (engine->正在遍历 || engine->数据库状态 == XJS_DB_STATE_LOADING ||
        engine->数据库状态 == XJS_DB_STATE_SAVING) {
        迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    if (!engine->锁.加写锁(0)) {
        迅捷搜::工具::置错误码(XJS_ERROR_DB_BUSY);
        return FALSE;
    }
    engine->同步统计开关.store(enable != FALSE, std::memory_order_relaxed);
    engine->锁.解写锁();
    return TRUE;
}

// 旧源 API：读取同步性能统计开关。
XJS_API BOOL XJS_CALL xjs_sync_IsPerformanceSwitch(xjs_engine* engine) {
    if (engine == nullptr) return FALSE;
    return engine->同步统计开关.load(std::memory_order_relaxed) ? TRUE : FALSE;
}

// 引擎内部参数设置：只写队列侧的原子阈值，不写库、不加引擎锁，任意线程（含回调内）可调。
// 取值上限 1e8：USN 硬天花板 = 软上限×16 仍在 size_t 内，且内存占用可控。
XJS_API BOOL XJS_CALL xjs_SetValue(xjs_engine* engine, int valueType, unsigned long long value) {
    if (engine == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    constexpr unsigned long long 取值上限 = 100000000ull;
    switch (valueType) {
        case XJS_VALUE_SYNC_API_QUEUE_LIMIT:
            if (value < 1 || value > 取值上限) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->同步事件队列.设置API队列硬上限(static_cast<std::size_t>(value));
            return TRUE;
        case XJS_VALUE_SYNC_API_QUEUE_WAIT_MS:
            if (value > 取值上限) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->同步事件队列.设置API等待毫秒(static_cast<std::size_t>(value));
            return TRUE;
        case XJS_VALUE_SYNC_USN_QUEUE_LIMIT:
            if (value < 1 || value > 取值上限) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->同步事件队列.设置USN队列软上限(static_cast<std::size_t>(value));
            return TRUE;
        // ── 4~9 号：0 = 恢复内置/平台默认（见 xunjieso.h 各值注释）──────────────
        case XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT:
            if (value > 取值上限) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            // 消费线程每拍现读引擎原子（构造时已注入参数源），改值下一批即生效。
            engine->同步消费每批上限.store(
                value == 0 ? static_cast<std::size_t>(4096) : static_cast<std::size_t>(value),
                std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_SYNC_CONSUME_WINDOW_MS:
            if (value > 60000ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->同步消费窗口毫秒.store(
                value == 0 ? static_cast<std::int64_t>(100) : static_cast<std::int64_t>(value),
                std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_SYNC_WATCH_BUFFER_BYTES:
            if (value != 0 && (value < 4096ull || value > 67108864ull)) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            // 缓冲在监听线程启动时分配一次：已在跑的监听线程不受影响，下次启动才生效。
            engine->同步事件队列.设置监听缓冲字节(static_cast<std::size_t>(value));
            return TRUE;
        case XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES:
            if (value != 0 && (value < 33554432ull || value > 536870912ull)) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            // 下次扫描生效（扫描入口现读引擎原子透传给 MFT 遍历）。
            engine->扫描MFT流缓冲字节.store(static_cast<std::uint32_t>(value),
                                            std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_SCAN_MFT_INFLIGHT_READS:
            if (value > 64ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->扫描MFT在飞读取数.store(static_cast<int>(value), std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_AUTO_RESUME_DELAY_MS:
            if (value > 600000ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            // 延迟线程已排上时改值不追溯，下次加载后安排才生效。
            engine->自动恢复延迟毫秒.store(static_cast<int>(value), std::memory_order_relaxed);
            return TRUE;
        // ── 10~14 号：与各自旧 API 写同一份原子（旧 API 的门禁/写锁语义不变）────────
        case XJS_VALUE_PERF_SWITCH_LOADSAVE:
            if (value > 1ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->加载保存统计开关.store(value != 0, std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_PERF_SWITCH_SCAN:
            if (value > 1ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->遍历统计开关.store(value != 0, std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_PERF_SWITCH_SYNC:
            if (value > 1ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            engine->同步统计开关.store(value != 0, std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_DEFAULT_QUERY_SAVE:
            if (value > 1ull) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            // 保存路径每趟把该标志同步进默认查询序 → 下次保存生效。
            engine->默认查询是否落盘.store(value != 0, std::memory_order_relaxed);
            return TRUE;
        case XJS_VALUE_FILE_READ_LIMIT_MB:
            if (value > 取值上限) {
                迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
                return FALSE;
            }
            // 与 xjs_db_SetFileReadLimitJSON 的"读取大小限制"同一份原子；0 = 不限制。
            engine->读取限制配置.置文件读取大小限制(static_cast<std::int64_t>(value));
            return TRUE;
        default:
            迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
            return FALSE;
    }
}

XJS_API BOOL XJS_CALL xjs_GetValue(xjs_engine* engine, int valueType, unsigned long long* value) {
    if (engine == nullptr || value == nullptr) {
        迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    // 与 xjs_SetValue 同一套 valueType：1~5 号返回当前生效值，6~9 号未覆盖时返回 0（0 = 按平台默认）。
    switch (valueType) {
        case XJS_VALUE_SYNC_API_QUEUE_LIMIT:
            *value = static_cast<unsigned long long>(engine->同步事件队列.取API队列硬上限());
            return TRUE;
        case XJS_VALUE_SYNC_API_QUEUE_WAIT_MS:
            *value = static_cast<unsigned long long>(engine->同步事件队列.取API等待毫秒());
            return TRUE;
        case XJS_VALUE_SYNC_USN_QUEUE_LIMIT:
            *value = static_cast<unsigned long long>(engine->同步事件队列.取USN队列软上限());
            return TRUE;
        case XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT:
            *value = static_cast<unsigned long long>(
                engine->同步消费每批上限.load(std::memory_order_relaxed));
            return TRUE;
        case XJS_VALUE_SYNC_CONSUME_WINDOW_MS:
            *value = static_cast<unsigned long long>(
                engine->同步消费窗口毫秒.load(std::memory_order_relaxed));
            return TRUE;
        case XJS_VALUE_SYNC_WATCH_BUFFER_BYTES:
            *value = static_cast<unsigned long long>(engine->同步事件队列.取监听缓冲字节());
            return TRUE;
        case XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES:
            *value = static_cast<unsigned long long>(
                engine->扫描MFT流缓冲字节.load(std::memory_order_relaxed));
            return TRUE;
        case XJS_VALUE_SCAN_MFT_INFLIGHT_READS:
            *value = static_cast<unsigned long long>(
                engine->扫描MFT在飞读取数.load(std::memory_order_relaxed));
            return TRUE;
        case XJS_VALUE_AUTO_RESUME_DELAY_MS:
            *value = static_cast<unsigned long long>(
                engine->自动恢复延迟毫秒.load(std::memory_order_relaxed));
            return TRUE;
        case XJS_VALUE_PERF_SWITCH_LOADSAVE:
            *value = engine->加载保存统计开关.load(std::memory_order_relaxed) ? 1ull : 0ull;
            return TRUE;
        case XJS_VALUE_PERF_SWITCH_SCAN:
            *value = engine->遍历统计开关.load(std::memory_order_relaxed) ? 1ull : 0ull;
            return TRUE;
        case XJS_VALUE_PERF_SWITCH_SYNC:
            *value = engine->同步统计开关.load(std::memory_order_relaxed) ? 1ull : 0ull;
            return TRUE;
        case XJS_VALUE_DEFAULT_QUERY_SAVE:
            *value = engine->默认查询是否落盘.load(std::memory_order_relaxed) ? 1ull : 0ull;
            return TRUE;
        case XJS_VALUE_FILE_READ_LIMIT_MB:
            *value = static_cast<unsigned long long>(engine->读取限制配置.取文件读取大小限制());
            return TRUE;
        default:
            迅捷搜::工具::置错误码(XJS_ERROR_INVALID_ARG);
            return FALSE;
    }
}
