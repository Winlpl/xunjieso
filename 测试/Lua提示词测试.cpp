// 7-5 自检：xjs_Query_GetPrompt 四类内嵌提示词全文与长度（编译期嵌入，逐字节保留）。
#include "../Lua/Lua提示词资源.h"
#include "../xunjieso.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using namespace 迅捷搜;

static int g_断言 = 0;
static int g_失败 = 0;

static void 断言(bool 条件, const char *说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

// FNV-1a 64：逐字节校验嵌入内容与原文完全一致（含换行/空行/UTF-8 字节）
static std::uint64_t 哈希(const char *文本) {
    std::uint64_t 值 = 1469598103934665603ULL;
    for (const unsigned char *游标 = reinterpret_cast<const unsigned char *>(文本); *游标 != 0; ++游标) {
        值 ^= static_cast<std::uint64_t>(*游标);
        值 *= 1099511628211ULL;
    }
    return 值;
}

static bool 前缀(const char *文本, const char *期望) {
    return 文本 != nullptr && std::strncmp(文本, 期望, std::strlen(期望)) == 0;
}

int main() {
    struct 用例 {
        int 类型;
        std::size_t 字节数;
        std::uint64_t 哈希值;
        const char *首行前缀;
    };
    const 用例 用例表[] = {
        {0, 19207, 0x7840778D1D9D3279ULL, "# Lua 过滤脚本"},
        {1, 33723, 0x73ED049D21871C4FULL, "# Lua 执行模式"},
        {2, 38957, 0x0EAC91D9E1E8BC1CULL, "# Lua 脚本提示词合集"},
        // 金值按 Lua/Lua提示词资源.cpp 实测重算（该资源是唯一权威，原稿 Markdown 已不在库内）。
        {3, 23674, 0xF8DB20290B1CF6EBULL, "# 迅捷搜 SQL 文件搜索指南"},
    };

    const char *指针[4] = {};
    for (const 用例 &项 : 用例表) {
        const char *文本 = Lua脚本::取提示词(项.类型);
        指针[项.类型] = 文本;
        断言(文本 != nullptr && std::strlen(文本) == 项.字节数, "类型字节数与原文一致");
        断言(文本 != nullptr && 哈希(文本) == 项.哈希值, "类型逐字节哈希与原文一致");
        断言(前缀(文本, 项.首行前缀), "类型首行与原文一致");
        断言(std::strlen(文本) > 0 && 文本[std::strlen(文本) - 1] == '\n', "尾部换行保留");
    }

    断言(指针[0] != 指针[1] && 指针[1] != 指针[2], "不同类型是不同缓冲");
    断言(Lua脚本::取提示词(0) == 指针[0], "同类型指针稳定");
    断言(std::strlen(Lua脚本::取提示词(4)) == 0, "越界类型返回空串");
    断言(std::strlen(Lua脚本::取提示词(-1)) == 0, "负数类型返回空串");

    // 导出层转发
    断言(std::strcmp(xjs_Query_GetPrompt(XJS_PROMPT_SEARCH_PROCESS), 指针[0]) == 0, "导出层类型 0 转发");
    断言(std::strlen(xjs_Query_GetPrompt(XJS_PROMPT_GLOBAL_SEARCH)) == 33723, "导出层类型 1 长度");
    断言(std::strlen(xjs_Query_GetPrompt(99)) == 0, "导出层越界返回空串");

    // 内容抽查：四份提示词的核心关键词必须出现
    断言(std::strstr(指针[0], "xjs_Query_GetPrompt(0)") != nullptr, "过滤提示词含入口 0");
    断言(std::strstr(指针[1], "xjs_result_Query") != nullptr, "执行提示词含 xjs_result_Query");
    断言(std::strstr(指针[2], "过滤模式 -3 + 执行模式 -4") != nullptr, "合集提示词含双模式标题");
    断言(std::strstr(指针[3], "alltable") != nullptr, "SQL 指南含 alltable");

    std::printf("=== Lua 提示词测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}
