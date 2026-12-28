// 测试/结果导出测试.cpp
// 8-B result 组第一批：xjs_result 句柄生命周期 + 结果级 Lua 注册/注销 + output 统计列展示出口。
#include "../xunjieso.h"

#include "../结果/结果对象.h"
#include "../结果/结果对象.h"
#include "../引擎/引擎对象.h"
#include "../引擎/根指纹记录.h"
#include "../匹配/匹配掩码.h"
#include "../结果/排序类型.h"
#include "../存储/文件属性压缩.h"
#include "../存储/数据库镜像.h"
#include "../存储/行编码.h"
#include "../平台/平台.h"
#include "../查询/单文件评估.h"
#include "../存储/文件内容读取.h"
#include "../工具/时间戳.h"

namespace 迅捷搜::引擎 {
// 引擎对象.cpp 内部结果桥（Q-022 生产者接线用）；此处仅测试直接调用。
bool 通知结果单文件变化前(xjs_engine*, std::int32_t, int);
void 通知结果单文件变化后(xjs_engine*, std::int32_t, int);
}

#ifndef _WIN32
#include "../平台/Unix/盘符枚举_POSIX.h"
#include "../平台/平台.h"
#include "../工具/时间戳.h"
#else
#include <windows.h>
#include <shlwapi.h>
#endif

#include <cstdio>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

int g_加载回调次数 = 0;
int g_加载回调文件数 = -1;
std::atomic<int> g_加载开始次数{0};
std::atomic<int> g_加载开始先于完成{0};
int g_枚举分区次数 = 0;
std::string g_最近枚举分区;

struct 同步错误记录 {
    int 次数 = 0;
    std::string 路径;
    int 错误码 = 0;
    std::string 文本;
};

void XJS_CALL 同步错误回调(void* userData, xjs_engine*, const char* path, int errorCode,
                          const char* errorText) {
    auto* 记录 = static_cast<同步错误记录*>(userData);
    if (记录 == nullptr) return;
    ++记录->次数;
    记录->路径 = path != nullptr ? path : "";
    记录->错误码 = errorCode;
    记录->文本 = errorText != nullptr ? errorText : "";
}

void XJS_CALL 加载开始计数回调(void*, xjs_engine*) {
    ++g_加载开始次数;
}

void XJS_CALL 加载完成计数回调(void*, xjs_engine*, int fileCount) {
    if (g_加载开始次数.load() > 0) {
        g_加载开始先于完成.store(1);
    }
    ++g_加载回调次数;
    g_加载回调文件数 = fileCount;
}

void XJS_CALL 枚举分区计数回调(void*, xjs_engine*, const char* 分区) {
    ++g_枚举分区次数;
    if (分区 != nullptr) {
        g_最近枚举分区 = 分区;
    }
}

int XJS_CALL 遍历计数回调(xjs_engine*, int, void* userData, void*, void*) {
    ++*static_cast<int*>(userData);
    return XJS_TRAVERSE_CONTINUE;
}

int XJS_CALL 遍历停止回调(xjs_engine*, int, void*, void*, void*) {
    return XJS_TRAVERSE_STOP;
}

int XJS_CALL 假用户函数(void*) { return 0; }

int g_回调指纹 = -1;
std::string g_回调文本;
int g_回调数值[5] = {};
xjs_engine* g_创建回调引擎 = nullptr;
xjs_result* g_创建回调结果 = nullptr;
int g_图标询问次数 = 0;
int g_图标绘制次数 = 0;
int g_图标绘制长度 = 0;
int g_图标绘制文件ID = -1;
std::string g_图标回调信息;
int g_变化重置 = -1;

int XJS_CALL 结果变化回调(void* 用户数据, xjs_engine*, xjs_result*, BOOL 是否重置表项) {
    ++*static_cast<int*>(用户数据);
    g_变化重置 = 是否重置表项 ? 1 : 0;
    return 1;
}

int XJS_CALL 图标询问回调(void*, xjs_engine*, xjs_result*, int, int 文件ID, int, int,
                          const char* 回调信息) {
    ++g_图标询问次数;
    g_图标绘制文件ID = 文件ID;
    g_图标回调信息 = 回调信息 != nullptr ? 回调信息 : "";
    return 1;
}

void XJS_CALL 图标绘制回调(void*, xjs_engine*, xjs_result*, int, int 文件ID, int,
                          const void* 图标数据, int 图标长度, const char* 回调信息) {
    ++g_图标绘制次数;
    g_图标绘制文件ID = 文件ID;
    g_图标绘制长度 = 图标长度;
    g_图标回调信息 = 回调信息 != nullptr ? 回调信息 : "";
    (void)图标数据;
}

void XJS_CALL 结果创建回调(void* 用户数据, xjs_engine* 引擎, xjs_result* 结果) {
    ++*static_cast<int*>(用户数据);
    g_创建回调引擎 = 引擎;
    g_创建回调结果 = 结果;
}

int XJS_CALL 即将搜索回调(void* 用户数据, xjs_engine*, xjs_result*, int 指纹, const char* 搜索词) {
    ++*static_cast<int*>(用户数据);
    g_回调指纹 = 指纹;
    g_回调文本 = 搜索词 == nullptr ? "" : 搜索词;
    return 0;
}

int XJS_CALL 搜索过程回调(void* 用户数据, xjs_engine*, xjs_result*, const char* 搜索词) {
    ++*static_cast<int*>(用户数据);
    g_回调文本 = 搜索词 == nullptr ? "" : 搜索词;
    return 0;
}

int XJS_CALL 搜索完成回调(void* 用户数据, xjs_engine*, xjs_result*, int 指纹, const char* 搜索词,
                          BOOL 被丢弃) {
    ++*static_cast<int*>(用户数据);
    g_回调指纹 = 指纹;
    g_回调文本 = 搜索词 == nullptr ? "" : 搜索词;
    g_回调数值[0] = 被丢弃 ? 1 : 0;
    return 0;
}

int XJS_CALL 搜索失败回调(void* 用户数据, xjs_engine*, xjs_result*, int 指纹, const char* 错误JSON) {
    ++*static_cast<int*>(用户数据);
    g_回调指纹 = 指纹;
    g_回调文本 = 错误JSON == nullptr ? "" : 错误JSON;
    return 0;
}

int XJS_CALL 结果增量回调(void* 用户数据, xjs_engine*, xjs_result*, int 指纹, int 新增, int 累计,
                          int 已扫描, int 候选) {
    ++*static_cast<int*>(用户数据);
    g_回调指纹 = 指纹;
    g_回调数值[0] = 新增;
    g_回调数值[1] = 累计;
    g_回调数值[2] = 已扫描;
    g_回调数值[3] = 候选;
    return 0;
}

int XJS_CALL 内容片段回调(void* 用户数据, xjs_engine*, xjs_result*, int 指纹, int ID,
                          const char* 片段, int 片段长度, int 关键词偏移, int 关键词长度,
                          int 行号) {
    ++*static_cast<int*>(用户数据);
    g_回调指纹 = 指纹;
    g_回调文本.assign(片段, static_cast<std::size_t>(片段长度));
    g_回调数值[0] = ID;
    g_回调数值[1] = 关键词偏移;
    g_回调数值[2] = 关键词长度;
    g_回调数值[3] = 行号;
    return 0;
}

bool 等文本(const char* 实际, const char* 期望) {
    return 实际 != nullptr && std::strcmp(实际, 期望) == 0;
}

}  // namespace

int main() {
    using 迅捷搜::结果::Lua统计列集合;

    断言(xjs_result_Create(nullptr) == nullptr, "Create(NULL) 返回空");
    xjs_engine* 测试引擎 = xjs_Create();
    断言(测试引擎 != nullptr, "测试引擎 Create");
    断言(等文本(xjs_db_GetEnabledFields(测试引擎),
                "[\"文件名索引\",\"父索引\",\"文件类型\",\"文件编号\"]") &&
             测试引擎->数据库->行宽() == 17,
         "默认 schema 仅 4 必建字段 17B/行");
    // 旧源 数据库:1669-1698：可选字段按 AddField 注册才进字段表。
    // 本套件要覆盖全部可选字段行为，先按旧源顺序注册（返回 TRUE 由后续字段断言覆盖）。
    for (const char* 字段名 : {"文件大小", "修改时间", "文件评分", "文件属性", "创建时间", "访问时间"}) {
        xjs_db_AddField(测试引擎, 字段名, nullptr);
    }
    断言(测试引擎->数据库->行宽() == 42,
         "AddField 注册 6 可选字段后行宽 42（偏移随字段表重建）");
    int 创建回调计数 = 0;
    断言(xjs_SetCallback(测试引擎, XJS_EVENT_RESULT_CREATE, reinterpret_cast<const void *>(&结果创建回调), &创建回调计数) == TRUE,
         "注册结果创建回调");
    xjs_result* 句柄 = xjs_result_Create(测试引擎);
    断言(句柄 != nullptr, "Create 非空");
    断言(创建回调计数 == 1 && g_创建回调引擎 == 测试引擎 && g_创建回调结果 == 句柄,
         "Create 触发 RESULT_CREATE");
    断言(xjs_result_IsEffective(句柄) == TRUE, "IsEffective 新建=真");
    断言(xjs_ResultIsExist(测试引擎, 句柄) == TRUE, "ResultIsExist 登记后=真");
    断言(xjs_ResultIsExist(nullptr, 句柄) == FALSE, "ResultIsExist 空引擎=假");
    断言(xjs_GetCurrentSearchObject(测试引擎) == nullptr, "当前搜索结果 初始为空");
    断言(xjs_result_GetFingerprint(句柄) == 0, "指纹初值 0");
    断言(xjs_result_IsCompleted(句柄, 0) == TRUE, "完成态 0");
    断言(xjs_result_GetElapsed(句柄) == 0, "耗时初值 0");
    断言(xjs_result_GetXjsEngine(句柄) == 测试引擎, "GetXjsEngine 回原指针");

    // 结果数组夹具：11/22/33 三行（走真实 搜索完成 交换入口）
    std::vector<std::int32_t> ID数组{11, 22, 33};
    迅捷搜::SQL::SQL输出列表 空输出;
    句柄->对象.事件_搜索完成(ID数组, 0, 空输出);
    断言(xjs_result_GetCount(句柄) == 3, "GetCount 3 行");
    断言(xjs_result_GetFileId(句柄, 0) == 11, "GetFileId[0]");
    断言(xjs_result_GetFileId(句柄, 2) == 33, "GetFileId[2]");
    断言(xjs_result_GetFileId(句柄, 3) == -1, "GetFileId 越界 -1");
    断言(xjs_result_GetFileId(句柄, -1) == -1, "GetFileId 负索引 -1");
    断言(xjs_result_GetFileIdIndex(句柄, 22) == 1, "GetFileIdIndex 命中");
    断言(xjs_result_GetFileIdIndex(句柄, 99) == -1, "GetFileIdIndex 未命中 -1");
    int 复制全[4] = {};
    断言(xjs_result_CopyAllFileId(句柄, 复制全, 4) == 3, "CopyAll 全部 3");
    断言(复制全[0] == 11 && 复制全[2] == 33, "CopyAll 内容顺序");
    int 复制小[2] = {};
    断言(xjs_result_CopyAllFileId(句柄, 复制小, 2) == 2, "CopyAll 容量截断");
    断言(xjs_result_CopyAllFileId(句柄, nullptr, 2) == 0, "CopyAll 空缓冲 0");
    int 范围[3] = {};
    断言(xjs_result_CopyFileIdsByRange(句柄, 1, 范围, 3) == 2, "CopyRange 1.. 两个");
    断言(范围[0] == 22 && 范围[1] == 33, "CopyRange 内容");
    断言(xjs_result_CopyFileIdsByRange(句柄, 3, 范围, 3) == 0, "CopyRange 起始越界 0");
    断言(xjs_result_CopyFileIdsByRange(句柄, -1, 范围, 3) == 0, "CopyRange 负起点 0");

    断言(等文本(xjs_result_GetSortField(句柄), "文件评分"), "GetSortField 默认文件评分");
    断言(xjs_result_GetSortway(句柄) == FALSE, "GetSortway 默认降序");
    xjs_result_SetSortField(句柄, "文件大小", TRUE);
    断言(等文本(xjs_result_GetSortField(句柄), "文件大小") && xjs_result_GetSortway(句柄) == TRUE,
         "SetSortField 文件大小升序");
    xjs_result_SetSortField(句柄, "不存在的字段", FALSE);
    断言(等文本(xjs_result_GetSortField(句柄), "文件名") && xjs_result_GetSortway(句柄) == FALSE,
         "SetSortField 非法名重定向文件名");
    xjs_result_SetSortField(句柄, "文件评分", FALSE);
    断言(等文本(xjs_result_GetAllSortFieldArray(句柄),
                "[\"文件评分\",\"文件名\",\"文件夹\",\"创建时间\",\"修改时间\",\"访问时间\","
                "\"文件大小\",\"文件属性\",\"文件类型\",\"扩展名\",\"主文件名\",\"父名称\","
                "\"任何父名称\",\"父路径\",\"文件路径\",\"根目录\",\"编号\",\"是否为目录\","
                "\"文件编号\",\"层数\",\"子树文件数\",\"子树目录数\",\"子树条目数\","
                "\"直接子文件数\",\"直接子目录数\"]"),
         "GetAllSortFieldArray 默认 schema 25 个数据库字段");
    断言(等文本(xjs_result_GetSelectedFilter(句柄), "[\"全部\"]"), "GetSelectedFilter 默认全部");
    断言(xjs_result_SetSelectedFilter(句柄, "[\"图片\",\"视频\"]") == TRUE &&
             等文本(xjs_result_GetSelectedFilter(句柄), "[\"图片\",\"视频\"]"),
         "SetSelectedFilter 多选按类型升序回显");
    断言(xjs_result_SetSelectedFilter(句柄, "图片") == TRUE &&
             等文本(xjs_result_GetSelectedFilter(句柄), "[\"图片\"]"),
         "SetSelectedFilter 单名称兼容");
    断言(xjs_result_SetSelectedFilter(句柄, "[\"不存在\"]") == TRUE &&
             等文本(xjs_result_GetSelectedFilter(句柄), "[\"全部\"]"),
         "SetSelectedFilter 全未知回退全部");
    const std::string 全部筛选 = xjs_result_GetAllFilter(句柄);
    断言(全部筛选.find("\"名称\":\"全部\",\"类型\":0") != std::string::npos &&
             全部筛选.find("\"名称\":\"压缩包\",\"类型\":60") != std::string::npos &&
             全部筛选.find("\"名称\":\"文件夹\",\"类型\":255") != std::string::npos,
         "GetAllFilter 默认配置按类型升序");
    xjs_result_SetSelectedFilter(句柄, nullptr);
    断言(等文本(xjs_filter_GetFilterJSON(测试引擎), xjs_result_GetAllFilter(句柄)),
         "filter_GetFilterJSON 与 result_GetAllFilter 同源");
    {
        const std::string 默认筛选配置(xjs_filter_GetFilterJSON(测试引擎));
#if defined(_WIN32)
        const char* 快捷方式默认后缀 = "\"后缀\":\"LNK\"";
#elif defined(__APPLE__)
        const char* 快捷方式默认后缀 = "\"后缀\":\"WEBLOC\"";
#else
        const char* 快捷方式默认后缀 = "\"后缀\":\"DESKTOP\"";
#endif
        断言(默认筛选配置.find(快捷方式默认后缀) != std::string::npos,
             "默认快捷方式后缀按平台");
        断言(xjs_filter_SetFilterJSON(测试引擎,
                                      "[{\"名称\":\"程序\",\"类型\":99,\"后缀\":\"EXE,BAT\"}]", FALSE,
                                      FALSE) == TRUE &&
                 std::strstr(xjs_filter_GetFilterJSON(测试引擎), "\"程序\"") != nullptr &&
                 std::strstr(xjs_filter_GetFilterJSON(测试引擎), "EXE,BAT") != nullptr,
             "筛选器 SetFilterJSON 生效");
        断言(xjs_filter_SetFilterJSON(测试引擎, "not-json", FALSE, FALSE) == TRUE &&
                 xjs_filter_GetFilterJSON(测试引擎)[0] == '[' &&
                 xjs_filter_SetFilterJSON(nullptr, "[]", FALSE, FALSE) == FALSE,
             "筛选器 解析失败回退默认/空引擎");
         xjs_filter_SetFilterJSON(测试引擎, 默认筛选配置.c_str(), FALSE, FALSE);
    }
    断言(xjs_icon_GetPendingCount(测试引擎) == 0 && xjs_icon_GetPendingCount(nullptr) == 0,
         "图标队列待处理数 初值/空引擎");

    {
        const bool 是POSIX = 迅捷搜::平台::路径分隔符() == '/';
        const char 测试盘符 = 是POSIX ? '/' : 'C';
        const char* 期望盘符JSON = 是POSIX ? "[\"/\"]" : "[\"C:\"]";
        const char* 测试路径 = 是POSIX ? "/" : "C:";
        断言(std::strcmp(xjs_sync_GetMonitoredDrives(测试引擎), "[]") == 0 &&
                 xjs_sync_GetPendingCount(测试引擎) == 0 && xjs_sync_GetPendingCount(nullptr) == 0,
             "同步 初始空盘符/空队列");
        断言(xjs_sync_AddPath(测试引擎, 测试盘符) == TRUE &&
                 xjs_sync_AddPath(测试引擎, 测试盘符) == TRUE &&
                 xjs_sync_AddPath(测试引擎, '1') == FALSE &&
                 xjs_sync_AddPath(nullptr, 测试盘符) == FALSE,
             "同步 AddPath 规范化/重复/非法盘符");
        断言(xjs_sync_GetDriveAutoSync(测试引擎, 测试路径) == TRUE &&
                 xjs_sync_SetDriveAutoSync(测试引擎, 测试路径, FALSE) == TRUE &&
                 xjs_sync_GetDriveAutoSync(测试引擎, 测试路径) == FALSE &&
                 std::strstr(xjs_sync_GetMonitoredDrives(测试引擎), 测试路径) != nullptr &&
                 std::strstr(xjs_sync_GetActiveDrives(测试引擎), 测试路径) == nullptr &&
                 xjs_sync_SetDriveAutoSync(测试引擎, 测试路径, TRUE) == TRUE &&
                 xjs_sync_GetDriveAutoSync(测试引擎, 测试路径) == TRUE &&
                 std::strstr(xjs_sync_GetActiveDrives(测试引擎), 测试路径) != nullptr &&
                 xjs_sync_SetDriveAutoSync(nullptr, 测试路径, TRUE) == FALSE,
             "同步 按盘自动同步开关/关闭保留盘符记录/活动监听集");
        const char* 同步状态JSON = xjs_sync_GetDriveStatusJson(测试引擎);
        断言(同步状态JSON != nullptr &&
                 std::strstr(同步状态JSON, "\"待补齐\":") != nullptr &&
                 std::strstr(同步状态JSON, "\"断点\":") != nullptr &&
                 std::strstr(同步状态JSON, "\"USN错误码\":") != nullptr,
             "同步 状态 JSON 暴露待补齐/断点/错误码");
#ifndef _WIN32
        // POSIX 根是目录监听（非 USN）：关闭自动同步后必须标待补齐，不能静默从当前点续读。
        断言(std::strstr(同步状态JSON, "\"待补齐\":true") != nullptr,
             "同步 非 USN 关闭后标记待补齐");
#endif
        断言(std::strcmp(xjs_sync_GetMonitoredDrives(测试引擎), 期望盘符JSON) == 0 &&
                 xjs_sync_IsRunning(测试引擎) == TRUE,
             "同步 盘符 JSON/未 Start 也视为运行");
        断言(xjs_sync_Start(测试引擎) == TRUE && xjs_sync_RemovePath(测试引擎, 测试盘符) == TRUE &&
                 std::strcmp(xjs_sync_GetMonitoredDrives(测试引擎), "[]") == 0,
             "同步 Start/RemovePath");
        断言(xjs_sync_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_TEXT)[0] != '\0' &&
                 std::strstr(xjs_sync_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_TEXT), "取文件ID") != nullptr,
             "同步性能阶段文本");
        {
            const char* 同步统计JSON = xjs_sync_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_JSON);
            断言(同步统计JSON != nullptr &&
                     std::strstr(同步统计JSON, "\"节点\":[") != nullptr &&
                     std::strstr(同步统计JSON, "\"名称\":\"同步\"") != nullptr &&
                     std::strstr(同步统计JSON, "\"附注\":[") != nullptr &&
                     std::strstr(同步统计JSON, "同步完成=") != nullptr,
                 "同步性能阶段 JSON 节点/附注");
        }
        xjs_sync_ClearPerformanceText(测试引擎);
        断言(xjs_sync_SetPerformanceSwitch(测试引擎, FALSE) == TRUE &&
                 xjs_sync_IsPerformanceSwitch(测试引擎) == FALSE &&
                 xjs_sync_SetPerformanceSwitch(测试引擎, TRUE) == TRUE &&
                 xjs_sync_IsPerformanceSwitch(测试引擎) == TRUE &&
                 xjs_sync_SetPerformanceSwitch(nullptr, TRUE) == FALSE,
             "同步性能统计开关");
        xjs_sync_AddPath(测试引擎, 测试盘符);
        xjs_sync_Pause(测试引擎, TRUE);
        xjs_sync_Pause(测试引擎, FALSE);
        xjs_sync_AllStop(测试引擎, FALSE);
        // P1-7：GetMonitoredDrives 改读库内盘符表；原版 全部停止监视（src\文件同步更新:438-476）
        // 只停线程/清队列，不清盘符记录（重启还要按它恢复监视），故停后仍列出已登记盘符。
        断言(std::strcmp(xjs_sync_GetMonitoredDrives(测试引擎), 期望盘符JSON) == 0 &&
                 xjs_sync_IsRunning(测试引擎) == FALSE,
             "同步 AllStop 清盘符/停止");
        xjs_sync_Pause(nullptr, TRUE);
        xjs_sync_AllStop(nullptr, TRUE);
        xjs_sync_ClearPerformanceText(nullptr);
#ifndef _WIN32
        const auto 目录监听夹具 = std::filesystem::temp_directory_path() / "xjs_sync_dir_fixture";
        std::filesystem::remove_all(目录监听夹具);
        std::filesystem::create_directories(目录监听夹具);
        const std::string 目录监听文本 = 目录监听夹具.string();
        断言(xjs_sync_AddPathEx(测试引擎, 目录监听文本.c_str()) == TRUE &&
                 xjs_sync_AddPathEx(测试引擎, 目录监听文本.c_str()) == TRUE &&
                 xjs_sync_AddPathEx(测试引擎, "relative/path") == FALSE &&
                 xjs_sync_AddPathEx(nullptr, 目录监听文本.c_str()) == FALSE,
             "同步 AddPathEx 绝对目录/重复/相对路径");
        断言(std::strstr(xjs_sync_GetMonitoredDrives(测试引擎), 目录监听文本.c_str()) != nullptr,
             "同步 AddPathEx 登记进入监控路径 JSON");
        断言(xjs_sync_RemovePathEx(测试引擎, 目录监听文本.c_str()) == TRUE &&
                 std::strstr(xjs_sync_GetMonitoredDrives(测试引擎), 目录监听文本.c_str()) == nullptr,
             "同步 RemovePathEx 目录路径/退出监控 JSON");
        /* 关闭自动同步后监听已停，但盘符记录还在；移除索引/移除路径必须仍能删记录。 */
        const auto 关闭目录夹具 = std::filesystem::temp_directory_path() / "xjs_sync_dir_closed_fixture";
        std::filesystem::remove_all(关闭目录夹具);
        std::filesystem::create_directories(关闭目录夹具);
        const std::string 关闭目录文本 = 关闭目录夹具.string();
        断言(xjs_sync_AddPathEx(测试引擎, 关闭目录文本.c_str()) == TRUE &&
                 xjs_sync_SetDriveAutoSync(测试引擎, 关闭目录文本.c_str(), FALSE) == TRUE &&
                 xjs_sync_GetDriveAutoSync(测试引擎, 关闭目录文本.c_str()) == FALSE,
             "同步 关闭自动同步的目录保留盘符记录");
        断言(xjs_sync_RemovePathEx(测试引擎, 关闭目录文本.c_str()) == TRUE &&
                 std::strstr(xjs_sync_GetMonitoredDrives(测试引擎), 关闭目录文本.c_str()) == nullptr,
             "同步 关闭自动同步的目录仍可 RemovePathEx");
        std::filesystem::remove_all(关闭目录夹具);
        std::filesystem::remove_all(目录监听夹具);
#else
        // 同一磁盘只能使用一种监听方式：目录监听已存在时拒绝卷根监听，并通过引擎错误事件上报。
        断言(迅捷搜::平台::监听键模式冲突("C:", "C:\\Users") &&
                迅捷搜::平台::监听键模式冲突("C:\\Users", "C:") &&
                !迅捷搜::平台::监听键模式冲突("C:\\Users", "D:\\Users") &&
                !迅捷搜::平台::监听键模式冲突("C:\\Users", "C:\\ProgramData"),
             "监听键模式冲突 同盘双向拒绝/跨盘与同方式不冲突");
        const auto 冲突目录夹具 = std::filesystem::temp_directory_path() / "xjs_sync_conflict_fixture";
        std::filesystem::remove_all(冲突目录夹具);
        std::filesystem::create_directories(冲突目录夹具);
        const std::string 冲突目录文本 = 冲突目录夹具.string();
        同步错误记录 错误记录;
        断言(xjs_SetCallback(测试引擎, XJS_EVENT_SYNC_ERROR, 同步错误回调, &错误记录) != FALSE,
             "同步 注册引擎级错误事件回调");
        断言(xjs_sync_AddPathEx(测试引擎, 冲突目录文本.c_str()) == TRUE,
             "同步 冲突夹具 目录监听登记成功");
        xjs_ClearLastError(测试引擎);
        断言(xjs_sync_AddPath(测试引擎, 'C') == FALSE,
             "同步 同盘已有目录监听时拒绝卷根监听");
        断言(xjs_GetLastError(测试引擎) == XJS_ERROR_SYNC_CONFLICT,
             "同步 监听方式冲突返回错误码 62");
        断言(错误记录.次数 == 1 && 错误记录.错误码 == XJS_ERROR_SYNC_CONFLICT &&
                错误记录.路径 == "C:" && !错误记录.文本.empty(),
             "同步 监听方式冲突触发引擎级错误事件并携带目标路径/错误码/文本");
        断言(xjs_sync_RemovePathEx(测试引擎, 冲突目录文本.c_str()) == TRUE,
             "同步 冲突夹具 清理目录监听");
        xjs_SetCallback(测试引擎, XJS_EVENT_SYNC_ERROR, nullptr, nullptr);
        std::filesystem::remove_all(冲突目录夹具);
#endif
    }

    断言(xjs_result_AddBoostPath(句柄, "C:\\Temp\\a.txt", 5) == 1 &&
             xjs_result_AddBoostExt(句柄, "txt", -3) == 2,
         "AddBoostPath/AddBoostExt 规则ID递增");
    断言(xjs_result_AddBoostPath(句柄, "", 0) == -1 && xjs_result_AddBoostExt(句柄, nullptr, 3) == -1,
         "AddBoost 零分/空值拒绝");
    断言(xjs_result_AddBoostPath(nullptr, "C:\\A", 1) == -1, "AddBoostPath 空结果拒绝");
    断言(xjs_db_IsPerformanceSwitch(测试引擎) == TRUE && xjs_db_IsScanPerformanceSwitch(测试引擎) == TRUE &&
             xjs_db_IsDefaultQuerySave(测试引擎) == TRUE,
         "DB 三个开关默认开");
    断言(xjs_db_SetPerformanceSwitch(测试引擎, FALSE) == TRUE &&
             xjs_db_IsPerformanceSwitch(测试引擎) == FALSE,
         "SetPerformanceSwitch 写入/回读");
    断言(xjs_db_SetScanPerformanceSwitch(测试引擎, FALSE) == TRUE &&
             xjs_db_IsScanPerformanceSwitch(测试引擎) == FALSE,
         "SetScanPerformanceSwitch 写入/回读");
    断言(xjs_db_SetDefaultQuerySave(测试引擎, FALSE) == TRUE &&
             xjs_db_IsDefaultQuerySave(测试引擎) == FALSE,
         "SetDefaultQuerySave 写入/回读");
    断言(xjs_db_SetPerformanceSwitch(nullptr, FALSE) == FALSE &&
             xjs_db_IsPerformanceSwitch(nullptr) == FALSE,
         "DB 开关空引擎拒绝");
    断言(xjs_db_SetPerformanceSwitch(测试引擎, TRUE) == TRUE &&
             xjs_db_SetScanPerformanceSwitch(测试引擎, TRUE) == TRUE &&
             xjs_db_SetDefaultQuerySave(测试引擎, TRUE) == TRUE,
         "DB 开关恢复默认");
    断言(xjs_db_HasMeta(测试引擎, "k1") == FALSE &&
             等文本(xjs_db_GetMetaText(测试引擎, "k1"), ""),
         "Meta 不存在返回空");
    断言(xjs_db_SetMetaText(测试引擎, "k1", "v1") == TRUE &&
             xjs_db_HasMeta(测试引擎, "k1") == TRUE &&
             等文本(xjs_db_GetMetaText(测试引擎, "k1"), "v1"),
         "Meta 写入/存在/回读");
    断言(xjs_db_SetMetaText(测试引擎, "k1", "v2") == TRUE &&
             等文本(xjs_db_GetMetaText(测试引擎, "k1"), "v2"),
         "Meta 同键覆盖");
    断言(xjs_db_DelMeta(测试引擎, "k1") == TRUE &&
             xjs_db_HasMeta(测试引擎, "k1") == FALSE &&
             xjs_db_DelMeta(测试引擎, "k1") == FALSE,
         "Meta 删除/重删返回假");
    断言(xjs_db_SetMetaText(nullptr, "k", "v") == FALSE &&
             xjs_db_SetMetaText(测试引擎, nullptr, "v") == FALSE &&
             xjs_db_SetMetaText(测试引擎, "k", nullptr) == FALSE,
         "Meta 空引擎/空键/空值拒绝");
    断言(等文本(xjs_db_GetMetaText(nullptr, "k"), "") && xjs_db_HasMeta(测试引擎, nullptr) == FALSE &&
             xjs_db_DelMeta(测试引擎, nullptr) == FALSE,
         "Meta 空键读取/查询/删除拒绝");
    断言(等文本(xjs_db_GetExcludedDirs(测试引擎), "[]"), "排除目录默认空");
    if (迅捷搜::平台::路径分隔符() == '/') {
        断言(xjs_db_AddExcludedDir(测试引擎, "/tmp/xjs-excluded/ABC/") == TRUE &&
                 等文本(xjs_db_GetExcludedDirs(测试引擎), "[\"/tmp/xjs-excluded/ABC\"]"),
             "排除目录添加/去尾斜杠（POSIX 绝对路径）");
        断言(xjs_db_AddExcludedDir(测试引擎, "/tmp/xjs-excluded/ABC") == TRUE &&
                 等文本(xjs_db_GetExcludedDirs(测试引擎), "[\"/tmp/xjs-excluded/ABC\"]"),
             "排除目录重复添加幂等");
        断言(xjs_db_RemoveExcludedDir(测试引擎, "/tmp/xjs-excluded/ABC") == TRUE &&
                 等文本(xjs_db_GetExcludedDirs(测试引擎), "[]"),
             "排除目录移除");
        // D-160：POSIX 区分大小写，/tmp/xjs-excluded/abc 不是 ABC 的重复项。
        if (迅捷搜::平台::创建路径语义()->路径大小写敏感("/tmp/xjs-excluded")) {
            断言(xjs_db_AddExcludedDir(测试引擎, "/tmp/xjs-excluded/ABC") == TRUE &&
                     xjs_db_AddExcludedDir(测试引擎, "/tmp/xjs-excluded/abc") == TRUE &&
                     等文本(xjs_db_GetExcludedDirs(测试引擎),
                            "[\"/tmp/xjs-excluded/ABC\",\"/tmp/xjs-excluded/abc\"]"),
                 "排除目录 POSIX 大小写不同视为两个目录");
            断言(xjs_db_RemoveExcludedDir(测试引擎, "/tmp/xjs-excluded/abc") == TRUE &&
                     等文本(xjs_db_GetExcludedDirs(测试引擎), "[\"/tmp/xjs-excluded/ABC\"]"),
                 "排除目录 POSIX 精确移除小写项");
            断言(xjs_db_RemoveExcludedDir(测试引擎, "/tmp/xjs-excluded/ABC") == TRUE &&
                     等文本(xjs_db_GetExcludedDirs(测试引擎), "[]"),
                 "排除目录 POSIX 精确移除大写项");
        }
    } else {
        断言(xjs_db_AddExcludedDir(测试引擎, "d:\\ABC\\") == TRUE &&
                 等文本(xjs_db_GetExcludedDirs(测试引擎), "[\"D:\\\\ABC\"]"),
             "排除目录添加/盘符大写/去尾斜杠");
        断言(xjs_db_AddExcludedDir(测试引擎, "D:\\abc") == TRUE &&
                 等文本(xjs_db_GetExcludedDirs(测试引擎), "[\"D:\\\\ABC\"]"),
             "排除目录重复添加幂等");
        断言(xjs_db_RemoveExcludedDir(测试引擎, "d:\\abc") == TRUE &&
                 等文本(xjs_db_GetExcludedDirs(测试引擎), "[]"),
             "排除目录移除忽略大小写");
    }
    断言(xjs_db_AddExcludedDir(测试引擎, "relative\\dir") == FALSE &&
             xjs_db_AddExcludedDir(测试引擎, "") == FALSE &&
             xjs_db_AddExcludedDir(nullptr, "C:\\A") == FALSE,
         "排除目录非法路径/空路径/空引擎拒绝");
    断言(xjs_db_RemoveExcludedDir(测试引擎, "C:\\NOTLISTED") == FALSE &&
             xjs_db_RemoveExcludedDir(nullptr, "C:\\A") == FALSE,
         "排除目录移除未列出/空引擎返回假");
    auto* 库 = 测试引擎->数据库.get();
    断言(库 != nullptr && 库->槽数() == 0 && xjs_db_GetFileCount(测试引擎) == 0 &&
             xjs_db_GetFileCountEX(测试引擎) == 0,
         "数据库内存默认空");
    const int 目录ID = 库->分配ID();
    库->置文件名索引(目录ID, 测试引擎->文件名池.新建_唯一("C:"));
    库->写字段(目录ID, 迅捷搜::存储::字段_文件类型, 255);
    库->写字段(目录ID, 迅捷搜::存储::字段_父索引, -1);  // A-4/生产口径:盘符根父索引=-1(盘符入库器),自指行走原版重建不进根表
    const int 文件ID = 库->分配ID();
    库->置文件名索引(文件ID, 测试引擎->文件名池.新建_唯一("a.TXT"));
    库->写字段(文件ID, 迅捷搜::存储::字段_文件类型, 99);
    库->写字段(文件ID, 迅捷搜::存储::字段_父索引, 目录ID);
    库->写字段(文件ID, 迅捷搜::存储::字段_文件编号, 0x123456789LL);
    库->写字段(文件ID, 迅捷搜::存储::字段_文件大小, 123456);
    库->写字段(文件ID, 迅捷搜::存储::字段_修改时间, 11644473600LL + 111);
    库->写字段(文件ID, 迅捷搜::存储::字段_创建时间, 11644473600LL + 222);
    库->写字段(文件ID, 迅捷搜::存储::字段_访问时间, 11644473600LL + 333);
    库->写字段(文件ID, 迅捷搜::存储::字段_文件属性, 迅捷搜::存储::压缩文件属性(0x20));
    库->写字段(文件ID, 迅捷搜::存储::字段_文件评分, -5);
    const int 待删ID = 库->分配ID();
    库->置文件名索引(待删ID, 测试引擎->文件名池.新建_唯一("b.txt"));
    库->写字段(待删ID, 迅捷搜::存储::字段_文件类型, 80);
    库->写字段(待删ID, 迅捷搜::存储::字段_父索引, 目录ID);
    const int 子目录ID = 库->分配ID();
    库->置文件名索引(子目录ID, 测试引擎->文件名池.新建_唯一("docs"));
    库->写字段(子目录ID, 迅捷搜::存储::字段_文件类型, 255);
    库->写字段(子目录ID, 迅捷搜::存储::字段_父索引, 目录ID);
    const int 嵌套ID = 库->分配ID();
    库->置文件名索引(嵌套ID, 测试引擎->文件名池.新建_唯一("n.txt"));
    库->写字段(嵌套ID, 迅捷搜::存储::字段_文件类型, 80);
    库->写字段(嵌套ID, 迅捷搜::存储::字段_父索引, 子目录ID);
    // A-4：原版路径反查是纯链式定位（数据库:6026-6170）——手工建行的夹具与生产
    // 建库路径同口径地把 根表/子链/目录编号索引 建起来，否则路径反查/别名按路径
    // 应用（原版即返回 -1）无入口。
    测试引擎->索引->重建根表与子链();
    (void)测试引擎->索引->目录索引().重建();
    测试引擎->索引已重建 = true;
    断言(库->记录数量() == 5 && 库->槽数() == 5,
         "数据库记录数/槽数");
    断言(xjs_db_IsFileIdValid(测试引擎, 目录ID) == TRUE &&
             xjs_db_IsFileIdValid(测试引擎, 文件ID) == TRUE &&
             xjs_db_IsFileIdValid(测试引擎, 99) == FALSE,
         "文件ID有效性");
    断言(xjs_db_IsDir(测试引擎, 目录ID) == TRUE && xjs_db_IsDir(测试引擎, 文件ID) == FALSE,
         "目录判定");
    断言(xjs_db_GetFileSize(测试引擎, 文件ID) == 123456 &&
             xjs_db_GetFileSize(测试引擎, 99) == -1,
         "文件大小/无效ID");
    断言(xjs_db_GetModifyTime(测试引擎, 文件ID) == 111000 &&
             xjs_db_GetCreateTime(测试引擎, 文件ID) == 222000 &&
             xjs_db_GetAccessTime(测试引擎, 文件ID) == 333000,
         "修改/创建/访问时间（数据库 1601 秒 → Unix 毫秒）");
    断言(xjs_db_GetFileAttributes(测试引擎, 文件ID) == 0x20 &&
             xjs_db_GetFileType(测试引擎, 文件ID) == 99 &&
             xjs_db_GetFileNumber(测试引擎, 文件ID) == 0x123456789ULL,
         "文件属性/类型/编号");
    断言(xjs_db_GetParentDirectoryId(测试引擎, 文件ID) == 目录ID &&
             xjs_db_GetRating(测试引擎, 文件ID) == -5 &&
             xjs_db_GetParentDirectoryId(测试引擎, 99) == -1,
         "父目录ID/评分");
    库->释放ID(待删ID);
    断言(xjs_db_GetFileCount(测试引擎) == 4 && xjs_db_IsFileIdValid(测试引擎, 待删ID) == FALSE &&
             xjs_db_GetFileCountEX(测试引擎) == 5,
         "释放后记录数减/槽数不变");
    断言(xjs_db_IsParentSizeSync(测试引擎) == FALSE &&
             xjs_db_SetParentSizeSync(测试引擎, TRUE) == TRUE &&
             xjs_db_IsParentSizeSync(测试引擎) == TRUE &&
             xjs_db_SetParentSizeSync(测试引擎, FALSE) == TRUE,
         "上级目录大小同步开关");
    断言(xjs_db_GetEngineState(测试引擎) == XJS_DB_STATE_IDLE &&
             xjs_db_GetDatabaseVersion(测试引擎) == 1.46 &&
             xjs_db_GetDatabaseVersion(nullptr) == 0.0,
         "引擎状态/数据库版本");
    const char* 默认读取限制 = xjs_db_GetFileReadLimitJSON(测试引擎);
    const char* const 默认白名单文档扩展[] = {
        "*.doc",  "*.dot",  "*.docx", "*.docm", "*.dotx", "*.dotm", "*.xls",  "*.xlt",  "*.xlsx",
        "*.xlsm", "*.xltx", "*.xltm", "*.ppt",  "*.pot",  "*.pptx", "*.pptm", "*.potx", "*.potm"};
    bool 默认文档扩展齐全 = true;
    for (const char* 扩展 : 默认白名单文档扩展) {
        const std::string 片段 = std::string("\"通配符\":\"") + 扩展 + "\"";
        默认文档扩展齐全 = 默认文档扩展齐全 && std::strstr(默认读取限制, 片段.c_str()) != nullptr;
    }
    断言(默认读取限制 != nullptr && std::strstr(默认读取限制, "\"读取大小限制\":5") != nullptr &&
             std::strstr(默认读取限制, "\"白名单\"") != nullptr &&
             std::strstr(默认读取限制, "\"黑名单\"") != nullptr && 默认文档扩展齐全 &&
             std::strstr(默认读取限制, "Office 文档（抽取正文）") != nullptr,
         "默认读取限制 JSON（5MB 上限 + 白名单含 Office 扩展名）");
    断言(xjs_db_SetFileReadLimitJSON(测试引擎, "{\"读取大小限制\":8}") == TRUE &&
             std::strstr(xjs_db_GetFileReadLimitJSON(测试引擎), "\"读取大小限制\":8") != nullptr,
         "读取限制部分更新");
    断言(xjs_db_SetFileReadLimitJSON(测试引擎, "{bad") == FALSE &&
             xjs_db_SetFileReadLimitJSON(nullptr, "{}") == FALSE,
         "读取限制非法 JSON/空引擎回假");
    // P1-33 旧源 API:2924/:3025：别名功能未开启（未 AddField("别名")）时
    // Set 返回假+err30、Get 返回空串；空别名删除也返回假。
    {
        xjs_engine* 未开别名 = xjs_Create();
        断言(未开别名 != nullptr &&
                 xjs_db_GetAlias(未开别名, 0)[0] == '\0' &&
                 xjs_db_SetAlias(未开别名, 0, "x") == FALSE &&
                 xjs_GetLastError(未开别名) == XJS_ERROR_INVALID_ARG,
             "别名未开启：Get 空串 / Set 假+err30");
        xjs_Destroy(未开别名);
    }
    // P1-33 别名写读移到 AddField("别名") 之后（功能未开启时 Set/Get 已按旧源拒绝）。
    断言(xjs_db_AllRating(测试引擎, 文件ID, 10) == 5 &&
             xjs_db_AllRating(测试引擎, 文件ID, -6) == -1 &&
             xjs_db_AllRating(测试引擎, 99, 1) == 0,
         "评分增减/无效ID");
    // P0-18 旧源 数据库:7507-7560：上下限夹取；已到 SHRT_MAX 后**锁死**，再增减一律不改
    {
        xjs_engine* 评分引擎 = xjs_Create();
        // 先注册字段再建行：空库时 AddField 会按注册字段重建数据库，先建的行会被重建冲掉。
        xjs_db_AddField(评分引擎, "文件评分", nullptr);
        auto* 评分库 = 评分引擎->数据库.get();
        const int 上限文件 = 评分库->分配ID();
        评分库->置文件名索引(上限文件, 评分引擎->文件名池.新建_唯一("rating_hi.txt"));
        评分库->写字段(上限文件, 迅捷搜::存储::字段_文件类型, 80);
        断言(xjs_db_AllRating(评分引擎, 上限文件, 10) == 10 &&
                 xjs_db_AllRating(评分引擎, 上限文件, 32767) == 32767 &&
                 xjs_db_AllRating(评分引擎, 上限文件, -1) == 32767,
             "评分上限夹取/到上限后锁死");
        const int 下限文件 = 评分库->分配ID();
        评分库->置文件名索引(下限文件, 评分引擎->文件名池.新建_唯一("rating_lo.txt"));
        评分库->写字段(下限文件, 迅捷搜::存储::字段_文件类型, 80);
        断言(xjs_db_AllRating(评分引擎, 下限文件, -5) == -5 &&
                 xjs_db_AllRating(评分引擎, 下限文件, -32768) == -32768,
             "评分下限夹取");
        xjs_Destroy(评分引擎);
    }
    断言(std::strcmp(xjs_db_GetEnabledFields(测试引擎),
                       "[\"文件名索引\",\"父索引\",\"文件类型\",\"文件编号\",\"文件大小\",\"修改时间\","
                       "\"文件评分\",\"文件属性\",\"创建时间\",\"访问时间\"]") == 0 &&
             xjs_db_IsFieldEnabled(测试引擎, "文件编号") == TRUE &&
             xjs_db_IsFieldEnabled(测试引擎, "别名") == FALSE &&
             xjs_db_IsFieldEnabled(测试引擎, "不存在") == FALSE,
         "已开启字段/别名未开");
    断言(xjs_db_AddField(测试引擎, "别名", nullptr) == TRUE &&
             xjs_db_IsFieldEnabled(测试引擎, "别名") == TRUE &&
             std::strstr(xjs_db_GetEnabledFields(测试引擎), "\"文件评分\",\"别名\",\"文件属性\"") != nullptr,
         "AddField 别名");
    断言(xjs_db_GetAlias(测试引擎, 文件ID)[0] == '\0' &&
             xjs_db_SetAlias(测试引擎, 文件ID, "别名甲") == TRUE &&
             std::strcmp(xjs_db_GetAlias(测试引擎, 文件ID), "别名甲") == 0 &&
             xjs_db_SetAlias(测试引擎, 文件ID, nullptr) == TRUE &&
             xjs_db_GetAlias(测试引擎, 文件ID)[0] == '\0',
         "别名写读/删除");
    断言(xjs_db_SetAlias(测试引擎, 99, "x") == FALSE &&
             xjs_db_GetAlias(测试引擎, 99)[0] == '\0',
         "别名无效ID");
    // P0-12：旧源 数据库:563-576 只拒 父索引/文件名索引/文件类型 三个必建名；
    // 其余任意名（含自定义名"未知字段"）登记后返回真，且自定义名不建列（GetEnabledFields 不列出）。
    断言(xjs_db_AddField(测试引擎, "未知字段", nullptr) == TRUE &&
             xjs_db_IsFieldEnabled(测试引擎, "未知字段") == FALSE &&
             std::strstr(xjs_db_GetEnabledFields(测试引擎), "未知字段") == nullptr &&
             xjs_db_AddField(测试引擎, "文件编号", nullptr) == TRUE &&
             xjs_db_AddField(测试引擎, "父索引", nullptr) == FALSE &&
             xjs_db_AddField(测试引擎, "文件名索引", nullptr) == FALSE &&
             xjs_db_AddField(测试引擎, "文件类型", nullptr) == FALSE,
         "AddField 自定义名登记/三必建名拒绝");
    断言(xjs_db_GetMemorySize(测试引擎) > 0 &&
             std::strstr(xjs_db_GetMemorySizeString(测试引擎), "总占用:") != nullptr &&
             std::strstr(xjs_db_GetMemorySizeString(测试引擎), "[文件名]:") != nullptr &&
             std::strstr(xjs_db_GetMemorySizeString(测试引擎), "结果对象数:") != nullptr,
         "内存占用/详情报告");
    断言(std::strstr(xjs_db_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_TEXT), "保存_等待写锁") != nullptr &&
             std::strstr(xjs_db_GetScanPerformanceText(测试引擎, XJS_PERF_FORMAT_TEXT), "MFT扫描") != nullptr,
         "性能统计阶段树");
    xjs_db_ClearPerformanceText(测试引擎);
    xjs_db_ClearScanPerformanceText(测试引擎);
    断言(std::strstr(xjs_db_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_TEXT), "保存_等待写锁") != nullptr &&
             std::strstr(xjs_db_GetScanPerformanceText(测试引擎, XJS_PERF_FORMAT_TEXT), "结果顺序重建") != nullptr,
         "性能统计清零保留阶段名");
    断言(std::strstr(xjs_db_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_JSON), "\"节点\":[") != nullptr &&
             std::strstr(xjs_db_GetPerformanceText(测试引擎, XJS_PERF_FORMAT_JSON), "\"名称\":\"加载保存\"") != nullptr &&
             std::strstr(xjs_db_GetScanPerformanceText(测试引擎, XJS_PERF_FORMAT_JSON), "\"名称\":\"遍历\"") != nullptr,
         "性能统计阶段 JSON");
    断言(xjs_db_GetScanProgress(测试引擎) == -1.0 &&
             xjs_db_StopScan(测试引擎) == FALSE,
         "未遍历进度/停止无效");
    测试引擎->正在遍历 = true;
    测试引擎->遍历进度 = 0.0;
    断言(xjs_db_StopScan(测试引擎) == TRUE && xjs_db_GetScanProgress(测试引擎) == 0.0 &&
             测试引擎->停止遍历请求,
         "遍历中停止置位/进度直读");
    测试引擎->正在遍历 = false;
    测试引擎->停止遍历请求 = false;
    断言(std::strcmp(xjs_db_GetName(测试引擎, 文件ID), "a.TXT") == 0 &&
             std::strcmp(xjs_db_GetName(测试引擎, 目录ID), "C:") == 0 &&
             xjs_db_GetName(测试引擎, 99)[0] == '\0',
         "取文件名/无效ID空串");
    // 根行路径形态对齐原版 拷贝完整路径/拷贝目录：根名直起("C:")、子行 = 根名 + 分隔符 +
    // 各段，父目录路径带尾分隔符（数据库:2389-2560 生产口径，夹具根名 "C:"）。
    // 两处口径必须分开：
    //   · 回写（GetPath/GetParentDirectory）对「盘符根 C: 及其后代」固定用反斜杠，
    //     两平台一致（路径拼接.cpp 选择分隔符：长度>=2 且第 1 位 ':' → '\\'）；
    //     只有根行自身的父目录缓冲为空，走平台分隔符。
    //   · 反查（GetFileIdByPath）按 平台::路径分隔符() 拆段，所以查表串另按平台构造。
    const char 测分隔 = 迅捷搜::平台::路径分隔符();
    const std::string 期望文件父目录 = std::string("C:") + '\\';
    const std::string 期望文件路径 = 期望文件父目录 + "a.TXT";
    const std::string 期望查路径 = std::string("C:") + 测分隔 + "a.TXT";
    const std::string 期望根父目录(1, 测分隔);
    断言(std::strcmp(xjs_db_GetParentDirectory(测试引擎, 文件ID), 期望文件父目录.c_str()) == 0 &&
             std::strcmp(xjs_db_GetPath(测试引擎, 文件ID), 期望文件路径.c_str()) == 0 &&
             std::strcmp(xjs_db_GetPath(测试引擎, 目录ID), "C:") == 0 &&
             std::strcmp(xjs_db_GetParentDirectory(测试引擎, 目录ID), 期望根父目录.c_str()) == 0 &&
             xjs_db_GetPath(测试引擎, 99)[0] == '\0',
         "父目录/完整路径/根路径");
    断言(std::strcmp(xjs_db_GetFileExt(测试引擎, 文件ID), "TXT") == 0 &&
             xjs_db_GetFileExt(测试引擎, 目录ID)[0] == '\0',
         "文件扩展名/目录无扩展名");
    断言(std::strcmp(xjs_db_GetFileTypeStr(测试引擎, 文件ID), "程序") == 0 &&
             std::strcmp(xjs_db_GetFileTypeStr(测试引擎, 目录ID), "目录") == 0,
         "文件类型文本");
    // P2-30 / 数据库:7201-7224：fileId==folderId 返回 -1（不再返回 0）。
    断言(xjs_db_GetPathDepth(测试引擎, 目录ID, 文件ID) == 1 &&
             xjs_db_GetPathDepth(测试引擎, 目录ID, 目录ID) == -1 &&
             xjs_db_GetPathDepth(测试引擎, 文件ID, 目录ID) == -1,
         "文件夹层数");
    断言(xjs_db_GetRootDirectoryId(测试引擎, 文件ID) == 目录ID &&
             xjs_db_GetDriveLetter(测试引擎, 文件ID) == 'C' &&
             xjs_db_GetDriveRootId(测试引擎, 文件ID) == 目录ID &&
             xjs_db_GetDriveLetter(测试引擎, 99) == 0,
         "根目录ID/盘符");
    断言(xjs_db_GetFileIdByPath(测试引擎, 期望查路径.c_str()) == 文件ID &&
             xjs_db_GetFileIdByPathIgnoreCase(
                 测试引擎, (std::string("c:") + 测分隔 + "a.txt").c_str()) == 文件ID &&
             xjs_db_GetFileIdByPath(测试引擎, (std::string("C:") + 测分隔 + "missing").c_str()) == -1,
         "路径反查/忽略大小写");
    int 子项缓冲区[8] = {};
    断言(xjs_db_GetChildrenIds(测试引擎, 目录ID, FALSE, 子项缓冲区, 8) == 2 &&
             xjs_db_GetChildrenIds(测试引擎, 目录ID, TRUE, 子项缓冲区, 8) == 3,
         "直接/递归子项ID");
    int 全库ID[8] = {};
    断言(xjs_db_CopyAllFileId(测试引擎, 全库ID, 8) == 4 && 全库ID[0] == 目录ID &&
             xjs_db_CopyAllFileId(测试引擎, 全库ID, 2) == 2,
         "复制全部文件ID/容量截断");
    断言(xjs_db_GetChildrenCount(测试引擎, 目录ID, XJS_CHILDREN_DIRECT_FILES) == 1 &&
             xjs_db_GetChildrenCount(测试引擎, 目录ID, XJS_CHILDREN_DIRECT_DIRS) == 1 &&
             xjs_db_GetChildrenCount(测试引擎, 目录ID, XJS_CHILDREN_TREE_FILES) == 2 &&
             xjs_db_GetChildrenCount(测试引擎, 目录ID, XJS_CHILDREN_TREE_DIRS) == 1 &&
             xjs_db_GetChildrenCount(测试引擎, 目录ID, XJS_CHILDREN_TREE_ALL) == 3,
         "子项计数五种模式");
    断言(xjs_db_IsFileIdBroken(测试引擎, 目录ID) == FALSE &&
             xjs_db_IsFileIdBroken(测试引擎, 嵌套ID) == FALSE,
         "父链断层判定");
    // P0-13：无效 ID 不判定（旧源 API:3415-3422 先验证 ID，无效直接返回假），
    // 不能拿无效 ID 去取父目录 ID 导致越界/误报断层。
    断言(xjs_db_IsFileIdBroken(测试引擎, 99) == FALSE &&
             xjs_db_IsFileIdBroken(测试引擎, -1) == FALSE,
         "无效 ID 不判断层（返回假）");
    // P0-14：有效 ID → 盘符根；无效 ID → 0；引擎为空 → -1（头文件契约）。
    断言(xjs_db_GetRootDirectoryId(测试引擎, 嵌套ID) >= 0 &&
             xjs_db_GetRootDirectoryId(测试引擎, 99) == 0 &&
             xjs_db_GetRootDirectoryId(nullptr, 0) == -1,
         "取根目录 ID：有效/无效/空引擎三档");
    int 回调数 = 0;
    断言(xjs_db_TraverseChildrenIds(测试引擎, 目录ID, TRUE, 遍历计数回调, &回调数, nullptr, nullptr) == 3 &&
             回调数 == 3 &&
             xjs_db_TraverseChildrenIds(测试引擎, 目录ID, TRUE, 遍历停止回调, nullptr, nullptr, nullptr) == 1,
         "回调遍历/停止语义");
    // P3-6（2026-12-10 拍板保留）：对非目录行查询子项返回 0，并按头文件承诺置 30。
    xjs_ClearLastError(测试引擎);
    int 非目录子项[4] = {};
    断言(xjs_db_GetChildrenIds(测试引擎, 文件ID, FALSE, 非目录子项, 4) == 0 &&
             xjs_GetLastError(测试引擎) == XJS_ERROR_INVALID_ARG,
         "P3-6 非目录 GetChildrenIds → 0 + 参数无效30");
    xjs_ClearLastError(测试引擎);
    断言(xjs_db_GetChildrenCount(测试引擎, 文件ID, XJS_CHILDREN_TREE_FILES) == 0 &&
             xjs_GetLastError(测试引擎) == XJS_ERROR_INVALID_ARG,
         "P3-6 非目录 GetChildrenCount → 0 + 参数无效30");
    xjs_result* 统计句柄 = xjs_result_Create(测试引擎);
    断言(统计句柄 != nullptr, "统计结果 Create");
    const std::int32_t 统计ID[4] = {目录ID, 文件ID, 子目录ID, 嵌套ID};
    断言(统计句柄->对象.重置搜索ID(统计ID, 4) == 4, "统计结果装 4 行");
    const char* 类型统计 = xjs_result_GetFileTypeStats(统计句柄);
#if defined(_WIN32)
    const std::string 程序统计 = "{\"名称\":\"程序\",\"类型\":99,\"后缀\":\"EXE,BAT,MSI\",\"数量\":1}";
#elif defined(__APPLE__)
    const std::string 程序统计 = "{\"名称\":\"程序\",\"类型\":99,\"后缀\":\"APP,DMG,PKG,COMMAND,SH,BIN\",\"数量\":1}";
#else
    const std::string 程序统计 = "{\"名称\":\"程序\",\"类型\":99,\"后缀\":\"ELF,SH,APPIMAGE,DEB,RPM,BIN,RUN\",\"数量\":1}";
#endif
    断言(类型统计 != nullptr &&
             std::strstr(类型统计, "{\"名称\":\"全部\",\"类型\":0,\"数量\":4}") != nullptr &&
             std::strstr(类型统计, 程序统计.c_str()) != nullptr &&
             std::strstr(类型统计, "{\"名称\":\"文档\",\"类型\":80,") != nullptr &&
             std::strstr(类型统计, "{\"名称\":\"文件夹\",\"类型\":255,\"数量\":2}") != nullptr,
         "文件类型统计 JSON");
    断言(xjs_result_Destroy(统计句柄) == TRUE, "统计结果 Destroy");
    // F-4：旧源 :1404-1414 重置按 数据库_ID是否有效 过滤——夹具行用真实行 ID
    //（目录ID/文件ID/子目录ID），无效 ID（99）与负值/重复同样被丢弃。
    const int 重置ID[] = {文件ID, 目录ID, 文件ID, 子目录ID, -1, 99};
    断言(xjs_result_ResetFileId(句柄, 重置ID, 6) == 3 && xjs_result_GetCount(句柄) == 3 &&
             xjs_result_GetFileId(句柄, 0) == 文件ID && xjs_result_GetFileId(句柄, 1) == 目录ID &&
             xjs_result_GetFileId(句柄, 2) == 子目录ID,
         "ResetFileId 去重/负值/无效ID过滤");
    const int 删除ID[] = {目录ID, 999};
    断言(xjs_result_RemoveFileId(句柄, 删除ID, 2) == 1 && xjs_result_GetCount(句柄) == 2 &&
             xjs_result_GetFileId(句柄, 0) == 文件ID && xjs_result_GetFileId(句柄, 1) == 子目录ID,
         "RemoveFileId 按ID移除并保持顺序");
    断言(xjs_result_RemoveFileId(句柄, nullptr, 0) == 0 && xjs_result_GetCount(句柄) == 0,
         "RemoveFileId 空数组=清空");
    断言(xjs_result_ResetFileId(句柄, nullptr, 1) == 0, "ResetFileId 空数组配成员数>0 拒绝");

    // 空列集：JSON 数组文本
    断言(等文本(xjs_result_GetLuaKeyArray(句柄), "[]"), "GetLuaKeyArray 空列=[]");
    断言(等文本(xjs_result_GetLuaStats(句柄, 2), ""), "GetLuaStats 空列=空串");

    const int 数值列 = 句柄->对象.Lua_建输出列("视频数量", Lua统计列集合::列_数值, 8);
    const int 文本列 = 句柄->对象.Lua_建输出列("来源", Lua统计列集合::列_文本, 8);
    断言(数值列 == 0 && 文本列 == 1, "建数值列/文本列");
    句柄->对象.Lua_置统计值(数值列, 2, 7);
    const std::int64_t 文本号 = 句柄->对象.Lua_文本入号("网络");
    句柄->对象.Lua_置统计值(文本列, 2, 文本号);
    句柄->对象.Lua_置统计值(文本列, 3, 句柄->对象.Lua_文本入号("本地"));

    断言(等文本(xjs_result_GetLuaKeyArray(句柄),
                 "[{\"主键\":\"视频数量\",\"类型\":\"数值\"},{\"主键\":\"来源\",\"类型\":\"文本\"}]"),
         "GetLuaKeyArray 两列 JSON");
    断言(等文本(xjs_result_GetLuaStats(句柄, 2), "视频数量:7 来源:网络"), "GetLuaStats ID2 数值+文本");
    断言(等文本(xjs_result_GetLuaStats(句柄, 3), "来源:本地"), "GetLuaStats ID3 只显写过列");
    断言(等文本(xjs_result_GetLuaStats(句柄, 1), ""), "GetLuaStats 未写过=空串");

    断言(xjs_result_GetLuaNumber(句柄, "视频数量", 2) == 7, "GetLuaNumber 数值列");
    断言(xjs_result_GetLuaNumber(句柄, "视频数量", 1) == 0, "GetLuaNumber 未写过=0");
    断言(xjs_result_GetLuaNumber(句柄, "来源", 2) == 0, "GetLuaNumber 文本列回默认 0");
    断言(xjs_result_GetLuaNumber(句柄, "不存在", 2) == 0, "GetLuaNumber 缺列=0");

    断言(等文本(xjs_result_GetLuaText(句柄, "来源", 2), "网络"), "GetLuaText 文本列");
    断言(等文本(xjs_result_GetLuaText(句柄, "来源", 1), ""), "GetLuaText 未写过=空串");
    断言(等文本(xjs_result_GetLuaText(句柄, "视频数量", 2), ""), "GetLuaText 数值列回默认空串");
    断言(等文本(xjs_result_GetLuaText(句柄, "不存在", 2), ""), "GetLuaText 缺列=空串");

    断言(xjs_result_IsLuaValueWritten(句柄, "视频数量", 2) == TRUE, "IsWritten 数值写过");
    断言(xjs_result_IsLuaValueWritten(句柄, "视频数量", 1) == FALSE, "IsWritten 数值未写");
    断言(xjs_result_IsLuaValueWritten(句柄, "来源", 3) == TRUE, "IsWritten 文本写过");
    断言(xjs_result_IsLuaValueWritten(句柄, "不存在", 2) == FALSE, "IsWritten 缺列=假");

    // 片段上限：0=默认、下界/上界钳制
    断言(xjs_result_SetSnippetLimit(句柄, 0) == XJS_SNIPPET_LIMIT_DEFAULT, "SnippetLimit 0=默认");
    断言(xjs_result_SetSnippetLimit(句柄, -1) == XJS_SNIPPET_LIMIT_MIN, "SnippetLimit 下界");
    断言(xjs_result_SetSnippetLimit(句柄, 10000) == XJS_SNIPPET_LIMIT_MAX, "SnippetLimit 上界");
    断言(xjs_result_GetSnippetLimit(句柄) == XJS_SNIPPET_LIMIT_MAX, "GetSnippetLimit 回显");
    断言(xjs_result_SetSnippetLimit(nullptr, 100) == 0, "SnippetLimit 空结果=0");

    // 搜索类型 / SQL 聚合 / SQL 错误区间
    断言(xjs_result_GetSearchType(句柄) == 0, "GetSearchType 默认通配符 0");
    句柄->对象.用户输入类型 = 迅捷搜::查询::搜索类型::SQL语句;
    断言(xjs_result_GetSearchType(句柄) == 2, "GetSearchType SQL=2");
    句柄->对象.SQL_设置是否聚合查询(true);
    断言(xjs_result_IsSQLAggregate(句柄) == 1, "IsSQLAggregate 真=1");
    句柄->对象.SQL_设置是否聚合查询(false);
    断言(xjs_result_IsSQLAggregate(句柄) == 0, "IsSQLAggregate 假=0");
    句柄->对象.SQL_设置错误信息("near SELECT");
    句柄->对象.SQL_设置错误位置(3, 6);
    断言(等文本(xjs_result_GetSQLErrorMessage(句柄), "near SELECT"), "GetSQLErrorMessage");
    断言(xjs_result_GetSQLErrorPosition(句柄) == 3, "GetSQLErrorPosition");
    断言(xjs_result_GetSQLErrorLength(句柄) == 6, "GetSQLErrorLength");
    断言(xjs_result_GetSQLErrorPosition(nullptr) == -1, "SQL错误位置 空结果 -1");

    // 同步文件变化 / 用户值
    断言(xjs_result_IsSyncFileChange(句柄) == TRUE, "Sync 默认真");
    断言(xjs_result_SetSyncFileChange(句柄, FALSE) == TRUE, "SetSync 成功");
    断言(xjs_result_IsSyncFileChange(句柄) == FALSE, "Sync 置假");
    断言(xjs_result_SetSyncFileChange(nullptr, TRUE) == FALSE, "SetSync 空结果假");
    int 用户值 = 123;
    xjs_result_SetUserValue(句柄, &用户值);
    断言(xjs_result_GetUserValue(句柄) == &用户值, "UserValue 回原指针");
    xjs_result_SetUserValue(句柄, nullptr);
    断言(xjs_result_GetUserValue(句柄) == nullptr, "UserValue 置空");
    断言(xjs_result_GetUserValue(nullptr) == nullptr, "UserValue 空结果");

    // SQL 输出读回夹具：3 列（文本/长整数/整数）+ 2 分组
    迅捷搜::SQL::SQL输出列表 SQL输出;
    SQL输出.添加字段("名称");
    SQL输出.添加字段("大小");
    SQL输出.添加字段("数量");
    SQL输出.字段值数组[0].emplace_back(std::string("a"));
    SQL输出.字段值数组[0].emplace_back(std::string("b"));
    SQL输出.字段值数组[1].emplace_back(std::int64_t{100});
    SQL输出.字段值数组[1].emplace_back(std::int64_t{200});
    SQL输出.字段值数组[2].emplace_back(std::int32_t{1});
    SQL输出.字段值数组[2].emplace_back(std::int32_t{2});
    迅捷搜::SQL::SQL聚合分组项 组0;
    组0.分组键整数 = 10;
    组0.计数 = 2;
    组0.求和值 = 300;
    组0.最小值 = 100;
    组0.最大值 = 200;
    组0.聚合值数组 = {5, 7};
    组0.成员ID数组 = {11, 22};
    组0.组统计.assign(迅捷搜::SQL::分组统计项::统计项数, 0);
    组0.组统计[迅捷搜::SQL::分组统计项::条目总数] = 2;
    组0.组统计[迅捷搜::SQL::分组统计项::文件总数] = 2;
    组0.组统计[迅捷搜::SQL::分组统计项::总字节] = 300;
  组0.去重文本集合 = {"txt", "pdf"};
  组0.去重整数集合 = {1, 2, 3};
    迅捷搜::SQL::SQL聚合分组项 组1;
    组1.分组键整数 = 22;  // 文本键时=该组首个文件ID（契约）
    组1.分组键文本 = "组B";
    组1.计数 = 1;
    组1.求和值 = 200;
    组1.最小值 = 200;
    组1.最大值 = 200;
    组1.聚合值数组 = {200};
    组1.成员ID数组 = {33};
    组1.组统计.assign(迅捷搜::SQL::分组统计项::统计项数, 0);
    SQL输出.分组数组.push_back(std::move(组0));
    SQL输出.分组数组.push_back(std::move(组1));
    std::vector<std::int32_t> SQL行ID{11, 22, 33};
    句柄->对象.事件_搜索完成(SQL行ID, 0, SQL输出);
    句柄->对象.SQL排序_设置排序信息({"大小", "名称"}, {false, true});

    断言(xjs_result_GetSQLFieldCount(句柄) == 3, "SQL 字段 3 列");
    断言(xjs_result_GetSQLRowCount(句柄) == 2, "SQL 行 2");
    断言(等文本(xjs_result_GetSQLFieldName(句柄, 0), "名称"), "SQL 字段名 0");
    断言(等文本(xjs_result_GetSQLFieldName(句柄, 2), "数量"), "SQL 字段名 2");
    断言(等文本(xjs_result_GetSQLFieldName(句柄, 3), ""), "SQL 字段名越界空");
    断言(xjs_result_GetSQLFieldType(句柄, 0) == XJS_SQL_FIELD_TEXT, "SQL 类型 0 文本");
    断言(xjs_result_GetSQLFieldType(句柄, 1) == XJS_SQL_FIELD_INT64, "SQL 类型 1 长整数");
    断言(xjs_result_GetSQLFieldType(句柄, 2) == XJS_SQL_FIELD_INT, "SQL 类型 2 整数");
    断言(xjs_result_GetSQLFieldType(句柄, 9) == XJS_SQL_FIELD_UNKNOWN, "SQL 类型越界未知");
    断言(等文本(xjs_result_GetSQLTextValue(句柄, 0, 1), "b"), "SQL 文本值 0,1");
    断言(等文本(xjs_result_GetSQLTextValue(句柄, 1, 1), ""), "SQL 文本值 数值列空");
    断言(xjs_result_GetSQLInt64Value(句柄, 1, 0) == 100, "SQL 长整数 1,0");
    断言(xjs_result_GetSQLInt64Value(句柄, 0, 0) == 0, "SQL 长整数 文本列 0");
    断言(xjs_result_GetSQLIntValue(句柄, 2, 1) == 2, "SQL 整数 2,1");
    断言(xjs_result_GetSQLIntValue(句柄, 1, 1) == 0, "SQL 整数 长整数列 0");

    断言(xjs_result_GetSQLGroupCount(句柄) == 2, "SQL 分组 2");
    断言(xjs_result_GetSQLGroupKeyInt64(句柄, 0) == 10, "SQL 组0 键整数");
    断言(xjs_result_GetSQLGroupKeyInt64(句柄, 1) == 22, "SQL 组1 文本键回首个 ID");
    断言(等文本(xjs_result_GetSQLGroupKeyText(句柄, 0), ""), "SQL 组0 文本键空");
    断言(等文本(xjs_result_GetSQLGroupKeyText(句柄, 1), "组B"), "SQL 组1 文本键");
    断言(xjs_result_GetSQLGroupCountValue(句柄, 0) == 2, "SQL 组0 计数");
    断言(xjs_result_GetSQLGroupSum(句柄, 0) == 300, "SQL 组0 求和");
    断言(xjs_result_GetSQLGroupMin(句柄, 0) == 100, "SQL 组0 最小");
    断言(xjs_result_GetSQLGroupMax(句柄, 0) == 200, "SQL 组0 最大");
    断言(xjs_result_GetSQLGroupAggCount(句柄, 0) == 2, "SQL 组0 聚合数 2");
    断言(xjs_result_GetSQLGroupAggValue(句柄, 0, 1) == 7, "SQL 组0 聚合值 1");
    断言(xjs_result_GetSQLGroupAggValue(句柄, 0, 2) == 0, "SQL 组0 聚合越界 0");
    断言(xjs_result_GetSQLGroupMemberCount(句柄, 0) == 2, "SQL 组0 成员 2");
    断言(xjs_result_GetSQLGroupMemberId(句柄, 0, 1) == 22, "SQL 组0 成员 1");
    断言(xjs_result_GetSQLGroupMemberId(句柄, 0, 2) == -1, "SQL 组0 成员越界 -1");
    断言(xjs_result_GetSQLGroupCount(句柄) == 2, "SQL 组数复核");
    断言(xjs_result_GetSQLGroupStatCount(句柄) == 22, "SQL 组统计项 22");
    断言(等文本(xjs_result_GetSQLGroupStatName(句柄, 0), "itemCount"), "SQL 统计项名 0");
    断言(等文本(xjs_result_GetSQLGroupStatName(句柄, 21), "compressedOrEncryptedCount"),
         "SQL 统计项名 21");
    断言(等文本(xjs_result_GetSQLGroupStatName(句柄, 22), ""), "SQL 统计项名越界空");
    断言(xjs_result_GetSQLGroupStat(句柄, 0, 迅捷搜::SQL::分组统计项::条目总数) == 2,
         "SQL 组0 统计条目数");
    断言(xjs_result_GetSQLGroupStat(句柄, 0, 迅捷搜::SQL::分组统计项::总字节) == 300,
         "SQL 组0 统计总字节");
    断言(xjs_result_GetSQLGroupStat(句柄, 0, 22) == 0, "SQL 统计项越界 0");
    断言(xjs_result_GetSQLGroupStat(句柄, 2, 0) == 0, "SQL 分组越界 0");
    断言(xjs_result_IsSQLGroupStatEnabled(句柄, 0) == TRUE, "SQL 统计项 0 可用");
    断言(xjs_result_IsSQLGroupStatEnabled(句柄, 21) == TRUE, "SQL 统计项 21 可用");
    断言(xjs_result_IsSQLGroupStatEnabled(句柄, 22) == FALSE, "SQL 统计项越界不可用");
    断言(xjs_result_IsSQLGroupStatEnabled(nullptr, 0) == FALSE, "SQL 统计项空结果不可用");
    断言(xjs_result_GetSQLGroupDistinctTextCount(句柄, 0) == 2, "SQL 组0 去重文本数");
    断言(xjs_result_GetSQLGroupDistinctIntCount(句柄, 0) == 3, "SQL 组0 去重整数数");
    断言(xjs_result_GetSQLGroupDistinctTextCount(句柄, 1) == 0 &&
             xjs_result_GetSQLGroupDistinctIntCount(句柄, 1) == 0,
         "SQL 组1 无去重集合");
    断言(xjs_result_GetSQLGroupDistinctTextCount(句柄, 2) == 0 &&
             xjs_result_GetSQLGroupDistinctTextCount(nullptr, 0) == 0,
         "SQL 去重计数越界/空结果");

    断言(xjs_result_GetSQLSortColumnCount(句柄) == 2, "SQL 排序列 2");
    断言(等文本(xjs_result_GetSQLSortColumnName(句柄, 0), "大小"), "SQL 排序列名 0");
    断言(xjs_result_GetSQLSortDescending(句柄, 0) == XJS_SQL_SORT_ASC, "SQL 排序 0 升序");
    断言(xjs_result_GetSQLSortDescending(句柄, 1) == XJS_SQL_SORT_DESC, "SQL 排序 1 降序");
    断言(xjs_result_GetSQLSortDescending(句柄, 2) == XJS_SQL_SORT_ASC, "SQL 排序越界默认升序");

    // SQL JSON：聚合/非聚合两条分页路径
    句柄->对象.SQL_设置是否聚合查询(true);
    const char* 聚合JSON = xjs_result_GetSQLJson(句柄, 1, 1);
    断言(聚合JSON != nullptr && std::strstr(聚合JSON, "\"聚合\":true") != nullptr,
         "SQL JSON 聚合标志");
    断言(std::strstr(聚合JSON, "\"起始\":1") != nullptr &&
             std::strstr(聚合JSON, "\"限制\":1") != nullptr,
         "SQL JSON 分页参数");
    断言(std::strstr(聚合JSON, "\"总数量\":2") != nullptr, "SQL JSON 分组总数");
    断言(std::strstr(聚合JSON, "\"键文本\":\"组B\"") != nullptr, "SQL JSON 组1 键文本");
    断言(std::strstr(聚合JSON, "\"成员数量\":1") != nullptr, "SQL JSON 组成员数");
    断言(std::strstr(聚合JSON, "\"分组\":[") != nullptr, "SQL JSON 分组数组");

    句柄->对象.SQL_设置是否聚合查询(false);
    const char* 行JSON = xjs_result_GetSQLJson(句柄, 0, 1);
    断言(行JSON != nullptr && std::strstr(行JSON, "\"聚合\":false") != nullptr,
         "SQL JSON 非聚合标志");
    断言(std::strstr(行JSON, "\"字段\":[\"名称\",\"大小\",\"数量\"]") != nullptr,
         "SQL JSON 字段数组");
    断言(std::strstr(行JSON, "\"类型\":[1,3,2]") != nullptr, "SQL JSON 类型数组");
    断言(std::strstr(行JSON, "\"行\":[[\"a\",100,1]]") != nullptr, "SQL JSON 首行值");
    断言(std::strstr(行JSON, "\"总数量\":2") != nullptr, "SQL JSON 行总数");
    const char* 空JSON = xjs_result_GetSQLJson(nullptr, 0, 1);
    断言(空JSON != nullptr && std::strcmp(空JSON, "") == 0, "SQL JSON 空结果空串");

    // 纯聚合：没有分组数组，但 SQL 输出只有一行；JSON 必须把这一行放进 行，不能只回空分组。
    {
        xjs_result* 纯聚合句柄 = xjs_result_Create(测试引擎);
        断言(纯聚合句柄 != nullptr, "纯聚合结果创建");
        if (纯聚合句柄) {
            迅捷搜::SQL::SQL输出列表 纯聚合输出;
            纯聚合输出.添加字段("总数");
            纯聚合输出.字段值数组[0].emplace_back(std::int64_t{5035535});
            std::vector<std::int32_t> 纯聚合行ID{11};
            纯聚合句柄->对象.事件_搜索完成(纯聚合行ID, 0, 纯聚合输出);
            纯聚合句柄->对象.SQL_设置是否聚合查询(true);
            断言(xjs_result_GetSQLRowCount(纯聚合句柄) == 1, "纯聚合引擎行数 1");
            const char* 纯聚合JSON = xjs_result_GetSQLJson(纯聚合句柄, 0, 10);
            断言(纯聚合JSON != nullptr && std::strstr(纯聚合JSON, "\"聚合\":true") != nullptr,
                 "纯聚合 JSON 聚合标志");
            断言(std::strstr(纯聚合JSON, "\"总数量\":1") != nullptr, "纯聚合 JSON 总数量 1");
            断言(std::strstr(纯聚合JSON, "\"分组\":[]") != nullptr, "纯聚合 JSON 分组空");
            断言(std::strstr(纯聚合JSON, "\"行\":[[5035535]]") != nullptr, "纯聚合 JSON 行值");
            xjs_result_Destroy(纯聚合句柄);
        }
    }

    // 搜索设置 JSON：默认值 → 部分字段覆盖 → 非法 JSON
    const char* 默认设置 = xjs_result_GetSearchSettings(句柄);
    断言(默认设置 != nullptr && std::strstr(默认设置, "\"支持首拼\":true") != nullptr &&
             std::strstr(默认设置, "\"支持问号\":true") != nullptr &&
             std::strstr(默认设置, "\"同音别字容错\":0") != nullptr,
         "搜索设置默认位");
    断言(std::strstr(默认设置, "\"且\":\" \"") != nullptr &&
             std::strstr(默认设置, "\"或\":\"|\"") != nullptr,
         "搜索设置默认分隔符");
    断言(xjs_result_SetSearchSettings(
             句柄,
             "{\"支持问号\":false,\"同音别字容错\":1,\"且\":\"+\",\"或\":\"&\","
             "\"删搜索词首尾空\":false,\"区分大小写\":true}") == TRUE,
         "搜索设置部分覆盖");
    const char* 改后设置 = xjs_result_GetSearchSettings(句柄);
    断言(std::strstr(改后设置, "\"支持问号\":false") != nullptr &&
             std::strstr(改后设置, "\"同音别字容错\":1") != nullptr,
         "搜索设置覆盖位");
    断言(std::strstr(改后设置, "\"且\":\"+\"") != nullptr &&
             std::strstr(改后设置, "\"或\":\"&\"") != nullptr &&
             std::strstr(改后设置, "\"区分大小写\":true") != nullptr,
         "搜索设置覆盖分隔符/大小写");
    断言(std::strstr(改后设置, "\"删搜索词首尾空\":false") != nullptr &&
             std::strstr(改后设置, "\"支持首拼\":true") != nullptr,
         "搜索设置保留未覆盖字段");
    断言(xjs_result_SetSearchSettings(句柄, "{") == FALSE, "搜索设置非法 JSON");
    断言(xjs_result_SetSearchSettings(句柄, nullptr) == FALSE, "搜索设置空指针");
    断言(xjs_result_SetSearchSettings(nullptr, "{}") == FALSE, "搜索设置空结果");
    断言(等文本(xjs_result_GetSearchSettings(nullptr), "{}"), "搜索设置空结果 JSON");

    // JSON 转义：主键含引号/反斜杠/换行
    句柄->对象.Lua_建输出列("a\"b\\c\n", Lua统计列集合::列_数值, 4);
    const char* 键数组 = xjs_result_GetLuaKeyArray(句柄);
    断言(键数组 != nullptr && std::strstr(键数组, "a\\\"b\\\\c\\n") != nullptr,
         "GetLuaKeyArray 转义引号/反斜杠/换行");

    // 结果对象级 Lua 注册/注销
    断言(xjs_result_LuaRegisterFunction(句柄, "工具", "计数", 假用户函数) == TRUE, "LuaRegister 成功");
    断言(句柄->对象.Lua_取用户函数数量() == 1, "LuaRegister 进注册表");
    断言(xjs_result_LuaRegisterFunction(句柄, nullptr, "计数", 假用户函数) == FALSE,
         "LuaRegister 类名 NULL 拒绝");
    断言(xjs_result_LuaRegisterFunction(nullptr, "工具", "计数", 假用户函数) == FALSE,
         "LuaRegister 结果 NULL 拒绝");
    断言(xjs_result_LuaUnregisterFunction(句柄, "工具", "计数") == TRUE, "LuaUnregister 成功");
    断言(句柄->对象.Lua_取用户函数数量() == 0, "LuaUnregister 后注册表空");
    断言(xjs_result_LuaUnregisterFunction(句柄, nullptr, "计数") == FALSE,
         "LuaUnregister 类名 NULL 拒绝");

    // 选中集：按 ID 存、复制按结果数组顺序、全选/清空/按索引
    断言(xjs_result_GetSelectedCount(句柄) == 0, "选中初始 0");
    断言(xjs_result_SelectAdd(句柄, 22) == TRUE, "SelectAdd 22");
    断言(xjs_result_SelectAdd(句柄, 22) == FALSE, "SelectAdd 重复假");
    断言(xjs_result_SelectAdd(句柄, 11) == TRUE, "SelectAdd 11");
    断言(xjs_result_GetSelectedCount(句柄) == 2, "选中数量 2");
    断言(xjs_result_IsSelected(句柄, 11) == TRUE, "IsSelected 11");
    断言(xjs_result_IsSelected(句柄, 99) == FALSE, "IsSelected 未选中");
    断言(xjs_result_IsSelectedByIndex(句柄, 0) == TRUE, "IsSelectedByIndex 0=11");
    断言(xjs_result_IsSelectedByIndex(句柄, 1) == TRUE, "IsSelectedByIndex 1=22");
    断言(xjs_result_IsSelectedByIndex(句柄, 2) == FALSE, "IsSelectedByIndex 2=33");
    断言(xjs_result_IsSelectedByIndex(句柄, -1) == FALSE, "IsSelectedByIndex 负索引");
    int 选中缓冲[3] = {};
    断言(xjs_result_CopySelectedFileId(句柄, 选中缓冲, 3) == 2, "CopySelected 两个");
    断言(选中缓冲[0] == 11 && 选中缓冲[1] == 22, "CopySelected 数组顺序");
    断言(xjs_result_CopySelectedFileId(句柄, 选中缓冲, 1) == 1, "CopySelected 容量 1");
    断言(xjs_result_CopySelectedFileId(句柄, nullptr, 3) == 0, "CopySelected 空缓冲");
    断言(xjs_result_SelectRemove(句柄, 22) == TRUE, "SelectRemove 22");
    断言(xjs_result_SelectRemove(句柄, 22) == FALSE, "SelectRemove 再删假");
    xjs_result_SelectClear(句柄);
    断言(xjs_result_GetSelectedCount(句柄) == 0, "SelectClear 后 0");
    断言(xjs_result_SelectAll(句柄) == TRUE, "SelectAll 成功");
    断言(xjs_result_GetSelectedCount(句柄) == 3, "SelectAll 数量 3");
    断言(xjs_result_IsSelected(句柄, 33) == TRUE, "SelectAll 含 33");
    断言(xjs_result_SelectAdd(nullptr, 1) == FALSE, "SelectAdd 空结果假");

    // Clear：清数组/选中/SQL 错误/统计列，置直读与乱序复位
    断言(xjs_result_Clear(句柄, FALSE) == TRUE, "Clear 成功");
    断言(xjs_result_GetCount(句柄) == 0, "Clear 后 0 行");
    断言(xjs_result_GetSQLFieldCount(句柄) == 0, "Clear 清 SQL 输出");
    断言(xjs_result_GetSQLGroupCount(句柄) == 0, "Clear 清 SQL 分组");
    断言(xjs_result_GetSQLSortColumnCount(句柄) == 0, "Clear 清 SQL 排序列");
    断言(xjs_result_GetSelectedCount(句柄) == 0, "Clear 清选中");
    断言(等文本(xjs_result_GetSQLErrorMessage(句柄), ""), "Clear 清 SQL 错误");
    断言(xjs_result_GetSQLErrorPosition(句柄) == -1, "Clear 复位错误位置");
    断言(等文本(xjs_result_GetLuaKeyArray(句柄), "[]"), "Clear 清统计列");
    断言(xjs_result_Clear(nullptr, FALSE) == FALSE, "Clear 空结果假");

    // 搜索身份/完成态：放在所有事件夹具之后，避免写内容换代影响事件指纹门控
    const int 新指纹 = 句柄->对象.m_用户输入.写内容(
        "测试词", 迅捷搜::查询::搜索类型::通配符, "{}");
    断言(新指纹 == 1, "写内容指纹 1");
    断言(xjs_result_GetFingerprint(句柄) == 1, "指纹读回 1");
    断言(等文本(xjs_result_GetKeyword(句柄), "测试词"), "搜索词读回");
    断言(xjs_result_IsCompleted(句柄, 1) == FALSE, "新指纹未完成");
    断言(xjs_result_IsCompleted(句柄, 0) == TRUE, "旧指纹已完成");
    断言(xjs_result_GetFingerprint(nullptr) == -1, "空结果指纹 -1");
    断言(等文本(xjs_result_GetKeyword(nullptr), ""), "空结果搜索词空");
    断言(xjs_result_IsCompleted(nullptr, 0) == FALSE, "空结果完成态假");

    // 事件回调：SetCallback 登记 → 结果集事件方法真实调用裸函数指针
    xjs_result* 回调句柄 = xjs_result_Create(测试引擎);
    断言(回调句柄 != nullptr, "回调句柄 Create");
    int 回调计数 = 0;
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_BEFORE, reinterpret_cast<const void *>(&即将搜索回调),
                                &回调计数) == TRUE,
         "SetCallback 即将搜索");
    断言(回调句柄->对象.有回调(迅捷搜::结果::搜索结果集::掩码_即将搜索),
         "SetCallback 写入回调槽");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_PROCESS, reinterpret_cast<const void *>(&搜索过程回调),
                                &回调计数) == TRUE,
         "SetCallback 搜索过程");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_COMPLETE, reinterpret_cast<const void *>(&搜索完成回调),
                                &回调计数) == TRUE,
         "SetCallback 搜索完成");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_FAILED, reinterpret_cast<const void *>(&搜索失败回调),
                                &回调计数) == TRUE,
         "SetCallback 搜索失败");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_PARTIAL, reinterpret_cast<const void *>(&结果增量回调),
                                &回调计数) == TRUE,
         "SetCallback 结果增量");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_SNIPPET, reinterpret_cast<const void *>(&内容片段回调),
                                &回调计数) == TRUE,
         "SetCallback 内容片段");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_CHANGE,
                                reinterpret_cast<const void *>(&结果变化回调), &回调计数) == TRUE,
         "SetCallback 结果变化");
    断言(xjs_result_SetCallback(回调句柄, 99, reinterpret_cast<const void *>(&搜索完成回调), &回调计数) == FALSE,
         "SetCallback 非法事件");
    断言(xjs_result_SetCallback(nullptr, XJS_RESULT_EVENT_BEFORE, reinterpret_cast<const void *>(&即将搜索回调),
                                &回调计数) == FALSE,
         "SetCallback 空结果");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_WAIT, reinterpret_cast<const void *>(&搜索完成回调),
                                &回调计数) == TRUE,
         "SetCallback 等待事件登记");

    const int 回调指纹 = 回调句柄->对象.m_用户输入.写内容(
        "回调词", 迅捷搜::查询::搜索类型::通配符, "{}");
    回调计数 = 0;
    断言(回调句柄->对象.事件_触发即将搜索(回调指纹) == 0, "即将搜索回调返回");
    断言(回调计数 == 1 && g_回调指纹 == 回调指纹 && g_回调文本 == "回调词",
         "即将搜索回调参数");
    回调计数 = 0;
    断言(回调句柄->对象.事件_搜索过程(回调指纹, "过程词", 0, 7) == 0, "搜索过程回调返回");
    断言(回调计数 == 1 && g_回调文本 == "过程词", "搜索过程回调参数");
    回调计数 = 0;
    std::vector<std::int32_t> 回调ID{42};
    迅捷搜::SQL::SQL输出列表 回调空输出;
    回调句柄->对象.事件_搜索完成(回调ID, 回调指纹, 回调空输出);
    断言(回调计数 == 1 && g_回调指纹 == 回调指纹 && g_回调文本 == "回调词" &&
             g_回调数值[0] == 0,
         "搜索完成回调参数");
    断言(xjs_result_GetElapsed(回调句柄) >= 0, "搜索完成耗时");
    断言(xjs_result_GetElapsed(nullptr) == -1, "空结果耗时 -1");
    回调计数 = 0;
    回调句柄->对象.事件_搜索失败(回调指纹, "{\"错误类型\":\"测试\"}");
    断言(回调计数 == 1 && g_回调文本 == "{\"错误类型\":\"测试\"}", "搜索失败回调参数");
    回调计数 = 0;
    回调句柄->对象.事件_结果增量更新(回调指纹, 2, 3, 4, 5);
    断言(回调计数 == 1 && g_回调数值[0] == 2 && g_回调数值[1] == 3 &&
             g_回调数值[2] == 4 && g_回调数值[3] == 5,
         "结果增量回调参数");
    回调计数 = 0;
    回调句柄->对象.事件_内容片段(回调指纹, 7, "ctx", 3, 1, 2, 1);
    断言(回调计数 == 1 && g_回调指纹 == 回调指纹 && g_回调文本 == "ctx" &&
             g_回调数值[0] == 7 && g_回调数值[1] == 1 && g_回调数值[2] == 2 &&
             g_回调数值[3] == 1,
         "内容片段回调参数");
    回调计数 = 0;
    断言(回调句柄->对象.事件_文件发生变化(true) == 1 && 回调计数 == 1 && g_变化重置 == 1,
         "结果变化回调参数");
    const int 变化ID[1] = {文件ID};  // F-4：重置按 数据库_ID是否有效 过滤，夹具须用真实行 ID
    断言(xjs_result_ResetFileId(回调句柄, 变化ID, 1) == 1,
         "结果变化夹具 ID");
    断言(xjs_result_SetSyncFileChange(回调句柄, FALSE) == TRUE,
         "关闭结果同步文件变化");
    回调计数 = 0;
    回调句柄->对象.尝试触发_文件发生变化(文件ID, 2);
    断言(回调计数 == 0 && xjs_result_GetCount(回调句柄) == 1,
         "关闭后结果变化不触发");
    断言(xjs_result_SetSyncFileChange(回调句柄, TRUE) == TRUE,
         "恢复结果同步文件变化");
    回调计数 = 0;
    回调句柄->对象.尝试触发_文件发生变化(文件ID, 2);
    断言(回调计数 == 1 && xjs_result_GetCount(回调句柄) == 0 && g_变化重置 == 1,
         "删除变化移除 ID 并触发结果变化");
    断言(xjs_result_SetCallback(回调句柄, XJS_RESULT_EVENT_BEFORE, nullptr, nullptr) == TRUE,
         "注销即将搜索");
    回调计数 = 0;
    回调句柄->对象.事件_触发即将搜索(回调指纹);
    断言(回调计数 == 0, "注销后不再触发");
    断言(xjs_result_Destroy(回调句柄) == TRUE, "回调句柄 Destroy");

    断言(xjs_result_Destroy(nullptr) == FALSE, "Destroy(NULL) 假");
    断言(xjs_result_Destroy(句柄) == TRUE, "Destroy 成功");
    xjs_engine* 删引擎 = xjs_Create();
    auto* 删库 = 删引擎->数据库.get();
    const int 删根 = 删库->分配ID();
    删库->置文件名索引(删根, 删引擎->文件名池.新建_唯一("D:"));
    删库->写字段(删根, 迅捷搜::存储::字段_文件类型, 255);
    删库->写字段(删根, 迅捷搜::存储::字段_父索引, -1);  // 生产/原版口径:盘符根父索引=-1
    const int 删目录 = 删库->分配ID();
    删库->置文件名索引(删目录, 删引擎->文件名池.新建_唯一("temp"));
    删库->写字段(删目录, 迅捷搜::存储::字段_文件类型, 255);
    删库->写字段(删目录, 迅捷搜::存储::字段_父索引, 删根);
    const int 删文件 = 删库->分配ID();
    删库->置文件名索引(删文件, 删引擎->文件名池.新建_唯一("x.log"));
    删库->写字段(删文件, 迅捷搜::存储::字段_文件类型, 80);
    删库->写字段(删文件, 迅捷搜::存储::字段_父索引, 删目录);
    const int 删同级 = 删库->分配ID();
    删库->置文件名索引(删同级, 删引擎->文件名池.新建_唯一("y.txt"));
    删库->写字段(删同级, 迅捷搜::存储::字段_文件类型, 80);
    删库->写字段(删同级, 迅捷搜::存储::字段_父索引, 删根);
    // A-4：路径反查/RemovePath 走纯链式定位——夹具按生产建库口径补建索引。
    删引擎->索引->重建根表与子链();
    (void)删引擎->索引->目录索引().重建();
    删引擎->索引已重建 = true;
    xjs_result* 删结果 = xjs_result_Create(删引擎);
    const int 删结果ID[2] = {删目录, 删文件};
    断言(删结果 != nullptr && xjs_result_ResetFileId(删结果, 删结果ID, 2) == 2,
         "RemovePath 结果夹具");
    int 删结果回调 = 0;
    断言(xjs_result_SetCallback(删结果, XJS_RESULT_EVENT_CHANGE,
                                reinterpret_cast<const void*>(&结果变化回调), &删结果回调) == TRUE,
         "RemovePath 结果变化回调登记");
    // 夹具根名 "D:"（与 Windows 库同构），路径分隔符按平台取（盘符根用反斜杠，
    // 但删除入口只认平台分隔符拆段，故这里构造平台分隔符路径即可两平台通用）。
    const char 删分隔 = 迅捷搜::平台::路径分隔符();
    const std::string 删目录路径 = std::string("D:") + 删分隔 + "temp";
    const std::string 删文件路径 = std::string("D:") + 删分隔 + "y.txt";
    断言(xjs_db_RemovePath(删引擎, 删目录路径.c_str()) == 2 &&
             xjs_db_GetFileCount(删引擎) == 2 &&
             xjs_db_GetPath(删引擎, 删文件)[0] == '\0' &&
             删结果回调 == 1 && xjs_result_GetCount(删结果) == 0,
         "RemovePath 删整棵子树并同步结果变化(整批一次回调, 旧源 :1584 口径)");
    断言(xjs_result_Destroy(删结果) == TRUE, "RemovePath 结果销毁");
    断言(xjs_db_RemovePathEx(删引擎, 删文件路径.c_str(), TRUE, TRUE) == 1 &&
             xjs_db_GetFileCount(删引擎) == 1,
         "RemovePathEx 删单文件");
    断言(xjs_db_AddField(删引擎, "别名", nullptr) == TRUE &&
             xjs_db_SetMetaText(删引擎, "清库检查", "旧值") == TRUE &&
             xjs_db_Clear(删引擎) == TRUE &&
             xjs_db_GetFileCount(删引擎) == 0 && xjs_db_GetFileCountEX(删引擎) == 0 &&
             xjs_db_GetName(删引擎, 删根)[0] == '\0' &&
             xjs_db_HasMeta(删引擎, "清库检查") == FALSE &&
             删引擎->数据库->路径托管号下一个() == 1 &&
             xjs_db_IsFieldEnabled(删引擎, "别名") == FALSE,
         "Clear 清空行/槽/名字池/别名字段/附加数据/路径托管号游标");
    xjs_Destroy(删引擎);

    const char* 盘符JSON = xjs_db_GetDrivesJson(测试引擎, XJS_DRIVE_ALL);
    断言(盘符JSON != nullptr && 盘符JSON[0] == '[' &&
             std::strstr(盘符JSON, "\"盘类型\":") != nullptr &&
             xjs_db_GetDrivesJson(测试引擎, 99)[0] == '\0',
         "盘符列表 JSON/非法类型空串");

    {
        float 得分 = -1.0f;
        const std::string 时间文本(xjs_util_FormatTimestamp(1700000000000LL));
        // P1-10：按原版 vpkg_文件.cpp:978-998 口径（-1→空、0→"0 Byte"、单位 Byte/KB…、
        // 级≥6→MaxSize、两位舍入不补尾零）。
        断言(std::strcmp(xjs_util_FormatFileSize(0), "0 Byte") == 0 &&
                 std::strcmp(xjs_util_FormatFileSize(-1), "") == 0 &&
                 std::strcmp(xjs_util_FormatFileSize(1024), "1 KB") == 0 &&
                 std::strcmp(xjs_util_FormatFileSize(1536), "1.5 KB") == 0 &&
                 std::strcmp(xjs_util_FormatFileSize(1LL << 60), "MaxSize") == 0 &&
                 std::strcmp(xjs_util_FormatTimestamp(0), "") == 0 && std::strlen(时间文本.c_str()) == 19 &&
                 时间文本[4] == '-' && 时间文本[10] == ' ',
             "文件大小/时间格式化");
        断言(xjs_util_WildcardMatch("abc.txt", "*.txt", XJS_WILD_SEARCH_DEFAULT, &得分) == TRUE &&
                 得分 >= 0.0f &&
                 xjs_util_WildcardMatch("abc.txt", "*.log", XJS_WILD_SEARCH_DEFAULT, &得分) == FALSE &&
                 xjs_util_WildcardMatch("abc.txt", "*.txt", XJS_WILD_SEARCH_DEFAULT, nullptr) == TRUE &&
                 xjs_util_WildcardMatch(nullptr, "*.txt", XJS_WILD_SEARCH_DEFAULT, &得分) == FALSE,
             "通配判定/匹配度/空指针");
        断言(std::strcmp(xjs_util_WildcardMatchEX("12月报表.xlsx", "报表", XJS_WILD_SEARCH_DEFAULT,
                                                   &得分),
                          "[\"报表\"]") == 0 &&
                 std::strcmp(xjs_util_WildcardMatchEX("abc123def", "*123*", XJS_WILD_SEARCH_DEFAULT,
                                                      &得分),
                             "[\"123\"]") == 0 &&
                 std::strcmp(xjs_util_WildcardMatchEX("hello world", "\"hello world\"",
                                                      XJS_WILD_SEARCH_DEFAULT, &得分),
                             "[\"hello world\"]") == 0 &&
                 xjs_util_WildcardMatchEX("world hello", "\"hello world\"",
                                          XJS_WILD_SEARCH_DEFAULT, &得分)[0] == '\0' &&
                 xjs_util_WildcardMatchEX("abc", "*.log", XJS_WILD_SEARCH_DEFAULT, &得分)[0] == '\0',
             "通配高亮EX/自动加星/未命中空串/引号分组");
    }

    {
        xjs_result* 高亮句柄 = xjs_result_Create(测试引擎);
        高亮句柄->对象.m_用户输入.写内容("*.txt", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "xunjieso.txt"), "[\".txt\"]") == 0 &&
                 std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, nullptr), "[]") == 0 &&
                 xjs_result_GetMatchKeywords(nullptr, "abc")[0] == '\0',
             "通配高亮片段/空文本与空句柄契约");
        // 裸词在搜索侧会自动前后加星；高亮必须同一口径，不能按整串精确匹配（否则能搜到却不高亮）。
        高亮句柄->对象.m_用户输入.写内容("xunjieso", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "xunjieso1.0.dll"),
                          "[\"xunjieso\"]") == 0,
             "通配裸词自动加星高亮");
        高亮句柄->对象.m_用户输入.写内容("hello world", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "hello world.txt"),
                          "[\"hello\",\"world\"]") == 0,
             "通配且项逐词高亮");
        // 拼音必须脱离外部 匹配/数据 目录也能工作：宿主只部署 DLL，原版 DLL 内嵌码表。
        高亮句柄->对象.m_用户输入.写内容("bczs", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "编程助手.exe"),
                          "[\"编程助手\"]") == 0,
             "拼音首拼命中并高亮整词");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "WCS_BackLabelZeastBST1.zip"),
                          "[]") == 0,
             "纯英文名不误判拼音命中");
        // 旧源 搜索查询:1963 先做 子文本替换(表达式, "/", "\\")，再按最后一个 '\' 拆
        // 目录/文件名两段分别提取；因此 "c/c++" 不是保留字面，而是拆成 "c" + "c++"。
        高亮句柄->对象.m_用户输入.写内容("c/c++", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "c/c++.txt"),
                          "[\"c\",\"c++\"]") == 0,
             "高亮按原版先斜杠归一再拆段提取");
        高亮句柄->对象.m_用户输入.写内容("\" hello \"", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "hello world.txt"),
                          "[\"hello\"]") == 0,
             "引号内首尾空格裁后高亮");
        高亮句柄->对象.m_用户输入.写内容("[0-9]+", 迅捷搜::查询::搜索类型::正则, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "xunjieso1.0.dll"),
                          "[\"1\",\"0\"]") == 0,
             "正则高亮片段");
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT * WHERE Fname LIKE '%1.0%'", 迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "xunjieso1.0.dll"),
                          "[\"1.0\"]") == 0,
             "SQL LIKE 高亮片段");
        // 回归：只有时间/数值字面量的 SQL（无 LIKE/~ 模式）不得把整列点成高亮。
        // 旧源 高亮_SQL 只认字符串字面量，普通字面量在文本里找不到就是空数组。
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT * FROM alltable WHERE ModTime >= '2026-01-01 00:00:00' AND ModTime < "
            "'2027-01-01 00:00:00'",
            迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "英雄联盟WeGame版.lnk"), "[]") == 0,
             "SQL 无字面量命中 → 不高亮整串");
        // 普通字面量（= / IN 等）按出现即高亮，而不是整串文本
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT * WHERE Fname = 'abc.txt'", 迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "abc.txt"),
                          "[\"abc.txt\"]") == 0,
             "SQL 普通字面量按出现高亮");
        // 引号内的 LIKE 字样只是字面量内容，不能改变模式判定
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT * WHERE Alias = 'like me'", 迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "like me"),
                          "[\"like me\"]") == 0,
             "引号内 LIKE 字样不改变模式");
        // 注释里的 LIKE 模式不参与高亮
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT /* LIKE '%zzz%' */ * WHERE Fname = 'abc.txt'", 迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "abc.txt"),
                          "[\"abc.txt\"]") == 0,
             "块注释中的 LIKE 不参与高亮");
        // 正则高亮必须与搜索端同源：默认不分大小写；打开区分大小写后精确匹配
        高亮句柄->对象.m_用户输入.写内容("abc", 迅捷搜::查询::搜索类型::正则, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "ABC.txt"), "[\"ABC\"]") == 0,
             "正则高亮默认忽略大小写");
        高亮句柄->对象.m_搜索设置.掩码 |= 迅捷搜::匹配::掩码_区分大小写;
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "ABC.txt"), "[]") == 0,
             "正则高亮区分大小写开关生效");
        高亮句柄->对象.m_搜索设置.掩码 &= ~迅捷搜::匹配::掩码_区分大小写;
        // 多重搜索正则阶段：匹配目标=主文件名 先切片，不把扩展名的点算进高亮
        高亮句柄->对象.m_用户输入.写内容(
            R"([{"搜索模式":"正则","搜索词":"\\.","匹配目标":"主文件名"}])",
            迅捷搜::查询::搜索类型::多重搜索, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "a.txt"), "[]") == 0,
             "多重搜索正则按主文件名切片");
        高亮句柄->对象.m_用户输入.写内容(
            R"([{"搜索模式":"正则","搜索词":"\\."}])",
            迅捷搜::查询::搜索类型::多重搜索, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "a.txt"), "[\".\"]") == 0,
             "多重搜索正则自动目标对整列匹配");
        // 通配问号模式必须按「包含」抽片段，不能退化成整串相等
        高亮句柄->对象.m_用户输入.写内容("a?c", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "xxabcxx"), "[\"abc\"]") == 0,
             "通配问号模式包含高亮");
        // 路径型搜索词按最后一个 \ 无条件拆两段（旧源口径，不先试整段）
        高亮句柄->对象.m_用户输入.写内容("D:\\download\\*.png", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "D:\\download\\a.png"),
                          "[\"D:\\\\download\",\".png\"]") == 0,
             "通配路径拆段不带尾部反斜杠");
#if !defined(_WIN32)
        // POSIX 原生路径：按 '/' 拆段，文件名里的 '\' 不是分隔符。
        高亮句柄->对象.m_用户输入.写内容("/tmp/download/*.png", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "/tmp/download/a.png"),
                          "[\"/tmp/download\",\".png\"]") == 0,
             "POSIX 路径按 '/' 拆段高亮");
        高亮句柄->对象.m_用户输入.写内容("/tmp/a\\b/*.txt", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "/tmp/a\\b/file.txt"),
                          "[\"/tmp/a\\\\b\",\".txt\"]") == 0,
             "POSIX 文件名里的 '\\' 保持字面量参与高亮");
#endif
        // SQL ~ 与 ~* 的大小写口径必须与 SQL 编译端一致
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT * WHERE Fname ~ 'ABC'", 迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "abc.txt"), "[]") == 0,
             "SQL ~ 区分大小写不高亮");
        高亮句柄->对象.m_用户输入.写内容(
            "SELECT * WHERE Fname ~* 'ABC'", 迅捷搜::查询::搜索类型::SQL语句, "");
        断言(std::strcmp(xjs_result_GetMatchKeywords(高亮句柄, "abc.txt"), "[\"abc\"]") == 0,
             "SQL ~* 忽略大小写高亮");

        auto* 高亮库 = 测试引擎->数据库.get();
        const int 高亮ID = 高亮库->分配ID();
        高亮库->置文件名索引(高亮ID, 测试引擎->文件名池.新建_唯一("xunjieso1.0.dll"));
        高亮库->写字段(高亮ID, 迅捷搜::存储::字段_文件类型, 80);
        高亮库->写字段(高亮ID, 迅捷搜::存储::字段_父索引, 0);
        xjs_db_AddField(测试引擎, "别名", nullptr);
        xjs_db_SetAlias(测试引擎, 高亮ID, "别名1.0");
        高亮句柄->对象.m_用户输入.写内容("*1.0*", 迅捷搜::查询::搜索类型::通配符, "");
        断言(std::strcmp(xjs_result_GetMatchKeywordsEx(高亮句柄, 高亮ID),
                          "{\"文件名\":[\"1.0\"],\"文件夹\":[],\"别名\":[\"1.0\"]}") == 0,
             "分类高亮 文件名/文件夹/别名");
        // 旧源 数据库_遍历或加载中：遍历/加载期间直接返回空串/空对象，不进锁等待
        测试引擎->正在遍历 = true;
        断言(xjs_result_GetMatchKeywords(高亮句柄, "xunjieso1.0.dll")[0] == '\0' &&
                 std::strcmp(xjs_result_GetMatchKeywordsEx(高亮句柄, 高亮ID), "{}") == 0,
             "遍历中高亮接口直接返回空");
        测试引擎->正在遍历 = false;
        xjs_result_Destroy(高亮句柄);
    }

    {
        // 别名键按平台构造：JSON 文本里 Windows 反斜杠要再转义一层（\\），POSIX 直接 '/'。
        const std::string 别名JSON分隔 = (迅捷搜::平台::路径分隔符() == '\\')
                                              ? std::string("\\\\")
                                              : std::string("/");
        const std::string 别名键甲 = std::string("C:") + 别名JSON分隔 + "a.TXT";
        const std::string 别名键乙 = std::string("C:") + 别名JSON分隔 + "missing.exe";
        const std::string 别名JSON =
            "{\"" + 别名键甲 + "\":\"别名A\",\"" + 别名键乙 + "\":\"别名B\"}";
        const std::string 别名JSON新 = "{\"" + 别名键甲 + "\":\"新别名\"}";
        断言(std::strcmp(xjs_alias_GetAliasJSON(测试引擎), "{}") == 0 &&
                 xjs_alias_SetAliasJSON(测试引擎, 别名JSON.c_str(), TRUE, FALSE) == TRUE,
             "路径别名配置 初始空/整体替换");
        断言(std::strcmp(xjs_alias_GetAliasJSON(测试引擎), 别名JSON.c_str()) == 0,
             "路径别名 Get 按路径序输出 JSON");
        断言(std::strcmp(xjs_db_GetAlias(测试引擎, 文件ID), "别名A") == 0 &&
                 库->读字段(文件ID, 迅捷搜::存储::字段_文件评分) == 4,
             "路径别名同步现有库 写行别名/评分+5");
        断言(xjs_alias_SetAliasJSON(测试引擎, 别名JSON新.c_str(), TRUE, FALSE) == TRUE &&
                 std::strcmp(xjs_db_GetAlias(测试引擎, 文件ID), "别名A") == 0,
             "已有别名不被覆盖");
        断言(xjs_alias_SetAliasJSON(测试引擎, "[]", TRUE, FALSE) == FALSE &&
                 xjs_alias_SetAliasJSON(nullptr, "{}", TRUE, FALSE) == FALSE,
             "路径别名 非对象/空引擎返回假");
    }

    {
        // 旧源 别名 的路径通配：?: 的 ? 必须吃盘符一个字符，* 也不能跨目录层。
        const std::string 别名JSON分隔 = (迅捷搜::平台::路径分隔符() == '\\')
                                              ? std::string("\\\\")
                                              : std::string("/");
        const std::string 通配键 = "?" + std::string(":") + 别名JSON分隔 + "a.TXT";
        const std::string 星号键 = "*" + 别名JSON分隔 + "a.TXT";
        const std::string 通配JSON = "{\"" + 通配键 + "\":\"问号别名\"}";
        const std::string 星号JSON = "{\"" + 星号键 + "\":\"星号别名\"}";
        const std::string 不匹配JSON = "{\"" + std::string("?") + ":" + 别名JSON分隔 +
                                       "b.TXT\":\"不应命中\"}";

        断言(xjs_db_SetAlias(测试引擎, 文件ID, nullptr) == TRUE &&
                 xjs_alias_SetAliasJSON(测试引擎, 通配JSON.c_str(), TRUE, FALSE) == TRUE &&
                 std::strcmp(xjs_db_GetAlias(测试引擎, 文件ID), "问号别名") == 0,
             "路径别名 ? 匹配盘符通配");
        断言(xjs_db_SetAlias(测试引擎, 文件ID, nullptr) == TRUE &&
                 xjs_alias_SetAliasJSON(测试引擎, 星号JSON.c_str(), TRUE, FALSE) == TRUE &&
                 std::strcmp(xjs_db_GetAlias(测试引擎, 文件ID), "星号别名") == 0,
             "路径别名 * 匹配父目录段");
        断言(xjs_db_SetAlias(测试引擎, 文件ID, nullptr) == TRUE &&
                 xjs_alias_SetAliasJSON(测试引擎, 不匹配JSON.c_str(), TRUE, FALSE) == TRUE &&
                 xjs_db_GetAlias(测试引擎, 文件ID)[0] == '\0',
             "路径别名 非命中不写行");
    }


    {
        xjs_engine* 存引擎 = xjs_Create();
        auto* 存库 = 存引擎->数据库.get();
        const int 根 = 存库->分配ID();
        存库->置文件名索引(根, 存引擎->文件名池.新建_唯一("D:\\rt"));
        存库->写字段(根, 迅捷搜::存储::字段_文件类型, 255);
        存库->写字段(根, 迅捷搜::存储::字段_父索引, 根);
        const std::int64_t 根托管号 = 存库->分配路径托管号();
        存库->写字段(根, 迅捷搜::存储::字段_文件编号, 根托管号);
        const int 文件 = 存库->分配ID();
        存库->置文件名索引(文件, 存引擎->文件名池.新建_唯一("a.txt"));
        存库->写字段(文件, 迅捷搜::存储::字段_文件类型, 80);
        存库->写字段(文件, 迅捷搜::存储::字段_父索引, 根);
        const std::int64_t 文件托管号 = 存库->分配路径托管号();
        存库->写字段(文件, 迅捷搜::存储::字段_文件编号, 文件托管号);
        const std::uint64_t 存后游标 = 存库->路径托管号下一个();
        xjs_db_AddField(存引擎, "别名", nullptr);
        xjs_db_SetAlias(存引擎, 文件, "测试别名");

        const auto 路径 = std::filesystem::temp_directory_path() / "xjs_roundtrip.db";
        const std::string 路径文本 = 路径.string();
        const std::string 本机硬件码 = 迅捷搜::平台::取机器标识();
        const std::size_t 存默认数 = 存引擎->默认查询序->取数组().size();  // 构建后随 [7] 段落盘
        const bool 保存成功 = xjs_db_Save(存引擎, 路径文本.c_str()) == TRUE;

        // 硬件码绑定：Save 必须写本机标识，不是早期占位 "?"。
        std::ifstream 存档(路径, std::ios::binary);
        std::vector<std::uint8_t> 存档字节;
        存档字节.assign(std::istreambuf_iterator<char>(存档), std::istreambuf_iterator<char>());
        std::string 镜像原因;
        迅捷搜::存储::数据库镜像 检查镜像;
        const bool 本机码写入 =
            迅捷搜::存储::加载镜像(存档字节, 本机硬件码, 检查镜像, &镜像原因) ==
                迅捷搜::存储::加载状态::成功 &&
            检查镜像.附加.取文本("硬件码") == 本机硬件码;
        断言(保存成功 && 本机码写入, "Save 写入本机硬件码并可被本机码加载");
        断言(检查镜像.附加.取整数(迅捷搜::存储::路径托管号下一个键, 0) ==
                     static_cast<std::int64_t>(存后游标) &&
                 存后游标 == 3,
             "Save 持久化路径托管号游标");

        // D-460 加载/持久化边界：游标键有效/边界、非法回落、旧库缺键扫描现存高 16 位为 0 编号兜底。
        {
            const auto 临时路径 = std::filesystem::temp_directory_path() / "xjs_roundtrip_cursor.db";
            const auto 写库并加载游标 = [&](std::vector<std::uint8_t>& 字节, int& 加载码) {
                {
                    std::ofstream 输出(临时路径, std::ios::binary | std::ios::trunc);
                    输出.write(reinterpret_cast<const char*>(字节.data()),
                               static_cast<std::streamsize>(字节.size()));
                }
                xjs_engine* 引擎 = xjs_Create();
                加载码 = xjs_db_Load(引擎, 临时路径.string().c_str(), FALSE);
                const std::uint64_t 游标 =
                    (加载码 == XJS_LOAD_OK && 引擎->数据库 != nullptr)
                        ? 引擎->数据库->路径托管号下一个()
                        : 0;
                xjs_Destroy(引擎);
                return 游标;
            };
            std::vector<std::uint8_t> 字节;
            int 加载码 = 0;

            检查镜像.附加.置整数(迅捷搜::存储::路径托管号下一个键, 99);
            const bool 游标序列化 =
                迅捷搜::存储::保存镜像(检查镜像, 本机硬件码, 1234567890.0, 字节, &镜像原因);
            断言(游标序列化 && 写库并加载游标(字节, 加载码) == 99 && 加载码 == XJS_LOAD_OK,
                 "Load 按持久化游标恢复路径托管号");

            const std::uint64_t 最大游标 = 迅捷搜::存储::路径托管号上限 + 1;
            检查镜像.附加.置整数(迅捷搜::存储::路径托管号下一个键,
                              static_cast<std::int64_t>(最大游标));
            字节.clear();
            const bool 边界序列化 =
                迅捷搜::存储::保存镜像(检查镜像, 本机硬件码, 1234567890.0, 字节, &镜像原因);
            断言(边界序列化 && 写库并加载游标(字节, 加载码) == 最大游标 &&
                     加载码 == XJS_LOAD_OK,
                 "Load 接受边界游标 路径托管号上限+1");

            检查镜像.附加.置整数(迅捷搜::存储::路径托管号下一个键,
                              static_cast<std::int64_t>(最大游标 + 1));
            字节.clear();
            const bool 越界序列化 =
                迅捷搜::存储::保存镜像(检查镜像, 本机硬件码, 1234567890.0, 字节, &镜像原因);
            断言(越界序列化 && 写库并加载游标(字节, 加载码) == 3 &&
                     加载码 == XJS_LOAD_OK,
                 "Load 拒绝越界游标键并回落到现存编号+1");

            const auto* 编号字段 = 检查镜像.字段.取(迅捷搜::存储::字段_文件编号);
            constexpr std::int64_t 旧路径编号 = 0x0000ABCDEF123456LL;
            断言(编号字段 != nullptr &&
                     旧路径编号 <= static_cast<std::int64_t>(迅捷搜::存储::路径托管号上限),
                 "旧库兜底夹具字段可定位");
            迅捷搜::存储::写行字段(检查镜像.行数据(文件), 编号字段->偏移, 编号字段->长度,
                                旧路径编号);
            检查镜像.附加.删除(迅捷搜::存储::路径托管号下一个键);
            字节.clear();
            const bool 旧库序列化 =
                迅捷搜::存储::保存镜像(检查镜像, 本机硬件码, 1234567890.0, 字节, &镜像原因);
            断言(旧库序列化 &&
                     写库并加载游标(字节, 加载码) ==
                         static_cast<std::uint64_t>(旧路径编号) + 1 &&
                     加载码 == XJS_LOAD_OK,
                 "旧库缺游标键：加载扫描现存高16=0编号（含旧CRC64大编号）取最大值+1");
            迅捷搜::存储::写行字段(检查镜像.行数据(文件), 编号字段->偏移, 编号字段->长度,
                                文件托管号);
            检查镜像.附加.置整数(迅捷搜::存储::路径托管号下一个键,
                              static_cast<std::int64_t>(存后游标));
            std::error_code 清错;
            std::filesystem::remove(临时路径, 清错);
        }

        // P3-5（2026-12-10 拍板保留）：保存时间按 UTC OLE 写入，不掺本地时区。
        const double 实际保存时间 = 检查镜像.附加.取小数("保存时间");
        const double 期望保存时间 = 迅捷搜::工具::时间戳到OLE日期(
            static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970, 0);
        const double 保存时间差 = 实际保存时间 - 期望保存时间;
        断言(实际保存时间 > 0.0 && 保存时间差 > -10.0 / 86400.0 && 保存时间差 < 10.0 / 86400.0,
             "P3-5 保存时间 = UTC OLE（±10 秒，保留当前口径）");

        // 另一个硬件码生成的同内容库，API 层必须返回 3。
        std::vector<std::uint8_t> 异机字节;
        检查镜像.附加.置文本("硬件码", "XJS-HW-OTHER");
        const bool 异机序列化 =
            迅捷搜::存储::保存镜像(检查镜像, "XJS-HW-OTHER", 1234567890.0, 异机字节, &镜像原因);
        const auto 异机路径 = std::filesystem::temp_directory_path() / "xjs_roundtrip_other.db";
        {
            std::ofstream 输出(异机路径, std::ios::binary | std::ios::trunc);
            输出.write(reinterpret_cast<const char*>(异机字节.data()),
                       static_cast<std::streamsize>(异机字节.size()));
            断言(异机序列化 && 输出.good(), "异机硬件码库写入临时文件");
        }
        xjs_engine* 异机引擎 = xjs_Create();
        const int 异机码 = xjs_db_Load(异机引擎, 异机路径.string().c_str(), FALSE);
        断言(异机码 == XJS_LOAD_HWID_MISMATCH, "API Load 拒绝其他硬件码的库(3)");
        xjs_Destroy(异机引擎);

        // 严格硬件码：早期重构版写出的 "?" 占位库也必须拒载，不能放宽比对。
        std::vector<std::uint8_t> 占位字节;
        检查镜像.附加.置文本("硬件码", "?");
        const bool 占位序列化 =
            迅捷搜::存储::保存镜像(检查镜像, "?", 1234567890.0, 占位字节, &镜像原因);
        const auto 占位路径 = std::filesystem::temp_directory_path() / "xjs_roundtrip_legacy_q.db";
        {
            std::ofstream 输出(占位路径, std::ios::binary | std::ios::trunc);
            输出.write(reinterpret_cast<const char*>(占位字节.data()),
                       static_cast<std::streamsize>(占位字节.size()));
            断言(占位序列化 && 输出.good(), "旧占位硬件码库写入临时文件");
        }
        xjs_engine* 占位引擎 = xjs_Create();
        const int 占位码 = xjs_db_Load(占位引擎, 占位路径.string().c_str(), FALSE);
        断言(占位码 == XJS_LOAD_HWID_MISMATCH, "API Load 拒绝 \"?\" 占位库(3)");
        xjs_Destroy(占位引擎);

        xjs_engine* 载引擎 = xjs_Create();
        g_加载回调次数 = 0;
        g_加载回调文件数 = -1;
        g_加载开始次数 = 0;
        g_加载开始先于完成 = 0;
        xjs_SetCallback(载引擎, XJS_EVENT_LOAD_START,
                        reinterpret_cast<const void*>(加载开始计数回调), nullptr);
        xjs_SetCallback(载引擎, XJS_EVENT_LOAD_COMPLETE,
                        reinterpret_cast<const void*>(加载完成计数回调), nullptr);
        const int 加载码 = xjs_db_Load(载引擎, 路径文本.c_str(), FALSE);
        断言(保存成功 && 加载码 == XJS_LOAD_OK && xjs_db_GetFileCount(载引擎) == 2 &&
                 std::strcmp(xjs_db_GetPath(载引擎, 文件), "D:\\rt\\a.txt") == 0 &&
                 std::strcmp(xjs_db_GetAlias(载引擎, 文件), "测试别名") == 0 &&
                 xjs_db_IsFieldEnabled(载引擎, "别名") == TRUE &&
                 载引擎->数据库->路径托管号下一个() == 存后游标 &&
                 xjs_db_GetFileNumber(载引擎, 文件) ==
                     static_cast<std::uint64_t>(文件托管号) &&
                 载引擎->默认查询序->已构建() &&
                 载引擎->默认查询序->取数组().size() == 存默认数,
             "Save/Load 九段镜像回灌（含默认查询顺序 [7] 段）与路径托管号");
        断言(根托管号 == 1 && 文件托管号 == 2, "Save/Load 夹具托管号连续");
        断言(g_加载回调次数 == 1 && g_加载回调文件数 == 2,
             "Load 成功必须触发 LOAD_COMPLETE 且带正确文件数（GUI g_dbReady 的唯一入口）");
        断言(g_加载开始次数.load() == 1 && g_加载开始先于完成.load() == 1,
             "同步 Load 在执行前触发一次 LOAD_START 且先于 LOAD_COMPLETE");

        // 异步 Load：立即返回 OK，后台线程走完再回调；GUI 正是 async=TRUE 的调用方。
        g_加载回调次数 = 0;
        g_加载回调文件数 = -1;
        g_加载开始次数 = 0;
        g_加载开始先于完成 = 0;
        xjs_engine* 异步载引擎 = xjs_Create();
        xjs_SetCallback(异步载引擎, XJS_EVENT_LOAD_START,
                        reinterpret_cast<const void*>(加载开始计数回调), nullptr);
        xjs_SetCallback(异步载引擎, XJS_EVENT_LOAD_COMPLETE,
                        reinterpret_cast<const void*>(加载完成计数回调), nullptr);
        const int 异步码 = xjs_db_Load(异步载引擎, 路径文本.c_str(), TRUE);
        for (int 等待 = 0; 等待 < 10000 && g_加载回调次数 == 0; ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(异步码 == XJS_LOAD_OK && g_加载回调次数 == 1 && g_加载回调文件数 == 2 &&
                 xjs_db_GetFileCount(异步载引擎) == 2,
             "异步 Load 立即返回且 LOAD_COMPLETE 带真实文件数");
        断言(g_加载开始次数.load() == 1 && g_加载开始先于完成.load() == 1,
             "异步 Load 在加载线程触发一次 LOAD_START 且先于 LOAD_COMPLETE");
        // 异步入口预检失败（缺库文件，不启动加载线程）不得触发 LOAD_START
        g_加载开始次数 = 0;
        g_加载开始先于完成 = 0;
        xjs_engine* 缺库引擎 = xjs_Create();
        xjs_SetCallback(缺库引擎, XJS_EVENT_LOAD_START,
                        reinterpret_cast<const void*>(加载开始计数回调), nullptr);
        const auto 缺库路径 = std::filesystem::temp_directory_path() / "xjs_missing_db_no_start.db";
        const int 缺库码 = xjs_db_Load(缺库引擎, 缺库路径.string().c_str(), TRUE);
        断言(缺库码 == XJS_LOAD_FILE_NOT_FOUND && g_加载开始次数.load() == 0,
             "异步 Load 入口预检失败不触发 LOAD_START");
        xjs_Destroy(缺库引擎);
        xjs_Destroy(异步载引擎);
        xjs_Destroy(载引擎);
        xjs_Destroy(存引擎);
        std::error_code 错误;
        std::filesystem::remove(路径, 错误);
        std::filesystem::remove(异机路径, 错误);
        std::filesystem::remove(占位路径, 错误);
    }

    {
        const auto 根 = std::filesystem::temp_directory_path() / "xjs_scan_fixture";
        std::error_code 错误;
        std::filesystem::remove_all(根, 错误);
        std::filesystem::create_directories(根 / "sub", 错误);
        std::filesystem::create_directories(根 / "aliasdir", 错误);
        std::filesystem::create_directories(根 / "folderres", 错误);
        std::ofstream(根 / "a.txt") << "A";
        std::ofstream(根 / "sub" / "b.log") << "B";
        std::ofstream(根 / "aliasdir" / "c.txt") << "C";
        std::ofstream(根 / "aliasdir" / "foo.txt") << "F";
        std::ofstream(根 / "aliasdir" / "res.txt") << "R";
        std::ofstream(根 / "aliasdir" / "bad.lnk") << "B";
        // 覆盖原版 desktop.ini 四类语义：目录 LocalizedResourceName、键大小写不敏感、
        // 完整文件名精确匹配（foo 不能套到 foo.txt）、资源引用解析/缺失资源返回空。
        std::ofstream(根 / "aliasdir" / "desktop.ini")
            << "[.ShellClassInfo]\nLocalizedResourceName=FolderAlias\n"
               "[LocalizedFileNames]\nC.TXT=AliasC\nfoo=AliasFoo\n"
               "res.txt=@%SystemRoot%\\system32\\WindowsPowerShell\\v1.0\\powershell.exe,-101\n"
               "bad.lnk=@%SystemRoot%\\system32\\FXSRSRESM.dll,-114\n";
        std::ofstream(根 / "folderres" / "desktop.ini")
            << "[.ShellClassInfo]\n"
               "LocalizedResourceName=@%SystemRoot%\\system32\\shell32.dll,-21770\n";
        std::string 转义;
        for (const char 字符 : 根.string()) {
            if (字符 == '\\' || 字符 == '"') 转义.push_back('\\');
            转义.push_back(字符);
        }
        const std::string 路径JSON = "[\"" + 转义 + "\"]";

        xjs_engine* 扫描引擎 = xjs_Create();
        const bool 别名字段 = xjs_db_AddField(扫描引擎, "别名", nullptr) == TRUE;
        const bool 大小字段 = xjs_db_AddField(扫描引擎, "文件大小", nullptr) == TRUE;
        const bool 创建字段 = xjs_db_AddField(扫描引擎, "创建时间", nullptr) == TRUE;
        const bool 修改字段 = xjs_db_AddField(扫描引擎, "修改时间", nullptr) == TRUE;
        const bool 访问字段 = xjs_db_AddField(扫描引擎, "访问时间", nullptr) == TRUE;
        const bool 属性字段 = xjs_db_AddField(扫描引擎, "文件属性", nullptr) == TRUE;
        // 旧源 搜索结果:535-558：二次评分排序要求「文件评分字段已开启」(字段偏移 != -1)，
        // 否则直接放弃加分重排。这里必须注册该字段，否则下面的 AddBoostPath/AddBoostExt
        // 断言只是在赌默认文件名顺序，并未真正验证加分。
        const bool 评分字段 = xjs_db_AddField(扫描引擎, "文件评分", nullptr) == TRUE;
        g_枚举分区次数 = 0;
        g_最近枚举分区.clear();
        xjs_SetCallback(扫描引擎, XJS_EVENT_ENUM_PARTITION,
                        reinterpret_cast<const void*>(枚举分区计数回调), nullptr);
        const bool 扫描成功 = xjs_db_ScanPath(扫描引擎, 路径JSON.c_str(), FALSE) == TRUE;
        断言(g_枚举分区次数 >= 1 && !g_最近枚举分区.empty(),
             "扫描：每个扫描根触发 ENUM_PARTITION 且参数非空");
#ifdef _WIN32
        断言(g_最近枚举分区.size() == 1 &&
                 (g_最近枚举分区[0] >= 'A' && g_最近枚举分区[0] <= 'Z'),
             "Windows 扫描：ENUM_PARTITION 参数为盘符字母");
#else
        断言(g_最近枚举分区.find("xjs_scan_fixture") != std::string::npos,
             "POSIX 扫描：ENUM_PARTITION 参数为扫描根路径");
#endif
        const int 扫描数 = xjs_db_GetFileCount(扫描引擎);
        const std::string 根路径 = xjs_db_GetPath(扫描引擎, 0);
        const bool 根是目录 = xjs_db_GetFileType(扫描引擎, 0) == 255;
        bool 有甲 = false;
        bool 有乙 = false;
        bool 扫描编号全托管 = true;
        int 扫描甲ID = -1;
        bool 有别名 = false;
        bool 有目录别名 = false;
        bool 无主名回退 = false;
        bool 缺失资源为空 = false;
        bool 资源别名正确 = false;
        bool 有资源目录别名 = false;
        auto 路径尾 = [](const std::string& 文本, std::string_view 尾) {
            return 文本.size() >= 尾.size() &&
                   文本.compare(文本.size() - 尾.size(), 尾.size(), 尾) == 0;
        };
#ifdef _WIN32
        const auto 读取间接字符串 = [](const wchar_t* 源) {
            std::string 输出;
            wchar_t 缓冲[1024] = {};
            if (SUCCEEDED(::SHLoadIndirectString(源, 缓冲, static_cast<UINT>(std::size(缓冲)), nullptr))) {
                const int 字节数 = ::WideCharToMultiByte(CP_UTF8, 0, 缓冲, -1, nullptr, 0, nullptr, nullptr);
                if (字节数 > 1) {
                    输出.resize(static_cast<std::size_t>(字节数 - 1));
                    ::WideCharToMultiByte(CP_UTF8, 0, 缓冲, -1, 输出.data(), 字节数, nullptr, nullptr);
                }
            }
            return 输出;
        };
        // 资源字符串随系统 UI 语言本地化（如 shell32.dll,-21770 在中文 Windows 为“文档”、
        // 英文 Windows 为“Documents”）；期望值用同一系统 API 现取，测试不绑定某一种系统语言。
        const std::string 期望PowerShell别名 =
            读取间接字符串(L"@%SystemRoot%\\system32\\WindowsPowerShell\\v1.0\\powershell.exe,-101");
        const std::string 期望目录资源别名 =
            读取间接字符串(L"@%SystemRoot%\\system32\\shell32.dll,-21770");
#endif
        for (int ID = 0; ID < 扫描数; ++ID) {
            const std::string 文本 = xjs_db_GetPath(扫描引擎, ID);
            const char* 别名 = xjs_db_GetAlias(扫描引擎, ID);
            if (!迅捷搜::存储::是路径托管号(
                    static_cast<std::int64_t>(xjs_db_GetFileNumber(扫描引擎, ID)))) {
                扫描编号全托管 = false;
            }
            if (路径尾(文本, "a.txt")) {
                有甲 = true;
                扫描甲ID = ID;
            }
            if (路径尾(文本, "c.txt")) {
                有别名 = std::strcmp(别名, "AliasC") == 0;
            }
            if (路径尾(文本, "b.log")) 有乙 = true;
            if (路径尾(文本, "aliasdir") && xjs_db_GetFileType(扫描引擎, ID) == 255) {
                有目录别名 = std::strcmp(别名, "FolderAlias") == 0;
            }
            if (路径尾(文本, "foo.txt")) {
                无主名回退 = 别名 != nullptr && 别名[0] == '\0';
            }
            if (路径尾(文本, "bad.lnk")) {
                缺失资源为空 = 别名 != nullptr && 别名[0] == '\0';
            }
            if (路径尾(文本, "res.txt")) {
#ifdef _WIN32
                资源别名正确 = !期望PowerShell别名.empty() && 别名 != nullptr &&
                               std::strcmp(别名, 期望PowerShell别名.c_str()) == 0;
#else
                // POSIX 无 SHLoadIndirectString：资源引用不可解析时按原版“失败返回空”，
                // 绝不把 @... 原串当别名（跨平台同口径）。
                资源别名正确 = 别名 != nullptr && 别名[0] == '\0';
#endif
            }
            if (路径尾(文本, "folderres") && xjs_db_GetFileType(扫描引擎, ID) == 255) {
#ifdef _WIN32
                有资源目录别名 = !期望目录资源别名.empty() && 别名 != nullptr &&
                                 std::strcmp(别名, 期望目录资源别名.c_str()) == 0;
#else
                有资源目录别名 = 别名 != nullptr && 别名[0] == '\0';
#endif
            }
        }
        const bool 根路径符合 = 迅捷搜::平台::路径分隔符() == '/'
                                   ? 根路径 == "/"
                                   : (根路径.size() == 2 && 根路径[1] == ':');
        const bool 元数据字段 = 评分字段 && 大小字段 && 创建字段 && 修改字段 && 访问字段 && 属性字段;
        const bool 文件元数据 = 扫描甲ID >= 0 && xjs_db_GetFileSize(扫描引擎, 扫描甲ID) == 1 &&
                                xjs_db_GetCreateTime(扫描引擎, 扫描甲ID) > 0 &&
                                xjs_db_GetModifyTime(扫描引擎, 扫描甲ID) > 0 &&
                                xjs_db_GetAccessTime(扫描引擎, 扫描甲ID) > 0;
        const bool 目录属性 = (xjs_db_GetFileAttributes(扫描引擎, 0) & 0x10) != 0;
        断言(扫描成功 && 扫描数 >= 4 && 根是目录 && 根路径符合 &&
                 有甲 && 有乙,
             "ScanPath 递归建索引（根路径按平台）");
        断言(元数据字段 && 文件元数据, "ScanPath 写入大小/创建/修改/访问时间");
        断言(扫描甲ID >= 0 && xjs_db_GetFileType(扫描引擎, 扫描甲ID) == 80,
             "ScanPath 按筛选配置写入文件类型（txt=文档 80）");
        断言(目录属性, "ScanPath 目录属性含 FILE_ATTRIBUTE_DIRECTORY");
        断言(扫描编号全托管 && xjs_db_GetFileNumber(扫描引擎, 0) == 1,
             "ScanPath 路径行统一分配路径托管号（根行从 1 开始）");
        断言(别名字段 && 有别名, "ScanPath 应用 desktop.ini 别名");
        断言(有目录别名 && 有资源目录别名,
             "desktop.ini LocalizedResourceName 同时写目录自身（纯文本/资源引用）");
        断言(无主名回退, "desktop.ini LocalizedFileNames 只按完整文件名匹配，不回落主名");
        断言(缺失资源为空 && 资源别名正确,
             "desktop.ini 资源引用经 SHLoadIndirectString 解析；缺失资源返回空不保留 @ 原串");

#ifndef _WIN32
        // D-152：POSIX 目录枚举器直接单测（根 "/" 以外不能从 ScanPath 进入，避免改变祖先目录语义）
        {
            const auto 枚举根 = std::filesystem::temp_directory_path() / "xjs_posix_enum_fixture";
            std::error_code 清理错误;
            std::filesystem::remove_all(枚举根, 清理错误);
            std::filesystem::create_directories(枚举根 / "子目录", 清理错误);
            std::ofstream(枚举根 / "甲.txt") << "A";
            std::ofstream(枚举根 / "子目录" / "乙.log") << "B";
            xjs_engine* 枚举引擎 = xjs_Create();
            const auto 是否停止 = [] { return false; };
            const std::int64_t 枚举当前时间 =
                static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970;
            迅捷搜::索引::盘符枚举结果 枚举结果;
            std::string 枚举错误;
            const bool 枚举成功 = 迅捷搜::平台::Unix::枚举目录_POSIX(
                *枚举引擎->数据库, 枚举引擎->文件名池, *枚举引擎->索引,
                枚举根.string(), 是否停止, 枚举当前时间, 枚举结果, 枚举错误);
            断言(枚举成功 && xjs_db_GetFileCount(枚举引擎) >= 4,
                 "POSIX 目录枚举器入库根/子目录/文件");
            bool 枚举有乙 = false;
            for (int ID = 0; ID < xjs_db_GetFileCount(枚举引擎); ++ID) {
                const std::string 文本 = xjs_db_GetPath(枚举引擎, ID);
                if (文本.ends_with("乙.log")) 枚举有乙 = true;
            }
            断言(枚举有乙, "POSIX 目录枚举器父链可还原嵌套文件路径");
            const std::int64_t POSIX根编号 =
                static_cast<std::int64_t>(xjs_db_GetFileNumber(枚举引擎, 0));
            const std::int64_t NTFS根编号 = (std::int64_t{5} << 48) | 5;
            断言(迅捷搜::存储::是路径托管号(POSIX根编号) && POSIX根编号 != NTFS根编号 &&
                     POSIX根编号 == 1,
                 "POSIX 目录枚举根行领路径托管号，不冒用 NTFS 根编号");
            bool 合成编号均非托管 = true;
            for (int ID = 1; ID < xjs_db_GetFileCount(枚举引擎); ++ID) {
                const auto 编号 =
                    static_cast<std::int64_t>(xjs_db_GetFileNumber(枚举引擎, ID));
                if (编号 <= 0 || 迅捷搜::存储::是路径托管号(编号)) {
                    合成编号均非托管 = false;
                }
            }
            // POSIX 子项合成编号高 16 位非 0，不落路径托管号命名空间。
            断言(合成编号均非托管,
                 "POSIX 子项合成编号高 16 位非 0，不落路径托管号命名空间");
            xjs_Destroy(枚举引擎);
            std::filesystem::remove_all(枚举根, 清理错误);
        }

        // POSIX 卷/路径语义：枚举卷、卷根、取盘符、位图必须是同一份挂载序；macOS 走 getmntinfo，
        // Linux 走 /proc/mounts，两边都不允许再出现“B 槽位固定映射 /mnt/B”的假根。
        {
            auto 卷提供器 = 迅捷搜::平台::创建卷提供器();
            auto 路径语义 = 迅捷搜::平台::创建路径语义();
            断言(卷提供器 != nullptr && 路径语义 != nullptr, "POSIX 卷提供器/路径语义工厂非空");
            if (卷提供器 != nullptr && 路径语义 != nullptr) {
                const auto 卷表 = 卷提供器->枚举卷();
                断言(!卷表.empty(), "POSIX 至少枚举出一个卷（根卷兜底）");
                断言(!卷表.empty() && 卷表.front().盘符 == 'A' && 卷表.front().根路径 == "/",
                     "POSIX A 槽位稳定指向根卷 /");
                const std::uint32_t 位图 = 卷提供器->取卷位图();
                for (std::size_t i = 0; i < 卷表.size(); ++i) {
                    const 迅捷搜::平台::卷信息& 卷 = 卷表[i];
                    断言(路径语义->卷根(卷.盘符) == 卷.根路径,
                         "POSIX 卷根与枚举卷同一槽位/同一根路径");
                    断言(路径语义->取盘符(卷.根路径 + "/x") == 卷.盘符,
                         "POSIX 取盘符按最长挂载前缀回槽位");
                    断言(卷提供器->卷存在(卷.盘符), "POSIX 卷存在与枚举卷一致");
                    if (i < 26) {
                        断言((位图 & (1u << i)) != 0, "POSIX 卷位图覆盖枚举槽位");
                    }
                }
                if (卷表.size() < 26) {
                    断言(路径语义->卷根('Z').empty(), "POSIX 未知槽位不伪造 /mnt/Z 假根");
                }
                断言(路径语义->规范化("//tmp///x/") == "/tmp/x",
                     "POSIX 路径规范化折叠重复分隔符/去尾斜杠");
#if defined(__APPLE__)
                断言(路径语义->路径大小写敏感("/") == 路径语义->大小写敏感(), "macOS 启动卷大小写口径一致");
#else
                断言(路径语义->大小写敏感(), "Linux 路径大小写敏感");
#endif
            }
        }
#endif

        // 8-A 搜索调度接线：Query 返回指纹 → 后台线程搜 → IsCompleted 轮询 → 读结果
        xjs_result* 查询结果 = xjs_result_Create(扫描引擎);
        const int 查询指纹 = xjs_result_Query(查询结果, "a.txt", 0, nullptr, FALSE);
        断言(查询结果 != nullptr && 查询指纹 > 0, "Query 返回递增指纹");
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 查询指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(xjs_result_IsCompleted(查询结果, 查询指纹) == TRUE, "Query 后台线程完成");
        const int 命中数 = xjs_result_GetCount(查询结果);
        const int 通配文件ID = xjs_result_GetFileId(查询结果, 0);
        断言(命中数 == 1 && 通配文件ID >= 0, "Query 通配符命中 a.txt");

        // 空搜索词：设置关=空结果；设置开=默认查询序全量（不是走通配解析得到 0 命中）。
        断言(xjs_result_SetSearchSettings(
                 查询结果, "{\"搜索词为空时显示所有文件\":false}") == TRUE,
             "关闭空词显示全部");
        const int 空词关指纹 = xjs_result_Query(查询结果, "", 0, nullptr, FALSE);
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 空词关指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(xjs_result_IsCompleted(查询结果, 空词关指纹) == TRUE &&
                 xjs_result_GetCount(查询结果) == 0,
             "空词关：0 命中");
        断言(xjs_result_SetSearchSettings(
                 查询结果, "{\"搜索词为空时显示所有文件\":true}") == TRUE,
             "开启空词显示全部");
        const int 空词开指纹 = xjs_result_Query(查询结果, "", 0, nullptr, FALSE);
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 空词开指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(xjs_result_IsCompleted(查询结果, 空词开指纹) == TRUE &&
                 xjs_result_GetCount(查询结果) == xjs_db_GetFileCount(扫描引擎),
             "空词开：默认查询序全量");

        // 空词 + 选中分类：空词全量分支也必须过类型筛选（选中「文档」只留 txt/doc，
        // 不能把目录/日志一起亮出来；旧源 搜索查询:2405-2411）。
        {
            断言(xjs_result_SetSelectedFilter(查询结果, "文档") == TRUE, "空词前选中文档分类");
            const int 筛后指纹 = xjs_result_Query(查询结果, "", 0, nullptr, FALSE);
            for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 筛后指纹); ++等待) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const int 筛后数 = xjs_result_GetCount(查询结果);
            bool 全为文档 = 筛后数 > 0 && 筛后数 < xjs_db_GetFileCount(扫描引擎);
            for (int 序 = 0; 序 < 筛后数 && 全为文档; ++序) {
                const int ID = xjs_result_GetFileId(查询结果, 序);
                if (xjs_db_GetFileType(扫描引擎, ID) != 80) 全为文档 = false;
            }
            断言(全为文档, "空词 + 文档分类：只返回文档类型");
            断言(xjs_result_SetSelectedFilter(查询结果, "压缩包") == TRUE, "切换到压缩包分类");
            const int 压缩指纹 = xjs_result_Query(查询结果, "", 0, nullptr, FALSE);
            for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 压缩指纹); ++等待) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            断言(xjs_result_GetCount(查询结果) == 0, "空词 + 压缩包分类：夹具无压缩包 → 0");
            断言(xjs_result_SetSelectedFilter(查询结果, "全部") == TRUE, "恢复全部分类");
            const int 恢复指纹 = xjs_result_Query(查询结果, "", 0, nullptr, FALSE);
            for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 恢复指纹); ++等待) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            断言(xjs_result_GetCount(查询结果) == xjs_db_GetFileCount(扫描引擎),
                 "恢复全部后空词回到全量");
        }

        // 8-B 图标 3 条：同步取真实 PNG + 异步入队 → ICON_ASK/DRAW_ICON 回调。
        // POSIX 图标提供器已真实实现（主题 + 图标包，D-346/D-347）；测试夹具不保证容器里装了
        // 对应主题图标，也不写用户图标包，所以保持跳过而不是把“无图”当失败。
        // 取 a.txt 命中时的文件 ID：空词全量查询的首行是盘根，不能拿它做异步图标测试。
        const int 图标文件ID = 通配文件ID;
        if (迅捷搜::平台::平台名() != "Windows") {
            std::printf("  [跳过] POSIX 测试夹具无可用主题图标/图标包\n");
        } else {
        int 同步图标长度 = 0;
        const void* 同步图标 =
            xjs_result_GetFileIco(查询结果, 图标文件ID, XJS_ICON_SYNC_GET, 16, &同步图标长度, nullptr);
        断言(同步图标 != nullptr && 同步图标长度 > 0, "GetFileIco 同步返回真实 PNG");
        断言(xjs_result_GetPendingIconCount(查询结果, 查询指纹) == 0 &&
                 xjs_result_IsIconPending(查询结果, 查询指纹, 图标文件ID) == FALSE,
             "同步图标不入队列");

        g_图标询问次数 = 0;
        g_图标绘制次数 = 0;
        g_图标绘制长度 = 0;
        断言(xjs_result_SetCallback(查询结果, XJS_RESULT_EVENT_ICON_ASK, reinterpret_cast<const void *>(&图标询问回调), nullptr) ==
                 TRUE &&
                 xjs_result_SetCallback(查询结果, XJS_RESULT_EVENT_DRAW_ICON, reinterpret_cast<const void *>(&图标绘制回调),
                                        nullptr) == TRUE,
             "注册图标询问/绘制回调");
        int 异步图标长度 = 0;
        const void* 临时图标 = xjs_result_GetFileIco(查询结果, 图标文件ID, 0, 16, &异步图标长度,
                                                    "cb-icon");
        断言(临时图标 != nullptr && 异步图标长度 > 0, "异步首次返回默认图标");
        for (int 等待 = 0; 等待 < 2000 && g_图标绘制次数 == 0; ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(g_图标询问次数 == 1, "异步图标先触发 ICON_ASK");
        断言(g_图标绘制次数 == 1 && g_图标绘制长度 > 0, "异步图标触发 DRAW_ICON 真实 PNG");
        断言(g_图标回调信息 == "cb-icon", "回调信息原样回传");
        断言(xjs_result_GetPendingIconCount(查询结果, 查询指纹) == 0 &&
                 xjs_result_IsIconPending(查询结果, 查询指纹, 图标文件ID) == FALSE,
             "异步图标完成后队列清空");
        断言(xjs_icon_GetPendingCount(扫描引擎) == 0, "引擎图标待处理数随队列归零");
        }

        断言(xjs_result_CancelSearch(查询结果, 查询指纹, FALSE) == FALSE &&
                 xjs_GetLastError(扫描引擎) == XJS_ERROR_STOP_SEARCH_FAILED,
             "已完成搜索 CancelSearch 拒绝并置 72");
        断言(xjs_result_Query(查询结果, "*.txt", 0, nullptr, FALSE) > 0,
             "同一结果对象可再次 Query");
        for (int 等待 = 0; 等待 < 2000; ++等待) {
            if (xjs_result_GetCount(查询结果) == 1 &&
                xjs_result_IsCompleted(查询结果, 查询结果->对象.m_用户输入.取本次搜索指纹())) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        // 8-A 搜索范围筛选：范围父ID + 递归子目录注入 搜索函数，四个分支共用候选过滤。
        auto 路径转义 = [](const std::string& 路径) {
            std::string 输出;
            for (const char 字符 : 路径) {
                if (字符 == '\\' || 字符 == '"') 输出.push_back('\\');
                输出.push_back(字符);
            }
            return 输出;
        };
        const std::string 子目录 = (根 / "sub").string();
        const std::string 子目录JSON =
            std::string("{\"搜索范围\":[{\"路径\":\"") + 路径转义(子目录) +
            "\",\"递归子目录\":false}]}";
        const int 范围指纹 = xjs_result_Query(查询结果, "*.txt", 0, 子目录JSON.c_str(), FALSE);
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 范围指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(xjs_result_IsCompleted(查询结果, 范围指纹) == TRUE &&
                 xjs_result_GetCount(查询结果) == 0,
             "搜索范围非递归 sub 排除根下 a.txt");

        const int 递归指纹 = xjs_result_Query(查询结果, "*.log", 0, 子目录JSON.c_str(), FALSE);
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 递归指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(xjs_result_IsCompleted(查询结果, 递归指纹) == TRUE &&
                 xjs_result_GetCount(查询结果) == 1,
             "搜索范围 sub 命中 b.log");

        const std::string 甲路径 = (根 / "a.txt").string();
        const int 甲ID = xjs_db_GetFileIdByPath(扫描引擎, 甲路径.c_str());
        断言(甲ID >= 0 && xjs_db_SetAlias(扫描引擎, 甲ID, "秘密甲") == TRUE,
             "写别名进入名字池/别名索引");
        const int 别名指纹 =
            xjs_result_Query(查询结果, "秘密甲", 0, "{\"搜索范围\":[]}", FALSE);
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(查询结果, 别名指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(xjs_result_IsCompleted(查询结果, 别名指纹) == TRUE &&
                 xjs_result_GetCount(查询结果) == 1 &&
                 xjs_result_GetFileId(查询结果, 0) == 甲ID,
             "别名回退命中 a.txt");
        // 8-A 目录大小级联：关=直接子文件；开=全部后代文件之和。
        const int 根ID = xjs_db_GetFileIdByPath(扫描引擎, 根.string().c_str());
        const int 子ID = xjs_db_GetFileIdByPath(扫描引擎, (根 / "sub").string().c_str());
        const int 乙ID = xjs_db_GetFileIdByPath(扫描引擎, (根 / "sub" / "b.log").string().c_str());
        const long long 甲大小 = xjs_db_GetFileSize(扫描引擎, 甲ID);
        const long long 乙大小 = xjs_db_GetFileSize(扫描引擎, 乙ID);
        long long 全部文件大小 = 0;
        for (int ID = 0; ID < 扫描数; ++ID) {
            if (xjs_db_GetFileType(扫描引擎, ID) != 255) {
                全部文件大小 += xjs_db_GetFileSize(扫描引擎, ID);
            }
        }
        断言(根ID >= 0 && 子ID >= 0 && 乙ID >= 0 &&
                 xjs_db_GetFileSize(扫描引擎, 根ID) == 甲大小 &&
                 xjs_db_GetFileSize(扫描引擎, 子ID) == 乙大小,
             "目录大小默认只统计直接子文件");
        // P2-33 / 数据库:7627-7653：开=两遍仅直接子文件口径；关=不重算。
        断言(xjs_db_SetParentSizeSync(扫描引擎, TRUE) == TRUE &&
                 xjs_db_GetFileSize(扫描引擎, 根ID) == 甲大小,
             "开启上级目录大小同步按直接子文件口径重算");
        断言(xjs_db_SetParentSizeSync(扫描引擎, FALSE) == TRUE &&
                 xjs_db_GetFileSize(扫描引擎, 根ID) == 甲大小,
             "关闭同步不重算，保持原值");
        // 8-A 动态评分：AddBoostPath/AddBoostExt 规则 → 搜索线程内二次排序
        xjs_result* 增强结果 = xjs_result_Create(扫描引擎);
        断言(xjs_result_AddBoostPath(增强结果, 甲路径.c_str(), 5) >= 0 &&
                 xjs_result_AddBoostExt(增强结果, "txt", -2) >= 0,
             "评分规则登记");
        const int 增强指纹 = xjs_result_Query(增强结果, "*", 0, nullptr, FALSE);
        for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(增强结果, 增强指纹); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const int 增强命中 = xjs_result_GetCount(增强结果);
        断言(xjs_result_IsCompleted(增强结果, 增强指纹) == TRUE && 增强命中 >= 2,
             "评分搜索完成且命中全库");
        // 名次口径：路径递归建库把根目录行固定打 32767（路径根评分，接口/实现_数据库.cpp），
        // 它恒占第一，「某文件全库居首」在两平台都不成立（与平台无关的结构事实）。
        // 真正要验的是「AddBoostPath +5 生效」——故比同夹具两文件的相对名次：a.txt 必须压过 b.log。
        int 甲名次 = -1;
        int 乙名次 = -1;
        for (int 位 = 0; 位 < 增强命中; ++位) {
            const int 行ID = xjs_result_GetFileId(增强结果, 位);
            if (行ID == 甲ID) 甲名次 = 位;
            if (行ID == 乙ID) 乙名次 = 位;
        }
        断言(甲名次 >= 0 && 乙名次 >= 0 && 甲名次 < 乙名次,
             "路径加分 +5 / 后缀 -2 重排后 a.txt 名次压过 b.log");
        xjs_result_Destroy(增强结果);

        // xjs_result_ParallelForEach：范围/全量并行逐行回调、只读导出并发读、提前停止、门禁与参数错误码。
        {
            struct 行回调上下文 {
                int 起始 = 0;
                int 行数 = 0;
                std::vector<int> 每行次数;
                std::vector<int> 槽位ID;
                std::vector<long long> 槽位大小;
                std::atomic<int> 回调GetFileId一致{1};
                int 提前停止相对位 = -1;
            };
            auto 普通回调 = [](xjs_engine* 引擎, xjs_result* 结果, int 行号, int 文件ID,
                               void* 用户) -> int {
                auto* c = static_cast<行回调上下文*>(用户);
                const int 槽 = 行号 - c->起始;
                if (槽 < 0 || 槽 >= c->行数) return 0;
                // 每个行号槽位按契约只对应一个回调线程，并发写各自独立内存位置安全。
                c->每行次数[size_t(槽)] += 1;
                c->槽位ID[size_t(槽)] = 文件ID;
                c->槽位大小[size_t(槽)] = static_cast<long long>(xjs_db_GetFileSize(引擎, 文件ID));
                if (xjs_result_GetFileId(结果, 行号) != 文件ID) {
                    c->回调GetFileId一致.store(0, std::memory_order_relaxed);
                }
                if (c->提前停止相对位 >= 0 && 槽 == c->提前停止相对位) return 1;
                return 0;
            };
            auto 跑范围并核对 = [&](xjs_result* 结果, int 起始, int 请求行数, int 预期行数,
                                    int 线程数, int 提前停止位, bool 校验数值, const char* 标签) {
                行回调上下文 c;
                c.起始 = 起始;
                const int 容量 = 请求行数 > 预期行数 ? 请求行数 : 预期行数;
                c.行数 = 容量 > 1 ? 容量 : 1;
                c.每行次数.assign(static_cast<size_t>(c.行数), 0);
                c.槽位ID.assign(static_cast<size_t>(c.行数), -2);
                c.槽位大小.assign(static_cast<size_t>(c.行数), -2);
                c.提前停止相对位 = 提前停止位;
                const int 实返 = xjs_result_ParallelForEach(扫描引擎, 结果, 线程数, 普通回调, &c,
                                                            起始, 请求行数);
                bool 对 = 实返 == 预期行数 && 提前停止位 < 0 &&
                          c.回调GetFileId一致.load(std::memory_order_relaxed) == 1;
                if (提前停止位 >= 0) {
                    // 单线程提前停止：只触发前 提前停止位+1 行。
                    对 = 实返 == 提前停止位 + 1;
                    for (int j = 0; j < 提前停止位 + 1 && 对; ++j) {
                        对 = c.每行次数[size_t(j)] == 1;
                    }
                    对 = 对 && c.每行次数[size_t(提前停止位 + 1)] == 0;
                } else {
                    for (int j = 0; j < c.行数 && 对; ++j) {
                        const int 次数 = c.每行次数[size_t(j)];
                        if (j < 预期行数) {
                            const int 期望ID = xjs_result_GetFileId(结果, 起始 + j);
                            对 = 次数 == 1 && c.槽位ID[size_t(j)] == 期望ID;
                            if (校验数值) {
                                对 = 对 && c.槽位大小[size_t(j)] ==
                                              static_cast<long long>(xjs_db_GetFileSize(扫描引擎, 期望ID));
                            }
                        } else {
                            对 = 次数 == 0;
                        }
                    }
                }
                std::string 说明 = std::string("ParallelForEach ") + 标签;
                断言(对, 说明.c_str());
            };
            auto 等待完成 = [](xjs_result* 结果, int 指纹) {
                for (int 等待 = 0; 等待 < 2000 && !xjs_result_IsCompleted(结果, 指纹); ++等待) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                return xjs_result_IsCompleted(结果, 指纹) == TRUE;
            };

            // 0) 先准备直读默认结果（空词显示全部），同时取其真实 fileId 构造 >=2048 行的非直读夹具
            xjs_result* 直读结果 = xjs_result_Create(扫描引擎);
            断言(xjs_result_SetSearchSettings(直读结果, "{\"搜索词为空时显示所有文件\":true}") == TRUE,
                 "ParallelForEach 直读结果设置");
            const int d指纹 = xjs_result_Query(直读结果, "", 0, nullptr, FALSE);
            断言(等待完成(直读结果, d指纹) && 直读结果->对象.结果直读默认 == true &&
                     xjs_result_GetCount(直读结果) >= 1,
                 "ParallelForEach 直读默认夹具就绪且 结果直读默认=真");
            const int 直读行 = xjs_result_GetCount(直读结果);
            std::vector<int> 库内ID(static_cast<size_t>(直读行));
            for (int j = 0; j < 直读行; ++j) 库内ID[size_t(j)] = xjs_result_GetFileId(直读结果, j);

            // 1) 非直读（自有 m_数组）5000 行夹具：行数 > 2048 才会走 TBB 多工作线程分支
            xjs_result* 并行结果 = xjs_result_Create(扫描引擎);
            std::vector<std::int32_t> 夹具ID(5000);
            for (int i = 0; i < 5000; ++i) 夹具ID[size_t(i)] = 库内ID[size_t(i) % 库内ID.size()];
            迅捷搜::SQL::SQL输出列表 空SQL;
            并行结果->对象.事件_搜索完成(夹具ID, 并行结果->对象.m_用户输入.取本次搜索指纹(), 空SQL);
            断言(并行结果->对象.结果直读默认 == false && xjs_result_GetCount(并行结果) == 5000,
                 "ParallelForEach 非直读 5000 行夹具就绪（强制多线程分支）");
            const int 总行 = xjs_result_GetCount(并行结果);
            跑范围并核对(并行结果, 0, 0, 总行, 4, -1, true, "非直读全量多线程(rowCount=0)");
            跑范围并核对(并行结果, 1, 2, 2, 3, -1, true, "非直读范围[startIndex=1,rowCount=2)");
            跑范围并核对(并行结果, 0, 总行, 总行, 1, -1, true, "非直读单线程全量");
            跑范围并核对(并行结果, 总行 - 1, 100000, 1, 4, -1, true, "rowCount 超末尾自动截断");
            跑范围并核对(并行结果, 0, 3, 3, -5, -1, true, "threadCount<=0 自动取并发线程数");
            跑范围并核对(并行结果, 总行, 5, 0, 2, -1, false, "startIndex>=末尾返回0且不进入回调");
            跑范围并核对(并行结果, 0, 总行, 0, 1, 0, false, "单线程首行提前停止返回1");

            // 参数错误码
            行回调上下文 参数ctx;
            参数ctx.起始 = 0; 参数ctx.行数 = 1;
            参数ctx.每行次数.assign(1, 0); 参数ctx.槽位ID.assign(1, -2); 参数ctx.槽位大小.assign(1, -2);
            xjs_ClearLastError(扫描引擎);
            断言(xjs_result_ParallelForEach(nullptr, 并行结果, 1, 普通回调, &参数ctx, 0, 1) == 0 &&
                     xjs_GetLastError(扫描引擎) == XJS_ERROR_INVALID_ARG,
                 "ParallelForEach engine=null 返回0并置 INVALID_ARG");
            xjs_ClearLastError(扫描引擎);
            断言(xjs_result_ParallelForEach(扫描引擎, 并行结果, 1, nullptr, &参数ctx, 0, 1) == 0 &&
                     xjs_GetLastError(扫描引擎) == XJS_ERROR_INVALID_ARG,
                 "ParallelForEach callback=null 返回0并置 INVALID_ARG");
            xjs_ClearLastError(扫描引擎);
            断言(xjs_result_ParallelForEach(扫描引擎, 并行结果, 1, 普通回调, &参数ctx, -1, 1) == 0 &&
                     xjs_GetLastError(扫描引擎) == XJS_ERROR_INVALID_ARG,
                 "ParallelForEach startIndex<0 返回0并置 INVALID_ARG");
            xjs_ClearLastError(扫描引擎);
            断言(xjs_result_ParallelForEach(扫描引擎, 并行结果, 1, 普通回调, &参数ctx, 0, -1) == 0 &&
                     xjs_GetLastError(扫描引擎) == XJS_ERROR_INVALID_ARG,
                 "ParallelForEach rowCount<0 返回0并置 INVALID_ARG");

            // 门禁：持引擎读锁的外部线程调用 → 拒绝 THREAD_FORBIDDEN；回调内嵌套调用 → 拒绝 THREAD_FORBIDDEN。
            xjs_ClearLastError(扫描引擎);
            const BOOL 加锁成 = xjs_Lock(扫描引擎, TRUE);
            const int 持锁返回 = 加锁成 ? xjs_result_ParallelForEach(扫描引擎, 并行结果, 2, 普通回调, &参数ctx, 0, 1) : -1;
            const int 持锁错误 = xjs_GetLastError(扫描引擎);
            if (加锁成) xjs_Unlock(扫描引擎, TRUE);
            断言(加锁成 && 持锁返回 == 0 && 持锁错误 == XJS_ERROR_THREAD_FORBIDDEN,
                 "ParallelForEach 调用线程持引擎读锁时拒绝并置 THREAD_FORBIDDEN");

            auto 嵌套测试回调 = [](xjs_engine* 引擎, xjs_result* 结果, int, int, void* 用户) -> int {
                auto* 数据 = static_cast<std::pair<int, int>*>(用户);
                xjs_ClearLastError(引擎);
                const int r = xjs_result_ParallelForEach(
                    引擎, 结果, 1, [](xjs_engine*, xjs_result*, int, int, void*) -> int { return 0; },
                    nullptr, 0, 1);
                数据->second = xjs_GetLastError(引擎);
                数据->first = r;
                return 1;
            };
            std::pair<int, int> 嵌套结果{-1, 0};
            const int 外层返 = xjs_result_ParallelForEach(扫描引擎, 并行结果, 2, 嵌套测试回调, &嵌套结果, 0, 1);
            断言(外层返 == 1 && 嵌套结果.first == 0 && 嵌套结果.second == XJS_ERROR_THREAD_FORBIDDEN,
                 "ParallelForEach 回调内(XJS_THREAD_SEARCH)嵌套调用被拒绝并置 THREAD_FORBIDDEN");

            // 2) 直读默认视图补充并行范围
            跑范围并核对(直读结果, 0, 0, 直读行, 4, -1, true, "直读默认视图全量");
            跑范围并核对(直读结果, 1, 2, 2, 2, -1, true, "直读默认视图子范围并行");

            // 3) 空结果：正常返回 0 且不写错误码
            xjs_result* 空结果 = xjs_result_Create(扫描引擎);
            const int e指纹 = xjs_result_Query(空结果, "__no_such_file_zzz__.qqq", 0, nullptr, FALSE);
            断言(等待完成(空结果, e指纹) && xjs_result_GetCount(空结果) == 0, "ParallelForEach 空结果夹具为0");
            xjs_ClearLastError(扫描引擎);
            断言(xjs_result_ParallelForEach(扫描引擎, 空结果, 4, 普通回调, nullptr, 0, 0) == 0 &&
                     xjs_GetLastError(扫描引擎) == XJS_ERROR_OK,
                 "ParallelForEach 空结果返回0且不写错误码");
            xjs_result_Destroy(空结果);
            xjs_result_Destroy(直读结果);
            xjs_result_Destroy(并行结果);
        }

        // 根目录遍历指纹：xjs_db_GetRootFingerprint 规范化读取、ScanPath 换 GUID、增量互不干扰、
        // Save/Load 持久化与 xjs_db_Clear 清空。卷根与文件夹根共用扫描执行同一收口，这里用轻量文件夹根验证。
        {
            using 迅捷搜::引擎::根指纹规范键;
            if (迅捷搜::平台::平台有盘符()) {
                断言(根指纹规范键("c:") == "C:" && 根指纹规范键("c:/") == "C:" &&
                         根指纹规范键("C:\\") == "C:" && 根指纹规范键("d:\\Folder\\") == "D:\\Folder",
                     "根指纹规范键 Windows 盘符大写与卷根去尾斜杠");
            } else {
                断言(根指纹规范键("/") == "/" && 根指纹规范键("/tmp/fp/") == "/tmp/fp",
                     "根指纹规范键 POSIX 根与去尾斜杠");
            }

            const auto 根A = std::filesystem::temp_directory_path() / "xjs_fp_fixture_a";
            const auto 根B = std::filesystem::temp_directory_path() / "xjs_fp_fixture_b";
            std::error_code 清理错;
            std::filesystem::remove_all(根A, 清理错);
            std::filesystem::remove_all(根B, 清理错);
            std::filesystem::create_directories(根A / "sub_fp", 清理错);
            std::filesystem::create_directories(根B, 清理错);
            std::ofstream(根A / "a.txt") << "alpha";
            std::ofstream(根B / "b.txt") << "beta";
            const auto 转JSON = [](const std::filesystem::path& p) {
                std::string 转义;
                for (const char c : p.string()) {
                    if (c == '\\' || c == '"') 转义.push_back('\\');
                    转义.push_back(c);
                }
                return std::string("[\"") + 转义 + "\"]";
            };
            const std::string A文本 = 根A.string();
            const std::string B文本 = 根B.string();

            xjs_engine* 指纹引擎 = xjs_Create();
            xjs_ClearLastError(指纹引擎);
            断言(std::strlen(xjs_db_GetRootFingerprint(指纹引擎, A文本.c_str())) == 0 &&
                     xjs_GetLastError(指纹引擎) == XJS_ERROR_OK,
                 "未遍历根指纹返回空串且不置错误码");
            xjs_ClearLastError(指纹引擎);
            断言(xjs_db_GetRootFingerprint(nullptr, A文本.c_str())[0] == '\0' &&
                     xjs_db_GetRootFingerprint(指纹引擎, nullptr)[0] == '\0' &&
                     xjs_GetLastError(指纹引擎) == XJS_ERROR_INVALID_ARG,
                 "GetRootFingerprint 空引擎/空路径参数拒绝并置 INVALID_ARG");
            xjs_ClearLastError(指纹引擎);

            断言(xjs_db_ScanPath(指纹引擎, 转JSON(根A).c_str(), FALSE) == TRUE, "指纹夹具扫描根A");
            const std::string 指纹A1 = xjs_db_GetRootFingerprint(指纹引擎, A文本.c_str());
            断言(指纹A1.size() == 36 &&
                     xjs_db_GetRootFingerprint(指纹引擎, (A文本 + "/").c_str()) == 指纹A1,
                 "遍历后根A生成 36 位 GUID 且尾斜杠变体同键命中");
            断言(std::string(xjs_db_GetRootFingerprint(指纹引擎, B文本.c_str())).empty(),
                 "未扫描的根B无指纹");

            std::ofstream(根A / "a2.txt") << "gamma";
            断言(xjs_db_ScanPath(指纹引擎, 转JSON(根A).c_str(), FALSE) == TRUE, "增量重扫根A");
            const std::string 指纹A2 = xjs_db_GetRootFingerprint(指纹引擎, A文本.c_str());
            断言(!指纹A2.empty() && 指纹A2 != 指纹A1, "增量重扫根A后指纹变更");

            断言(xjs_db_ScanPath(指纹引擎, 转JSON(根B).c_str(), FALSE) == TRUE, "补扫根B");
            const std::string 指纹B1 = xjs_db_GetRootFingerprint(指纹引擎, B文本.c_str());
            std::ofstream(根A / "a3.txt") << "delta";
            断言(!指纹B1.empty() &&
                     xjs_db_ScanPath(指纹引擎, 转JSON(根A).c_str(), FALSE) == TRUE,
                 "重扫根A前根B指纹就绪");
            const std::string 指纹A3 = xjs_db_GetRootFingerprint(指纹引擎, A文本.c_str());
            断言(!指纹A3.empty() && 指纹A3 != 指纹A2 &&
                     xjs_db_GetRootFingerprint(指纹引擎, B文本.c_str()) == 指纹B1,
                 "重扫根A只换根A指纹，根B指纹保持不变");

            const auto 指纹库文件 = std::filesystem::temp_directory_path() / "xjs_fp_fixture.dat";
            std::filesystem::remove(指纹库文件, 清理错);
            xjs_engine* 载指纹引擎 = xjs_Create();
            const BOOL 指纹存成 = xjs_db_Save(指纹引擎, 指纹库文件.string().c_str());
            const int 指纹载码 = 指纹存成 ? xjs_db_Load(载指纹引擎, 指纹库文件.string().c_str(), FALSE) : -1;
            断言(指纹存成 == TRUE && 指纹载码 == XJS_LOAD_OK &&
                     xjs_db_GetRootFingerprint(载指纹引擎, A文本.c_str()) == 指纹A3 &&
                     xjs_db_GetRootFingerprint(载指纹引擎, (B文本 + "/").c_str()) == 指纹B1,
                 "根指纹随 Save/Load 落盘恢复且键规范化一致");
            断言(xjs_db_Clear(载指纹引擎) == TRUE &&
                     std::string(xjs_db_GetRootFingerprint(载指纹引擎, A文本.c_str())).empty(),
                 "xjs_db_Clear 同时清空根目录指纹");
            xjs_Destroy(载指纹引擎);
            std::filesystem::remove(指纹库文件, 清理错);

            xjs_Destroy(指纹引擎);
            std::filesystem::remove_all(根A, 清理错);
            std::filesystem::remove_all(根B, 清理错);
        }

        // 8-A XJS_RESULT_EVENT_WAIT：waitComplete 真时调用线程触发等待回调；返回 CONTINUE 等搜索完成。
        {
            xjs_result* 等待结果 = xjs_result_Create(扫描引擎);
            std::atomic<int> 等待次数{0};
            auto 等待回调 = [](void* 用户, xjs_engine*, xjs_result*, int) -> int {
                static_cast<std::atomic<int>*>(用户)->fetch_add(1, std::memory_order_relaxed);
                return XJS_SEARCH_WAIT_CONTINUE;
            };
            断言(xjs_result_SetCallback(
                     等待结果, XJS_RESULT_EVENT_WAIT,
                     reinterpret_cast<const void*>(+等待回调), &等待次数) == TRUE,
                 "WAIT 回调登记");
            int 等待指纹 = -1;
            std::thread 等待线程([&] {
                等待指纹 = xjs_result_Query(等待结果, "*", 0, nullptr, TRUE);
            });
            等待线程.join();
            断言(等待指纹 > 0 && 等待次数.load(std::memory_order_relaxed) >= 1 &&
                     xjs_result_IsCompleted(等待结果, 等待指纹) == TRUE,
                 "waitComplete 触发 WAIT 回调并等待搜索完成");
            xjs_result_Destroy(等待结果);
        }

        // 8-A 筛选器 sync_existing_db：新后缀表直接重算全库文件类型，目录保持 255。
        const std::string 原筛选JSON = xjs_filter_GetFilterJSON(扫描引擎);
        const char* 自定义筛选 =
            "[{\"名称\":\"全部\",\"类型\":0},{\"名称\":\"文件夹\",\"类型\":255},"
            "{\"名称\":\"甲类\",\"类型\":42,\"后缀\":\"TXT\"}]";
        断言(xjs_filter_SetFilterJSON(扫描引擎, 自定义筛选, TRUE, FALSE) == TRUE &&
                 xjs_db_GetFileType(扫描引擎, 甲ID) == 42,
             "sync_existing_db 按新后缀表重算 a.txt 类型 42");
        // 8-A refresh_results：批量改库后清空候选查询序，下次 Query 重新取默认序；当前结果数组不动。
        const char* 自定义筛选2 =
            "[{\"名称\":\"全部\",\"类型\":0},{\"名称\":\"文件夹\",\"类型\":255},"
            "{\"名称\":\"乙类\",\"类型\":41,\"后缀\":\"TXT\"}]";
        xjs_result* 刷新结果 = xjs_result_Create(扫描引擎);
        刷新结果->对象.m_等待查询ID = {甲ID};
        断言(xjs_filter_SetFilterJSON(扫描引擎, 自定义筛选2, TRUE, TRUE) == TRUE &&
                 xjs_db_GetFileType(扫描引擎, 甲ID) == 41 &&
                 刷新结果->对象.m_等待查询ID.empty(),
             "refresh_results 清空已登记结果的候选查询序");
        刷新结果->对象.m_等待查询ID = {甲ID};
        断言(xjs_filter_SetFilterJSON(扫描引擎, 原筛选JSON.c_str(), TRUE, FALSE) == TRUE &&
                 !刷新结果->对象.m_等待查询ID.empty(),
             "refresh_results 假时保留候选查询序");
        xjs_result_Destroy(刷新结果);
        断言(xjs_filter_SetFilterJSON(扫描引擎, 原筛选JSON.c_str(), TRUE, FALSE) == TRUE &&
                 xjs_db_GetFileType(扫描引擎, 甲ID) == 80,
             "恢复默认筛选配置后 a.txt 类型回到文档 80");
        // 8-A 排除目录 Add 立即删库内整棵子树。
        const int 删除前条数 = xjs_db_GetFileCount(扫描引擎);
        断言(xjs_db_AddExcludedDir(扫描引擎, (根 / "sub").string().c_str()) == TRUE &&
                 xjs_db_GetFileCount(扫描引擎) < 删除前条数 &&
                 xjs_db_GetFileIdByPath(扫描引擎, (根 / "sub" / "b.log").string().c_str()) < 0,
             "AddExcludedDir 立即删除 sub 整棵子树");

        xjs_result_Destroy(查询结果);

        // Q-022 普通内容谓词：名称命中后还要读正文，a.txt 内容 A 命中，c.txt 内容 C 不命中。
        {
            const int 内容丙ID =
                xjs_db_GetFileIdByPath(扫描引擎, (根 / "aliasdir" / "c.txt").string().c_str());
            断言(扫描甲ID >= 0 && 内容丙ID >= 0, "Q-022 内容谓词夹具 ID");
            // 临时目录在默认读取黑名单里；清空名单只影响本夹具，后面随即销毁扫描引擎。
            断言(扫描引擎->读取限制配置.从JSON载入(
                     R"({"白名单":[],"黑名单":[]})"),
                 "Q-022 内容谓词临时目录解除读取黑名单");
            xjs_result* 内容结果 = xjs_result_Create(扫描引擎);
            迅捷搜::查询::搜索筛选条件 内容筛选;
            内容筛选.内容包含 = "A";
            迅捷搜::查询::搜索环境 内容环境;
            内容环境.库 = 扫描引擎->数据库.get();
            内容环境.名字池 = &扫描引擎->文件名池;
            内容环境.别名表 = &扫描引擎->别名索引;
            内容环境.读取限制 = &扫描引擎->读取限制配置;
            内容环境.根表 = &扫描引擎->索引->根表();
            内容环境.子链 = &扫描引擎->索引->子链();
            内容环境.结果 = &内容结果->对象;
            内容环境.设置 = &内容结果->对象.m_搜索设置;
            内容环境.文件评分字段开启 = true;
            内容环境.别名功能开启指针 = &扫描引擎->别名字段开启;
            auto 内容评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
                内容环境, "*.txt", 迅捷搜::查询::搜索类型::通配符,
                内容结果->对象.取类型筛选副本(), 内容结果->对象.m_搜索设置,
                内容筛选, 0);
            断言(内容评估->评估(扫描甲ID) == 迅捷搜::查询::单文件评估器::结论::命中,
                 "Q-022 内容谓词 A 命中 a.txt");
            断言(内容评估->评估(内容丙ID) == 迅捷搜::查询::单文件评估器::结论::未命中,
                 "Q-022 内容谓词 A 排除 c.txt");
            xjs_result_Destroy(内容结果);
        }
    {
        // D-149 旧源 API: scanPath(async=true) 立即返回，后台遍历线程由 IsScanning 轮询。
        const auto 异步根 = std::filesystem::temp_directory_path() / "xjs_scan_async";
        std::error_code 异步错误;
        std::filesystem::remove_all(异步根, 异步错误);
        std::filesystem::create_directories(异步根, 异步错误);
        for (int 序号 = 0; 序号 < 1200; ++序号) {
            std::ofstream(异步根 / ("f" + std::to_string(序号) + ".txt")) << "x";
        }
        std::string 异步转义;
        for (const char 字符 : 异步根.string()) {
            if (字符 == '\\' || 字符 == '"') 异步转义.push_back('\\');
            异步转义.push_back(字符);
        }
        const std::string 异步JSON = "[\"" + 异步转义 + "\"]";
        xjs_engine* 异步引擎 = xjs_Create();
        const bool 异步启动 = xjs_db_ScanPath(异步引擎, 异步JSON.c_str(), TRUE) == TRUE;
        const auto 枚举忙 = [异步引擎]() {
            const int 状态 = xjs_db_GetEngineState(异步引擎);
            return 状态 == XJS_DB_STATE_LOADING || 状态 == XJS_DB_STATE_SCANNING;
        };
        const bool 启动时在扫 = xjs_db_GetEngineState(异步引擎) == XJS_DB_STATE_SCANNING;
        for (int 等待 = 0; 等待 < 10000 && 枚举忙(); ++等待) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const int 异步数 = xjs_db_GetFileCount(异步引擎);
        断言(异步启动 && 启动时在扫 && !枚举忙() && 异步数 >= 1200,
             "ScanPath async 后台遍历并可由 GetEngineState 轮询完成");
        xjs_Destroy(异步引擎);
        std::filesystem::remove_all(异步根, 异步错误);
    }

        {
            // D-412/D-413：文件夹索引扫描=自动登记监听；扫描开始前已起监听，队列在暂停态积压，
            // 解锁后统一消费。这里验证登记 + 扫描后的实时新建确实能入库（POSIX inotify /
            // Windows ReadDirectoryChangesW 两条平台路径共用同一断言）。
            const auto 根字节 = 根.u8string();
            const std::string 根UTF8(根字节.begin(), 根字节.end());
            std::string 转义根;
            for (const char 字符 : 根UTF8) {
                if (字符 == '\\' || 字符 == '"') 转义根.push_back('\\');
                转义根.push_back(字符);
            }
            const char* 监控JSON = xjs_sync_GetMonitoredDrives(扫描引擎);
            断言(xjs_sync_IsRunning(扫描引擎) == TRUE &&
                     std::strstr(监控JSON, 转义根.c_str()) != nullptr,
                 "ScanPath 文件夹索引自动登记监听根");
            const auto 实时路径 = 根 / std::filesystem::u8path("实时新增.txt");
            std::ofstream(实时路径) << "live";
            const auto 实时字节 = 实时路径.u8string();
            const std::string 实时新增(实时字节.begin(), 实时字节.end());
            int 实时ID = -1;
            for (int 等待 = 0; 等待 < 5000 && 实时ID < 0; ++等待) {
                实时ID = xjs_db_GetFileIdByPath(扫描引擎, 实时新增.c_str());
                if (实时ID < 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            断言(实时ID >= 0, "ScanPath 自动监听后实时新建文件入库");
        }
        xjs_Destroy(扫描引擎);
        std::filesystem::remove_all(根, 错误);
    }

    // ---- Q-022：单文件评估器 + 结果集有序插入/预移除/复评估 ----
    {
        xjs_engine* q引擎 = xjs_Create();
        断言(q引擎 != nullptr, "Q-022 夹具引擎");
        // 可选字段必须先注册（AddField 重建 schema），否则写字段是空操作。
        for (const char* 字段名 : {"文件大小", "修改时间", "文件评分"}) {
            xjs_db_AddField(q引擎, 字段名, nullptr);
        }
        auto* q库 = q引擎->数据库.get();
        const int q根 = q库->分配ID();
        q库->置文件名索引(q根, q引擎->文件名池.新建_唯一("Q:"));
        q库->写字段(q根, 迅捷搜::存储::字段_文件类型, 255);
        q库->写字段(q根, 迅捷搜::存储::字段_父索引, -1);
        const int q甲 = q库->分配ID();
        q库->置文件名索引(q甲, q引擎->文件名池.新建_唯一("a.txt"));
        q库->写字段(q甲, 迅捷搜::存储::字段_文件类型, 80);
        q库->写字段(q甲, 迅捷搜::存储::字段_父索引, q根);
        const int q乙 = q库->分配ID();
        q库->置文件名索引(q乙, q引擎->文件名池.新建_唯一("b.txt"));
        q库->写字段(q乙, 迅捷搜::存储::字段_文件类型, 80);
        q库->写字段(q乙, 迅捷搜::存储::字段_父索引, q根);
        const int q丙 = q库->分配ID();
        q库->置文件名索引(q丙, q引擎->文件名池.新建_唯一("c.txt"));
        q库->写字段(q丙, 迅捷搜::存储::字段_文件类型, 80);
        q库->写字段(q丙, 迅捷搜::存储::字段_父索引, q根);
        const int q图 = q库->分配ID();
        q库->置文件名索引(q图, q引擎->文件名池.新建_唯一("p.png"));
        q库->写字段(q图, 迅捷搜::存储::字段_文件类型, 41);
        q库->写字段(q图, 迅捷搜::存储::字段_父索引, q根);
        q库->写字段(q甲, 迅捷搜::存储::字段_文件大小, 50);
        q库->写字段(q丙, 迅捷搜::存储::字段_文件大小, 50);
        q引擎->索引->重建根表与子链();
        q引擎->索引已重建 = true;

        xjs_result* q结果 = xjs_result_Create(q引擎);
        断言(q结果 != nullptr, "Q-022 结果 Create");
        std::vector<std::int32_t> q初始;
        迅捷搜::SQL::SQL输出列表 q空输出;
        q结果->对象.事件_搜索完成(q初始, 0, q空输出);

        迅捷搜::查询::搜索环境 q环境;
        q环境.库 = q库;
        q环境.名字池 = &q引擎->文件名池;
        q环境.别名表 = &q引擎->别名索引;
        q环境.默认查询序 = q引擎->默认查询序.get();
        q环境.根表 = &q引擎->索引->根表();
        q环境.子链 = &q引擎->索引->子链();
        q环境.结果 = &q结果->对象;
        q环境.设置 = &q结果->对象.m_搜索设置;
        q环境.文件评分字段开启 = false;
        q环境.别名功能开启指针 = &q引擎->别名字段开启;
        迅捷搜::查询::搜索筛选条件 q筛选;
        迅捷搜::查询::类型筛选 q类型;
        auto q评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "*.txt", 迅捷搜::查询::搜索类型::通配符, q类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(q评估->可用(), "Q-022 评估器可用");
        断言(q评估->可单文件评估(), "Q-022 普通通配可单文件评估");
        断言(q评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 甲命中");
        断言(q评估->评估(q乙) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 乙命中");

        // 别名每事件刷新：评估器构造后才开别名、才给高 ID 落别名，
        // 缓存参数若沿用构造期快照会漏掉这个新建文件。
        auto q别名评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "别名*", 迅捷搜::查询::搜索类型::通配符, q类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(q别名评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 别名开启前不命中");
        const std::int32_t q别名槽 = q引擎->文件名池.新建_唯一("别名甲");
        断言(q引擎->别名索引.设置(q甲, q别名槽), "Q-022 别名表落高 ID");
        q引擎->别名字段开启 = true;
        断言(q别名评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 别名开关/位图上限每事件刷新后命中");

        // 空词快捷路径 + 类型筛选：空词不是二次全匹配，但必须复查选中类型。
        迅捷搜::查询::类型筛选 q全类型;
        auto q空词评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "", 迅捷搜::查询::搜索类型::通配符, q全类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(q空词评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 空词 + 显示所有文件命中");
        迅捷搜::查询::类型筛选 q仅图片;
        q仅图片.全不选();
        q仅图片.置(41);
        auto q空词仅图 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "", 迅捷搜::查询::搜索类型::通配符, q仅图片,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(q空词仅图->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 空词类型筛选排除 txt");
        断言(q空词仅图->评估(q图) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 空词类型筛选保留 png");
        迅捷搜::查询::搜索设置 q空词关设置 = q结果->对象.m_搜索设置;
        q空词关设置.搜索词为空时显示所有文件 = false;
        auto q空词关 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "", 迅捷搜::查询::搜索类型::通配符, q全类型,
            q空词关设置, q筛选, 0);
        断言(q空词关->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 空词关闭显示所有文件 → 不入结果");

        // 普通路径模式：目标自动识别带分隔符的搜索词，按完整路径匹配。
        const std::string q路径词 = std::string("Q:") + 迅捷搜::平台::路径分隔符() + "*.txt";
        auto q路径评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, q路径词, 迅捷搜::查询::搜索类型::通配符, q全类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(q路径评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 普通路径模式命中 a.txt");

        // Lua 过滤：每个事件独立求值。
        const std::int32_t q甲名槽 = q库->取文件名索引(q甲);
        const std::int32_t q乙名槽 = q库->取文件名索引(q乙);
        断言(q甲名槽 >= 0 && q引擎->文件名池.取文本(static_cast<std::size_t>(q甲名槽)) == "a.txt",
             "Q-022 甲初始名 a.txt");
        断言(q乙名槽 >= 0 && q引擎->文件名池.取文本(static_cast<std::size_t>(q乙名槽)) == "b.txt",
             "Q-022 乙初始名 b.txt");
        auto qLua评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "f.fname() == 'a.txt'", 迅捷搜::查询::搜索类型::Lua过滤, q全类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(qLua评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 Lua 过滤 a.txt 命中");
        断言(qLua评估->评估(q乙) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 Lua 过滤 b.txt 未命中");

        // 多重搜索：逐阶段判定，任一阶段不命中即不属于结果。
        const std::string q多重词 =
            R"([{"搜索模式":"通配符","搜索词":"*.txt"},{"搜索模式":"通配符","搜索词":"a*"}])";
        auto q多重评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, q多重词, 迅捷搜::查询::搜索类型::多重搜索, q全类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(q多重评估->可单文件评估(), "Q-022 多重阶段可单文件评估");
        断言(q多重评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 多重阶段全部命中");
        断言(q多重评估->评估(q乙) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 多重阶段任一未命中");
        q结果->对象.置单文件评估器(q评估);
        // 用非默认查询字段（修改时间升序）保证结果对象走自己的字段比较；
        // 初始数组由两次新增自己建立，避免手工顺序与比较器不一致。
        xjs_result_SetSortField(q结果, "修改时间", TRUE);
        q结果->对象.是否乱序 = false;  // SetSortField 在空结果上也会置乱序；本夹具模拟搜索完成后的有序态
        断言(q结果->对象.新增搜索结果(q甲), "Q-022 新增甲");
        断言(q结果->对象.新增搜索结果(q丙), "Q-022 新增丙");
        断言(xjs_result_GetFileIdIndex(q结果, q甲) == 0 &&
                 xjs_result_GetFileIdIndex(q结果, q丙) == 1,
             "Q-022 初始两个按名字升序");

        断言(q结果->对象.新增搜索结果(q乙), "Q-022 新增搜索结果 插入");
        断言(xjs_result_GetCount(q结果) == 3, "Q-022 插入后 3 行");
        断言(xjs_result_GetFileIdIndex(q结果, q乙) == 1, "Q-022 插入位置按默认序");

        // 未预移除的修改：旧源 SQL/多重分支只发“变化(假)”刷新，不重复插入。
        断言(q结果->对象.完成文件变化(q乙, 3), "Q-022 命中在结果中的修改仍通知" );
        断言(xjs_result_GetCount(q结果) == 3 && xjs_result_GetFileIdIndex(q结果, q乙) == 1,
             "Q-022 重复修改不新增行");

        auto q前 = q结果->对象.准备文件变化(q甲, 3);
        断言(q前.改前在结果 && q前.已移除 && q前.需要后置,
             "Q-022 修改：排序字段命中时预移除");
        const std::int32_t q甲新槽 = q引擎->文件名池.新建_唯一("z.txt");
        q库->置文件名索引(q甲, q甲新槽);
        断言(q结果->对象.完成文件变化(q甲, 3), "Q-022 修改后复评估");
        断言(xjs_result_GetFileIdIndex(q结果, q甲) == 2, "Q-022 修改后按新键重插");

        auto q前乙 = q结果->对象.准备文件变化(q乙, 3);
        断言(q前乙.已移除, "Q-022 修改乙预移除");
        const std::int32_t q乙新槽 = q引擎->文件名池.新建_唯一("b.log");
        q库->置文件名索引(q乙, q乙新槽);
        断言(q结果->对象.完成文件变化(q乙, 3), "Q-022 修改后未命中移除");
        断言(xjs_result_GetFileIdIndex(q结果, q乙) == -1, "Q-022 未命中不在结果");

        auto q前丙 = q结果->对象.准备文件变化(q丙, 4);
        断言(q前丙.改前在结果 && q前丙.已移除 && q前丙.需要后置,
             "Q-022 重命名预移除");
        q库->置文件名索引(q丙, q引擎->文件名池.新建_唯一("c2.txt"));
        断言(q结果->对象.完成文件变化(q丙, 4), "Q-022 重命名后复评估");
        断言(xjs_result_GetFileIdIndex(q结果, q丙) >= 0, "Q-022 重命名后仍在结果");

        // SQL/Lua/多重：修改后仍命中且未预移除时，旧源只发“变化(假)”刷新显示值，
        // 不能再走 新增 路径把已有行当新增（重复插入失败后也不应沉默丢通知）。
        auto qLua命中 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "f.fname() == 'c2.txt'", 迅捷搜::查询::搜索类型::Lua过滤, q全类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        q结果->对象.置单文件评估器(qLua命中);
        q结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::Lua过滤;
        xjs_result_SetSortField(q结果, "文件名", TRUE);
        q结果->对象.是否乱序 = true;  // 测试夹具数组未经过搜索排序，用线性定位验证语义
        const auto q前Lua修改 = q结果->对象.准备文件变化(q丙, 3);
        断言(q前Lua修改.改前在结果 && !q前Lua修改.已移除 && q前Lua修改.需要后置,
             "Q-022 Lua 修改命中在结果中不预移除");
        const int qLua修改前行数 = xjs_result_GetCount(q结果);
        断言(q结果->对象.完成文件变化(q丙, 3),
             "Q-022 Lua 修改命中发变化(假)");
        断言(xjs_result_GetCount(q结果) == qLua修改前行数 &&
                xjs_result_GetFileIdIndex(q结果, q丙) >= 0,
             "Q-022 Lua 修改命中不重复插入");

        // 重命名即使不可复评估（Lua执行/无 WHERE SQL/聚合 SQL），旧源数据库仍会在改库前
        // 按旧键预定位移除；改后只发“变化(真)”剔除，不再插回。
        auto q不可评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "", 迅捷搜::查询::搜索类型::Lua执行, q全类型,
            q结果->对象.m_搜索设置, q筛选, 0);
        断言(!q不可评估->可单文件评估(), "Q-022 Lua执行不可单文件评估");
        q结果->对象.置单文件评估器(q不可评估);
        const auto q前不可评估 = q结果->对象.准备文件变化(q丙, 4);
        断言(q前不可评估.改前在结果 && q前不可评估.已移除 && q前不可评估.需要后置,
             "Q-022 不可评估重命名仍预移除旧行");
        q库->置文件名索引(q丙, q引擎->文件名池.新建_唯一("d.txt"));
        断言(q结果->对象.完成文件变化(q丙, 4), "Q-022 不可评估重命名发变化(真)");
        断言(xjs_result_GetFileIdIndex(q结果, q丙) == -1,
             "Q-022 不可评估重命名旧行不复活");

        // Lua执行：旧源顶层同步直接跳过，但 数据库_重命名 仍会预定位移除旧行；
        // 此处验证只摘行、不触发单文件复评估。
        q结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::Lua执行;
        const auto q前Lua执行 = q结果->对象.准备文件变化(q甲, 4);
        断言(q前Lua执行.改前在结果 && q前Lua执行.已移除 && q前Lua执行.需要后置,
             "Q-022 Lua执行重命名仍预移除旧行");
        q库->置文件名索引(q甲, q引擎->文件名池.新建_唯一("e.txt"));
        断言(!q结果->对象.完成文件变化(q甲, 4),
             "Q-022 Lua执行重命名不做单文件复评估");
        断言(xjs_result_GetFileIdIndex(q结果, q甲) == -1,
             "Q-022 Lua执行重命名不复活旧行");
        q结果->对象.置单文件评估器(q评估);
        q结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        q结果->对象.是否乱序 = false;
        断言(q结果->对象.新增搜索结果(q甲), "Q-022 Lua执行测试后补回 q甲");
        q结果->对象.禁用创建更新.store(true);
        const int q禁用前数 = xjs_result_GetCount(q结果);
        const auto q禁用前 = q结果->对象.准备文件变化(q图, 1);
        断言(!q禁用前.需要后置, "Q-022 禁用创建更新 → 新建不预评估");
        断言(!q结果->对象.完成文件变化(q图, 1) &&
                xjs_result_GetCount(q结果) == q禁用前数,
             "Q-022 禁用创建更新 → 新建不入结果");
        q结果->对象.禁用创建更新.store(false);


        // 引擎桥：同步消费者回调最终落到已登记结果对象，而不是只测结果类方法。
        const bool q桥前 = 迅捷搜::引擎::通知结果单文件变化前(q引擎, q甲, 3);
        断言(q桥前, "Q-022 引擎桥 变化前");
        迅捷搜::引擎::通知结果单文件变化后(q引擎, q甲, 3);
        断言(xjs_result_GetFileIdIndex(q结果, q甲) >= 0, "Q-022 引擎桥 变化后仍命中");

        q结果->对象.清除单文件评估器();
        xjs_result_Destroy(q结果);

        // 生产入口：xjs_result_Query 收口后必须给结果对象注入单文件评估器。
        xjs_result* q查询结果 = xjs_result_Create(q引擎);
        int q指纹 = 0;
        std::thread q查询线程([&] {
            q指纹 = xjs_result_Query(q查询结果, "*.txt", 0, nullptr, TRUE);
        });
        q查询线程.join();
        断言(q指纹 > 0, "Q-022 Query 返回指纹");
        断言(xjs_result_GetCount(q查询结果) == 2, "Q-022 Query 搜到改名后的两个 txt");
        断言(q查询结果->对象.有单文件评估器(), "Q-022 Query 收口注入评估器");
        const bool q查询桥前 = 迅捷搜::引擎::通知结果单文件变化前(q引擎, q甲, 3);
        断言(q查询桥前, "Q-022 Query 结果注册表 → 变化前");
        迅捷搜::引擎::通知结果单文件变化后(q引擎, q甲, 3);
        断言(xjs_result_GetCount(q查询结果) == 2 &&
                xjs_result_GetFileIdIndex(q查询结果, q甲) >= 0,
             "Q-022 Query 结果先移除后仍命中 → 重新插入/保持在结果");
        xjs_result_Destroy(q查询结果);

        // 范围条件每事件刷新：评估器构造时的 q筛选 为空，父ID 由结果对象的
        // 用户输入在每次评估时重新解析；范围外的 txt 不得命中。
        const int q外 = q库->分配ID();
        q库->置文件名索引(q外, q引擎->文件名池.新建_唯一("outside.txt"));
        q库->写字段(q外, 迅捷搜::存储::字段_文件类型, 80);
        q库->写字段(q外, 迅捷搜::存储::字段_父索引, -1);
        q引擎->索引->重建根表与子链();
        xjs_result* q范围结果 = xjs_result_Create(q引擎);
        断言(q范围结果 != nullptr, "Q-022 范围夹具结果 Create");
        q范围结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        const std::int32_t q范围指纹 = q范围结果->对象.m_用户输入.写内容(
            "*.txt", 迅捷搜::查询::搜索类型::通配符,
            R"({"搜索范围":[{"路径":"Q:","递归子目录":true}]})");
        断言(q范围指纹 > 0, "Q-022 范围筛选 JSON 写入");
        q环境.结果 = &q范围结果->对象;
        q环境.设置 = &q范围结果->对象.m_搜索设置;
        auto q范围评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "*.txt", 迅捷搜::查询::搜索类型::通配符, q类型,
            q范围结果->对象.m_搜索设置, q筛选, 0);
        断言(q范围评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::命中,
             "Q-022 范围路径 Q: 内命中");
        断言(q范围评估->评估(q外) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 范围路径外不命中");
        xjs_result_Destroy(q范围结果);

        // P1 小结果直接排序快路径：当前结果行数很少时表头排序直接按单文件评估器原地排序，
        // 不扫全库构建 6M 级候选序；排序结果必须与全库候选序口径一致（含升/降序平局规则），
        // 且下一次 Query 仍必须按当前排序字段输出（候选为空分支按需重建）。
        {
            xjs_result* q小结果 = xjs_result_Create(q引擎);
            断言(q小结果 != nullptr, "P1 小结果 Create");
            q小结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
            const std::int32_t 小指纹 = q小结果->对象.m_用户输入.写内容(
                "*", 迅捷搜::查询::搜索类型::通配符, "{}");
            q小结果->对象.m_用户输入.置搜索完成指纹(小指纹);
            std::vector<std::int32_t> 小初始 = {q丙, q图, q甲, q乙};
            迅捷搜::SQL::SQL输出列表 小空SQL;
            q小结果->对象.事件_搜索完成(小初始, 小指纹, 小空SQL);
            q环境.结果 = &q小结果->对象;
            q环境.设置 = &q小结果->对象.m_搜索设置;
            auto 小评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
                q环境, "*", 迅捷搜::查询::搜索类型::通配符, q全类型,
                q小结果->对象.m_搜索设置, q筛选, 0, 小指纹);
            q小结果->对象.置单文件评估器(小评估);
            断言(q小结果->对象.有单文件评估器(), "P1 小结果已注入评估器");

            xjs_result_SetSortField(q小结果, "文件大小", TRUE);
            断言(q小结果->对象.取内存明细().查询顺序 == 0,
                 "P1 小结果直接排序不驻留全库查询顺序");
            断言(xjs_result_GetFileIdIndex(q小结果, q乙) == 0 &&
                    xjs_result_GetFileIdIndex(q小结果, q图) == 1 &&
                    xjs_result_GetFileIdIndex(q小结果, q丙) == 2 &&
                    xjs_result_GetFileIdIndex(q小结果, q甲) == 3,
                 "P1 小结果按文件大小升序：0 大小 b/p 在前，50 大小 d/e 在后");
            xjs_result_SetSortField(q小结果, "文件大小", FALSE);
            断言(xjs_result_GetFileIdIndex(q小结果, q甲) == 0 &&
                    xjs_result_GetFileIdIndex(q小结果, q丙) == 1 &&
                    xjs_result_GetFileIdIndex(q小结果, q图) == 2 &&
                    xjs_result_GetFileIdIndex(q小结果, q乙) == 3,
                 "P1 小结果按文件大小降序：50 大小 e/d 在前，0 大小 p/b 在后");
            xjs_result_SetSortField(q小结果, "文件名", FALSE);
            断言(xjs_result_GetFileIdIndex(q小结果, q图) == 0 &&
                    xjs_result_GetFileIdIndex(q小结果, q甲) == 1 &&
                    xjs_result_GetFileIdIndex(q小结果, q丙) == 2 &&
                    xjs_result_GetFileIdIndex(q小结果, q乙) == 3,
                 "P1 小结果按文件名降序 p/e/d/b");
             // 下一次 Query：候选序为空 → 必须按当前“文件名降序”重建候选并输出有序结果。
            int 小查询指纹 = 0;
            std::thread 小查询线程([&] {
                小查询指纹 = xjs_result_Query(q小结果, "*", 0, nullptr, TRUE);
            });
            小查询线程.join();
            const int 小查询数 = xjs_result_GetCount(q小结果);
            const int 小图位 = xjs_result_GetFileIdIndex(q小结果, q图);
            const int 小甲位 = xjs_result_GetFileIdIndex(q小结果, q甲);
            const int 小丙位 = xjs_result_GetFileIdIndex(q小结果, q丙);
            const int 小乙位 = xjs_result_GetFileIdIndex(q小结果, q乙);
            断言(小查询指纹 > 0 && 小查询数 >= 5 && 小图位 >= 0 &&
                    小图位 < 小甲位 && 小甲位 < 小丙位 && 小丙位 < 小乙位,
                 "P1 小结果排序后再次 Query 按当前排序字段输出（p/e/d/b 降序关系）");
            xjs_result_Destroy(q小结果);
        }

        // 评分动态序的线性查重兜底：后缀加分把 p.png 推到数组最前，按基础分二分
        // 找不到它；新增同一 ID 必须返回假而不是重复插入。
        q库->写字段(q甲, 迅捷搜::存储::字段_文件评分, 10);
        q库->写字段(q丙, 迅捷搜::存储::字段_文件评分, 20);
        q库->写字段(q图, 迅捷搜::存储::字段_文件评分, 0);
        xjs_result* q评分结果 = xjs_result_Create(q引擎);
        断言(q评分结果 != nullptr, "Q-022 评分序结果 Create");
        q评分结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        q评分结果->对象.m_评分排序.添加后缀(".png", 999);
        xjs_result_SetSortField(q评分结果, "文件评分", TRUE);
        int q评分指纹 = 0;
        std::thread q评分线程([&] {
            q评分指纹 = xjs_result_Query(q评分结果, "*", 0, nullptr, TRUE);
        });
        q评分线程.join();
        断言(q评分指纹 > 0, "Q-022 评分序 Query 成功");
        const int q评分行数 = xjs_result_GetCount(q评分结果);
        断言(q评分行数 > 0, "Q-022 评分序结果非空");
        const auto q评分前 = q评分结果->对象.准备文件变化(q图, 3);
        断言(q评分前.改前在结果 && !q评分前.已移除,
             "Q-022 评分动态序线性识别已在结果中");
        断言(!q评分结果->对象.新增搜索结果(q图),
             "Q-022 评分动态序线性查重拒绝重复行");
        const int q评分前位 = xjs_result_GetFileIdIndex(q评分结果, q甲);
        const short q评分新值 = xjs_db_AllRating(q引擎, q甲, 100);
        断言(q评分新值 == 110, "Q-022 评分变更写回新分");
        const int q评分后位 = xjs_result_GetFileIdIndex(q评分结果, q甲);
        断言(xjs_result_GetCount(q评分结果) == q评分行数 && q评分后位 != q评分前位,
             "Q-022 评分变更按新键删旧位/插新位");
        xjs_result_Destroy(q评分结果);

        // 搜索指纹守卫：旧代评估器不能往新一代结果数组插行。
        xjs_result* q守卫结果 = xjs_result_Create(q引擎);
        断言(q守卫结果 != nullptr, "Q-022 指纹守卫结果 Create");
        q守卫结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        const std::int32_t q守卫指纹 = q守卫结果->对象.m_用户输入.写内容(
            "*.txt", 迅捷搜::查询::搜索类型::通配符, "{}");
        q守卫结果->对象.m_用户输入.置搜索完成指纹(q守卫指纹);
        q环境.结果 = &q守卫结果->对象;
        q环境.设置 = &q守卫结果->对象.m_搜索设置;
        auto q守卫评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "*.txt", 迅捷搜::查询::搜索类型::通配符, q类型,
            q守卫结果->对象.m_搜索设置, q筛选, 0, q守卫指纹);
        q守卫结果->对象.置单文件评估器(q守卫评估);
        xjs_result_SetSortField(q守卫结果, "修改时间", TRUE);
        q守卫结果->对象.是否乱序 = false;
        断言(q守卫结果->对象.新增搜索结果(q丙), "Q-022 指纹守卫同代插入");
        const std::int32_t q新指纹 = q守卫结果->对象.m_用户输入.写内容(
            "*.txt", 迅捷搜::查询::搜索类型::通配符, "{}");
        断言(q新指纹 != q守卫指纹, "Q-022 新一轮搜索指纹已换代");
        const auto q守卫前 = q守卫结果->对象.准备文件变化(q丙, 3);
        断言(!q守卫前.改前在结果 && !q守卫前.已移除 && !q守卫前.需要后置,
             "Q-022 旧代修改不预移除新一代行");
        断言(!q守卫结果->对象.完成文件变化(q丙, 3),
             "Q-022 旧代完成不触碰新一代数组");
        断言(xjs_result_GetFileIdIndex(q守卫结果, q丙) == 0,
             "Q-022 新一代已插入行仍保留");
        断言(!q守卫结果->对象.新增搜索结果(q外),
             "Q-022 旧代评估器不向新一代数组插行");
        xjs_result_Destroy(q守卫结果);

        // 直读默认：结果对象不写私有 m_数组，只清选中位；新建/修改仍按默认序跟随。
        xjs_result* q直读 = xjs_result_Create(q引擎);
        断言(q直读 != nullptr, "Q-022 直读结果 Create");
        q直读->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        q直读->对象.置结果直读默认(true);
        q直读->对象.直读默认数量 = [] { return std::size_t(1); };
        q直读->对象.直读默认ID索引 = [q甲](std::int32_t ID) -> std::int32_t {
            return ID == q甲 ? 0 : -1;
        };
        q直读->对象.直读默认取ID = [q甲](std::size_t 下标) -> std::int32_t {
            return 下标 == 0 ? q甲 : -1;
        };
        迅捷搜::查询::搜索环境 q直读环境 = q环境;
        q直读环境.结果 = &q直读->对象;
        q直读环境.设置 = &q直读->对象.m_搜索设置;
        auto q直读评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q直读环境, "*", 迅捷搜::查询::搜索类型::通配符, q全类型,
            q直读->对象.m_搜索设置, q筛选, 0);
        q直读->对象.置单文件评估器(q直读评估);
        const auto q直读前 = q直读->对象.准备文件变化(q图, 1);
        断言(!q直读前.改前在结果 && q直读前.需要后置,
             "Q-022 直读默认新建：不定位私有数组、改后评估");
        断言(q直读->对象.完成文件变化(q图, 1),
             "Q-022 直读默认新建 → 变化(真)");
        断言(q直读->对象.当前结果数组为空() &&
                xjs_result_GetCount(q直读) == 1,
             "Q-022 直读默认新建不写私有数组、只清选中位");
        const auto q直读修改 = q直读->对象.准备文件变化(q甲, 3);
        断言(q直读修改.改前在结果 && !q直读修改.已移除 && q直读修改.需要后置,
             "Q-022 直读默认修改：默认序识别已在结果");
        断言(q直读->对象.完成文件变化(q甲, 3) &&
                xjs_result_GetCount(q直读) == 1,
             "Q-022 直读默认修改 → 变化(假)");
        xjs_result_Destroy(q直读);

        // 变化回调重入：回调内 Create / Destroy / 再次 Query 不得 UAF/死锁。
        struct Q重入上下文 {
            xjs_engine* 引擎 = nullptr;
            int 创建次数 = 0;
            int 销毁次数 = 0;
            xjs_result* 查询结果 = nullptr;
        };
        Q重入上下文 q重入上下文{q引擎};
        auto q重入回调 = +[](void* 用户数据, xjs_engine* 引擎, xjs_result*, BOOL) -> int {
            auto* 上下文 = static_cast<Q重入上下文*>(用户数据);
            xjs_result* 临时 = xjs_result_Create(引擎);
            ++上下文->创建次数;
            xjs_result_Destroy(临时);
            ++上下文->销毁次数;
            xjs_result* 查询 = xjs_result_Create(引擎);
            ++上下文->创建次数;
            上下文->查询结果 = 查询;
            xjs_result_Query(查询, "*", 0, nullptr, FALSE);
            return 0;
        };
        xjs_result* q重入 = xjs_result_Create(q引擎);
        q重入->对象.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        迅捷搜::查询::搜索环境 q重入环境 = q环境;
        q重入环境.结果 = &q重入->对象;
        q重入环境.设置 = &q重入->对象.m_搜索设置;
        auto q重入评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q重入环境, "*", 迅捷搜::查询::搜索类型::通配符, q全类型,
            q重入->对象.m_搜索设置, q筛选, 0);
        q重入->对象.置单文件评估器(q重入评估);
        断言(q重入->对象.新增搜索结果(q甲), "Q-022 重入夹具初始行");
        xjs_result_SetCallback(q重入, XJS_RESULT_EVENT_CHANGE,
                              reinterpret_cast<const void*>(q重入回调), &q重入上下文);
        断言(q重入->对象.完成文件变化(q图, 1), "Q-022 重入夹具待变化");
        断言(q重入->对象.触发待定变化事件(), "Q-022 重入回调已触发");
        断言(q重入上下文.创建次数 == 2 && q重入上下文.销毁次数 == 1,
             "Q-022 回调内 Create/Destroy 完成");
        for (int i = 0; i < 2000 && xjs_IsSearching(q引擎); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        断言(q重入上下文.查询结果 != nullptr && !xjs_IsSearching(q引擎),
             "Q-022 回调内再次 Query 完成");
        xjs_result_Destroy(q重入上下文.查询结果);
        xjs_result_Destroy(q重入);

        // SQL 分支：无 ORDER BY/LIMIT 的 WHERE 可单文件评估；未预移除的修改在改后
        // 不再满足条件时，必须由 完成文件变化 实际摘行，而不是只发变化事件。
        xjs_result* qSQL结果 = xjs_result_Create(q引擎);
        qSQL结果->对象.用户输入类型 = 迅捷搜::查询::搜索类型::SQL语句;
        qSQL结果->对象.m_用户输入.写内容("*", 迅捷搜::查询::搜索类型::SQL语句, "");
        const auto qSQL指纹 = qSQL结果->对象.m_用户输入.取本次搜索指纹();
        qSQL结果->对象.m_用户输入.置搜索完成指纹(qSQL指纹);
        std::vector<std::int32_t> qSQL初始{q甲, q丙};
        迅捷搜::SQL::SQL输出列表 qSQL输出;
        qSQL输出.字段数组 = {"大小"};
        qSQL输出.字段值数组 = {{std::int32_t{0}, std::int32_t{0}}};
        qSQL结果->对象.事件_搜索完成(qSQL初始, qSQL指纹, qSQL输出);
        断言(qSQL结果->对象.取结果数量() == 2 && qSQL结果->对象.SQL输出行数() == 2,
             "Q-022 SQL 初始结果与输出行对齐");
        q环境.结果 = &qSQL结果->对象;
        q环境.设置 = &qSQL结果->对象.m_搜索设置;
        auto qSQL评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
            q环境, "SELECT * FROM alltable WHERE Size < 100",
            迅捷搜::查询::搜索类型::SQL语句, q类型, qSQL结果->对象.m_搜索设置,
            q筛选, 0);
        断言(qSQL评估->可单文件评估(), "Q-022 SQL WHERE 可单文件评估");
        qSQL结果->对象.置单文件评估器(qSQL评估);
        xjs_result_SetSortField(qSQL结果, "文件评分", TRUE);
        qSQL结果->对象.是否乱序 = false;
        断言(qSQL结果->对象.新增搜索结果(q图) && qSQL结果->对象.SQL输出行数() == 3,
             "Q-022 SQL 新增同时插入输出行");
        std::int32_t q图删除数组[] = {q图};
        断言(qSQL结果->对象.删除搜索ID(q图删除数组, 1) == 1 &&
                qSQL结果->对象.SQL输出行数() == 2,
             "Q-022 SQL 删除同时摘输出行");
        auto qSQL前 = qSQL结果->对象.准备文件变化(q甲, 3);
        断言(qSQL前.改前在结果 && !qSQL前.已移除 && qSQL前.需要后置,
             "Q-022 SQL 排序键不受影响 → 不预移除、改后评估");
        q库->写字段(q甲, 迅捷搜::存储::字段_文件大小, 200);
        断言(q库->取文件大小(q甲) == 200, "Q-022 SQL 夹具文件大小已更新");
        断言(qSQL评估->评估(q甲) == 迅捷搜::查询::单文件评估器::结论::未命中,
             "Q-022 SQL 改大小后评估未命中");
        断言(qSQL结果->对象.完成文件变化(q甲, 3), "Q-022 SQL 修改后不命中仍通知");
        断言(xjs_result_GetCount(qSQL结果) == 1 &&
                 xjs_result_GetFileIdIndex(qSQL结果, q甲) == -1,
             "Q-022 SQL 修改后不命中摘行");
        xjs_result_Destroy(qSQL结果);

        // Q-022 性能基准：只测结果数组维护（编号排序，不读数据库行），
        // 修改准备走二分；新增走有序插入；重命名准备走旧键预移除。
        for (const std::size_t q基准行数 : {std::size_t{100000}, std::size_t{1000000}}) {
            xjs_result* q基准 = xjs_result_Create(q引擎);
            if (q基准 == nullptr) {
                continue;
            }
            q基准->对象.m_用户输入.写内容("*", 迅捷搜::查询::搜索类型::通配符, "");
            const auto q基准指纹 = q基准->对象.m_用户输入.取本次搜索指纹();
            q基准->对象.m_用户输入.置搜索完成指纹(q基准指纹);
            std::vector<std::int32_t> q基准ID;
            q基准ID.reserve(q基准行数);
            for (std::size_t i = 0; i < q基准行数; ++i) {
                q基准ID.push_back(static_cast<std::int32_t>(2 * i));
            }
            迅捷搜::SQL::SQL输出列表 q基准空输出;
            q基准->对象.事件_搜索完成(q基准ID, q基准指纹, q基准空输出);
            q基准->对象.m_当前排序字段 = static_cast<std::int32_t>(迅捷搜::结果::排序字段::编号);
            q基准->对象.m_排序_从小到大 = true;
            q基准->对象.是否乱序 = false;
            q环境.结果 = &q基准->对象;
            q环境.设置 = &q基准->对象.m_搜索设置;
            auto q基准评估 = std::make_shared<迅捷搜::查询::单文件评估器>(
                q环境, "*", 迅捷搜::查询::搜索类型::通配符, q类型,
                q基准->对象.m_搜索设置, q筛选, 0);
            q基准->对象.置单文件评估器(q基准评估);
            const std::int32_t q基准中 = static_cast<std::int32_t>(q基准行数);
            const std::int32_t q基准奇 = q基准中 + 1;
            const int q准备次数 = q基准行数 >= 1000000 ? 100 : 200;
            const auto q准备起 = std::chrono::steady_clock::now();
            for (int i = 0; i < q准备次数; ++i) {
                (void)q基准->对象.准备文件变化(q基准中, 3);
            }
            const auto q准备止 = std::chrono::steady_clock::now();
            const auto q新增起 = std::chrono::steady_clock::now();
            (void)q基准->对象.新增搜索结果(q基准奇);
            const auto q新增止 = std::chrono::steady_clock::now();
            const auto q重命名起 = std::chrono::steady_clock::now();
            (void)q基准->对象.准备文件变化(q基准中, 4);
            const auto q重命名止 = std::chrono::steady_clock::now();
            const auto q微秒 = [](auto 起, auto 止) {
                return std::chrono::duration_cast<std::chrono::microseconds>(止 - 起).count();
            };
            const auto q内存 = q基准->对象.取内存明细();
            std::printf("Q-022 基准 %zu 行：修改准备 %.2f us/次，新增 %.2f ms，重命名预移除 %.2f ms，结果内存 %.2f MB\n",
                        q基准行数,
                        static_cast<double>(q微秒(q准备起, q准备止)) / q准备次数,
                        static_cast<double>(q微秒(q新增起, q新增止)) / 1000.0,
                        static_cast<double>(q微秒(q重命名起, q重命名止)) / 1000.0,
                        static_cast<double>(q内存.合计()) / (1024.0 * 1024.0));
            xjs_result_Destroy(q基准);
        }
        xjs_Destroy(q引擎);
    }

    // Q-022 真实大库冒烟（可选）：设置 XJS_Q022_REAL_DB 指向导出的 xjs_db.dat。
    // 验证真实名字池/行数据上 xjs_result_Query 注入的评估器，以及结果桥的修改/重命名两条路径。
    if (const char* q真实库路径 = std::getenv("XJS_Q022_REAL_DB");
        q真实库路径 != nullptr && *q真实库路径 != '\0') {
        xjs_engine* q真引擎 = xjs_Create();
        if (q真引擎 != nullptr) {
            const int q载码 = xjs_db_Load(q真引擎, q真实库路径, FALSE);
            std::printf("Q-022 真实库 Load=%d 文件数=%lld\n", q载码,
                        static_cast<long long>(xjs_db_GetFileCount(q真引擎)));
            if (q载码 == XJS_LOAD_OK) {
                xjs_result* q真结果 = xjs_result_Create(q真引擎);
                int q真指纹 = 0;
                std::thread q真线程([&] {
                    q真指纹 = xjs_result_Query(q真结果, "名字池.cpp", 0, nullptr, TRUE);
                });
                q真线程.join();
                const int q真数量 = xjs_result_GetCount(q真结果);
                std::printf("Q-022 真实库 Query 指纹=%d 结果=%d\n", q真指纹, q真数量);
                if (q真数量 > 0 && q真结果->对象.有单文件评估器()) {
                    const std::int32_t q真ID = xjs_result_GetFileId(q真结果, 0);
                    auto* q真库 = q真引擎->数据库.get();
                    const std::int64_t q真旧大小 = q真库->取文件大小(q真ID);
                    const bool q真修改前 = 迅捷搜::引擎::通知结果单文件变化前(q真引擎, q真ID, 3);
                    q真库->写字段(q真ID, 迅捷搜::存储::字段_文件大小, q真旧大小 + 1);
                    迅捷搜::引擎::通知结果单文件变化后(q真引擎, q真ID, 3);
                    断言(q真修改前 && xjs_result_GetCount(q真结果) == q真数量 &&
                            xjs_result_GetFileIdIndex(q真结果, q真ID) >= 0,
                         "Q-022 真实库修改在结果中 → 不摘行");
                    const bool q真重命名前 = 迅捷搜::引擎::通知结果单文件变化前(q真引擎, q真ID, 4);
                    const std::string q真新名 = "q022_real_" + std::to_string(q真ID) + ".bin";
                    const std::int32_t q真槽 = q真引擎->文件名池.新建_唯一(q真新名);
                    q真库->置文件名索引(q真ID, q真槽);
                    迅捷搜::引擎::通知结果单文件变化后(q真引擎, q真ID, 4);
                    断言(q真重命名前 && xjs_result_GetCount(q真结果) == q真数量 - 1 &&
                            xjs_result_GetFileIdIndex(q真结果, q真ID) == -1,
                         "Q-022 真实库重命名后不命中 → 摘旧行");
                } else {
                    std::printf("Q-022 真实库 Query 无结果，跳过事件断言\n");
                }
                xjs_result_Destroy(q真结果);
            }
            xjs_Destroy(q真引擎);
        }
    }

    // ---- 引擎值参数 xjs_SetValue / xjs_GetValue：默认值 / 回读 / 边界 / 与旧 API 同源 / 持锁与遍历期可调 ----
    {
        unsigned long long 值参数 = 0;
        断言(xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, &值参数) == TRUE && 值参数 == 20000 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_WAIT_MS, &值参数) == TRUE && 值参数 == 3000 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_USN_QUEUE_LIMIT, &值参数) == TRUE && 值参数 == 3000 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, &值参数) == TRUE && 值参数 == 4096 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, &值参数) == TRUE && 值参数 == 100,
             "GetValue 1~5 号默认值：队列硬上限 20000 / 等待 3000 / USN 软 3000 / 每批 4096 / 去抖 100");
        断言(xjs_GetValue(测试引擎, XJS_VALUE_SYNC_WATCH_BUFFER_BYTES, &值参数) == TRUE && 值参数 == 0 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES, &值参数) == TRUE && 值参数 == 0 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SCAN_MFT_INFLIGHT_READS, &值参数) == TRUE && 值参数 == 0 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_AUTO_RESUME_DELAY_MS, &值参数) == TRUE && 值参数 == 0,
             "GetValue 6~9 号默认 0（0 = 按平台默认）");
        断言(xjs_GetValue(测试引擎, XJS_VALUE_PERF_SWITCH_LOADSAVE, &值参数) == TRUE && 值参数 == 1 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SCAN, &值参数) == TRUE && 值参数 == 1 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SYNC, &值参数) == TRUE && 值参数 == 1 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_DEFAULT_QUERY_SAVE, &值参数) == TRUE && 值参数 == 1 &&
                 xjs_GetValue(测试引擎, XJS_VALUE_FILE_READ_LIMIT_MB, &值参数) == TRUE &&
                 值参数 == static_cast<unsigned long long>(测试引擎->读取限制配置.取文件读取大小限制()),
             "GetValue 10~13 号默认 1 / 14 号与读取限制配置同源");

        // 写入 → 回读 + 落到对应承载
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, 40000) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, &值参数) == TRUE && 值参数 == 40000 &&
                 测试引擎->同步事件队列.取API队列软上限() == 10000,
             "SetValue 1 号：硬上限 40000 回读一致且软上限自动 = 10000");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_WAIT_MS, 0) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_WAIT_MS, &值参数) == TRUE && 值参数 == 0,
             "SetValue 2 号：等待毫秒可设 0（不等待）");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_USN_QUEUE_LIMIT, 9000) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_USN_QUEUE_LIMIT, &值参数) == TRUE && 值参数 == 9000,
             "SetValue 3 号：USN 软上限写入回读");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, 0) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, &值参数) == TRUE && 值参数 == 4096 &&
                 测试引擎->同步消费每批上限.load() == 4096,
             "SetValue 4 号：0 恢复默认每批 4096");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, 500) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, &值参数) == TRUE && 值参数 == 500 &&
                 测试引擎->同步消费窗口毫秒.load() == 500 &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, 0) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, &值参数) == TRUE && 值参数 == 100,
             "SetValue 5 号：去抖窗口写入回读 / 0 恢复默认 100");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_WATCH_BUFFER_BYTES, 4u * 1024u * 1024u) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_WATCH_BUFFER_BYTES, &值参数) == TRUE &&
                 值参数 == 4u * 1024u * 1024u &&
                 测试引擎->同步事件队列.取监听缓冲字节() == 4u * 1024u * 1024u,
             "SetValue 6 号：监听缓冲写入回读");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES, 64u * 1024u * 1024u) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES, &值参数) == TRUE &&
                 值参数 == 64u * 1024u * 1024u &&
                 测试引擎->扫描MFT流缓冲字节.load() == 64u * 1024u * 1024u,
             "SetValue 7 号：MFT 流缓冲写入回读");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SCAN_MFT_INFLIGHT_READS, 8) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SCAN_MFT_INFLIGHT_READS, &值参数) == TRUE && 值参数 == 8 &&
                 测试引擎->扫描MFT在飞读取数.load() == 8,
             "SetValue 8 号：MFT 在飞读取写入回读");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_AUTO_RESUME_DELAY_MS, 1500) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_AUTO_RESUME_DELAY_MS, &值参数) == TRUE && 值参数 == 1500 &&
                 测试引擎->自动恢复延迟毫秒.load() == 1500,
             "SetValue 9 号：自动恢复延迟写入回读");

        // 10~14 与各自旧 API 写同一份值
        断言(xjs_SetValue(测试引擎, XJS_VALUE_PERF_SWITCH_LOADSAVE, 0) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_PERF_SWITCH_LOADSAVE, &值参数) == TRUE && 值参数 == 0 &&
                 xjs_db_IsPerformanceSwitch(测试引擎) == FALSE &&
                 xjs_db_SetPerformanceSwitch(测试引擎, TRUE) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_PERF_SWITCH_LOADSAVE, &值参数) == TRUE && 值参数 == 1,
             "10 号加载保存统计开关：SetValue 与 xjs_db_SetPerformanceSwitch/Is 同源");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SCAN, 0) == TRUE &&
                 xjs_db_IsScanPerformanceSwitch(测试引擎) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SCAN, 1) == TRUE &&
                 xjs_db_IsScanPerformanceSwitch(测试引擎) == TRUE,
             "11 号遍历统计开关与 xjs_db_IsScanPerformanceSwitch 同源");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SYNC, 0) == TRUE &&
                 xjs_sync_IsPerformanceSwitch(测试引擎) == FALSE &&
                 xjs_sync_SetPerformanceSwitch(测试引擎, TRUE) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SYNC, &值参数) == TRUE && 值参数 == 1,
             "12 号同步统计开关与 xjs_sync_SetPerformanceSwitch/Is 同源");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_DEFAULT_QUERY_SAVE, 0) == TRUE &&
                 xjs_db_IsDefaultQuerySave(测试引擎) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_DEFAULT_QUERY_SAVE, 1) == TRUE &&
                 xjs_db_IsDefaultQuerySave(测试引擎) == TRUE,
             "13 号默认查询落盘开关与 xjs_db_IsDefaultQuerySave 同源");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_FILE_READ_LIMIT_MB, 16) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_FILE_READ_LIMIT_MB, &值参数) == TRUE && 值参数 == 16 &&
                 测试引擎->读取限制配置.取文件读取大小限制() == 16 &&
                 xjs_SetValue(测试引擎, XJS_VALUE_FILE_READ_LIMIT_MB, 0) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_FILE_READ_LIMIT_MB, &值参数) == TRUE && 值参数 == 0 &&
                 测试引擎->读取限制配置.取文件读取大小限制() == 0,
             "14 号读取大小限制与读取限制配置同源，0 = 不限制");

        // 空指针 / 未知类型 / 边界越界 → 拒绝并置 30，不改动原值
        xjs_ClearLastError(测试引擎);
        断言(xjs_SetValue(测试引擎, 0, 1) == FALSE && xjs_GetLastError(测试引擎) == XJS_ERROR_INVALID_ARG &&
                 xjs_SetValue(测试引擎, 15, 1) == FALSE &&
                 xjs_SetValue(nullptr, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, 1) == FALSE,
             "SetValue 未知类型（0/15）/ 空引擎 → 拒绝并置 30");
        xjs_ClearLastError(测试引擎);
        断言(xjs_GetValue(测试引擎, 99, &值参数) == FALSE && xjs_GetLastError(测试引擎) == XJS_ERROR_INVALID_ARG &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, nullptr) == FALSE &&
                 xjs_GetValue(nullptr, XJS_VALUE_SYNC_API_QUEUE_LIMIT, &值参数) == FALSE,
             "GetValue 未知类型 / 空出参 / 空引擎 → 拒绝并置 30");
        xjs_ClearLastError(测试引擎);
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, 0) == FALSE &&
                 xjs_GetLastError(测试引擎) == XJS_ERROR_INVALID_ARG &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, &值参数) == TRUE && 值参数 == 40000 &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, 100000001ull) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, 100000000ull) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, &值参数) == TRUE &&
                 值参数 == 100000000ull,
             "1 号硬上限：0 拒绝且原值不变 / 1e8 可设 / 超 1e8 拒绝");
        xjs_ClearLastError(测试引擎);
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_WATCH_BUFFER_BYTES, 100) == FALSE &&
                 xjs_GetLastError(测试引擎) == XJS_ERROR_INVALID_ARG &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_WATCH_BUFFER_BYTES, 67108865ull) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES, 1024) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SCAN_MFT_INFLIGHT_READS, 65) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_AUTO_RESUME_DELAY_MS, 600001) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, 60001) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_PERF_SWITCH_SYNC, 2) == FALSE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_FILE_READ_LIMIT_MB, 100000001ull) == FALSE,
             "各类型越界拒绝：监听缓冲<4096 或>64MB / MFT 流缓冲<32MB / 在飞>64 / 延迟>600000 / 去抖>60000 / 布尔>1 / 读取限制>1e8");

        // 不写库不加锁：宿主持读锁 / 写锁期间仍放行，且不置错误码
        xjs_ClearLastError(测试引擎);
        断言(xjs_Lock(测试引擎, TRUE) == TRUE, "值参数用例：手工加读锁");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, 250) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, &值参数) == TRUE && 值参数 == 250 &&
                 xjs_GetLastError(测试引擎) == 0,
             "持引擎读锁期间 SetValue/GetValue 放行且不置错");
        xjs_Unlock(测试引擎, TRUE);
        xjs_ClearLastError(测试引擎);
        断言(xjs_Lock(测试引擎, FALSE) == TRUE, "值参数用例：手工加写锁");
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, 100) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, &值参数) == TRUE && 值参数 == 100 &&
                 xjs_GetLastError(测试引擎) == 0,
             "持引擎写锁期间 SetValue/GetValue 放行且不置错");
        xjs_Unlock(测试引擎, FALSE);

        // 遍历中门禁（错误码 60）：写库公开 API 拒绝并置 60；原子开关与 SetValue/GetValue 放行
        const int 原数据库状态 = 测试引擎->数据库状态;
        测试引擎->正在遍历 = true;
        测试引擎->数据库状态 = XJS_DB_STATE_SCANNING;
        xjs_ClearLastError(测试引擎);
        const BOOL 遍历中元数据 = xjs_db_SetMetaText(测试引擎, "xjs_value_gate", "v");
        const int 遍历中元数据码 = xjs_GetLastError(测试引擎);
        xjs_ClearLastError(测试引擎);
        const BOOL 遍历中开关 = xjs_db_SetPerformanceSwitch(测试引擎, FALSE);
        const int 遍历中开关码 = xjs_GetLastError(测试引擎);
        断言(遍历中元数据 == FALSE && 遍历中元数据码 == XJS_ERROR_SCANNING &&
                 遍历中开关 == FALSE && 遍历中开关码 == XJS_ERROR_SCANNING,
             "遍历中写库公开 API 拒绝并置错误码 60（XJS_ERROR_SCANNING）");
        断言(xjs_db_HasMeta(测试引擎, "xjs_value_gate") == FALSE &&
                 xjs_db_IsPerformanceSwitch(测试引擎) == TRUE,
             "遍历中被拒写操作无副作用 / 只读原子开关照常可读");
        xjs_ClearLastError(测试引擎);
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, 2048) == TRUE &&
                 xjs_GetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, &值参数) == TRUE &&
                 值参数 == 2048 && xjs_GetLastError(测试引擎) == 0,
             "遍历中 SetValue/GetValue 仍放行（不碰库不加锁）");
        测试引擎->正在遍历 = false;
        测试引擎->数据库状态 = 原数据库状态;
        断言(xjs_db_SetMetaText(测试引擎, "xjs_value_gate", "v") == TRUE &&
                 xjs_db_DelMeta(测试引擎, "xjs_value_gate") == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, 0) == TRUE &&
                 xjs_db_SetPerformanceSwitch(测试引擎, TRUE) == TRUE,
             "遍历门禁解除后写库恢复 / 每批上限与统计开关复位");

        // 1~9 恢复默认，避免影响后续用例与引擎退出
        断言(xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_LIMIT, 20000) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_API_QUEUE_WAIT_MS, 3000) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_USN_QUEUE_LIMIT, 3000) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT, 0) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_CONSUME_WINDOW_MS, 0) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SYNC_WATCH_BUFFER_BYTES, 0) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES, 0) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_SCAN_MFT_INFLIGHT_READS, 0) == TRUE &&
                 xjs_SetValue(测试引擎, XJS_VALUE_AUTO_RESUME_DELAY_MS, 0) == TRUE,
             "SetValue 1~9 号恢复默认");
    }

    // ---- 监听事件被迫丢弃 → 队列丢弃通知 → 引擎通用错误回调 XJS_EVENT_SYNC_ERROR（错误码 63） ----
    {
        同步错误记录 丢弃记录;
        断言(xjs_SetCallback(测试引擎, XJS_EVENT_SYNC_ERROR, reinterpret_cast<const void*>(&同步错误回调),
                             &丢弃记录) != FALSE,
             "丢弃通知：注册 XJS_EVENT_SYNC_ERROR 回调");
        auto& 丢弃队列 = 测试引擎->同步事件队列;
        // 本文件前面的用例调过 xjs_sync_AllStop，引擎队列处于「退出后拒收新事件」态；
        // 本段直接驱动队列（模拟监听线程），先复位退出标志，结束后原样恢复。
        丢弃队列.清空();
        const bool 原退出标志 = 丢弃队列.正在退出();
        丢弃队列.置退出标志(false);
        const auto 原硬上限 = 丢弃队列.取API队列硬上限();
        const auto 原等待 = 丢弃队列.取API等待毫秒();
        const std::uint64_t 原超额丢弃 = 丢弃队列.取API超额丢弃();
        丢弃队列.设置API队列硬上限(1);
        丢弃队列.设置API等待毫秒(0);
        bool 因背压丢弃 = false;
        断言(丢弃队列.压入普通监听事件(迅捷搜::同步::文件变化类型::新建, false,
                                       "C:\\xjs_drop_fill.txt", "", true, &因背压丢弃) &&
                 !因背压丢弃 && 丢弃记录.次数 == 0,
             "丢弃通知夹具：硬上限 1 条，第 1 条占满不丢弃不回调");
        断言(!丢弃队列.压入普通监听事件(迅捷搜::同步::文件变化类型::新建, false,
                                        "C:\\xjs_drop_overflow.txt", "", true, &因背压丢弃) &&
                 因背压丢弃,
             "硬上限已满：不等待背压返回假并置 因背压丢弃");
        断言(丢弃记录.次数 == 1 && 丢弃记录.错误码 == XJS_ERROR_SYNC_EVENT_DROPPED &&
                 丢弃记录.路径 == "C:\\xjs_drop_overflow.txt" &&
                 丢弃记录.文本.find("累计丢弃 1 条") != std::string::npos,
             "丢弃经 XJS_EVENT_SYNC_ERROR 上报错误码 63 + 目标路径 + 累计丢弃 1 条文本");
        bool 丢弃二 = false;
        (void)丢弃队列.压入普通监听事件(迅捷搜::同步::文件变化类型::新建, false,
                                        "C:\\xjs_drop_overflow2.txt", "", true, &丢弃二);
        断言(丢弃二 && 丢弃记录.次数 == 1, "丢弃通知 1 秒节流窗内再丢只累计不重复回调");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        bool 丢弃三 = false;
        (void)丢弃队列.压入普通监听事件(迅捷搜::同步::文件变化类型::新建, false,
                                        "C:\\xjs_drop_overflow3.txt", "", true, &丢弃三);
        断言(丢弃三 && 丢弃记录.次数 == 2 && 丢弃记录.错误码 == XJS_ERROR_SYNC_EVENT_DROPPED &&
                 丢弃记录.路径 == "C:\\xjs_drop_overflow3.txt" &&
                 丢弃记录.文本.find("累计丢弃 2 条") != std::string::npos,
             "过 1 秒节流窗后再次回调（错误码 63），文本累计 2 条");
        丢弃队列.通知丢弃("D:", "目录监听内核缓冲溢出（模拟）");
        断言(丢弃记录.次数 == 2, "节流窗内平台主动上报只累计不回调");
        xjs_SetCallback(测试引擎, XJS_EVENT_SYNC_ERROR, nullptr, nullptr);
        丢弃队列.设置API队列硬上限(原硬上限);
        丢弃队列.设置API等待毫秒(原等待);
        丢弃队列.置退出标志(原退出标志);
        丢弃队列.清空();
        断言(丢弃队列.取API超额丢弃() == 原超额丢弃 + 3,
             "丢弃通知用例共产生 3 次溢出丢弃计数（节流窗内主动上报不计入 API 超额丢弃）");
    }

    xjs_Destroy(测试引擎);

    std::printf("=== 结果导出测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}
