// Lua/Lua栈辅助.h
// xjs_lua_* 栈辅助导出的转发层（旧源 Lua搜索:150-597 Lua栈辅助）。
// 宿主静态编译拿不到 DLL 内部 Lua 时，用这组函数在注册的 C 函数里取参数/压返回值。
// 栈索引遵守 Lua 惯例：1=第 1 个参数，负数=从栈顶倒数（-1=栈顶）；L 为 C 函数收到的 lua_State。
#pragma once

#include <cstdint>

namespace 迅捷搜::Lua脚本 {

int 取栈数量(void *L);
long long 取整数(void *L, int 索引);
double 取小数(void *L, int 索引);
const char *取文本指针(void *L, int 索引);  // 仅本次调用内有效
bool 取逻辑(void *L, int 索引);
void 压入整数(void *L, long long 值);
void 压入小数(void *L, double 值);
void 压入文本(void *L, const char *UTF8);  // 传 nullptr = 压 nil
void 压入逻辑(void *L, bool 值);
void 压入空(void *L);
bool 压入JSON(void *L, const char *JSON);  // 失败不压任何值
int 取JSON(void *L, int 索引, char *缓冲, int 缓冲字节数);
int 参数表取JSON(void *L, char *缓冲, int 缓冲字节数);

}  // namespace 迅捷搜::Lua脚本
