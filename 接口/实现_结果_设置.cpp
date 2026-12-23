// 接口/实现_结果_设置.cpp
// result 导出面的设置族：搜索设置读/写、排序字段、筛选、类型统计、加权与批量删/重置。
//
// 单独成 TU 的理由：这一族 400+ 行、全是「校验入参 → 取锁 → 改结果对象/引擎状态 → 置错误码」
// 的薄逻辑，混在生命周期/Query 里只会让「某设置在哪生效」无处可查。
#include "../xunjieso.h"

#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../公共/JSON读取.h"
#include "../引擎/引擎对象.h"
#include "../引擎/排序候选.h"
#include "../结果/排序类型.h"
#include "../筛选器/文件筛选器.h"
#include "../工具/线程错误码.h"
#include "../结果/结果对象.h"
#include "结果_内部.h"
#include "接口公共.h"
#include "线程门禁.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;
using 迅捷搜::接口::结果可用;
using 迅捷搜::接口::结果拦截遍历中;
using 迅捷搜::引擎::构建排序候选;

// 小结果直接排序只走单文件评估器的 O(1)/文本比较字段；路径拼接、子树统计、
// 层数上溯等每比较一次要回溯整棵目录树的字段仍走全库候选，避免比较器把排序放大成树遍历。
bool 可小结果直接排序字段(迅捷搜::结果::排序字段 字段) {
    using F = 迅捷搜::结果::排序字段;
    switch (字段) {
        case F::文件名:
        case F::别名:
        case F::扩展名:
        case F::主文件名:
        case F::父名称:
        case F::文件评分:
        case F::父索引:
        case F::创建时间:
        case F::修改时间:
        case F::访问时间:
        case F::文件大小:
        case F::文件属性:
        case F::文件类型:
        case F::编号:
        case F::是否为目录:
        case F::文件编号:
            return true;
        default:
            return false;
    }
}

}  // namespace

XJS_API const char* XJS_CALL xjs_result_GetSearchSettings(xjs_result* result) {
    if (!结果可用(result)) {
        return 置文本("{}");
    }
    const auto& 设置 = result->对象.m_搜索设置;
    std::string JSON;
    JSON.reserve(384);
    auto 布尔 = [&](const char* 键, bool 值) {
        JSON += ",\"";
        JSON += 键;
        JSON += "\":";
        JSON += 值 ? "true" : "false";
    };
    JSON += "{\"支持首拼\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_拼音首字母) ? "true" : "false";
    JSON += ",\"支持全拼\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_拼音全拼) ? "true" : "false";
    JSON += ",\"拼音完整匹配\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_拼音完全匹配) ? "true" : "false";
    JSON += ",\"同音别字容错\":";
    JSON += std::to_string(设置.同音别字容错);
    JSON += ",\"支持星号\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_星号) ? "true" : "false";
    JSON += ",\"支持问号\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_问号) ? "true" : "false";
    JSON += ",\"匹配全角\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_全半角) ? "true" : "false";
    JSON += ",\"简繁互搜\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_简繁) ? "true" : "false";
    JSON += ",\"区分大小写\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_区分大小写) ? "true" : "false";
    JSON += ",\"英文混合缩写\":";
    JSON += (设置.掩码 & 迅捷搜::匹配::掩码_英文缩写) ? "true" : "false";
    JSON += ",\"且\":\"";
    JSON += JSON转义(std::string(1, 设置.且));
    JSON += "\",\"或\":\"";
    JSON += JSON转义(std::string(1, 设置.或));
    JSON += "\"";
    布尔("删搜索词首尾空", 设置.删搜索词首尾空);
    布尔("搜索词为空时显示所有文件", 设置.搜索词为空时显示所有文件);
    JSON += "}";
    return 置文本(JSON);
}

XJS_API BOOL XJS_CALL xjs_result_SetSearchSettings(xjs_result* result, const char* json) {
    if (!结果可用(result) || json == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);  // P2-26 / vpkg_API.cpp:5939-6058：null 置 30
        return FALSE;
    }
    迅捷搜::公共::JSON值 根;
    std::string 错误;
    if (!迅捷搜::公共::解析JSON(json, 根, 错误) ||
        根.类型 != 迅捷搜::公共::JSON类型::对象) {
        置错误码(XJS_ERROR_INVALID_ARG);  // 解析失败同样置 30
        return FALSE;
    }
    auto& 设置 = result->对象.m_搜索设置;
    std::uint32_t 掩码 = 设置.掩码;
    auto 改位 = [&](const char* 键, std::uint32_t 位) {
        if (const auto* 值 = 根.取(键); 值 != nullptr && 值->类型 == 迅捷搜::公共::JSON类型::布尔) {
            if (值->布尔) {
                掩码 |= 位;
            } else {
                掩码 &= ~位;
            }
        }
    };
    改位("支持首拼", 迅捷搜::匹配::掩码_拼音首字母);
    改位("支持全拼", 迅捷搜::匹配::掩码_拼音全拼);
    改位("拼音完整匹配", 迅捷搜::匹配::掩码_拼音完全匹配);
    改位("支持星号", 迅捷搜::匹配::掩码_星号);
    改位("支持问号", 迅捷搜::匹配::掩码_问号);
    改位("匹配全角", 迅捷搜::匹配::掩码_全半角);
    改位("简繁互搜", 迅捷搜::匹配::掩码_简繁);
    改位("区分大小写", 迅捷搜::匹配::掩码_区分大小写);
    改位("英文混合缩写", 迅捷搜::匹配::掩码_英文缩写);
    if (const auto* 值 = 根.取("同音别字容错");
        值 != nullptr && 值->类型 == 迅捷搜::公共::JSON类型::数字) {
        const auto 档 = 值->是整数 ? 值->整数值 : static_cast<std::int64_t>(值->数字);
        // P2-26：同音档原值透传，不钳制到 0..2。
        设置.同音别字容错 = static_cast<std::uint8_t>(档);
    }
    if (const auto* 值 = 根.取("且");
        值 != nullptr && 值->类型 == 迅捷搜::公共::JSON类型::字符串 && !值->字符串.empty()) {
        设置.且 = 值->字符串.front();
    }
    if (const auto* 值 = 根.取("或");
        值 != nullptr && 值->类型 == 迅捷搜::公共::JSON类型::字符串 && !值->字符串.empty()) {
        设置.或 = 值->字符串.front();
    }
    if (const auto* 值 = 根.取("删搜索词首尾空");
        值 != nullptr && 值->类型 == 迅捷搜::公共::JSON类型::布尔) {
        设置.删搜索词首尾空 = 值->布尔;
    }
    if (const auto* 值 = 根.取("搜索词为空时显示所有文件");
        值 != nullptr && 值->类型 == 迅捷搜::公共::JSON类型::布尔) {
        设置.搜索词为空时显示所有文件 = 值->布尔;
    }
    设置.掩码 = 掩码;
    return TRUE;
}

XJS_API void XJS_CALL xjs_result_SetSortField(xjs_result* result, const char* fieldName,
                                              BOOL ascending) {
    // 旧源 API:5393-5451：空结果静默返回；非法字段名置参数无效且不改排序状态。
    if (!结果可用(result) || fieldName == nullptr) {
        return;
    }
    // D-474：引擎内部线程内改排序会取消/join 搜索线程并重排，直接拒绝并置专码。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return;
    }
    // F-10① / API:5409-5443：遍历/加载中门禁在最前（静默返回、排序状态不变）；
    // 旧实现先 置排序字段 后碰引擎——状态被改而错误码 35，与原版"不改状态"不符。
    if (结果拦截遍历中(result->引擎)) {
        return;
    }
    // D-475：宿主回调持引擎读/写锁期间禁止改排序（排序可能取消并 join 搜索线程、
    // 或重建候选扫全库，持锁回调内做这些会与外层锁互等）。显式拒绝并置 73，状态不变。
    if (迅捷搜::接口::线程门禁::持引擎锁(result->引擎)) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return;
    }
    // 用户口径（2026-12-10）：API 传入不存在的排序字段不再报参数无效，重定向为“文件名”。
    // 宿主配置里的旧字段名/空串进到这里时，若直接拒绝，结果对象会停在默认“文件评分”，
    // 空查询无法直读库默认序（重建后表现为同步新增行插到列表最前）。nullptr 仍按参数无效。
    std::string_view 目标字段 = fieldName;
    if (!迅捷搜::结果::是否内建字段(目标字段)) {
        目标字段 = 迅捷搜::结果::排序名称(迅捷搜::结果::排序字段::文件名);
    }
    // 用户指正：同字段同方向重复设置直接无视——非默认字段的 构建排序候选 要拼数百万条
    // 完整路径，宿主启动恢复排序/重复点列头每次都重跑一遍就是启动/操作卡顿。
    if (result->对象.排序状态相同(目标字段, ascending != FALSE)) {
        return;
    }
    if (!result->对象.置排序字段(目标字段, ascending != FALSE)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return;
    }
    auto* engine = result->引擎;
    if (engine == nullptr) {
        return;
    }
    // 用户要求：设置排序时若正在搜索，先取消该轮；否则旧实现会等搜索结束/宿主看到旧顺序。
    if (engine->正在搜索.load(std::memory_order_relaxed) ||
        result->对象.是否正在搜索.load(std::memory_order_relaxed)) {
        const std::int32_t 指纹 = result->对象.m_用户输入.取本次搜索指纹();
        if (指纹 > 0) {
            (void)xjs_result_CancelSearch(result, 指纹, TRUE);
        } else {
            std::lock_guard<std::mutex> 搜索锁(engine->搜索线程锁);
            if (engine->当前搜索对象 == result) {
                if (engine->当前搜索任务) {
                    engine->当前搜索任务->已放弃.store(true, std::memory_order_relaxed);
                }
                if (engine->搜索任务组) {
                    engine->搜索任务组->停止执行();
                }
                if (engine->搜索线程.joinable() &&
                    engine->搜索线程.get_id() != std::this_thread::get_id()) {
                    engine->搜索线程.join();
                }
                engine->当前搜索对象 = nullptr;
                engine->正在搜索.store(false, std::memory_order_relaxed);
            }
        }
    }
    if (engine->数据库 == nullptr) {
        return;
    }
    // 用户追加（2026-12-10）：目标恰好是库默认查询序时，不能再用 是否匹配默认查询() 判——
    // 该回调只在 Query 里装配，Create 后第一次 SetSortField（启动恢复 / URL 排序 / 重建后
    // 首点列头）它还是空，会把默认序判成非默认，白扫全库建候选（5M 行 ~600ms~1s，
    // 候选数组另占约 19MB），重建后还与首次 Query 的惰性构建重复一次。
    // 默认序未构建（重建收尾/删除路径只重置）时先补建，否则下面的默认序分支进不去。
    auto* 默认序对象 = engine->默认查询序.get();
    const bool 目标即默认序 =
        默认序对象 != nullptr &&
        默认序对象->取默认排序字段() ==
            static_cast<std::int32_t>(迅捷搜::结果::取排序字段(目标字段)) &&
        默认序对象->取默认排序方式() == (ascending != FALSE);
    if (目标即默认序) {
        (void)迅捷搜::引擎::确保默认查询序已构建(engine, 10000);
    }
    // D-314：启动恢复排序字段时，宿主通常先 Create 一个空结果再 SetSortField。
    // 旧实现无论当前有没有可见行、无论新字段是否就是库默认查询序，都会走
    // 构建排序候选() 扫全库并排 600 万行；空结果上这笔开销纯属浪费，正是
    // “加载完成后卡住”的来源之一。
    // 1) 新排序 == 库默认查询序：默认序已在 Load 反序列化，直接拿它重排当前可见行，
    //    不再重建候选；当前无物化行时连重排都不需要，启动恢复默认排序为 0ms。
    // 2) 非默认排序：即使当前无物化行，也必须按当前字段/方向重建候选；候选留给下一次
    //    Query 使用。这里不能像默认序一样短路，否则 Query 会退化成默认评分序。
    result->对象.刷新查询顺序();
    if (默认序对象 != nullptr && 目标即默认序 && 默认序对象->已构建()) {
        if (result->对象.当前结果数组为空()) {
            return;
        }
        // 2026-12-14 扁平视图不再常驻：这里按段摊平一次临时快照（一次 20MB，出作用域即还），
        // 不再为"切回默认排序"而把视图永久物化进对象里。
        std::vector<std::int32_t> 默认序快照;
        if (engine->锁.加读锁(0)) {
            const std::size_t 默认序总数 = engine->默认查询序->条目总数();
            默认序快照.resize(默认序总数);
            if (默认序总数 != 0) {
                engine->默认查询序->复制范围(0, 默认序快照.data(), 默认序总数);
            }
            engine->锁.解读锁();
        } else {
            置错误码(XJS_ERROR_DB_BUSY);
            return;
        }
        if (!默认序快照.empty()) {
            result->对象.按候选序重排当前数组(默认序快照);
        }
        return;
    }
    // 小结果快路径（表头点击常见场景）：当前结果只有少量行且已有单文件评估器时，
    // 直接按新排序键原地重排当前数组，不扫全库构建/常驻候选序。
    // 候选序刚才已被 刷新查询顺序() 释放；下一次 Query 会走它既有的“非默认排序且候选为空”
    // 分支按需重建，当前列表与后续搜索口径都不变。
    constexpr std::size_t 小结果直接排序上限 = 8192;
    const auto 排序字段 = static_cast<迅捷搜::结果::排序字段>(result->对象.m_当前排序字段);
    if (可小结果直接排序字段(排序字段) &&
        result->对象.取结果数量() <= 小结果直接排序上限 &&
        engine->锁.加读锁(0)) {
        const bool 已排好 = result->对象.小结果直接排序(小结果直接排序上限);
        engine->锁.解读锁();
        if (已排好) {
            return;
        }
    }
    // 非默认排序不能走上面的空结果短路：必须按当前字段/方向重建候选，否则
    // 下一次 Query 会拿到空候选（或旧实现灌入的默认评分序），结果顺序仍是评分序。
    if (!engine->锁.加读锁(0)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return;
    }
    const auto 候选 = 构建排序候选(
        engine, static_cast<迅捷搜::结果::排序字段>(result->对象.m_当前排序字段),
        result->对象.m_排序_从小到大);
    engine->锁.解读锁();
    result->对象.置排序候选(std::vector<std::int32_t>(候选));
    // 用户验收要求：排序字段一改，当前列表立刻按新序显示；原版只更新候选序，
    // 要等宿主重新 Query 才看到变化，宿主没重搜时就会“设置排序没有任何反应”。
    result->对象.按候选序重排当前数组(候选);
}

XJS_API BOOL XJS_CALL xjs_result_SetSelectedFilter(xjs_result* result, const char* filterJson) {
    // 旧源 API:6416-6447：null 分类按 ["全部"]；遍历/加载中失败；写的是结果对象选中位图。
    if (!结果可用(result)) {
        return FALSE;
    }
    // 旧源 API:6416-6447 只拒绝“遍历/加载中”（数据库_遍历或加载中），
    // 不拒绝正在搜索：宿主选中分类后会紧接着重搜，搜索中的旧任务由 Query 自行换代。
    if (result->引擎 != nullptr &&
        (result->引擎->正在遍历 ||
         result->引擎->数据库状态 == XJS_DB_STATE_LOADING ||
         result->引擎->数据库状态 == XJS_DB_STATE_SCANNING)) {
        置错误码(result->引擎->数据库状态 == XJS_DB_STATE_LOADING ? XJS_ERROR_DB_BUSY
                                                                  : XJS_ERROR_SCANNING);
        return FALSE;
    }
    const std::string_view 分类 = filterJson != nullptr ? std::string_view(filterJson) : std::string_view("[\"全部\"]");
    return result->对象.置筛选标题(分类) ? TRUE : FALSE;
}

XJS_API const char* XJS_CALL xjs_result_GetSelectedFilter(xjs_result* result) {
    // 旧源 API:6448-6474：空结果/忙返回空文本；正常返回 JSON 数组。
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    // 旧源 API:6448-6474 只在“遍历/加载中”返回空；正在搜索不影响取标题。
    if (result->引擎 != nullptr &&
        (result->引擎->正在遍历 ||
         result->引擎->数据库状态 == XJS_DB_STATE_LOADING ||
         result->引擎->数据库状态 == XJS_DB_STATE_SCANNING)) {
        return 迅捷搜::公共::空文本;
    }
    return 置文本(result->对象.取筛选标题());
}

XJS_API const char* XJS_CALL xjs_result_GetFileTypeStats(xjs_result* result) {
    // 旧源 API:4508-4570：结果逐 ID 按数据库 文件类型 字段计数，名称/类型/后缀取引擎筛选器配置。
    if (!结果可用(result) || result->引擎 == nullptr || result->引擎->数据库 == nullptr) {
        return 迅捷搜::公共::空文本;
    }
    auto* 引擎 = result->引擎;
    // F-9 / API:4520-4535：仅拒 遍历或加载中（60/35）；无"正在搜索"门——
    // 原版搜索进行中可并发统计（共享读锁），重构旧加的搜索门收窄了宿主能力。
    if (结果拦截遍历中(引擎)) {
        return 迅捷搜::公共::空文本;
    }
    if (!引擎->锁.加读锁(0)) {
        return 迅捷搜::公共::空文本;
    }
    std::array<std::size_t, 迅捷搜::筛选器::文件筛选器::类型数> 计数{};
    const std::size_t 结果总数 = result->对象.取结果数量();
    计数[0] = 结果总数;  // “全部”按结果总数
    /* 按行号分块统计：每块各自顺序读 ID，累加到自己的局部计数；块间不共享、无锁，
       全部块结束后按块号汇总 —— 与逐条串行统计结果一致。
       行寻址只做一次（取行文件类型 直接读行内类型字节，不再走 取文件类型 的第二次寻址）。
       600 万行单线程要 ~150ms 且全程占着引擎读锁；分块并行后读锁占用缩到 ~20ms。 */
    constexpr std::size_t 块条数 = 32768;
    constexpr int 复制批量 = 4096;
    const std::size_t 块数 = 结果总数 == 0 ? 0 : (结果总数 + 块条数 - 1) / 块条数;
    if (块数 > 0) {
        auto* 数据库 = 引擎->数据库.get();
        constexpr std::size_t 类型槽数 = 迅捷搜::筛选器::文件筛选器::类型数;
        std::vector<std::array<std::size_t, 类型槽数>> 块计数(块数);
        for (auto &块 : 块计数) {
            块.fill(0);
        }
        const auto 统计一块 = [&](std::size_t 块号) {
            auto &局部 = 块计数[块号];
            std::array<std::int32_t, 复制批量> 批{};
            std::size_t 起点 = 块号 * 块条数;
            const std::size_t 终点 =
                (起点 + 块条数 < 结果总数) ? (起点 + 块条数) : 结果总数;
            while (起点 < 终点) {
                const std::size_t 本批 =
                    (终点 - 起点 < 复制批量) ? (终点 - 起点) : 复制批量;
                const int 取到 = result->对象.复制范围ID(
                    static_cast<int>(起点), 批.data(), static_cast<int>(本批));
                if (取到 <= 0) {
                    break;
                }
                for (int i = 0; i < 取到; ++i) {
                    const std::int32_t ID = 批[static_cast<std::size_t>(i)];
                    if (ID < 0) {
                        continue;
                    }
                    const std::uint8_t *行 = 数据库->取有效行地址(ID);
                    if (行 == nullptr) {
                        continue;
                    }
                    const std::size_t 类型 = 数据库->取行文件类型(行);
                    // 类型 0 是保留的“全部”槽，已在 计数[0] 写入结果总数；
                    // 未配置后缀的文件类型字节也是 0，不能再次累加到“全部”。
                    if (类型 > 0 && 类型 < 类型槽数) {
                        ++局部[类型];
                    }
                }
                起点 += static_cast<std::size_t>(取到);
            }
        };
        /* 搜索回调里（搜索线程本体 / 搜索并行工作线程，TLS 都是 XJS_THREAD_SEARCH）不能
           再往同一个搜索线程池派 TBB 任务：工作线程本身就属于这个 arena，嵌套投入会互相
           等任务。此时改走分块串行（结果不变）；外部线程（插件统计后台线程 / MCP 等）
           照旧走并行循环。 */
        if (块数 > 1 && 引擎->搜索线程池.已启动() &&
            !迅捷搜::接口::线程门禁::是搜索线程()) {
            迅捷搜::平台::任务组 组;
            迅捷搜::平台::并行循环(引擎->搜索线程池, 组, 0, 块数, 统计一块);
        } else {
            for (std::size_t 块号 = 0; 块号 < 块数; ++块号) {
                统计一块(块号);
            }
        }
        for (const auto &局部 : 块计数) {
            for (std::size_t 类型 = 0; 类型 < 类型槽数; ++类型) {
                计数[类型] += 局部[类型];
            }
        }
    }
    std::string JSON = "[";
    bool 首项 = true;
    引擎->筛选配置.遍历类型([&](const 迅捷搜::筛选器::类型成员& 成员) {
        if (!首项) JSON.push_back(',');
        首项 = false;
        JSON += "{\"名称\":\"";
        JSON += JSON转义(成员.名称);
        JSON += "\",\"类型\":";
        JSON += std::to_string(static_cast<unsigned>(成员.类型));
        if (!成员.后缀.empty()) {
            JSON += ",\"后缀\":\"";
            JSON += JSON转义(成员.后缀);
            JSON += "\"";
        }
        JSON += ",\"数量\":";
        JSON += std::to_string(计数[static_cast<std::size_t>(成员.类型)]);
        JSON.push_back('}');
    });
    JSON.push_back(']');
    引擎->锁.解读锁();
    return 置文本(JSON);
}

XJS_API const char* XJS_CALL xjs_result_GetAllFilter(xjs_result* result) {
    // 旧源 API:6475-6495：返回引擎筛选器配置 JSON（按类型字节升序）。
    if (!结果可用(result) || result->引擎 == nullptr) {
        return 迅捷搜::公共::空文本;
    }
    // 旧源 API:6475-6495 只在“遍历/加载中”返回空；正在搜索可正常取筛选器配置。
    if (result->引擎->正在遍历 ||
        result->引擎->数据库状态 == XJS_DB_STATE_LOADING ||
        result->引擎->数据库状态 == XJS_DB_STATE_SCANNING) {
        return 迅捷搜::公共::空文本;
    }
    return 置文本(result->引擎->筛选配置.取JSON());
}

XJS_API int XJS_CALL xjs_result_AddBoostPath(xjs_result* result, const char* Path, short delta_score) {
    // 旧源 API:6382-6398：空结果 -1；空路径/零分置参数无效并 -1；其余返回规则 ID。
    if (!结果可用(result)) {
        return -1;
    }
    if (Path == nullptr || delta_score == 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return -1;
    }
    return result->对象.m_评分排序.添加路径(Path, static_cast<std::int16_t>(delta_score));
}

XJS_API int XJS_CALL xjs_result_AddBoostExt(xjs_result* result, const char* Ext, short delta_score) {
    // 旧源 API:6399-6415：同一套校验；后缀原样保存，匹配期由调用方决定大小写口径。
    if (!结果可用(result)) {
        return -1;
    }
    if (Ext == nullptr || delta_score == 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return -1;
    }
    return result->对象.m_评分排序.添加后缀(Ext, static_cast<std::int16_t>(delta_score));
}

XJS_API int XJS_CALL xjs_result_RemoveFileId(xjs_result* result, const int* idArray, int count) {
    // P2-24 / API:5920-6053：遍历中拒绝；搜索中不拒绝，等引擎写锁（无限）后删。
    if (!结果可用(result)) {
        return 0;
    }
    // D-474：搜索线程（本体 + 并行工作线程）内禁止移除结果 ID；旧实现对并行工作线程
    // 会进 加写锁(0) 永久死锁。
    if (迅捷搜::接口::线程门禁::拒搜索线程()) {
        return 0;
    }
    auto* engine = result->引擎;
    // D-475：宿主回调持引擎读/写锁期间禁止移除结果 ID（搜索中要等写锁，持锁回调内会互等）。
    if (迅捷搜::接口::线程门禁::持引擎锁(engine)) {
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return 0;
    }
    // F-5：原版 API:5932 经 数据库_遍历或加载中（遍历=60、加载=35；持写锁豁免）。
    if (结果拦截遍历中(engine)) {
        return 0;
    }
    if (idArray == nullptr) {
        result->对象.清空搜索结果(false);
        return 0;
    }
    if (count <= 0) {
        return 0;
    }
    bool 持写锁 = false;
    if (engine != nullptr && engine->正在搜索 && !engine->锁.当前线程持写锁()) {
        // F-3 / API:517-532 判断能否写锁：持读线程（搜索线程回调）不能升级写锁
        // ——原版直接拒绝 35；重构旧做法 加写锁(0) 等读者清空，而自己就是读者 → 自锁死。
        if (engine->锁.当前线程持读锁()) {
            置错误码(XJS_ERROR_DB_BUSY);
            return 0;
        }
        持写锁 = engine->锁.加写锁(0);
        if (!持写锁) {
            置错误码(XJS_ERROR_DB_BUSY);
            return 0;
        }
    }
    const int 结果数 =
        static_cast<int>(result->对象.删除搜索ID(idArray, static_cast<std::size_t>(count)));
    if (持写锁) engine->锁.解写锁();
    return 结果数;
}

XJS_API int XJS_CALL xjs_result_ResetFileId(xjs_result* result, const int* idArray, int count) {
    // P2-24 / API:5971-6053：null 数组配成员数>0 置 30；遍历中拒绝；
    // 搜索中只要读锁即可（后写者胜），不升级写锁。
    if (!结果可用(result)) {
        return 0;
    }
    // D-474：搜索完成回调（搜索线程本体）内重置结果是典型用法，放行；只拦并行工作线程。
    if (迅捷搜::接口::线程门禁::拒搜索工作线程(result->引擎)) {
        return 0;
    }
    if (idArray == nullptr && count > 0) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    auto* engine = result->引擎;
    // F-5：原版 API:5995 经 数据库_遍历或加载中（遍历=60、加载=35；持写锁豁免）。
    if (结果拦截遍历中(engine)) {
        return 0;
    }
    bool 持读锁 = false;
    if (engine != nullptr && engine->正在搜索 && !engine->锁.当前线程持读锁() &&
        !engine->锁.当前线程持写锁()) {
        持读锁 = engine->锁.加读锁(0);
        if (!持读锁) {
            置错误码(XJS_ERROR_DB_BUSY);
            return 0;
        }
    }
    const int 结果数 = static_cast<int>(
        result->对象.重置搜索ID(idArray, count > 0 ? static_cast<std::size_t>(count) : 0));
    if (持读锁) engine->锁.解读锁();
    return 结果数;
}

XJS_API const char* XJS_CALL xjs_result_GetAllSortFieldArray(xjs_result* result) {
    // 旧源 API:5496-5581：只列数据库字段，顺序固定（0~9 按字段索引，别名按功能开关，
    // 扩展字段恒可用，文件编号单独按字段索引），遍历/加载中直接返回空数组。
    if (!结果可用(result)) {
        return 置文本("[]");
    }
    auto* engine = result->引擎;
    if (engine == nullptr) {
        return 置文本("[]");
    }
    if (engine->正在遍历.load(std::memory_order_relaxed) ||
        engine->数据库状态 == XJS_DB_STATE_SCANNING ||
        engine->数据库状态 == XJS_DB_STATE_LOADING) {
        return 置文本("[]");
    }
    const bool 需要加锁 = !engine->锁.当前线程持读锁();
    if (需要加锁 && !engine->锁.加读锁(0)) {
        return 置文本("[]");
    }

    const auto 有字段 = [engine](std::string_view 名称) {
        return engine->数据库字段表.取(名称) != nullptr;
    };
    std::vector<迅捷搜::结果::排序字段> 字段序列;
    字段序列.reserve(26);
    if (有字段(迅捷搜::存储::字段_文件评分)) 字段序列.push_back(迅捷搜::结果::排序字段::文件评分);
    if (有字段(迅捷搜::存储::字段_文件名索引)) 字段序列.push_back(迅捷搜::结果::排序字段::文件名);
    if (有字段(迅捷搜::存储::字段_父索引)) 字段序列.push_back(迅捷搜::结果::排序字段::父索引);
    if (有字段(迅捷搜::存储::字段_创建时间)) 字段序列.push_back(迅捷搜::结果::排序字段::创建时间);
    if (有字段(迅捷搜::存储::字段_修改时间)) 字段序列.push_back(迅捷搜::结果::排序字段::修改时间);
    if (有字段(迅捷搜::存储::字段_访问时间)) 字段序列.push_back(迅捷搜::结果::排序字段::访问时间);
    if (有字段(迅捷搜::存储::字段_文件大小)) 字段序列.push_back(迅捷搜::结果::排序字段::文件大小);
    if (有字段(迅捷搜::存储::字段_文件属性)) 字段序列.push_back(迅捷搜::结果::排序字段::文件属性);
    if (有字段(迅捷搜::存储::字段_文件类型)) 字段序列.push_back(迅捷搜::结果::排序字段::文件类型);
    if (engine->别名字段开启) 字段序列.push_back(迅捷搜::结果::排序字段::别名);

    字段序列.push_back(迅捷搜::结果::排序字段::扩展名);
    字段序列.push_back(迅捷搜::结果::排序字段::主文件名);
    字段序列.push_back(迅捷搜::结果::排序字段::父名称);
    字段序列.push_back(迅捷搜::结果::排序字段::任何父名称);
    字段序列.push_back(迅捷搜::结果::排序字段::父路径);
    字段序列.push_back(迅捷搜::结果::排序字段::文件路径);
    字段序列.push_back(迅捷搜::结果::排序字段::根目录);
    字段序列.push_back(迅捷搜::结果::排序字段::编号);
    字段序列.push_back(迅捷搜::结果::排序字段::是否为目录);
    if (有字段(迅捷搜::存储::字段_文件编号)) 字段序列.push_back(迅捷搜::结果::排序字段::文件编号);
    字段序列.push_back(迅捷搜::结果::排序字段::层数);
    字段序列.push_back(迅捷搜::结果::排序字段::子树文件数);
    字段序列.push_back(迅捷搜::结果::排序字段::子树目录数);
    字段序列.push_back(迅捷搜::结果::排序字段::子树条目数);
    字段序列.push_back(迅捷搜::结果::排序字段::直接子文件数);
    字段序列.push_back(迅捷搜::结果::排序字段::直接子目录数);

    std::string JSON = "[";
    bool 首项 = true;
    for (const auto 字段 : 字段序列) {
        if (!首项) {
            JSON += ",";
        }
        首项 = false;
        JSON += "\"";
        JSON += 迅捷搜::结果::排序名称(字段);
        JSON += "\"";
    }
    JSON += "]";
    if (需要加锁) engine->锁.解读锁();
    return 置文本(JSON);
}
