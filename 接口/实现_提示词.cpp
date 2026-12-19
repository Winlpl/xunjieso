// 接口/实现_提示词.cpp
// 7-5 内嵌提示词资源（旧源 API:465-512）：0=Lua过滤 / 1=Lua执行 / 2=合集 / 3=SQL；
// 其它值返回空字符串。文本在编译期嵌入 Lua/Lua提示词资源.cpp，指针为进程级静态缓冲。
#include "../xunjieso.h"

#include "../Lua/Lua提示词资源.h"

XJS_API const char* XJS_CALL xjs_Query_GetPrompt(int promptType)
{
    return 迅捷搜::Lua脚本::取提示词(promptType);
}
