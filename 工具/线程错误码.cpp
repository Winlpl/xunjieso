// 工具/线程错误码.cpp
// 与 xunjieso.h 的 enum xjs_error_code 同值同源；编号只追加不改号。
#include "线程错误码.h"

#include "../xunjieso.h"

namespace 迅捷搜::工具 {
namespace {

thread_local int 本线程错误码 = 0;

// 错误码 -> 文本。P1-5：逐字对齐原版 vpkg_API.cpp:1651-1747 文本表：
//   0=OK、20=PG SQL不支持或编译失败（实际由 xjs_GetLastErrorMsg 先取引擎 SQL 详情）、
//   34=遍历失败、50=正在建立数据库_不能重复建立、53=需要管理员权限。
const char* 查文本(int 码) {
    switch (码) {
        case XJS_ERROR_OK: return "OK";
        case XJS_ERROR_UNKNOWN_CALLBACK: return "未知的回调常量";
        case XJS_ERROR_SQL_COMPILE: return "PG SQL不支持或编译失败";
        case XJS_ERROR_INVALID_ARG: return "参数无效";
        case XJS_ERROR_DB_FILE_NOT_FOUND: return "数据库文件不存在";
        case XJS_ERROR_DB_LOAD_FAILED: return "数据库加载失败";
        case XJS_ERROR_DB_SAVE_FAILED: return "数据库保存失败";
        case XJS_ERROR_ENUM_FAILED: return "遍历失败";
        case XJS_ERROR_DB_BUSY: return "数据库正忙";
        case XJS_ERROR_DB_REBUILDING: return "正在建立数据库_不能重复建立";
        case XJS_ERROR_THREAD_CREATE: return "线程创建失败";
        case XJS_ERROR_NOT_SCANNING: return "并没有在遍历磁盘";
        case XJS_ERROR_ADMIN_REQUIRED: return "需要管理员权限";
        case XJS_ERROR_SCANNING: return "正在遍历磁盘";
        case XJS_ERROR_SYNC_ADD_FAILED: return "同步_添加监控失败";
        case XJS_ERROR_SYNC_CONFLICT: return "同步_监听方式冲突";
        case XJS_ERROR_SYNC_EVENT_DROPPED: return "同步_监听事件丢弃";
        case XJS_ERROR_RESULT_INVALID: return "结果对象无效";
        case XJS_ERROR_MAIN_THREAD_WAIT: return "主线程禁止搜索等待";
        case XJS_ERROR_STOP_SEARCH_FAILED: return "停止搜索失败";
        case XJS_ERROR_THREAD_FORBIDDEN: return "当前线程禁止此操作";
        case XJS_ERROR_EXIT_REQUIRED: return "程序需要退出";
        default: return "未知的错误";
    }
}

}  // namespace

void 置错误码(int 码) { 本线程错误码 = 码; }

int 取错误码() { return 本线程错误码; }

const char* 取错误文本(int 码) { return 查文本(码); }

}  // namespace 迅捷搜::工具
