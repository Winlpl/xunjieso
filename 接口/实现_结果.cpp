// 接口/实现_结果.cpp
// 8-B result 组第一批：句柄生命周期 + 结果对象级 Lua 注册/注销 + output 统计列展示出口。
// 旧源：API:4245/4288（结果级 Lua 注册/注销）、xunjieso.h:1472-1496（统计列出口契约）。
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
#include "../平台/线程池.h"  // 平台::并行循环 / 线程池 / 任务组（引擎搜索设施）
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "../结果/排序类型.h"
#include "../结果/结果对象.h"
#include "接口公共.h"
#include "../查询/文本高亮.h"
#include "结果_内部.h"

#include <algorithm>
#include <array>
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
#include <oneapi/tbb/parallel_sort.h>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;
using 迅捷搜::接口::结果可用;
using 迅捷搜::接口::结果拦截遍历中;
using 迅捷搜::查询::正则高亮片段;
using 迅捷搜::查询::提取SQL高亮;
using 迅捷搜::查询::通配高亮片段;

std::string 区间JSON(std::string_view 文本, const std::vector<迅捷搜::匹配::匹配区间>& 片段) {
    std::string JSON = "[";
    bool 首项 = true;
    for (const auto& 区间 : 片段) {
        if (区间.起点 > 文本.size() || 区间.长度 == 0 ||
            区间.起点 + 区间.长度 > 文本.size()) {
            continue;
        }
        if (!首项) JSON.push_back(',');
        首项 = false;
        JSON.push_back('"');
        JSON += JSON转义(文本.substr(区间.起点, 区间.长度));
        JSON.push_back('"');
    }
    JSON.push_back(']');
    return JSON;
}

std::vector<迅捷搜::匹配::匹配区间> 取高亮片段(xjs_result* 结果句柄, std::string_view 文本) {
    if (文本.empty() || !结果可用(结果句柄)) return {};
    const std::string 搜索词 = 结果句柄->对象.m_用户输入.搜索词();
    if (搜索词.empty()) return {};
    const auto 类型 = 结果句柄->对象.m_用户输入.搜索类型();
    const auto& 设置 = 结果句柄->对象.m_搜索设置;
    const bool 正则忽略大小写 =
        (设置.掩码 & 迅捷搜::匹配::掩码_区分大小写) == 0;  // 与搜索端编译正则同源
    switch (类型) {
        case 迅捷搜::查询::搜索类型::正则:
            return 正则高亮片段(文本, 搜索词, 正则忽略大小写);
        case 迅捷搜::查询::搜索类型::SQL语句:
            return 提取SQL高亮(文本, 搜索词);
        case 迅捷搜::查询::搜索类型::多重搜索: {
            // 旧源 搜索查询:1910-1932：解析多重搜索，汇总所有 通配符/正则/SQL
            // 阶段的高亮；解析失败（理论上不会）返回空。
            std::vector<迅捷搜::查询::多重搜索阶段> 阶段列表;
            迅捷搜::查询::多重搜索错误 错误;
            if (迅捷搜::查询::解析多重搜索(搜索词, 阶段列表, 错误) <= 0) {
                return {};
            }
            std::vector<迅捷搜::匹配::匹配区间> 汇总;
            for (const auto& 阶段 : 阶段列表) {
                std::vector<迅捷搜::匹配::匹配区间> 本阶段;
                switch (阶段.搜索类型) {
                    case 迅捷搜::查询::关键词搜索类型::正则:
                        // 旧源 :1920：正则阶段把 匹配目标 一并传入（主文件名/扩展名先切片）
                        本阶段 = 正则高亮片段(文本, 阶段.搜索词, 正则忽略大小写, 阶段.匹配目标);
                        break;
                    case 迅捷搜::查询::关键词搜索类型::SQL语句:
                        本阶段 = 提取SQL高亮(文本, 阶段.搜索词);
                        break;
                    case 迅捷搜::查询::关键词搜索类型::通配符:
                        本阶段 = 通配高亮片段(文本, 阶段.搜索词, 设置.或, 设置.且,
                                              设置.删搜索词首尾空, 设置.通配符设置(),
                                              阶段.匹配目标);
                        break;
                    default:
                        break;
                }
                for (const auto& 项 : 本阶段) {
                    if (项.长度 != 0) 汇总.push_back(项);
                }
            }
            return 汇总;
        }
        default: {
            // 旧源 搜索查询:1949-1960：通配符高亮不做斜杠归一（由本函数做），
            // 路径型搜索词按最后一个 \ 拆成目录/文件名两段分别提取。
            return 通配高亮片段(文本, 搜索词, 设置.或, 设置.且, 设置.删搜索词首尾空,
                                设置.通配符设置());
        }
    }
}
}  // namespace


// ── 8-B result 第二批：数组读取 / 排序回显 / 清空 / 片段上限 / 搜索类型 / 同步标志 / 用户值 ──

// P1-11：直读默认五接口的入口门禁（旧源 API:5317-5353 / xunjieso.h:37-39）：
// 遍历/加载期间立即返回默认值并置 60/35，绝不进直读回调里 加读锁(0) 无限等写锁释放。
namespace {

bool 结果直读受阻(xjs_engine* 引擎, int& 错误码) {
    if (引擎 == nullptr) return false;
    if (引擎->正在遍历 || 引擎->数据库状态 == XJS_DB_STATE_SCANNING) {
        错误码 = XJS_ERROR_SCANNING;
        return true;
    }
    if (引擎->数据库状态 == XJS_DB_STATE_LOADING) {
        错误码 = XJS_ERROR_DB_BUSY;  // 契约：加载中 = 35（正在加载数据库）
        return true;
    }
    return false;
}

// 旧源 判断是否需要加读锁（API:534）+ 开始读(真)：同线程已持读/写锁时免锁；
// 拿不到锁（遍历/加载线程长期持写锁，或同步写者正在写）就按旧源失败返回空串，
// 绝不在高亮这种界面热路径上无限等写锁。
struct 高亮读锁守卫 {
    xjs_engine* 引擎 = nullptr;
    bool 已加 = false;

    explicit 高亮读锁守卫(xjs_engine* 引擎句柄) : 引擎(引擎句柄) {
        if (引擎 == nullptr) return;
        if (引擎->锁.当前线程持读锁() || 引擎->锁.当前线程持写锁()) return;
        if (引擎->锁.加读锁(0)) 已加 = true;
    }

    bool 获取成功() const {
        if (引擎 == nullptr) return false;
        return 已加 || 引擎->锁.当前线程持读锁() || 引擎->锁.当前线程持写锁();
    }

    ~高亮读锁守卫() {
        if (已加) 引擎->锁.解读锁();
    }
};

}  // namespace

XJS_API int XJS_CALL xjs_result_GetCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    // F-6 / API:5317-5353 取结果数量：60/35 门禁仅在 结果直读默认 分支内；
    // 非直读态直接读 m_数组（不涉引擎锁），遍历/加载期间原版返回真实数量。
    if (result->对象.结果直读默认) {
        int 错误码 = XJS_ERROR_OK;
        if (结果直读受阻(result->引擎, 错误码)) {
            置错误码(错误码);
            return 0;
        }
    }
    const std::size_t 数量 = result->对象.取结果数量();
    if (数量 > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return std::numeric_limits<int>::max();
    }
    return static_cast<int>(数量);
}

XJS_API int XJS_CALL xjs_result_GetFileId(xjs_result* result, int index) {
    if (!结果可用(result)) {
        return -1;
    }
    int 错误码 = XJS_ERROR_OK;
    if (结果直读受阻(result->引擎, 错误码)) {
        置错误码(错误码);
        return -1;
    }
    return result->对象.取文件ID(index);
}

XJS_API int XJS_CALL xjs_result_GetFileIdIndex(xjs_result* result, int FileId) {
    if (!结果可用(result)) {
        return -1;
    }
    int 错误码 = XJS_ERROR_OK;
    if (结果直读受阻(result->引擎, 错误码)) {
        置错误码(错误码);
        return -1;
    }
    return result->对象.取文件ID索引(FileId);
}

XJS_API int XJS_CALL xjs_result_CopyAllFileId(xjs_result* result, int* idArray, int bufferCount) {
    if (!结果可用(result)) {
        return 0;
    }
    int 错误码 = XJS_ERROR_OK;
    if (结果直读受阻(result->引擎, 错误码)) {
        置错误码(错误码);
        return 0;
    }
    if (idArray == nullptr || bufferCount <= 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    return result->对象.复制全部ID(idArray, bufferCount);
}

XJS_API int XJS_CALL xjs_result_CopyFileIdsByRange(xjs_result* result, int startIndex,
                                                   int* buffer, int bufferCount) {
    if (!结果可用(result)) {
        return 0;
    }
    int 错误码 = XJS_ERROR_OK;
    if (结果直读受阻(result->引擎, 错误码)) {
        置错误码(错误码);
        return 0;
    }
    if (buffer == nullptr || bufferCount <= 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    return result->对象.复制范围ID(startIndex, buffer, bufferCount);
}

XJS_API const char* XJS_CALL xjs_result_GetSortField(xjs_result* result) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    return 置文本(result->对象.取排序字段名());
}

XJS_API BOOL XJS_CALL xjs_result_GetSortway(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    return result->对象.取排序方向() ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_Clear(xjs_result* result, BOOL releaseMemory) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_DB_BUSY);  // 旧源 :6016 正在搜索/遍历时拒绝
        return FALSE;
    }
    // P2-24：Clear 补遍历/加载拒绝（LOADING→35，否则 60）。
    if (result->引擎 != nullptr && result->引擎->正在遍历.load(std::memory_order_relaxed)) {
        置错误码(result->引擎->数据库状态 == XJS_DB_STATE_LOADING ? XJS_ERROR_DB_BUSY
                                                                   : XJS_ERROR_SCANNING);
        return FALSE;
    }
    return result->对象.清空搜索结果(releaseMemory != FALSE) ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_result_SetSnippetLimit(xjs_result* result, int byteLimit) {
    if (!结果可用(result)) {
        return 0;
    }
    int 生效值 = byteLimit;
    if (生效值 == 0) {
        生效值 = XJS_SNIPPET_LIMIT_DEFAULT;
    } else if (生效值 < XJS_SNIPPET_LIMIT_MIN) {
        生效值 = XJS_SNIPPET_LIMIT_MIN;
    } else if (生效值 > XJS_SNIPPET_LIMIT_MAX) {
        生效值 = XJS_SNIPPET_LIMIT_MAX;
    }
    result->对象.置内容片段上限(生效值);
    return 生效值;
}

XJS_API int XJS_CALL xjs_result_GetSnippetLimit(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    return result->对象.取内容片段上限();
}

XJS_API int XJS_CALL xjs_result_GetSearchType(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    return static_cast<int>(result->对象.用户输入类型);
}

XJS_API int XJS_CALL xjs_result_IsSQLAggregate(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    return result->对象.SQL_取是否聚合查询() ? 1 : 0;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLErrorMessage(xjs_result* result) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    return 置文本(result->对象.SQL_取错误信息());
}

XJS_API int XJS_CALL xjs_result_GetSQLErrorPosition(xjs_result* result) {
    if (!结果可用(result)) {
        return -1;
    }
    return result->对象.SQL_取错误位置();
}

XJS_API int XJS_CALL xjs_result_GetSQLErrorLength(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    return result->对象.SQL_取错误长度();
}

XJS_API BOOL XJS_CALL xjs_result_SetSyncFileChange(xjs_result* result, BOOL sync) {
    if (!结果可用(result)) {
        return FALSE;
    }
    result->对象.同步文件变化.store(sync != FALSE, std::memory_order_relaxed);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_result_IsSyncFileChange(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    return result->对象.同步文件变化.load(std::memory_order_relaxed) ? TRUE : FALSE;
}

XJS_API void* XJS_CALL xjs_result_GetUserValue(xjs_result* result) {
    if (!结果可用(result)) {
        return nullptr;
    }
    return result->对象.用户值.load(std::memory_order_relaxed);
}

XJS_API void XJS_CALL xjs_result_SetUserValue(xjs_result* result, void* userData) {
    if (!结果可用(result)) {
        return;
    }
    result->对象.用户值.store(userData, std::memory_order_relaxed);
}

// ── 8-B result 第二批：选中集（旧源 API:6124-6380 / src/搜索结果:3852-3985）──

XJS_API BOOL XJS_CALL xjs_result_SelectAdd(xjs_result* result, int FileId) {
    if (!结果可用(result)) {
        return FALSE;
    }
    // F-8 / API:6124-6380：选中组八接口逐一有 遍历或加载中 门禁（60/35）。
    if (结果拦截遍历中(result->引擎)) {
        return FALSE;
    }
    return result->对象.选中_添加(FileId) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_SelectRemove(xjs_result* result, int FileId) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (结果拦截遍历中(result->引擎)) {
        return FALSE;
    }
    return result->对象.选中_删除(FileId) ? TRUE : FALSE;
}

XJS_API void XJS_CALL xjs_result_SelectClear(xjs_result* result) {
    if (!结果可用(result)) {
        return;
    }
    if (结果拦截遍历中(result->引擎)) {
        return;
    }
    result->对象.选中_清空();
}

XJS_API BOOL XJS_CALL xjs_result_IsSelected(xjs_result* result, int FileId) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (结果拦截遍历中(result->引擎)) {
        return FALSE;
    }
    return result->对象.选中_是否选中(FileId) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_IsSelectedByIndex(xjs_result* result, int index) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (结果拦截遍历中(result->引擎)) {
        return FALSE;
    }
    return result->对象.选中_表项是否选中(index) ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_result_GetSelectedCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    if (结果拦截遍历中(result->引擎)) {
        return 0;
    }
    return result->对象.选中_取数量();
}

XJS_API int XJS_CALL xjs_result_CopySelectedFileId(xjs_result* result, int* buffer,
                                                    int bufferCount) {
    if (!结果可用(result)) {
        return 0;
    }
    if (结果拦截遍历中(result->引擎)) {
        return 0;
    }
    if (buffer == nullptr || bufferCount <= 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    return result->对象.选中_复制ID(buffer, bufferCount);
}

XJS_API BOOL XJS_CALL xjs_result_SelectAll(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (结果拦截遍历中(result->引擎)) {
        return FALSE;
    }
    return result->对象.选中_全选() ? TRUE : FALSE;
}

// 8-B result 第五批：搜索身份/完成态读回（旧源 API:4624-4656 / :4904-4939 / :4941-4975）

XJS_API int XJS_CALL xjs_result_GetFingerprint(xjs_result* result) {
    if (!结果可用(result)) {
        return -1;
    }
    return result->对象.m_用户输入.取本次搜索指纹();
}

XJS_API const char* XJS_CALL xjs_result_GetKeyword(xjs_result* result) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    return 置文本(result->对象.m_用户输入.取内容());
}

XJS_API BOOL XJS_CALL xjs_result_IsCompleted(xjs_result* result, int searchFingerprint) {
    if (!结果可用(result)) {
        return FALSE;
    }
    return result->对象.m_用户输入.是否搜索完成(searchFingerprint) ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_result_GetElapsed(xjs_result* result) {
    if (!结果可用(result) || result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
        return -1;
    }
    // F-7 / API:5286-5313：遍历/加载中 → -1 + 60/35（读锁失败 → -1）。
    if (结果拦截遍历中(result->引擎)) {
        return -1;
    }
    return static_cast<int>(result->对象.搜索耗时.load(std::memory_order_relaxed));
}

// 8-B result 第七批：搜索设置 JSON（旧源 API:5108-5278）

// 旧源 API:4989-5031：按用户输入类型（通配/正则/SQL）从待高亮文本抽命中片段。
// 返回契约：空句柄/遍历或加载中/读锁失败 → ""；其余（含无命中、空文本、textToHighlight 为空）
// 一律是 JSON 数组（无命中 "[]"），与旧源 数组类.到JSON 一致。
XJS_API const char* XJS_CALL xjs_result_GetMatchKeywords(xjs_result* result, const char* textToHighlight) {
    if (result == nullptr) return 置文本("");
    if (结果拦截遍历中(result->引擎)) return 置文本("");
    高亮读锁守卫 读锁(result->引擎);
    if (!读锁.获取成功()) {
        置错误码(XJS_ERROR_DB_BUSY);
        return 置文本("");
    }
    if (!结果可用(result) || textToHighlight == nullptr) return 置文本("[]");
    const std::string 文本(textToHighlight);
    return 置文本(区间JSON(文本, 取高亮片段(result, 文本)));
}

// 旧源 API:5032-5105：文件名/父目录路径/别名三列分别取高亮词。
XJS_API const char* XJS_CALL xjs_result_GetMatchKeywordsEx(xjs_result* result, int fileId) {
    // 旧源 :5045-5068：空句柄/遍历或加载中/读锁失败/文件ID无效 一律返回空哈希 "{}"。
    if (result == nullptr) return 置文本("{}");
    if (结果拦截遍历中(result->引擎)) return 置文本("{}");
    高亮读锁守卫 读锁(result->引擎);
    if (!读锁.获取成功()) {
        置错误码(XJS_ERROR_DB_BUSY);
        return 置文本("{}");
    }
    if (!结果可用(result) || result->引擎 == nullptr ||
        !xjs_db_IsFileIdValid(result->引擎, fileId)) {
        return 置文本("{}");
    }
    const std::string 文件名称(xjs_db_GetName(result->引擎, fileId));
    const std::string 父目录路径(xjs_db_GetParentDirectory(result->引擎, fileId));
    const std::string 搜索词 = result->对象.m_用户输入.搜索词();
    std::string 别名;
    if (result->引擎->别名字段开启) {
        别名 = xjs_db_GetAlias(result->引擎, fileId);
    }
    std::string JSON = "{\"文件名\":";
    JSON += 区间JSON(文件名称, 取高亮片段(result, 文件名称));
    JSON += ",\"文件夹\":";
    if (搜索词.find_first_of(迅捷搜::平台::路径分隔符字符集(搜索词)) != std::string::npos) {
        JSON += 区间JSON(父目录路径, 取高亮片段(result, 父目录路径));
    } else {
        JSON += "[]";
    }
    JSON += ",\"别名\":";
    if (!别名.empty()) {
        JSON += 区间JSON(别名, 取高亮片段(result, 别名));
    } else {
        JSON += "[]";
    }
    JSON += "}";
    return 置文本(JSON);
}
