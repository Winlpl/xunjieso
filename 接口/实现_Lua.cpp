// 接口/实现_Lua.cpp
// 旧源 API:4179-4431（Lua_注册函数/注销函数 + 14 个栈辅助导出）。
// 注册表与栈辅助实现都在 Lua/ 层，本文件只做参数校验、错误码与 ABI 签名适配。
// 结果对象级 xjs_result_Lua* 在 接口/实现_结果.cpp 实现（xjs_result 句柄映射已落地），
// 本文件不重复定义，避免双实现。
#include "../xunjieso.h"

#include "../Lua/Lua栈辅助.h"
#include "../Lua/Lua用户函数.h"
#include "../工具/线程错误码.h"

namespace {
using 迅捷搜::工具::置错误码;
}

XJS_API BOOL XJS_CALL xjs_lua_RegisterFunction(xjs_engine* engine, const char* class_name,
                                               const char* method_name, xjs_lua_CFunction func) {
    if (engine == nullptr) {
        return FALSE;  // 旧源：引擎无效静默返回假，不写错误码
    }
    if (迅捷搜::Lua脚本::取进程用户函数注册表().注册(
            class_name, method_name, reinterpret_cast<迅捷搜::Lua脚本::用户函数地址>(func))) {
        return TRUE;
    }
    置错误码(XJS_ERROR_INVALID_ARG);
    return FALSE;
}

XJS_API BOOL XJS_CALL xjs_lua_UnregisterFunction(xjs_engine* engine, const char* class_name,
                                                 const char* method_name) {
    if (engine == nullptr) {
        return FALSE;  // 旧源：引擎无效静默返回假
    }
    if (class_name == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    return 迅捷搜::Lua脚本::取进程用户函数注册表().注销(class_name, method_name) ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_lua_GetTop(void* L) { return 迅捷搜::Lua脚本::取栈数量(L); }

XJS_API long long XJS_CALL xjs_lua_ToInteger(void* L, int index) {
    return 迅捷搜::Lua脚本::取整数(L, index);
}

XJS_API double XJS_CALL xjs_lua_ToNumber(void* L, int index) {
    return 迅捷搜::Lua脚本::取小数(L, index);
}

XJS_API const char* XJS_CALL xjs_lua_ToString(void* L, int index) {
    return 迅捷搜::Lua脚本::取文本指针(L, index);
}

XJS_API BOOL XJS_CALL xjs_lua_ToBoolean(void* L, int index) {
    return 迅捷搜::Lua脚本::取逻辑(L, index) ? TRUE : FALSE;
}

XJS_API void XJS_CALL xjs_lua_PushInteger(void* L, long long value) {
    迅捷搜::Lua脚本::压入整数(L, value);
}

XJS_API void XJS_CALL xjs_lua_PushNumber(void* L, double value) {
    迅捷搜::Lua脚本::压入小数(L, value);
}

XJS_API void XJS_CALL xjs_lua_PushString(void* L, const char* utf8) {
    迅捷搜::Lua脚本::压入文本(L, utf8);
}

XJS_API void XJS_CALL xjs_lua_PushBoolean(void* L, BOOL value) {
    迅捷搜::Lua脚本::压入逻辑(L, value != FALSE);
}

XJS_API void XJS_CALL xjs_lua_PushNil(void* L) { 迅捷搜::Lua脚本::压入空(L); }

XJS_API BOOL XJS_CALL xjs_lua_PushJson(void* L, const char* json_utf8) {
    return 迅捷搜::Lua脚本::压入JSON(L, json_utf8) ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_lua_ToJson(void* L, int index, char* buffer, int bufferCount) {
    return 迅捷搜::Lua脚本::取JSON(L, index, buffer, bufferCount);
}

XJS_API int XJS_CALL xjs_lua_ArgsToJson(void* L, char* buffer, int bufferCount) {
    return 迅捷搜::Lua脚本::参数表取JSON(L, buffer, bufferCount);
}
