// Lua/Lua提示词资源.h
// 7-5 内嵌提示词资源：编译期嵌入四份 Markdown 全文，返回进程级静态缓冲。
// 旧源 API:465-512（xjs_Query_GetPrompt：0=Lua过滤 / 1=Lua执行 / 2=合集 / 3=SQL）。
#pragma once

namespace 迅捷搜::Lua脚本 {

// 0=搜索过程提示词（过滤模式）/ 1=ExecuteLua 脚本生成提示词 / 2=合集 / 3=SQL 搜索指南
// 其它值返回空字符串。返回指针在进程生命期内有效，调用方不得改写/释放。
const char *取提示词(int 类型);

}  // namespace 迅捷搜::Lua脚本
