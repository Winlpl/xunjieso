// 测试/自定义字段测试.cpp
// 自定义字段公开 API / 二进制落盘 / SQL 动态列 / NULL / 类型化结果读回回归。
#include "../xunjieso.h"
#include "../引擎/引擎对象.h"
#include "../SQL/SQL输出.h"
#include "../查询/搜索参数.h"
#include "../存储/自定义字段.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_断言 = 0;
int g_失败 = 0;

int 跑SQL(xjs_result* 结果, const char* sql) {
    int 指纹 = -1;
    std::thread 线程([&] { 指纹 = xjs_result_Query(结果, sql, 2, nullptr, TRUE); });
    线程.join();
    return 指纹;
}

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

bool 文本相等(const char* 甲, const char* 乙) {
    return 甲 != nullptr && 乙 != nullptr && std::strcmp(甲, 乙) == 0;
}

int 建行(xjs_engine* 引擎, const char* 名称, std::int64_t 大小, int 父ID) {
    auto* 库 = 引擎->数据库.get();
    const int ID = 库->分配ID();
    库->置文件名索引(ID, 引擎->文件名池.新建_唯一(名称));
    库->写字段(ID, 迅捷搜::存储::字段_文件类型,
               std::strstr(名称, ".") != nullptr ? 80 : 255);
    库->写字段(ID, 迅捷搜::存储::字段_父索引, 父ID);
    库->写字段(ID, 迅捷搜::存储::字段_文件大小, 大小);
    return ID;
}

}  // namespace

int main() {
    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr, "xjs_Create");
    if (引擎 == nullptr) return 1;
    const int 根 = 建行(引擎, "C:", 0, -1);
    const int 甲 = 建行(引擎, "a.txt", 100, 根);
    const int 乙 = 建行(引擎, "b.txt", 200, 根);
    const int 丙 = 建行(引擎, "c.txt", 300, 根);
    const int 空ID = 99;
    引擎->索引->重建根表与子链();
    引擎->索引已重建 = true;

    // ---- 字段定义与全部类型 setter/getter ----
    断言(xjs_field_Create(引擎, "颜色", XJS_FIELD_TYPE_INT) == TRUE, "Create 颜色");
    断言(xjs_field_Create(引擎, "喜欢", XJS_FIELD_TYPE_STRING) == TRUE, "Create 喜欢");
    断言(xjs_field_Create(引擎, "开关", XJS_FIELD_TYPE_BOOL) == TRUE, "Create 开关");
    断言(xjs_field_Create(引擎, "大数", XJS_FIELD_TYPE_INT64) == TRUE, "Create 大数");
    断言(xjs_field_Create(引擎, "小数", XJS_FIELD_TYPE_FLOAT) == TRUE, "Create 小数");
    断言(xjs_field_Create(引擎, "精确", XJS_FIELD_TYPE_DOUBLE) == TRUE, "Create 精确");
    断言(xjs_field_Create(引擎, "生日", XJS_FIELD_TYPE_DATE) == TRUE, "Create 生日");
    断言(xjs_field_Create(引擎, "闹钟", XJS_FIELD_TYPE_TIME) == TRUE, "Create 闹钟");
    断言(xjs_field_Create(引擎, "创建", XJS_FIELD_TYPE_DATETIME) == TRUE, "Create 创建");
    断言(xjs_field_Create(引擎, "颜色", XJS_FIELD_TYPE_INT) == FALSE, "重复 Create 拒绝");
    断言(xjs_field_Create(引擎, "坏类型", 99) == FALSE, "未知类型拒绝");
    断言(xjs_field_Exists(引擎, "颜色") == TRUE, "Exists 颜色");
    断言(xjs_field_Exists(引擎, "不存在") == FALSE, "Exists 不存在");
    断言(xjs_field_GetType(引擎, "颜色") == XJS_FIELD_TYPE_INT, "GetType INT");
    断言(xjs_field_GetType(引擎, "喜欢") == XJS_FIELD_TYPE_STRING, "GetType STRING");
    断言(xjs_field_GetType(引擎, "创建") == XJS_FIELD_TYPE_DATETIME, "GetType DATETIME");
    断言(xjs_field_GetType(引擎, "不存在") == XJS_FIELD_TYPE_UNKNOWN, "GetType 不存在");
    // 字段目录枚举
    断言(xjs_field_GetCount(引擎) == 9, "GetCount 字段枚举 9");
    断言(xjs_field_GetCount(nullptr) == -1, "GetCount 空引擎 -1");
    断言(文本相等(xjs_field_GetNameAt(引擎, 0), "颜色"), "GetNameAt(0)");
    断言(xjs_field_GetTypeAt(引擎, 0) == XJS_FIELD_TYPE_INT, "GetTypeAt(0)");
    断言(文本相等(xjs_field_GetNameAt(引擎, 8), "创建"), "GetNameAt(8)");
    断言(xjs_field_GetTypeAt(引擎, 8) == XJS_FIELD_TYPE_DATETIME, "GetTypeAt(8)");
    断言(文本相等(xjs_field_GetNameAt(引擎, -1), ""), "GetNameAt(-1) 空串");
    断言(文本相等(xjs_field_GetNameAt(引擎, 9), ""), "GetNameAt 越界空串");
    断言(xjs_field_GetTypeAt(引擎, 9) == XJS_FIELD_TYPE_UNKNOWN, "GetTypeAt 越界 UNKNOWN");

    断言(xjs_field_SetInt(引擎, "颜色", 甲, 42) == TRUE, "SetInt 甲");
    断言(xjs_field_SetInt(引擎, "颜色", 乙, -7) == TRUE, "SetInt 乙");
    断言(xjs_field_SetString(引擎, "喜欢", 甲, "喜欢", 6) == TRUE, "SetString 甲");
    断言(xjs_field_SetString(引擎, "喜欢", 乙, "", 0) == TRUE, "SetString 空串 乙");
    断言(xjs_field_SetBool(引擎, "开关", 甲, TRUE) == TRUE, "SetBool 甲");
    断言(xjs_field_SetBool(引擎, "开关", 乙, FALSE) == TRUE, "SetBool 乙 false");
    断言(xjs_field_SetInt64(引擎, "大数", 甲, 9000000000LL) == TRUE, "SetInt64 甲");
    断言(xjs_field_SetInt64(引擎, "大数", 乙, -9000000000LL) == TRUE, "SetInt64 乙");
    断言(xjs_field_SetFloat(引擎, "小数", 甲, 1.9f) == TRUE, "SetFloat 甲");
    断言(xjs_field_SetFloat(引擎, "小数", 乙, 1.1f) == TRUE, "SetFloat 乙");
    断言(xjs_field_SetDouble(引擎, "精确", 甲, 3.141592653589) == TRUE, "SetDouble 甲");
    断言(xjs_field_SetDouble(引擎, "精确", 乙, 2.5) == TRUE, "SetDouble 乙");
    断言(xjs_field_SetDate(引擎, "生日", 甲, 19723) == TRUE, "SetDate 甲");
    断言(xjs_field_SetDate(引擎, "生日", 乙, 19724) == TRUE, "SetDate 乙");
    断言(xjs_field_SetTime(引擎, "闹钟", 甲, 43200000) == TRUE, "SetTime 甲");
    断言(xjs_field_SetTime(引擎, "闹钟", 乙, 0) == TRUE, "SetTime 乙 0");
    断言(xjs_field_SetDateTime(引擎, "创建", 甲, 1700000000123LL) == TRUE, "SetDateTime 甲");
    断言(xjs_field_SetDateTime(引擎, "创建", 乙, 1700086400678LL) == TRUE, "SetDateTime 乙");

    断言(xjs_field_SetInt(引擎, "颜色", 空ID, 1) == FALSE, "Set 无效 ID 拒绝");
    断言(xjs_field_SetInt(引擎, "喜欢", 甲, 1) == FALSE, "Set 类型不匹配拒绝");
    断言(xjs_field_SetInt(引擎, "不存在", 甲, 1) == FALSE, "Set 字段不存在拒绝");
    断言(xjs_field_SetFloat(引擎, "小数", 甲, NAN) == FALSE, "SetFloat NaN 拒绝");
    断言(xjs_field_SetDouble(引擎, "精确", 甲, INFINITY) == FALSE, "SetDouble INF 拒绝");

    int 整数 = 0;
    断言(xjs_field_GetInt(引擎, "颜色", 甲, &整数) == TRUE && 整数 == 42, "GetInt 甲");
    断言(xjs_field_GetInt(引擎, "颜色", 乙, &整数) == TRUE && 整数 == -7, "GetInt 乙");
    断言(xjs_field_GetInt(引擎, "颜色", 丙, &整数) == FALSE, "GetInt 丙 无值返回假");
    整数 = 12345;
    断言(xjs_field_GetInt(引擎, "喜欢", 甲, &整数) == FALSE && 整数 == 12345,
         "GetInt 类型不匹配不改出参");
    const char* 文本 = nullptr;
    int 长度 = 0;
    断言(xjs_field_GetString(引擎, "喜欢", 甲, &文本, &长度) == TRUE && 长度 == 6 &&
             文本 != nullptr && std::memcmp(文本, "喜欢", 6) == 0,
         "GetString 甲");
    断言(xjs_field_GetString(引擎, "喜欢", 乙, &文本, &长度) == TRUE && 长度 == 0 &&
             文本 != nullptr,
         "GetString 空串非空指针");
    BOOL 布尔 = FALSE;
    断言(xjs_field_GetBool(引擎, "开关", 甲, &布尔) == TRUE && 布尔 == TRUE, "GetBool 甲");
    断言(xjs_field_GetBool(引擎, "开关", 乙, &布尔) == TRUE && 布尔 == FALSE, "GetBool 乙");
    断言(xjs_field_GetBool(引擎, "开关", 丙, &布尔) == FALSE, "GetBool 丙 无值返回假");
    std::int64_t 长整数 = 0;
    断言(xjs_field_GetInt64(引擎, "大数", 甲, &长整数) == TRUE && 长整数 == 9000000000LL,
         "GetInt64 甲");
    float 单 = 0.0f;
    断言(xjs_field_GetFloat(引擎, "小数", 甲, &单) == TRUE && 单 == 1.9f, "GetFloat 甲");
    double 双 = 0.0;
    断言(xjs_field_GetDouble(引擎, "精确", 甲, &双) == TRUE && 双 == 3.141592653589,
         "GetDouble 甲");
    int 日 = 0;
    断言(xjs_field_GetDate(引擎, "生日", 甲, &日) == TRUE && 日 == 19723, "GetDate 甲");
    int 时 = 0;
    断言(xjs_field_GetTime(引擎, "闹钟", 甲, &时) == TRUE && 时 == 43200000, "GetTime 甲");
    std::int64_t 时间 = 0;
    断言(xjs_field_GetDateTime(引擎, "创建", 甲, &时间) == TRUE && 时间 == 1700000000123LL,
         "GetDateTime 甲");
    断言(xjs_field_HasValue(引擎, "颜色", 甲) == TRUE, "HasValue 甲");
    断言(xjs_field_HasValue(引擎, "颜色", 丙) == FALSE, "HasValue 丙");
    断言(xjs_field_GetValueCount(引擎, "颜色") == 2, "GetValueCount 颜色");
    断言(xjs_field_GetValueCount(引擎, "不存在") == -1, "GetValueCount 不存在");
    int IDs[8] = {};
    断言(xjs_field_GetValueIDs(引擎, "颜色", IDs, 8) == 2 && IDs[0] == 甲 && IDs[1] == 乙,
         "GetValueIDs 升序");
    断言(xjs_field_GetValueIDs(引擎, "不存在", IDs, 8) == -1, "GetValueIDs 不存在");

    // 重命名保持值与类型；删除值/清空值；删除字段。
    断言(xjs_field_Rename(引擎, "颜色", "色调") == TRUE, "Rename 颜色->色调");
    断言(xjs_field_Exists(引擎, "颜色") == FALSE && xjs_field_Exists(引擎, "色调") == TRUE,
         "Rename 旧名消失");
    断言(xjs_field_GetInt(引擎, "色调", 甲, &整数) == TRUE && 整数 == 42, "Rename 值保留");
    断言(xjs_field_RemoveValue(引擎, "色调", 乙) == TRUE, "RemoveValue 乙");
    断言(xjs_field_HasValue(引擎, "色调", 乙) == FALSE, "RemoveValue 生效");
    断言(xjs_field_GetValueCount(引擎, "色调") == 1, "RemoveValue 计数");
    断言(xjs_field_ClearValues(引擎, "色调") == TRUE, "ClearValues 色调");
    断言(xjs_field_GetValueCount(引擎, "色调") == 0, "ClearValues 计数 0");
    断言(xjs_field_SetInt(引擎, "色调", 甲, 77) == TRUE, "Clear 后重设");

    // 稀疏 -> 稠密切换在独立引擎里用 3000 个有效行验证。
    {
        xjs_engine* 密集引擎 = xjs_Create();
        const int 密根 = 建行(密集引擎, "C:", 0, -1);
        std::vector<int> 密集IDs;
        密集IDs.reserve(3000);
        for (int i = 0; i < 3000; ++i) {
            char 名[32];
            std::snprintf(名, sizeof(名), "f%04d.txt", i);
            密集IDs.push_back(建行(密集引擎, 名, i, 密根));
        }
        密集引擎->索引->重建根表与子链();
        密集引擎->索引已重建 = true;
        断言(xjs_field_Create(密集引擎, "密集", XJS_FIELD_TYPE_INT) == TRUE, "Create 密集");
        for (int i = 0; i < 3000; ++i) {
            断言(xjs_field_SetInt(密集引擎, "密集", 密集IDs[static_cast<std::size_t>(i)], i * 2) == TRUE,
                 i == 0 ? "密集首条 SetInt" : "密集 SetInt");
        }
        int 密集计数 = xjs_field_GetValueCount(密集引擎, "密集");
        断言(密集计数 == 3000, "密集字段 3000 条");
        const auto& 密集字段表 = 密集引擎->自定义字段.全部字段();
        断言(密集字段表.size() == 1 && 密集字段表[0]->稠密 == true,
             "3000 条写入后自动切到稠密切换");
        断言(xjs_field_GetInt(密集引擎, "密集", 密集IDs[2500], &整数) == TRUE && 整数 == 5000,
             "稠密取值");
        for (int i = 0; i < 2950; ++i) {
            xjs_field_RemoveValue(密集引擎, "密集", 密集IDs[static_cast<std::size_t>(i)]);
        }
        断言(xjs_field_GetValueCount(密集引擎, "密集") == 50, "削回稀疏 50 条");
        断言(密集字段表.size() == 1 && 密集字段表[0]->稠密 == false,
             "删除后自动削回稀疏形态");
        断言(xjs_field_GetInt(密集引擎, "密集", 密集IDs[2999], &整数) == TRUE && 整数 == 5998,
             "削回稀疏取值");
        // 布尔稠密切换：稀疏 0/1 与稠密 1=假/2=真/0=无值 两种编码必须正确互转。
        断言(xjs_field_Create(密集引擎, "密集开关", XJS_FIELD_TYPE_BOOL) == TRUE, "Create 密集开关");
        for (int i = 0; i < 3000; ++i) {
            断言(xjs_field_SetBool(密集引擎, "密集开关", 密集IDs[static_cast<std::size_t>(i)], TRUE) == TRUE,
                 i == 0 ? "密集首条 SetBool" : "密集 SetBool");
        }
        const auto& 开关字段表 = 密集引擎->自定义字段.全部字段();
        断言(开关字段表.size() == 2 && 开关字段表[1]->稠密 == true, "3000 条布尔写入后切稠密");
        断言(xjs_field_GetBool(密集引擎, "密集开关", 密集IDs[2500], &布尔) == TRUE && 布尔 == TRUE,
             "稠密布尔 true 编码");
        {
            std::vector<std::uint8_t> 段;
            断言(密集引擎->自定义字段.序列化(段) == true, "稠密布尔序列化");
            迅捷搜::存储::自定义字段集 副本;
            断言(副本.反序列化(段.data(), 段.size()) == true, "稠密布尔反序列化");
            bool 副本值 = false;
            断言(副本.取布尔("密集开关", 密集IDs[2500], 副本值) && 副本值,
                 "稠密布尔落盘往返 true");
        }
        for (int i = 0; i < 3000; ++i) {
            断言(xjs_field_SetBool(密集引擎, "密集开关", 密集IDs[static_cast<std::size_t>(i)], FALSE) == TRUE,
                 "密集 SetBool false");
        }
        断言(xjs_field_GetBool(密集引擎, "密集开关", 密集IDs[2999], &布尔) == TRUE && 布尔 == FALSE,
             "稠密布尔 false 编码");
        断言(xjs_field_SetBool(密集引擎, "密集开关", 密集IDs[2950], FALSE) == TRUE, "稠密设 false 保留");
        断言(xjs_field_SetBool(密集引擎, "密集开关", 密集IDs[2999], TRUE) == TRUE, "稠密设 true");
        for (int i = 0; i < 2950; ++i) {
            xjs_field_RemoveValue(密集引擎, "密集开关", 密集IDs[static_cast<std::size_t>(i)]);
        }
        断言(开关字段表[1]->稠密 == false, "布尔删除后削回稀疏");
        断言(xjs_field_GetBool(密集引擎, "密集开关", 密集IDs[2950], &布尔) == TRUE && 布尔 == FALSE,
             "布尔稠密→稀疏 false 保持");
        断言(xjs_field_GetBool(密集引擎, "密集开关", 密集IDs[2999], &布尔) == TRUE && 布尔 == TRUE,
             "布尔稠密→稀疏 true 保持");
        xjs_Destroy(密集引擎);
    }
    // 字符串字典：死亡条目复用与压实；字段数量上限。
    {
        xjs_engine* 字引擎 = xjs_Create();
        const int 字根 = 建行(字引擎, "C:", 0, -1);
        字引擎->索引->重建根表与子链();
        字引擎->索引已重建 = true;
        断言(xjs_field_Create(字引擎, "标签", XJS_FIELD_TYPE_STRING) == TRUE, "字符串 Create");
        for (int i = 0; i < 40; ++i) {
            断言(xjs_field_SetString(字引擎, "标签", 字根, "复用", 6) == TRUE, "字典复用 Set");
            断言(xjs_field_RemoveValue(字引擎, "标签", 字根) == TRUE, "字典复用 Remove");
        }
        const auto& 字字段 = 字引擎->自定义字段.全部字段()[0];
        断言(字字段->字典死亡数 <= 1, "同文本复发复用死亡字典项");
        // 单行反复覆盖 600 个不同文本：死亡数到 256 且占比 ≥25% 时自动压实。
        for (int i = 0; i < 600; ++i) {
            char 值[32];
            std::snprintf(值, sizeof(值), "v%03d", i);
            断言(xjs_field_SetString(字引擎, "标签", 字根, 值, static_cast<int>(std::strlen(值))) == TRUE,
                 "字典压实 Set");
        }
        const auto& 压实后 = 字引擎->自定义字段.全部字段()[0];
        std::size_t 存活数 = 0;
        for (const auto& 项 : 压实后->字典) {
            if (!项.死亡) ++存活数;
        }
        断言(存活数 >= 1 && 存活数 <= 2, "单行覆盖后字典存活项含哨兵");
        断言(压实后->字典死亡数 < 256 && 压实后->字典.size() < 512,
             "字典自动压实已触发（死亡项未无限累积）");
        const auto 字分项 = 迅捷搜::引擎::统计引擎内存(字引擎);
        断言(字分项.自定义字段 > 0 && 字分项.合计() >= 字分项.自定义字段,
             "内存分项单列自定义字段并计入合计");
        断言(xjs_db_GetMemorySize(字引擎) >= static_cast<long long>(字分项.自定义字段),
             "xjs_db_GetMemorySize 包含自定义字段占用");
        const char* 字内存报告 = xjs_db_GetMemorySizeString(字引擎);
        断言(字内存报告 != nullptr && std::strstr(字内存报告, "自定义字段占用:") != nullptr &&
                 std::strstr(字内存报告, "字段数 1") != nullptr,
             "内存报告含自定义字段占用/字段数/条目数");
        xjs_Destroy(字引擎);
    }
    {
        xjs_engine* 上限引擎 = xjs_Create();
        上限引擎->索引->重建根表与子链();
        上限引擎->索引已重建 = true;
        bool 全成 = true;
        for (int i = 0; i < 4096; ++i) {
            char 名[32];
            std::snprintf(名, sizeof(名), "f%04d", i);
            if (xjs_field_Create(上限引擎, 名, XJS_FIELD_TYPE_INT) != TRUE) {
                全成 = false;
                break;
            }
        }
        断言(全成 && xjs_field_GetCount(上限引擎) == 4096, "字段数量上限 4096 可建满");
        断言(xjs_field_Create(上限引擎, "f4096", XJS_FIELD_TYPE_INT) == FALSE, "第 4097 个字段拒绝");
        xjs_Destroy(上限引擎);
    }
    // 单字段不设 65535 条目上限：可写入 10 万条，覆盖/删除正常。
    {
        迅捷搜::存储::自定义字段集 满集;
        断言(满集.创建("满", 迅捷搜::存储::字段类型_整数), "满集 Create");
        auto* 满字段 = 满集.全部字段()[0].get();
        bool 填满成功 = true;
        for (int i = 0; i < 100000; ++i) {
            if (!满字段->设置整数(i, i)) {
                填满成功 = false;
                break;
            }
        }
        断言(填满成功 && 满字段->条目数() == 100000, "每字段 10 万条可写入");
        std::int32_t 读值 = 0;
        断言(满字段->设置整数(99999, 42) == true && 满字段->取整数值(99999, 读值) && 读值 == 42,
             "10 万条覆盖已有条目允许");
        断言(满字段->删除文件(0) == true && 满字段->设置整数(100000, 7) == true,
             "删除一条后可补入新 ID");
        断言(满字段->条目数() == 100000 && 满字段->取整数值(100000, 读值) && 读值 == 7,
             "10 万条删除补位后条目数正确");
    }

    // ---- SQL 动态列 ----
    xjs_result* 结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr, "result Create");
    const int 指纹 = 跑SQL(
        结果,
        "SELECT FName, 喜欢, 色调, 大数, 小数, 开关, 创建 FROM alltable WHERE 色调 IS NOT NULL ORDER BY 色调 DESC");
    断言(指纹 > 0, "SQL Query 发起成功");
    断言(xjs_result_IsSQLAggregate(结果) == FALSE, "SQL 非聚合");
    断言(xjs_result_GetSQLFieldCount(结果) == 7, "SQL 7 列");
    断言(xjs_result_GetSQLRowCount(结果) == 1, "SQL 1 行（只有甲有 色调）");
    断言(xjs_result_GetSQLFieldType(结果, 0) == XJS_SQL_FIELD_TEXT, "列0 文本");
    断言(xjs_result_GetSQLFieldType(结果, 1) == XJS_SQL_FIELD_TEXT, "列1 喜欢 TEXT");
    断言(xjs_result_GetSQLFieldType(结果, 2) == XJS_SQL_FIELD_INT, "列2 色调 INT");
    断言(xjs_result_GetSQLFieldType(结果, 3) == XJS_SQL_FIELD_INT64, "列3 大数 INT64");
    断言(xjs_result_GetSQLFieldType(结果, 4) == XJS_SQL_FIELD_FLOAT, "列4 小数 FLOAT");
    断言(xjs_result_GetSQLFieldType(结果, 5) == XJS_SQL_FIELD_BOOL, "列5 开关 BOOL");
    断言(xjs_result_GetSQLFieldType(结果, 6) == XJS_SQL_FIELD_DATETIME, "列6 创建 DATETIME");
    断言(xjs_result_GetSQLBoolValue(结果, 5, 0) == TRUE, "SQL Bool 值");
    断言(xjs_result_GetSQLIsNull(结果, 2, 0) == FALSE, "色调 非 NULL");
    断言(xjs_result_GetSQLIntValue(结果, 2, 0) == 77, "SQL Int 值");
    断言(文本相等(xjs_result_GetSQLTextValue(结果, 1, 0), "喜欢"), "SQL Text 值");
    断言(xjs_result_GetSQLInt64Value(结果, 3, 0) == 9000000000LL, "SQL Int64 值");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(结果, 4, 0) - 1.9) < 1e-6, "SQL Float 值");
    断言(xjs_result_GetSQLInt64Value(结果, 6, 0) == 1700000000123LL, "SQL DateTime 值");

    // NULL 行输出与 IS NULL / IS NOT NULL / 类型过滤
    跑SQL(结果, "SELECT FName, 色调 FROM alltable WHERE 色调 IS NULL ORDER BY FName");
    断言(xjs_result_GetSQLRowCount(结果) == 3, "IS NULL 3 行（根+乙+丙）");
    断言(xjs_result_GetSQLIsNull(结果, 1, 0) == TRUE, "NULL 单元格 IsNull");
    // 比较条件命中与浮点比较
    跑SQL(结果, "SELECT FName, 小数 FROM alltable WHERE 小数 > 0 ORDER BY 小数");
    // 浮点比较与浮点排序（1.9 / 1.1 截断成整数会变同值，必须按浮点真值排序）
    跑SQL(结果, "SELECT FName FROM alltable WHERE 小数 > 1.5 ORDER BY 小数");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "浮点比较 > 1.5 只命中甲");
    跑SQL(结果, "SELECT FName, 小数 FROM alltable WHERE 小数 IS NOT NULL ORDER BY 小数 ASC");
    断言(xjs_result_GetSQLRowCount(结果) == 2 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "b.txt") &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 1), "a.txt"),
         "浮点 ORDER BY ASC 按真值");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 0) - 1.1) < 1e-6 &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 1) - 1.9) < 1e-6,
         "浮点排序行值");
    跑SQL(结果, "SELECT FName FROM alltable WHERE 喜欢 = '喜欢' AND 大数 > 0");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "文本 + int64 条件命中甲");

    // 文本时间/布尔/浮点常量折叠（含自定义 DATE/TIME/DATETIME 原单位域）
    跑SQL(结果, "SELECT FName FROM alltable WHERE 生日 = '2024-01-01'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "DATE 文本常量");
    跑SQL(结果, "SELECT FName FROM alltable WHERE 闹钟 = '12:00:00'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "TIME 文本常量 12:00:00");
    跑SQL(结果, "SELECT FName FROM alltable WHERE 闹钟 = '00:00:00'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "b.txt"),
         "TIME 文本常量 00:00:00");
    跑SQL(结果, "SELECT FName FROM alltable WHERE 创建 = '2023-11-14 22:13:20.123'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "DATETIME 文本常量含毫秒");
    跑SQL(结果, "SELECT FName FROM alltable WHERE 开关 = 'true'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "BOOL 文本常量 true");
    跑SQL(结果, "SELECT FName FROM alltable WHERE 小数 = '1.9'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "FLOAT 文本常量");

    // NULL 三值逻辑：UNKNOWN 不被 NOT 翻成真，OR 真值可压过 UNKNOWN
    跑SQL(结果, "SELECT FName FROM alltable WHERE NOT (色调 = 77)");
    断言(xjs_result_GetSQLRowCount(结果) == 0, "NOT UNKNOWN 不命中");
    跑SQL(结果, "SELECT FName FROM alltable WHERE NOT (色调 = 77) OR 小数 > 1.5");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "OR 真值压过 UNKNOWN");

    // 标量函数 NULL 三值语义：空串是合法值、NULL 传进 LOWER/SUBSTRING 仍为 UNKNOWN。
    跑SQL(结果, "SELECT FName FROM alltable WHERE COALESCE(喜欢, '缺') = '缺' ORDER BY FName");
    断言(xjs_result_GetSQLRowCount(结果) == 2, "COALESCE 仅 NULL 回退（空串不回退）");
    bool 回退含甲 = false, 回退含乙 = false;
    for (int r = 0; r < 2; ++r) {
        const char* 名 = xjs_result_GetSQLTextValue(结果, 0, r);
        if (文本相等(名, "a.txt")) 回退含甲 = true;
        if (文本相等(名, "b.txt")) 回退含乙 = true;
    }
    断言(!回退含甲 && !回退含乙, "COALESCE 空串与有值行不落回退");
    跑SQL(结果, "SELECT FName FROM alltable WHERE COALESCE(喜欢, FName) = 'c.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "c.txt"),
         "COALESCE 回退列语义");
    跑SQL(结果, "SELECT FName FROM alltable WHERE NOT (LOWER(喜欢) = 'x') ORDER BY FName");
    断言(xjs_result_GetSQLRowCount(结果) == 2, "NOT(LOWER(NULL)=...) 不命中 NULL 行");
    断言(文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt") &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 1), "b.txt"),
         "LOWER 三值仅保留非 NULL 行");

    // 全 NULL 组聚合输出 SQL NULL；COUNT 仍为 0
    跑SQL(结果,
          "SELECT SUM(大数), AVG(大数), MIN(大数), MAX(大数), COUNT(大数) FROM alltable WHERE FName = 'c.txt'");
    断言(xjs_result_GetSQLRowCount(结果) >= 1, "全 NULL 聚合有输出行");
    断言(xjs_result_GetSQLIsNull(结果, 0, 0) == TRUE && xjs_result_GetSQLIsNull(结果, 1, 0) == TRUE &&
             xjs_result_GetSQLIsNull(结果, 2, 0) == TRUE && xjs_result_GetSQLIsNull(结果, 3, 0) == TRUE,
         "全 NULL 组 SUM/AVG/MIN/MAX 输出 SQL NULL");
    断言(xjs_result_GetSQLInt64Value(结果, 4, 0) == 0, "全 NULL 组 COUNT=0");

    // 聚合与分组
    跑SQL(结果, "SELECT SUM(小数), AVG(小数), MIN(小数), MAX(小数), COUNT(小数), COUNT(*) FROM alltable");
    断言(xjs_result_GetSQLRowCount(结果) >= 1, "浮点聚合有输出");
    断言(xjs_result_GetSQLFieldType(结果, 0) == XJS_SQL_FIELD_DOUBLE, "SUM 浮点类型 DOUBLE");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(结果, 0, 0) - 3.0) < 1e-5, "SUM 浮点 = 3.0");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 0) - 1.5) < 1e-5, "AVG 浮点 = 1.5");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(结果, 2, 0) - 1.1) < 1e-5, "MIN 浮点 = 1.1");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(结果, 3, 0) - 1.9) < 1e-5, "MAX 浮点 = 1.9");
    断言(xjs_result_GetSQLInt64Value(结果, 4, 0) == 2, "COUNT(列) 忽略 NULL = 2");
    断言(xjs_result_GetSQLInt64Value(结果, 5, 0) == 4, "COUNT(*) 计入全部 = 4");
    跑SQL(结果, "SELECT COUNT(DISTINCT 小数), COUNT(DISTINCT 喜欢) FROM alltable");
    断言(xjs_result_GetSQLRowCount(结果) >= 1, "COUNT DISTINCT 有输出");
    断言(xjs_result_GetSQLInt64Value(结果, 0, 0) == 2, "COUNT DISTINCT 浮点不截断 = 2");
    断言(xjs_result_GetSQLInt64Value(结果, 1, 0) == 2, "COUNT DISTINCT 字符串计入空串 = 2");
    跑SQL(结果, "SELECT COUNT(*) FROM alltable HAVING AVG(小数) > 1.4");
    断言(xjs_result_GetSQLRowCount(结果) == 1 && xjs_result_GetSQLInt64Value(结果, 0, 0) == 4,
         "HAVING 浮点聚合比较");
    跑SQL(结果, "SELECT COUNT(*) FROM alltable WHERE 小数 >= 0");
    断言(xjs_result_IsSQLAggregate(结果) == TRUE, "聚合标志");
    断言(xjs_result_GetSQLRowCount(结果) == 1 && xjs_result_GetSQLInt64Value(结果, 0, 0) == 2,
         "浮点范围计数 2");
    跑SQL(结果, "SELECT 开关, COUNT(*) FROM alltable GROUP BY 开关");
    断言(xjs_result_GetSQLGroupCount(结果) >= 1, "按布尔字段分组");
    跑SQL(结果, "SELECT 小数, COUNT(*) FROM alltable WHERE 小数 IS NOT NULL GROUP BY 小数 ORDER BY 小数 DESC");
    断言(xjs_result_GetSQLGroupCount(结果) == 2, "按浮点字段分组 2 组（1.9/1.1 不合并）");
    断言(xjs_result_GetSQLFieldType(结果, 0) == XJS_SQL_FIELD_FLOAT, "分组列类型 FLOAT");
    断言(xjs_result_GetSQLRowCount(结果) >= 2 &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 0, 0) - 1.9) < 1e-6 &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 0, 1) - 1.1) < 1e-6,
         "浮点分组按键值输出与排序");
    跑SQL(结果, "SELECT 色调, COUNT(*) FROM alltable GROUP BY 色调 ORDER BY 色调 DESC");
    断言(xjs_result_GetSQLGroupCount(结果) == 2, "整数分组：77 与 NULL 分为两组");
    断言(xjs_result_GetSQLRowCount(结果) == 4, "分组逐成员展开：1 + 3 行");
    断言(xjs_result_GetSQLIntValue(结果, 0, 0) == 77, "整数分组键输出真实键值而非首成员ID");
    断言(xjs_result_GetSQLIsNull(结果, 0, 1) == TRUE, "NULL 分组键输出 SQL NULL");
    断言(xjs_result_GetSQLInt64Value(结果, 1, 1) == 3, "NULL 分组计数 3");
    跑SQL(结果, "SELECT 小数, COUNT(*) FROM alltable GROUP BY 小数 HAVING 小数 IS NULL");
    断言(xjs_result_GetSQLGroupCount(结果) == 1, "HAVING IS NULL 保留 1 组");
    跑SQL(结果, "SELECT 喜欢, COUNT(*) FROM alltable GROUP BY 喜欢");
    断言(xjs_result_GetSQLGroupCount(结果) == 3, "字符串分组：有值/空串/NULL 3 组");
    断言(xjs_result_GetSQLRowCount(结果) == 4, "字符串分组逐成员展开 4 行");
    bool 见有值 = false, 见空串 = false, 见空组 = false;
    for (int 行 = 0; 行 < 4; ++行) {
        const BOOL 是空 = xjs_result_GetSQLIsNull(结果, 0, 行);
        const std::int64_t 组计数 = xjs_result_GetSQLInt64Value(结果, 1, 行);
        if (是空 == TRUE) {
            见空组 = 见空组 || 组计数 == 2;  // 根 + 丙无值归同一 NULL 组
        } else if (文本相等(xjs_result_GetSQLTextValue(结果, 0, 行), "喜欢")) {
            见有值 = 见有值 || 组计数 == 1;
        } else if (文本相等(xjs_result_GetSQLTextValue(结果, 0, 行), "")) {
            见空串 = 见空串 || 组计数 == 1;
        }
    }
    断言(见有值, "字符串分组有值组独立且计数 1");
    断言(见空串, "自定义合法空串独立成组且不是 NULL");
    断言(见空组, "NULL 分组独立、输出 NULL 且计数 2");
    断言(xjs_result_IsSQLAggregate(结果) == TRUE && xjs_result_GetSQLIsNull(结果, 0, 0) == TRUE,
         "NULL 浮点分组键输出 NULL");
    // 全 NULL 组的 SUM/AVG/MIN/MAX 是 SQL NULL，HAVING 比较应为 UNKNOWN（既不保留，也不被 NOT 翻成真）。
    跑SQL(结果, "SELECT 开关, SUM(精确) FROM alltable GROUP BY 开关 HAVING SUM(精确) = 0");
    断言(xjs_result_GetSQLRowCount(结果) == 0, "全 NULL 组 HAVING SUM = 0 不命中");
    跑SQL(结果, "SELECT 开关, SUM(精确) FROM alltable GROUP BY 开关 HAVING NOT (SUM(精确) = 0)");
    断言(xjs_result_GetSQLRowCount(结果) == 2, "全 NULL 组 HAVING NOT 比较仍为 UNKNOWN，仅两个有值组命中");
    // 表达式分组键：自定义 DOUBLE 保留完整精度（不能被取整成 3/2 并组），NULL 经 COALESCE 回退 0。
    跑SQL(结果, "SELECT COALESCE(精确, 0) AS 浮键, COUNT(*) FROM alltable GROUP BY COALESCE(精确, 0)");
    断言(xjs_result_GetSQLGroupCount(结果) == 3, "表达式分组键：DOUBLE 精度不截断且 NULL 回退共 3 组");
    断言(xjs_result_GetSQLRowCount(结果) == 4, "表达式分组键逐成员展开 4 行");
    bool 见零组 = false, 见二点五组 = false, 见精确组 = false;
    for (int 行 = 0; 行 < 4; ++行) {
        const std::string 键文本 = xjs_result_GetSQLTextValue(结果, 0, 行);
        const std::int64_t 组计数 = xjs_result_GetSQLInt64Value(结果, 1, 行);
        if (键文本 == "0") 见零组 = 见零组 || 组计数 == 2;
        else if (键文本 == "2.5") 见二点五组 = 见二点五组 || 组计数 == 1;
        else 见精确组 = 见精确组 || 组计数 == 1;
    }
    断言(见零组 && 见二点五组 && 见精确组,
         "表达式分组键输出 0(2行)/2.5(1行)/精确值(1行) 三组");

    // SELECT 投影标量函数：自定义空串与 NULL 区分、NULL 传播、浮点 CAST 不截断。
    跑SQL(结果, "SELECT COALESCE(喜欢, '缺') AS 喜欢值 FROM alltable "
                "WHERE FName IN ('a.txt','b.txt','c.txt') ORDER BY FName");
    断言(xjs_result_GetSQLRowCount(结果) == 3, "COALESCE 投影 3 行");
    断言(文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "喜欢"), "COALESCE 投影有值行");
    断言(xjs_result_GetSQLIsNull(结果, 0, 1) == FALSE &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 1), ""),
         "COALESCE 投影保留自定义空串");
    断言(文本相等(xjs_result_GetSQLTextValue(结果, 0, 2), "缺"), "COALESCE 投影 NULL 回退");
    跑SQL(结果, "SELECT LOWER(喜欢), LENGTH(喜欢), CAST(精确 AS TEXT), NULLIF(喜欢, '喜欢') "
                "FROM alltable WHERE FName = 'c.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1, "NULL 标量投影 1 行");
    for (int c = 0; c < 4; ++c) {
        断言(xjs_result_GetSQLIsNull(结果, c, 0) == TRUE, "NULL 标量投影输出 SQL NULL");
    }
    跑SQL(结果, "SELECT NULLIF(喜欢, '喜欢') FROM alltable WHERE FName = 'a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 && xjs_result_GetSQLIsNull(结果, 0, 0) == TRUE,
         "NULLIF 相等时投影输出 SQL NULL");
    跑SQL(结果, "SELECT CAST(精确 AS TEXT) FROM alltable WHERE FName = 'b.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "2.5"),
         "CAST(DOUBLE AS TEXT) 保留小数");
    跑SQL(结果, "SELECT FName FROM alltable WHERE CAST(精确 AS TEXT) = '2.5'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "b.txt"),
         "WHERE CAST(DOUBLE AS TEXT) 按完整小数命中");
    跑SQL(结果, "SELECT DISTINCT CAST(小数 AS TEXT) FROM alltable WHERE 小数 IS NOT NULL");
    断言(xjs_result_GetSQLRowCount(结果) == 2, "DISTINCT CAST(FLOAT AS TEXT) 不按整数截断并组");
    跑SQL(结果, "SELECT DISTINCT COALESCE(喜欢, '缺') FROM alltable");
    断言(xjs_result_GetSQLRowCount(结果) == 3,
         "DISTINCT COALESCE 区分 NULL 回退/空串/有值三行");
    // D-476：NULLIF(自定义 NULL, 非匹配参数) 的投影是 SQL NULL，DISTINCT/集合去重键必须
    // 与投影同口径记 NULL；修复前去重键拿空串比较，会把 NULL 行和合法空串行并成一行。
    跑SQL(结果, "SELECT DISTINCT NULLIF(喜欢, 'x') AS v FROM alltable "
                "WHERE FName IN ('a.txt','b.txt','c.txt')");
    断言(xjs_result_GetSQLRowCount(结果) == 3, "DISTINCT NULLIF 区分 SQL NULL/空串/有值三行");
    bool 见空值行 = false, 见空串行 = false, 见喜欢行 = false;
    for (int 行 = 0; 行 < 3; ++行) {
        if (xjs_result_GetSQLIsNull(结果, 0, 行) == TRUE) {
            见空值行 = true;
        } else {
            const std::string 值 = xjs_result_GetSQLTextValue(结果, 0, 行);
            if (值.empty()) 见空串行 = true;
            else if (值 == "喜欢") 见喜欢行 = true;
        }
    }
    断言(见空值行 && 见空串行 && 见喜欢行, "DISTINCT NULLIF 三行分别落 NULL/空串/喜欢");
    // D-476：自定义文本列上的标量函数 ORDER BY 必须按函数值排序，不能退化成常量键 0。
    // 三行喜欢值：a.txt="喜欢"（键非空）、b.txt=""、c.txt=NULL(文本空)，升序 a.txt 必须最后。
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName IN ('a.txt','b.txt','c.txt') "
                "ORDER BY LOWER(喜欢) ASC");
    断言(xjs_result_GetSQLRowCount(结果) == 3 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 2), "a.txt"),
         "ORDER BY LOWER(自定义文本列) 按函数值排序（a.txt 最后）");

    // 紧凑计数路径不得吞掉自定义字段聚合（小数被取整 / 文本 MIN 被当整数 / NULL 当 0）。
    跑SQL(结果, "SELECT ID, SUM(小数) AS s FROM alltable GROUP BY ID ORDER BY ID");
    断言(xjs_result_GetSQLRowCount(结果) == 4, "按 ID 分组浮点 SUM 4 行");
    断言(xjs_result_GetSQLIsNull(结果, 1, 0) == TRUE, "全 NULL 组 SUM 输出 NULL");
    断言(xjs_result_GetSQLIsNull(结果, 1, 1) == FALSE &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 1) - 1.9) < 1e-5,
         "紧凑计数分组 SUM(FLOAT) 保留 1.9");
    断言(xjs_result_GetSQLIsNull(结果, 1, 2) == FALSE &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 2) - 1.1) < 1e-5,
         "紧凑计数分组 SUM(FLOAT) 保留 1.1");
    断言(xjs_result_GetSQLIsNull(结果, 1, 3) == TRUE, "无值组 SUM 输出 NULL");
    跑SQL(结果, "SELECT ID, MIN(喜欢) AS m FROM alltable GROUP BY ID ORDER BY ID");
    断言(xjs_result_GetSQLRowCount(结果) == 4, "按 ID 分组文本 MIN 4 行");
    断言(xjs_result_GetSQLIsNull(结果, 1, 0) == TRUE, "无值组文本 MIN 输出 NULL");
    断言(文本相等(xjs_result_GetSQLTextValue(结果, 1, 1), "喜欢"), "文本 MIN 保留有值组");
    断言(xjs_result_GetSQLIsNull(结果, 1, 2) == FALSE &&
             文本相等(xjs_result_GetSQLTextValue(结果, 1, 2), ""),
         "文本 MIN 保留自定义空串且非 NULL");
    断言(xjs_result_GetSQLIsNull(结果, 1, 3) == TRUE, "全 NULL 组文本 MIN 输出 NULL");

    // 紧凑多聚合/紧凑纯键在 LIMIT >= 组数时也必须按 ORDER BY 排序。
    跑SQL(结果, "SELECT ID, COUNT(ID) AS c, SUM(Size) AS s FROM alltable "
                "GROUP BY ID ORDER BY ID DESC LIMIT 999");
    断言(xjs_result_GetSQLRowCount(结果) == 4 &&
             std::stoll(xjs_result_GetSQLTextValue(结果, 0, 0)) >
                 std::stoll(xjs_result_GetSQLTextValue(结果, 0, 3)),
         "紧凑多聚合 LIMIT>=组数时 ORDER BY DESC 生效");
    跑SQL(结果, "SELECT FName FROM alltable GROUP BY FName ORDER BY FName DESC LIMIT 999");
    断言(xjs_result_GetSQLRowCount(结果) == 4 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "c.txt") &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 3), "C:"),
         "紧凑纯键 LIMIT>=组数时 ORDER BY DESC 生效");

    跑SQL(结果, "SELECT MD5(喜欢) AS h, COUNT(*) AS c FROM alltable GROUP BY MD5(喜欢)");
    断言(xjs_result_GetSQLRowCount(结果) == 2,
         "GROUP BY MD5(自定义文本) 不得把 NULL 行并进空串 MD5 组");

// 聚合 ORDER BY：自定义浮点 SUM 与文本 MIN 不能用整数累加槽当排序键。
    跑SQL(结果, "SELECT ID, SUM(小数) AS s FROM alltable GROUP BY ID ORDER BY SUM(小数) DESC");
    断言(xjs_result_GetSQLRowCount(结果) == 4,
         "聚合 ORDER BY SUM(FLOAT) 输出 4 组");
    断言(xjs_result_GetSQLIsNull(结果, 1, 0) == FALSE &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 0) - 1.9) < 1e-5,
         "ORDER BY SUM(FLOAT) 第一组为 1.9");
    断言(xjs_result_GetSQLIsNull(结果, 1, 1) == FALSE &&
             std::fabs(xjs_result_GetSQLDoubleValue(结果, 1, 1) - 1.1) < 1e-5,
         "ORDER BY SUM(FLOAT) 第二组为 1.1");
    跑SQL(结果, "SELECT ID, MIN(喜欢) AS m FROM alltable GROUP BY ID ORDER BY MIN(喜欢) DESC");
    断言(xjs_result_GetSQLRowCount(结果) == 4,
         "聚合 ORDER BY MIN(文本) 输出 4 组");
    断言(xjs_result_GetSQLIsNull(结果, 1, 0) == FALSE &&
             文本相等(xjs_result_GetSQLTextValue(结果, 1, 0), "喜欢"),
         "ORDER BY MIN(文本) 第一组为「喜欢」");

// SUBSTRING 口径：负/零起点折算长度，显式长度 0 与省略长度必须区分。
    跑SQL(结果, "SELECT SUBSTRING(FName, 0, 2) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a"),
         "SUBSTRING(FName,0,2) 越界起点折成长度 1");
    跑SQL(结果, "SELECT SUBSTRING(FName, 0, 1) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), ""),
         "SUBSTRING(FName,0,1) 长度为 0 返回空串");
    跑SQL(结果, "SELECT SUBSTRING(FName, 1, 0) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), ""),
         "SUBSTRING(FName,1,0) 显式长度 0 返回空串而非到文尾");
    跑SQL(结果, "SELECT SUBSTRING(FName, -10, 3) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), ""),
         "SUBSTRING(FName,-10,3) 越界长度为 0 返回空串");
    跑SQL(结果, "SELECT SUBSTRING(FName, 2) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), ".txt"),
         "SUBSTRING(FName,2) 省略长度仍到文尾");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(FName, 0, 2) = 'a'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "a.txt"),
         "WHERE SUBSTRING(FName,0,2) 与投影同口径取 a");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(FName, 0, 2) = 'a.'");
    断言(xjs_result_GetSQLRowCount(结果) == 0,
         "WHERE SUBSTRING(FName,0,2) 不再按 0 基直取 2 字节");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(FName, 1, 0) = ''");
    断言(xjs_result_GetSQLRowCount(结果) == 1,
         "WHERE SUBSTRING(FName,1,0)='' 显式长度 0 命中空串");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(FName, -10, 3) = ''");
    断言(xjs_result_GetSQLRowCount(结果) == 1,
         "WHERE SUBSTRING(FName,-10,3)='' 越界长度为 0 命中空串");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(FName, 2) = '.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1,
         "WHERE SUBSTRING 省略长度到文尾");

// UPPER(SUBSTRING(...)) 投影/去重必须按“先截子串再大写”，不能丢掉子串参数。
    跑SQL(结果, "SELECT UPPER(SUBSTRING(FName, 1, 1)) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "A"),
         "UPPER(SUBSTRING(FName,1,1)) 输出首字符 A");
    跑SQL(结果, "SELECT UPPER(SUBSTRING(FName, 2, 1)) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "."),
         "UPPER(SUBSTRING(FName,2,1)) 输出第二个字符 .");
    跑SQL(结果, "SELECT UPPER(SUBSTRING(FName, 1, 0)) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), ""),
         "UPPER(SUBSTRING(FName,1,0)) 显式长度 0 输出空串");
    跑SQL(结果, "SELECT UPPER(SUBSTRING(FName, 2)) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), ".TXT"),
         "UPPER(SUBSTRING(FName,2)) 省略长度截到文尾再大写");
    跑SQL(结果,
         "SELECT DISTINCT UPPER(SUBSTRING(FName, 2, 1)) AS s FROM alltable WHERE FName LIKE '%.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "."),
         "DISTINCT UPPER(SUBSTRING(FName,2,1)) 按截取后结果去重");

// SUBSTRING 按 UTF-8 字符计，不能把中文文件名/自定义文本按字节切坏。
    跑SQL(结果, "SELECT SUBSTRING(喜欢, 1, 1) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "喜"),
         "SUBSTRING(喜欢,1,1) 返回首个中文字符「喜」");
    跑SQL(结果, "SELECT SUBSTRING(喜欢, 2, 1) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "欢"),
         "SUBSTRING(喜欢,2,1) 返回第二个中文字符「欢」");
    跑SQL(结果, "SELECT SUBSTRING(喜欢, 2) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "欢"),
         "SUBSTRING(喜欢,2) 从第二个中文字符到文尾");
    跑SQL(结果, "SELECT UPPER(SUBSTRING(喜欢, 1, 1)) AS s FROM alltable WHERE FName='a.txt'");
    断言(xjs_result_GetSQLRowCount(结果) == 1 &&
             文本相等(xjs_result_GetSQLTextValue(结果, 0, 0), "喜"),
         "UPPER(SUBSTRING(喜欢,1,1)) 中文首字符不变");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(喜欢, 1, 1) = '喜'");
    断言(xjs_result_GetSQLRowCount(结果) == 1,
         "WHERE SUBSTRING(喜欢,1,1)='喜' 命中");
    跑SQL(结果, "SELECT FName FROM alltable WHERE FName='a.txt' AND SUBSTRING(喜欢, 2, 1) = '欢'");
    断言(xjs_result_GetSQLRowCount(结果) == 1,
         "WHERE SUBSTRING(喜欢,2,1)='欢' 命中");

    xjs_result_Destroy(结果);

    // ---- 删除字段定义 ----
    断言(xjs_field_Drop(引擎, "开关") == TRUE, "Drop 开关");
    断言(xjs_field_Exists(引擎, "开关") == FALSE, "Drop 后不存在");

    // ---- 文件 ID 删除与清库生命周期 ----
    {
        xjs_engine* 删引擎 = xjs_Create();
        auto* 删库 = 删引擎->数据库.get();
        const int 删根 = 删库->分配ID();
        删库->置文件名索引(删根, 删引擎->文件名池.新建_唯一("D:"));
        删库->写字段(删根, 迅捷搜::存储::字段_文件类型, 255);
        删库->写字段(删根, 迅捷搜::存储::字段_父索引, -1);
        const int 删目录 = 删库->分配ID();
        删库->置文件名索引(删目录, 删引擎->文件名池.新建_唯一("temp"));
        删库->写字段(删目录, 迅捷搜::存储::字段_文件类型, 255);
        删库->写字段(删目录, 迅捷搜::存储::字段_父索引, 删根);
        const int 删文件 = 删库->分配ID();
        删库->置文件名索引(删文件, 删引擎->文件名池.新建_唯一("x.log"));
        删库->写字段(删文件, 迅捷搜::存储::字段_文件类型, 80);
        删库->写字段(删文件, 迅捷搜::存储::字段_父索引, 删目录);
        删引擎->索引->重建根表与子链();
        (void)删引擎->索引->目录索引().重建();
        删引擎->索引已重建 = true;
        断言(xjs_field_Create(删引擎, "标签", XJS_FIELD_TYPE_STRING) == TRUE, "生命周期 Create");
        断言(xjs_field_SetString(删引擎, "标签", 删目录, "目录", 6) == TRUE, "生命周期 Set 目录");
        断言(xjs_field_SetString(删引擎, "标签", 删文件, "文件", 6) == TRUE, "生命周期 Set 文件");
        const std::string 删路径 = std::string("D:") + 迅捷搜::平台::路径分隔符() + "temp";
        断言(xjs_db_RemovePath(删引擎, 删路径.c_str()) == 2, "RemovePath 子树删除 2 行");
        断言(xjs_field_HasValue(删引擎, "标签", 删目录) == FALSE, "删目录后自定义值清除");
        断言(xjs_field_HasValue(删引擎, "标签", 删文件) == FALSE, "删文件后自定义值清除");
        // 新分配到同一槽位时不得读到残留值。
        const int 复用ID = 删库->分配ID();
        断言(复用ID == 删目录 || 复用ID == 删文件, "ID 槽复用");
        断言(xjs_field_HasValue(删引擎, "标签", 复用ID) == FALSE, "复用 ID 无残留值");
        xjs_Destroy(删引擎);
    }
    {
        xjs_engine* 清引擎 = xjs_Create();
        const int 清根 = 建行(清引擎, "C:", 0, -1);
        清引擎->索引->重建根表与子链();
        清引擎->索引已重建 = true;
        断言(xjs_field_Create(清引擎, "评分2", XJS_FIELD_TYPE_INT) == TRUE, "清库 Create");
        断言(xjs_field_SetInt(清引擎, "评分2", 清根, 5) == TRUE, "清库 Set");
        断言(xjs_db_Clear(清引擎) == TRUE, "xjs_db_Clear");
        断言(xjs_field_Exists(清引擎, "评分2") == TRUE, "清库保留字段定义");
        断言(xjs_field_GetValueCount(清引擎, "评分2") == 0, "清库清空字段值");
        xjs_Destroy(清引擎);
    }
    {
        xjs_engine* 零引擎 = xjs_Create();
        const int 零根 = 建行(零引擎, "C:", 0, -1);
        const int 零甲 = 建行(零引擎, "zero1.txt", 10, 零根);
        const int 零乙 = 建行(零引擎, "zero2.txt", 20, 零根);
        零引擎->索引->重建根表与子链();
        零引擎->索引已重建 = true;
        断言(xjs_field_Create(零引擎, "零点", XJS_FIELD_TYPE_FLOAT) == TRUE, "DISTINCT Create");
        断言(xjs_field_SetFloat(零引擎, "零点", 零甲, -0.0f) == TRUE &&
                 xjs_field_SetFloat(零引擎, "零点", 零乙, 0.0f) == TRUE,
             "DISTINCT Set -0.0/0.0");
        xjs_result* 零结果 = xjs_result_Create(零引擎);
        跑SQL(零结果, "SELECT DISTINCT 零点 FROM alltable WHERE 零点 IS NOT NULL");
        断言(xjs_result_GetSQLRowCount(零结果) == 1,
             "DISTINCT 自定义浮点 -0.0 与 0.0 归一为一行");
        跑SQL(零结果, "SELECT COUNT(*) FROM alltable GROUP BY 零点");
        断言(xjs_result_GetSQLGroupCount(零结果) == 2,
             "GROUP BY 自定义浮点 -0.0 与 0.0 合并同组（另含 NULL 组）");
        断言(xjs_field_SetFloat(零引擎, "零点", 零甲, 2.5f) == TRUE &&
                 xjs_field_SetFloat(零引擎, "零点", 零乙, 2.9f) == TRUE,
             "DISTINCT SetFloat 2.5/2.9");
        跑SQL(零结果, "SELECT DISTINCT 零点 FROM alltable WHERE 零点 IS NOT NULL");
        断言(xjs_result_GetSQLRowCount(零结果) == 2,
             "DISTINCT 自定义单精度 2.5/2.9 不按整数截断去重");
        断言(xjs_field_Create(零引擎, "空浮", XJS_FIELD_TYPE_DOUBLE) == TRUE &&
                 xjs_field_SetDouble(零引擎, "空浮", 零甲, 0.0) == TRUE,
             "DISTINCT 空浮 Create/Set 0.0（零乙无值）");
        跑SQL(零结果, "SELECT DISTINCT 空浮 FROM alltable");
        断言(xjs_result_GetSQLRowCount(零结果) == 2,
             "DISTINCT 自定义浮点 NULL 与 0.0 分成两行");
        断言(xjs_field_Create(零引擎, "大浮", XJS_FIELD_TYPE_DOUBLE) == TRUE &&
                 xjs_field_SetDouble(零引擎, "大浮", 零甲, 1e30) == TRUE,
             "CAST 饱和 Create/SetDouble");
        跑SQL(零结果, "SELECT CAST(大浮 AS BIGINT) FROM alltable WHERE FName = 'zero1.txt'");
        断言(xjs_result_GetSQLRowCount(零结果) == 1 &&
                 xjs_result_GetSQLInt64Value(零结果, 0, 0) == 9223372036854775807LL,
             "CAST 自定义超范围 DOUBLE 饱和为 INT64_MAX，不触发溢出 UB");
        xjs_result_Destroy(零结果);
        xjs_Destroy(零引擎);
    }

    // ---- bool 位图存储：跨 64 位字边界插入/删除/覆盖/落盘往返 ----
    {
        using 迅捷搜::存储::自定义字段集;
        auto 验布尔 = [](const 自定义字段集& 集, int id, bool 期望, const char* 说明) {
            bool 值 = !期望;
            断言(集.取布尔("位图开关", id, 值) && 值 == 期望, 说明);
        };
        自定义字段集 稀疏集;
        断言(稀疏集.创建("位图开关", 迅捷搜::存储::字段类型_布尔), "位图布尔 Create");
        const int 插入序列[] = {130, 0, 64, 63, 65, 127, 128, 129, 1, 126};
        for (int id : 插入序列) {
            断言(稀疏集.设布尔("位图开关", id, (id % 2) == 0), "位图稀疏跨字插入");
        }
        const auto* 稀疏字段 = 稀疏集.按名称找("位图开关");
        断言(稀疏字段 != nullptr && !稀疏字段->稠密 && 稀疏字段->布尔值位图.成员数() == 10,
             "位图稀疏形态与成员数");
        for (int id : 插入序列) 验布尔(稀疏集, id, (id % 2) == 0, "位图稀疏取值");
        断言(稀疏集.设布尔("位图开关", 64, false), "位图稀疏覆盖 true→false");
        验布尔(稀疏集, 64, false, "位图稀疏覆盖后 false");
        断言(稀疏集.设布尔("位图开关", 65, true), "位图稀疏覆盖 false→true");
        验布尔(稀疏集, 65, true, "位图稀疏覆盖后 true");
        const int 删除序列[] = {0, 63, 64, 127, 130};
        for (int id : 删除序列) 断言(稀疏集.删除值("位图开关", id), "位图稀疏跨字删除");
        断言(稀疏字段->布尔值位图.成员数() == 5, "位图稀疏删除后成员数");
        const int 余IDs[] = {1, 65, 126, 128, 129};
        const bool 余期望[] = {false, true, true, true, false};
        for (std::size_t i = 0; i < 5; ++i) 验布尔(稀疏集, 余IDs[i], 余期望[i], "位图稀疏删除后取值");
        断言(稀疏集.设布尔("位图开关", 64, true), "位图稀疏中间再插入");
        断言(稀疏集.设布尔("位图开关", 127, false), "位图稀疏高位再插入");
        验布尔(稀疏集, 64, true, "位图稀疏中间插入 true");
        验布尔(稀疏集, 127, false, "位图稀疏高位插入 false");
        std::vector<std::uint8_t> 稀疏段;
        断言(稀疏集.序列化(稀疏段), "位图稀疏序列化");
        自定义字段集 稀疏副本;
        断言(稀疏副本.反序列化(稀疏段.data(), 稀疏段.size()), "位图稀疏反序列化");
        const auto* 稀疏副本字段 = 稀疏副本.按名称找("位图开关");
        断言(稀疏副本字段 != nullptr && !稀疏副本字段->稠密 &&
                 稀疏副本字段->布尔值位图.成员数() == 7,
             "位图稀疏落盘往返形态");
        for (int id : 余IDs) 验布尔(稀疏副本, id, (id == 65 || id == 126 || id == 128) ? true : false, "位图稀疏往返旧值");
        验布尔(稀疏副本, 64, true, "位图稀疏往返中间插入 true");
        验布尔(稀疏副本, 127, false, "位图稀疏往返高位插入 false");

        自定义字段集 稠密集;
        断言(稠密集.创建("位图开关", 迅捷搜::存储::字段类型_布尔), "位图稠密 Create");
        bool 写入全对 = true;
        for (int id = 0; id < 200; ++id) {
            写入全对 = 写入全对 && 稠密集.设布尔("位图开关", id, (id % 3) == 0);
        }
        断言(写入全对, "位图稠密写入 200 条");
        const auto* 稠密字段 = 稠密集.按名称找("位图开关");
        断言(稠密字段 != nullptr && 稠密字段->稠密, "布尔位图自动切稠密");
        断言(稠密字段->位图.成员数() == 200 && 稠密字段->布尔值位图.成员数() == 200 &&
                 稠密字段->位图.统计置位() == 200 && 稠密字段->布尔值位图.统计置位() == 67,
             "位图稠密存在位/真值位置位数");
        for (int id : {0, 1, 63, 64, 127, 128, 198, 199}) {
            验布尔(稠密集, id, (id % 3) == 0, "位图稠密跨字取值");
        }
        断言(稠密集.设布尔("位图开关", 64, true), "位图稠密改真");
        验布尔(稠密集, 64, true, "位图稠密改真后取值");
        断言(稠密集.设布尔("位图开关", 0, false), "位图稠密改假保留存在");
        验布尔(稠密集, 0, false, "位图稠密改假后取值");
        断言(稠密集.有值("位图开关", 0), "位图稠密改假仍算有值");
        std::vector<std::uint8_t> 稠密段;
        断言(稠密集.序列化(稠密段), "位图稠密序列化");
        自定义字段集 稠密副本;
        断言(稠密副本.反序列化(稠密段.data(), 稠密段.size()), "位图稠密反序列化");
        const auto* 稠密副本字段 = 稠密副本.按名称找("位图开关");
        断言(稠密副本字段 != nullptr && 稠密副本字段->稠密 &&
                 稠密副本字段->位图.统计置位() == 200 && 稠密副本字段->布尔值位图.统计置位() == 67,
             "位图稠密落盘往返位图");
        验布尔(稠密副本, 0, false, "位图稠密往返 false 保留有值");
        验布尔(稠密副本, 64, true, "位图稠密往返改真值");
        for (int id = 0; id < 180; ++id) 断言(稠密集.删除值("位图开关", id), "位图稠密删除前 180 条");
        断言(稠密字段->稠密 == false, "布尔位图低密度削回稀疏");
        断言(稠密字段->布尔值位图.成员数() == 20, "位图削回稀疏成员数 20");
        for (int id = 180; id < 200; ++id) 验布尔(稠密集, id, (id % 3) == 0, "位图削回稀疏取值");
        std::vector<std::uint8_t> 削回段;
        断言(稠密集.序列化(削回段), "位图削回稀疏序列化");
        自定义字段集 削回副本;
        断言(削回副本.反序列化(削回段.data(), 削回段.size()), "位图削回稀疏反序列化");
        const auto* 削回复本字段 = 削回副本.按名称找("位图开关");
        断言(削回复本字段 != nullptr && !削回复本字段->稠密 && 削回复本字段->布尔值位图.成员数() == 20,
             "位图削回稀疏往返形态");
        for (int id = 180; id < 200; ++id) 验布尔(削回副本, id, (id % 3) == 0, "位图削回稀疏往返取值");

        // 稀疏 bool 跨多字删除：删除位偏移 != 0 时后续字必须整体右移，不能保留旧低位。
        {
            自定义字段集 跨字集;
            断言(跨字集.创建("位图开关", 迅捷搜::存储::字段类型_布尔), "跨字删除 Create");
            bool 写入全对 = true;
            for (int i = 0; i < 150; ++i) {
                写入全对 = 写入全对 && 跨字集.设布尔("位图开关", i * 1000, (i % 3) == 0);
            }
            断言(写入全对, "跨字删除写入 150 条稀疏 bool");
            const int 删下标[] = {65, 0, 129, 64, 128, 1, 63, 127};
            bool 已删[150] = {};
            bool 删除全对 = true;
            for (int idx : 删下标) {
                已删[idx] = true;
                删除全对 = 删除全对 && 跨字集.删除值("位图开关", idx * 1000);
            }
            const auto* 跨字段 = 跨字集.按名称找("位图开关");
            断言(删除全对 && 跨字段 != nullptr && !跨字段->稠密 && 跨字段->条目数() == 142 &&
                     跨字段->布尔值位图.成员数() == 142,
                 "跨字删除后保持稀疏且成员数正确");
            bool 取值全对 = true;
            for (int i = 0; i < 150; ++i) {
                if (已删[i]) continue;
                bool 值 = !((i % 3) == 0);
                取值全对 = 取值全对 && 跨字集.取布尔("位图开关", i * 1000, 值) && 值 == ((i % 3) == 0);
            }
            断言(取值全对, "跨字删除后余下 bool 值全部正确");
        }
    }

    // ---- 10 万条 bool 稠密位图落盘加载往返 ----
    {
        迅捷搜::存储::自定义字段集 大开关集;
        断言(大开关集.创建("大开关", 迅捷搜::存储::字段类型_布尔), "10 万 bool Create");
        bool 大写入全对 = true;
        for (int i = 0; i < 100000; ++i) {
            大写入全对 = 大写入全对 && 大开关集.设布尔("大开关", i, (i % 2) == 0);
        }
        std::vector<std::uint8_t> 大段;
        断言(大写入全对 && 大开关集.序列化(大段), "10 万 bool 序列化");
        迅捷搜::存储::自定义字段集 大副本;
        断言(大副本.反序列化(大段.data(), 大段.size()), "10 万 bool 反序列化");
        bool 读对 = 大副本.取条目数("大开关") == 100000;
        for (int i = 0; i < 100000 && 读对; ++i) {
            bool 值 = !((i % 2) == 0);
            读对 = 大副本.取布尔("大开关", i, 值) && 值 == ((i % 2) == 0);
        }
        const auto* 大字段 = 大副本.按名称找("大开关");
        断言(读对 && 大字段 != nullptr && 大字段->稠密 && 大字段->位图.统计置位() == 100000 &&
                 大字段->布尔值位图.统计置位() == 50000,
             "10 万 bool 落盘往返位图一致");
    }

    // ---- XJSF v2 畸形位图严格拒载 ----
    {
        using 迅捷搜::存储::自定义字段集;
        自定义字段集 校集;
        断言(校集.创建("损坏", 迅捷搜::存储::字段类型_布尔), "畸形位图 Create");
        for (int i = 0; i < 70; ++i) 校集.设布尔("损坏", i, (i % 2) == 0);
        const auto* 校字段 = 校集.按名称找("损坏");
        std::vector<std::uint8_t> 段;
        断言(校字段 != nullptr && 校字段->稠密 && 校集.序列化(段), "畸形位图序列化基准");
        const std::size_t 位图起点 = 16 + 19 + std::string("损坏").size();
        断言(段.size() == 位图起点 + 32, "畸形位图段布局 2+2 字");
        auto 拒载 = [](const std::vector<std::uint8_t>& 数据) {
            自定义字段集 副本;
            return !副本.反序列化(数据.data(), 数据.size());
        };
        std::vector<std::uint8_t> 坏段 = 段;
        坏段[位图起点 + 8] ^= 0x40u;  // 存在位图第二字 bit6（成员数 70 的尾部未用位）
        断言(拒载(坏段), "稠密存在位图尾部未用位非零拒载");
        坏段 = 段;
        坏段[位图起点 + 16 + 8] ^= 0x40u;  // 真值位图第二字尾部未用位
        断言(拒载(坏段), "稠密真值位图尾部未用位非零拒载");
        坏段 = 段;
        坏段[位图起点] ^= 0x02u;  // 清掉 id=1 的存在位（其真值位为 0），置位总数变 69
        断言(拒载(坏段), "稠密存在位图置位数与声明条数不符拒载");

        自定义字段集 间隙集;
        断言(间隙集.创建("间隙", 迅捷搜::存储::字段类型_布尔), "间隙位图 Create");
        for (int i = 0; i < 70; ++i) {
            if (i != 60) 间隙集.设布尔("间隙", i, (i % 2) == 0);
        }
        std::vector<std::uint8_t> 间隙段;
        断言(间隙集.序列化(间隙段) && 间隙段.size() == 位图起点 + 32, "间隙位图序列化基准");
        间隙段[位图起点 + 16 + 7] ^= 0x10u;  // 真值位图 bit60，但存在位 bit60 为 0
        断言(拒载(间隙段), "稠密真值位不是存在位子集拒载");

        自定义字段集 稀疏截集;
        断言(稀疏截集.创建("稀疏", 迅捷搜::存储::字段类型_布尔), "截断位图 Create");
        for (int i = 0; i < 10; ++i) 稀疏截集.设布尔("稀疏", i * 1000, (i % 2) == 0);
        std::vector<std::uint8_t> 截段;
        断言(稀疏截集.序列化(截段) && !截段.empty(), "截断位图序列化基准");
        截段.pop_back();
        断言(拒载(截段), "稀疏 bool 位图段截断拒载");

        自定义字段集 重复ID集;
        断言(重复ID集.创建("dup", 迅捷搜::存储::字段类型_整数), "重复 ID 基准 Create");
        断言(重复ID集.设整数("dup", 100, 7) && 重复ID集.设整数("dup", 200, 8), "重复 ID 基准写两条");
        断言(重复ID集.设整数("dup", 100, 9) && 重复ID集.取条目数("dup") == 2,
             "同一 ID 覆盖不增加条目数");
         const auto* 重复ID字段 = 重复ID集.按名称找("dup");
        断言(重复ID字段 != nullptr && 重复ID字段->稀疏ID.size() == 2 &&
                 重复ID字段->稀疏ID[0] == 100 && 重复ID字段->稀疏ID[1] == 200,
             "同一 ID 覆盖不产生重复稀疏 ID");
        std::vector<std::uint8_t> 重复段;
        断言(重复ID集.序列化(重复段), "重复 ID 基准序列化");
        // 16B 段头 + 19B 字段头 + 3B 名称 "dup" 后是两条 ID（4B/条）。
        重复段[42] = 100;
        重复段[43] = 0;
        重复段[44] = 0;
        重复段[45] = 0;
        断言(拒载(重复段), "XJSF 稀疏重复 ID 拒载");
    }

    // ---- 保存/加载 ----
    const std::filesystem::path 库路径 =
        std::filesystem::temp_directory_path() / "xjs_custom_field_test.dat";
    std::filesystem::remove(库路径);
    断言(xjs_db_Save(引擎, 库路径.string().c_str()) == TRUE, "xjs_db_Save");
    xjs_engine* 加载引擎 = xjs_Create();
    const int 加载状态 = xjs_db_Load(加载引擎, 库路径.string().c_str(), FALSE);
    断言(加载状态 == XJS_LOAD_OK, "xjs_db_Load 同步成功");
    断言(xjs_field_GetType(加载引擎, "色调") == XJS_FIELD_TYPE_INT, "加载后字段定义");
    断言(xjs_field_Exists(加载引擎, "开关") == FALSE, "加载后已删字段不存在");
    断言(xjs_field_GetValueCount(加载引擎, "生日") == 2, "加载后生日字段条数 2");
    xjs_result* 加载结果 = xjs_result_Create(加载引擎);
    跑SQL(加载结果, "SELECT 色调, 喜欢, 大数, 精确, 创建 FROM alltable WHERE FName = 'a.txt'");
    断言(xjs_result_GetSQLRowCount(加载结果) == 1, "加载后 SQL 命中 a.txt");
    断言(xjs_result_GetSQLIntValue(加载结果, 0, 0) == 77, "加载后 INT 值");
    断言(文本相等(xjs_result_GetSQLTextValue(加载结果, 1, 0), "喜欢"), "加载后 STRING 值");
    断言(xjs_result_GetSQLInt64Value(加载结果, 2, 0) == 9000000000LL, "加载后 INT64 值");
    断言(std::fabs(xjs_result_GetSQLDoubleValue(加载结果, 3, 0) - 3.141592653589) < 1e-9,
         "加载后 DOUBLE 值");
    断言(xjs_result_GetSQLInt64Value(加载结果, 4, 0) == 1700000000123LL, "加载后 DATETIME 值");
    xjs_result_Destroy(加载结果);

    xjs_Destroy(加载引擎);
    xjs_Destroy(引擎);
    std::filesystem::remove(库路径);
    std::printf("=== 自定义字段测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}