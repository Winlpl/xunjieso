// 接口/实现_数据库_别名.cpp
// 数据库别名读写与 JSON 批量导入导出；别名键展开只在本文件使用。
#include "实现_数据库_公共.h"
#include "../xunjieso.h"
#include "../引擎/别名维护.h"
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

namespace {

std::string 展开别名键(std::string 键) {
    auto 全替换 = [](std::string& 文本, std::string_view 旧串, std::string_view 新串) {
        std::size_t 位置 = 0;
        while ((位置 = 文本.find(旧串, 位置)) != std::string::npos) {
            文本.replace(位置, 旧串.size(), 新串);
            位置 += 新串.size();
        }
    };
    全替换(键, "<系统盘>", 迅捷搜::平台::系统盘别名值());
    const std::string 用户名 = 迅捷搜::平台::当前用户名();
    全替换(键, "<用户名>", 用户名);
    // Windows 口径（旧源 别名:250-262 / vpkg_别名.cpp:377-406）：键内 '/' 一律折成 '\'。
    // POSIX 反查（索引::取文件路径ID）只按 '/' 拆段，折 '\' 会让绝对路径键查不到行，不折。
    if (迅捷搜::平台::平台有盘符()) {
        for (char& 字符 : 键) {
            if (字符 == '/') 字符 = '\\';
        }
    }
    return 键;
}
}  // namespace


// 旧源 API:3785-3855：Alias 走别名索引；nullptr=删除，空串=写空别名，超长拒绝。
// P0-5：别名槽必须走查重的 新建（同名共享槽、引用 +1），替换/删除都要先退旧槽引用，
// 否则保存/加载与反复改别名会让引用只增不减，且同一别名文本散成多个槽。
XJS_API BOOL XJS_CALL xjs_db_SetAlias(xjs_engine* engine, int fileId, const char* alias) {
    if (!公开写闸(engine)) {
        return FALSE;
    }
    // P1-33 旧源 API:2924 / 数据库:8175：别名功能未开启时 Set 直接失败（err30）。
    if (!engine->别名字段开启) {
        置错误码(XJS_ERROR_INVALID_ARG);
        engine->锁.解写锁();
        return FALSE;
    }
    bool 成功 = false;
    if (行有效(engine, fileId)) {
        // 旧槽（若有）先退引用：删除与替换共用
        bool 有旧别名 = false;
        auto 退旧槽 = [&] {
            std::int32_t 旧槽 = -1;
            if (engine->别名索引.取(fileId, 旧槽) && 旧槽 >= 0) {
                engine->文件名池.删除引用(static_cast<std::size_t>(旧槽));
                有旧别名 = true;
            }
            engine->别名表.erase(fileId);
            engine->别名索引.移除(fileId);
        };
        if (alias == nullptr) {
            退旧槽();
            // 旧源：无别名可删时返回假。
            成功 = 有旧别名;
        } else {
            const std::size_t 长度 = std::strlen(alias);
            if (长度 <= XJS_ALIAS_MAX_BYTES) {
                // C 字符串边界只量一次长度：新建/别名表都复用该长度，
                // 避免 新建(alias) 与 别名表=alias 各再做一次 strlen（长别名白扫三遍）。
                const std::string_view 别名视图(alias, 长度);
                std::int32_t 旧槽 = -1;
                const bool 有旧槽 = engine->别名索引.取(fileId, 旧槽) && 旧槽 >= 0;
                const std::int32_t 别名槽 = engine->文件名池.新建(别名视图);  // 查重：同名共享槽，引用 +1
                if (别名槽 >= 0 && engine->别名索引.设置(fileId, 别名槽)) {
                    if (有旧槽) {
                        engine->文件名池.删除引用(static_cast<std::size_t>(旧槽));  // 替换：旧槽引用 -1（同槽则自抵消）
                    }
                    engine->别名表[fileId] = std::string(别名视图);
                    成功 = true;
                }
            }
        }
    }
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    engine->锁.解写锁();
    return 成功 ? TRUE : FALSE;
}

XJS_API const char* XJS_CALL xjs_db_GetAlias(xjs_engine* engine, int fileId) {
    if (engine == nullptr) return 空文本;
    // P1-33 旧源 API:3025：别名功能未开启时 Get 返回空串（err30）。
    if (!engine->别名字段开启) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 空文本;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    std::string 别名;
    if (行有效(engine, fileId)) {
        const auto 迭代 = engine->别名表.find(fileId);
        if (迭代 != engine->别名表.end()) 别名 = 迭代->second;
    }
    return 置文本(别名);
}

// 旧源 API:3929-4005：路径别名配置整体替换；可选同步现有库（只补无别名行，评分 +5）。
XJS_API BOOL XJS_CALL xjs_alias_SetAliasJSON(xjs_engine* engine, const char* alias_json,
                                              BOOL sync_existing_db, BOOL refresh_results) {
    if (engine == nullptr || alias_json == nullptr || *alias_json == '\0') {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    迅捷搜::公共::JSON值 根;
    std::string 错误;
    if (!迅捷搜::公共::解析JSON(alias_json, 根, 错误) ||
        根.类型 != 迅捷搜::公共::JSON类型::对象) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (!公开写闸(engine)) {
        return FALSE;
    }
    std::map<std::string, std::string> 新配置;
    for (std::size_t i = 0; i < 根.对象键.size() && i < 根.对象值.size(); ++i) {
        if (根.对象值[i].类型 != 迅捷搜::公共::JSON类型::字符串) continue;
        if (根.对象键[i].empty() || 根.对象值[i].字符串.empty()) continue;
        // P2-34：键存展开后的绝对形态（<系统盘>/<用户名> → 实际，/ → \）。
        新配置[展开别名键(根.对象键[i])] = 根.对象值[i].字符串;
    }
    // D-326 v3：`路径别名配置` 不随 Save/Load 持久化（决策日志：1625），每个新进程里它都从空开始，
    // 所以"新配置 != 内存旧配置"在任何启动中都恒真，不能拿它当"配置变了"的判据。
    // 真正决定默认查询序是否需要重建的，只有一件事：本次是否真的改写了已入库行（评分+5）。
    // 宿主启动时补发的 sync=TRUE 在别名早已回填完毕的库上一条都改不动 → 重建纯属白干（实测 2986ms）。
    engine->路径别名配置 = std::move(新配置);
    engine->路径别名匹配器.重建(engine->路径别名配置);
    (void)refresh_results;  // 结果行别名按导出时实时解析，无缓存可清
    bool 有旧行回填 = false;
    if (sync_existing_db && engine->别名字段开启) {
        // 旧源 枚举文件:1317-1372：按 ?/* 路径规则扫全库，只补无别名行，+5 分。
        有旧行回填 = 迅捷搜::引擎::同步应用路径别名到现有库(engine) > 0;
    }
    if (engine->默认查询序 != nullptr && engine->默认查询序->已构建() && 有旧行回填) {
        engine->默认查询序->刷新();
    }
    engine->锁.解写锁();
    return TRUE;
}

// 旧源 API:4006-4027：输出路径别名配置对象；路径保持调用方写入的绝对形态。
XJS_API const char* XJS_CALL xjs_alias_GetAliasJSON(xjs_engine* engine) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return 空文本;
    }
    std::string JSON = "{";
    bool 首项 = true;
    for (const auto& 项 : engine->路径别名配置) {
        if (!首项) JSON.push_back(',');
        首项 = false;
        JSON += "\"";
        JSON += JSON转义(项.first);
        JSON += "\":\"";
        JSON += JSON转义(项.second);
        JSON += "\"";
    }
    JSON += "}";
    return 置文本(JSON);
}

