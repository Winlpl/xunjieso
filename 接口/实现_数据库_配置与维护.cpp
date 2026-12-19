// 接口/实现_数据库_配置与维护.cpp
// 从 实现_数据库.cpp 拆出：开关/读取限制、评分、字段、清库与按路径删除入口。
// 别名读写与 JSON 批量导入导出已拆到 实现_数据库_别名.cpp。
// 接口/实现_数据库.cpp
// 旧源：API:1577-1631（加载/保存性能开关）、:1724-1784（遍历性能开关）、:3706-3761（默认查询落盘开关）。
// D-125 起数据库组占位清零：字段配置/内存/删除/盘符/性能统计全部真实化。
// 2026-12-03 按域拆分：Load/Save → 实现_数据库_加载保存.cpp；ScanPath/根枚举 → 实现_数据库_扫描.cpp；
// 跨 TU 内核 → 实现_数据库_内部.{h,cpp}；别名收尾 → 引擎/别名维护.cpp。本文件只剩行/路径/字段/盘符等查询与删除。
#include "实现_数据库_公共.h"
#include "../xunjieso.h"
#include "../结果/结果对象.h"  // xjs_result 完整定义（内存明细逐结果对象需访问 对象.取内存明细）

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <exception>
#include <cstring>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cctype>
#include <chrono>
#include <limits>

#include "../存储/数据库镜像.h"
#include "../存储/行编码.h"
#include "../存储/别名表.h"
#include "../存储/文件属性压缩.h"
#include "../工具/时间戳.h"
#include "../工具/内存池.h"
#include "../公共/JSON读取.h"
#include "../平台/平台.h"


#include "../引擎/引擎对象.h"
#include "../索引/路径拼接.h"
#include "../索引/文件路径索引.h"
#include "../同步/重扫根路径.h"  // D-412：扫描根与监听根共用同一份“去尾斜杠”规范化
#include "../同步/排除目录匹配.h"  // 复用同一份“子树边界”判定，避免嵌套扫描根重复建监视
#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "数据库行读守卫.h"
#include "../引擎/别名维护.h"


// 跨 TU 内核（路径/闸门/排除目录/字段表/目录大小/子树删除）统一从内部层取用；
// 单一 using-directive 放在文件作用域，保证后面每个匿名块与导出都能看到同一份名字。
using namespace 迅捷搜::接口::数据库内部;

using namespace 迅捷搜::接口::数据库实现;

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;


#include <map>


XJS_API BOOL XJS_CALL xjs_db_SetParentSizeSync(xjs_engine* engine, BOOL enable) {
    if (!公开写闸(engine)) {
        return FALSE;
    }
    const bool 新值 = enable != FALSE;
    engine->同步上级目录大小 = 新值;
    // P2-33 / 数据库:7627-7653：关闭不重算；开启按“两遍、仅直接子文件”口径(级联=假)。
    if (新值) {
        重算目录大小(engine, false);
    }
    engine->锁.解写锁();
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_db_IsParentSizeSync(xjs_engine* engine) {
    return (engine != nullptr && engine->同步上级目录大小) ? TRUE : FALSE;
}

// 旧源 API:5569-5640：部分更新，只替换 JSON 中出现字段；失败时配置不变。
// 该配置运行期生效、不落库，内部互斥锁保护，不取引擎读写锁。
XJS_API BOOL XJS_CALL xjs_db_SetFileReadLimitJSON(xjs_engine* engine, const char* json_utf8) {
    if (engine == nullptr || json_utf8 == nullptr || *json_utf8 == '\0') {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // D-475：宿主回调持引擎锁期间拒绝（回调内统一只读；规避与遍历/加载路径的并发改写）。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    if (!engine->读取限制配置.从JSON载入(json_utf8)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    return TRUE;
}

XJS_API const char* XJS_CALL xjs_db_GetFileReadLimitJSON(xjs_engine* engine) {
    if (engine == nullptr) {
        return 空文本;
    }
    return 置文本(engine->读取限制配置.取JSON());
}

XJS_API int XJS_CALL xjs_db_GetEngineState(xjs_engine* engine) {
    if (engine == nullptr) {
        return XJS_DB_STATE_IDLE;
    }
    // 异步 Load 已返回、后台线程尚未拿到写锁的窗口也按 LOADING 报，宿主状态栏不会闪回 IDLE。
    if (engine->加载中.load(std::memory_order_acquire)) {
        return XJS_DB_STATE_LOADING;
    }
    return engine->数据库状态;
}

// 头文件契约：数据库结构版本（编译期常量，结构变化时递增）。
XJS_API double XJS_CALL xjs_db_GetDatabaseVersion(xjs_engine* engine) {
    return engine == nullptr ? 0.0 : 迅捷搜::存储::数据库版本号;
}

// 旧源 API:791-800 / 数据库:7507-7560 数据库_增加文件评分 +
//      API:2441-2496 三段联动：评分排序结果须"删旧分位→改库→插新分位"，
//      默认查询序由数据库内部维护（删旧位→改分→插新位）。
XJS_API short XJS_CALL xjs_db_AllRating(xjs_engine* engine, int fileId, short Rating) {
    if (!公开写闸(engine)) {
        return 0;
    }
    if (!行有效(engine, fileId)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        engine->锁.解写锁();
        return 0;
    }
    // 旧源 数据库_增加文件评分：未开评分字段直接失败；已到 SHRT_MAX 锁死（加/减都返回 32767）
    if (engine->数据库字段表.取(迅捷搜::存储::字段_文件评分) == nullptr) {
        engine->锁.解写锁();
        return 0;
    }
    const int 旧值 = static_cast<int>(读行字段(engine, fileId, 迅捷搜::存储::字段_文件评分));
    if (旧值 >= XJS_RATING_MAX) {
        engine->锁.解写锁();
        return static_cast<short>(旧值);
    }
    int 新值 = 旧值 + static_cast<int>(Rating);
    if (新值 > XJS_RATING_MAX) 新值 = XJS_RATING_MAX;
    if (新值 < -32768) 新值 = -32768;
    // 改库前按旧分摘除（顺序不能颠倒：先改库再按旧键二分会定位失败退化为线性扫描）
    std::vector<xjs_result*> 待补候选;
    std::vector<xjs_result*> 待重插结果;
    迅捷搜::引擎::通知评分变更_前(engine, fileId, 待补候选, 待重插结果);
    const bool 维护默认序 = engine->默认查询序 != nullptr && engine->默认查询序->已构建() &&
                             engine->默认查询序->取默认排序字段() == 0;  // 0=类型_文件评分
    if (维护默认序) {
        engine->默认查询序->删除ID(fileId);
    }
    engine->数据库->写字段(fileId, 迅捷搜::存储::字段_文件评分, 新值);
    if (维护默认序) {
        engine->默认查询序->添加ID(fileId);
        engine->默认查询序->提交插入();  // 宿主改分是低频动作：立刻归并，界面顺序即时生效
    }
    迅捷搜::引擎::通知评分变更_后(engine, fileId, 待补候选, 待重插结果);
    engine->锁.解写锁();
    return static_cast<short>(新值);
}

// 旧源 API:1284-1348：字段类型参数保留忽略；只有 3 个必建名被拒。
// 旧源 数据库:562-576 添加数据库字段：仅 父索引/文件名索引/文件类型 返回假，
// 其余任意名（含 "文件编号" 与自定义名）插入 m_数据库字段 后返回真；
// 数据库_创建（数据库:1669-1698）只按已知列名建行，自定义名"仅登记不建列"。
XJS_API BOOL XJS_CALL xjs_db_AddField(xjs_engine* engine, const char* fieldName, const char* fieldType) {
    (void)fieldType;
    if (engine == nullptr || fieldName == nullptr) {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (!公开写闸(engine)) {
        return FALSE;
    }
    bool 成功 = true;
    const std::string_view 名(fieldName);
    if (名 == "父索引" || 名 == "文件名索引" || 名 == "文件类型") {
        成功 = false;  // 原版只拒这 3 个必建名
    } else if (名 == "别名") {
        engine->别名字段开启 = true;
    } else if (名 == "文件编号") {
        // 常驻必建列，添加即成功，无需登记
    } else {
        bool 是已知可选 = false;
        for (const auto 候选 : 可选字段列表()) {
            if (名 == 候选) { 是已知可选 = true; break; }
        }
        if (是已知可选) {
            bool 已注册 = false;
            for (const auto& 候选 : engine->可选字段注册) {
                if (名 == 候选) { 已注册 = true; break; }
            }
            if (!已注册) {
                engine->可选字段注册.emplace_back(名);
            }
            // 空库（未 Scan/未 Load 出行）立即重建，后续直接写字段就能命中；
            // 已有行时只登记，下一次 ScanPath 按注册重建行宽（旧源“下次遍历生效”）。
            if (engine->数据库 != nullptr && engine->数据库->槽数() == 0 &&
                !迅捷搜::引擎::字段布局匹配注册(engine)) {
                迅捷搜::引擎::按注册字段重建数据库(engine);
            }
        }
        // 自定义名：原版只进 m_数据库字段 哈希表、不建列；这里等价于"登记即返回真"
    }
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    engine->锁.解写锁();
    return 成功 ? TRUE : FALSE;
}

// 旧源 API:3051-3120：4 个必建字段在前，7 个可选字段随后；别名按功能开关单独判断。
XJS_API const char* XJS_CALL xjs_db_GetEnabledFields(xjs_engine* engine) {
    if (engine == nullptr) return 置文本("[]");
    行读守卫 守卫(engine);
    if (!守卫) {
        return 置文本("[]");
    }
    std::string JSON = "[";
    bool 首项 = true;
    const auto 追加 = [&](std::string_view 名) {
        if (!首项) JSON.push_back(',');
        首项 = false;
        JSON.push_back('"');
        JSON += 名;
        JSON.push_back('"');
    };
    for (const auto 名 : 必建字段列表()) {
        if (字段已开启(engine, 名)) 追加(名);
    }
    for (const auto 名 : 可选字段列表()) {
        if (字段已开启(engine, 名)) 追加(名);
    }
    JSON.push_back(']');
    return 置文本(JSON);
}

// 旧源 API:3123-3205：仅 4 必建 + 7 可选可判断，其余一律 FALSE。
XJS_API BOOL XJS_CALL xjs_db_IsFieldEnabled(xjs_engine* engine, const char* fieldName) {
    if (engine == nullptr || fieldName == nullptr || *fieldName == '\0') {
        return FALSE;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return FALSE;
    }
    const bool 开启 = 是已知字段(fieldName) && 字段已开启(engine, fieldName);
    return 开启 ? TRUE : FALSE;
}

// 旧源 API:3040-3050（Clear）：释放全部区块/名字池/别名旁表，文件 ID 从 0 重新分配。
XJS_API BOOL XJS_CALL xjs_db_Clear(xjs_engine* engine) {
    if (!公开写闸(engine)) {
        return FALSE;
    }
    const bool 同步原运行 = engine->同步运行.load(std::memory_order_acquire);
    迅捷搜::引擎::停止同步线程(engine);
    engine->文件名池.全部清空();
    engine->别名表.clear();
    engine->别名索引.全部清空();
    engine->别名字段开启 = false;
    engine->自定义字段.清空全部值();  // 清库重置文件 ID：清值但保留字段定义
    迅捷搜::引擎::重建默认数据库(engine);  // 用户 AddField 注册的字段一并清除
    // 旧源 数据库:2193：清库会清掉附加数据，排除目录是引擎级配置，立即镜像写回。
    // D-460 补：附加数据里还承载路径托管号游标；不重置会让清库后残留旧游标/旧元数据。
    {
        std::lock_guard 附加锁(engine->附加数据锁);
        engine->附加数据 = 迅捷搜::存储::属性表{};
        镜像排除目录(engine);
    }
    if (同步原运行) {
        迅捷搜::引擎::启动同步线程(engine);
    }
    engine->锁.解写锁();
    return TRUE;
}


namespace {

int 删除路径并维护(xjs_engine* engine, const char* Path, bool 重置查询顺序, bool 同步结果) {
    if (engine == nullptr || Path == nullptr || *Path == '\0') {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    if (!公开写闸(engine)) {
        return 0;
    }
    const int 删除数 = 删除路径子树_无锁(engine, Path, 同步结果);
    if (重置查询顺序) {
        engine->默认查询序->重置();
        // 默认序已作废，各结果的候选序是旧库快照：一并作废，非默认排序的窗口
        // 下次 Query 才会按新库重建候选（否则删除后新行/改名行不出现）。
        迅捷搜::引擎::作废结果候选查询序(engine);
    }
    重算目录大小(engine, engine->同步上级目录大小);
    engine->锁.解写锁();
    return 删除数;
}

}  // namespace

// 旧源 API:691-760：按完整路径删索引；目录删整棵子树。同步结果/默认查询按参数联动。
XJS_API int XJS_CALL xjs_db_RemovePath(xjs_engine* engine, const char* Path) {
    return 删除路径并维护(engine, Path, true, true);
}

XJS_API int XJS_CALL xjs_db_RemovePathEx(xjs_engine* engine, const char* Path,
                                          BOOL syncQueryOrder, BOOL syncResult) {
    // syncQueryOrder=假 时保留默认查询顺序（旧源用于批量删除后自行增量维护）；
    // syncResult=假 时只删库内行，不通知结果对象（旧源同参数语义）。
    return 删除路径并维护(engine, Path, syncQueryOrder != FALSE, syncResult != FALSE);
}

// 旧源 API:6650-6710：按 GetDriveType 过滤；本 C++ 版尚无 USN 盘符登记表，
// 因此每条只输出 盘符/盘类型 两个字段（与“未登记的物理盘”口径一致）。
