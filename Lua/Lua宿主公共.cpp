// Lua/Lua宿主公共.cpp
// f/db/res/sql/output/meta 各表 TU 与主文件共用的上下文、行/名字/路径/时间/磁盘工具。
// 阶段 7-3：f 表 / db 表 / res 表的 C 回调实现。
// 旧源对照：Lua搜索 装配环境 :2704-2900（表清单）、:4177 起（f_* 家族）、:4910 起（类型名/属性）、
//           db_* 按 ID 访问器与遍历器、res_* 结果只读视图。
//
// 口径（不要自造）：
//   - 文本访问器的末位 模式：0/缺省/非整数 = 原样；1 小写 2 大写 3 半角 4 全角（平台::转换文本）。
//   - 时间字段一律 13 位 Unix 毫秒（工具::数据库时间戳到毫秒，0 保持 0）。
//   - ID 无效（负数/墓碑/空槽）→ nil；0 是合法 ID（盘符根）。
//   - db.match 模式非法抛错；ID 失效返回 false。
//   - 每 VM 一份上下文：-3 多线程各自一份（正则缓存与通配缓存无锁）。
#include "Lua宿主.h"
#include "Lua用户函数.h"
#include "Lua宿主内部.h"

#include "../索引/父目录子链.h"
#include "../索引/根ID表.h"
#include "../索引/文件路径索引.h"
#include "../平台/平台.h"
#include "../查询/文件名搜索.h"
#include "../查询/搜索参数.h"
#include "../结果/搜索结果集.h"
#include "../筛选器/文件筛选器.h"
#include "../存储/别名表.h"
#include "../存储/文件内容读取.h"
#include "../存储/文件读取限制.h"
#include "../存储/默认查询顺序.h"
#include "../存储/文件属性压缩.h"
#include "../工具/摘要.h"
#include "../工具/时间戳.h"
#include "../工具/文本编码.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>

#include "lua.h"
#include "lauxlib.h"
#include "Lua宿主内部.h"

namespace 迅捷搜::Lua脚本 {

char 上下文注册键 = 0;

Lua上下文 *取上下文内部(lua_State *L) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &上下文注册键);
    Lua上下文 *上下文 = static_cast<Lua上下文 *>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return 上下文;
}

bool 取结果对象(Lua上下文 *上下文, 结果::搜索结果集 *&对象) {
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->结果 == nullptr) {
        return false;
    }
    对象 = 上下文->环境->结果;
    return true;
}


bool 有效行(const 存储::数据库内存 &库, std::int32_t ID) {
    return ID >= 0 && static_cast<std::size_t>(ID) < 库.槽数() && 库.取有效行地址(ID) != nullptr;
}

int 取模式参数(lua_State *L, int 位置) {
    if (!lua_isinteger(L, 位置)) {
        return 0;
    }
    const lua_Integer 值 = lua_tointeger(L, 位置);
    if (值 < 0 || 值 > 4) {
        return 0;
    }
    return static_cast<int>(值);
}

int 压文本(lua_State *L, std::string_view 文本, int 模式) {
    if ((模式 == 1 || 模式 == 2) && !文本.empty() && 文本.size() <= 512) {
        bool 全ASCII = true;
        for (const char 字符 : 文本) {
            if (static_cast<unsigned char>(字符) >= 0x80) {
                全ASCII = false;
                break;
            }
        }
        if (全ASCII) {
            // 纯 ASCII 名字小写/大写直接在栈上折叠后压入 Lua，避免每行
            // 构造/销毁临时 std::string（6M 行过滤可省数百万次堆分配）。
            char 缓冲[512];
            const bool 到大写 = 模式 == 2;
            for (std::size_t i = 0; i < 文本.size(); ++i) {
                unsigned char 字符 = static_cast<unsigned char>(文本[i]);
                if (到大写) {
                    if (字符 >= 'a' && 字符 <= 'z') 字符 = static_cast<unsigned char>(字符 - 32);
                } else {
                    if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<unsigned char>(字符 + 32);
                }
                缓冲[i] = static_cast<char>(字符);
            }
            lua_pushlstring(L, 缓冲, 文本.size());
            return 1;
        }
    }
    if (模式 >= 1 && 模式 <= 4) {
        std::string 转换;
        if (平台::转换文本(文本, 模式, 转换)) {
            lua_pushlstring(L, 转换.data(), 转换.size());
            return 1;
        }
    }
    lua_pushlstring(L, 文本.data(), 文本.size());
    return 1;
}

// 文件名索引 → 文本；无效返回 false（调用方压 nil）
bool 取名(const 存储::数据库内存 &库, const 存储::名字池 &名字, std::int32_t ID,
          std::string_view &输出) {
    const std::int32_t 槽 = 库.取文件名索引(ID);
    if (槽 < 0 || !名字.是否有效(static_cast<std::size_t>(槽))) {
        return false;
    }
    输出 = 名字.取文本(static_cast<std::size_t>(槽));
    return true;
}

// 后缀：最后一个 '.' 之后；点在第 0 位或无点 → 空串（保留原样大小写）
std::string_view 取后缀(std::string_view 文件名) {
    const std::size_t 点 = 文件名.rfind('.');
    if (点 == std::string_view::npos || 点 == 0) {
        return {};
    }
    return 文件名.substr(点 + 1);
}

// 主文件名：最后一个 '.' 之前（无点 = 整名），供 db.match 的 name 目标
std::string_view 取主名(std::string_view 文件名) {
    const std::size_t 点 = 文件名.rfind('.');
    if (点 == std::string_view::npos) {
        return 文件名;
    }
    return 文件名.substr(0, 点);
}

// 沿父链到根：返回根 ID；断链/无效返回 -1。depth * 出参可空。
std::int32_t 取根ID(const 存储::数据库内存 &库, std::int32_t ID, std::int32_t *深度) {
    if (!有效行(库, ID)) {
        return -1;
    }
    std::int32_t 当前 = ID;
    std::int32_t 层 = 0;
    while (层 < 256) {
        const std::int32_t 父 = 库.取父索引(当前);
        if (父 == -1) {
            if (深度 != nullptr) *深度 = 层;
            return 当前;
        }
        if (父 < 0 || !有效行(库, 父)) {
            return -1;
        }
        当前 = 父;
        ++层;
    }
    return -1;
}

int 取深度(const 存储::数据库内存 &库, std::int32_t ID) {
    std::int32_t 层 = 0;
    if (取根ID(库, ID, &层) < 0) {
        return 0;  // 无效 ID 与 f.depth 同口径：0
    }
    return 层;
}

// 子树包含：从 id 沿父链上行，命中 dir 即真（不含 dir 自身）
bool 是否在子树下(const 存储::数据库内存 &库, std::int32_t ID, std::int32_t 目录ID) {
    if (!有效行(库, ID) || !有效行(库, 目录ID) || ID == 目录ID) {
        return false;
    }
    std::int32_t 当前 = ID;
    for (int 层 = 0; 层 < 256; ++层) {
        const std::int32_t 父 = 库.取父索引(当前);
        if (父 == 目录ID) {
            return true;
        }
        if (父 < 0 || !有效行(库, 父)) {
            return false;
        }
        当前 = 父;
    }
    return false;
}

// 相对层数：文件相对目录的层数（直接子项=0）；不属于返回 -1
int 相对层数(const 存储::数据库内存 &库, std::int32_t 目录ID, std::int32_t 文件ID) {
    if (!有效行(库, 目录ID) || !有效行(库, 文件ID) || 目录ID == 文件ID) {
        return -1;
    }
    std::int32_t 当前 = 文件ID;
    for (int 层 = 0; 层 < 256; ++层) {
        const std::int32_t 父 = 库.取父索引(当前);
        if (父 == 目录ID) {
            return 层;
        }
        if (父 < 0 || !有效行(库, 父)) {
            return -1;
        }
        当前 = 父;
    }
    return -1;
}

// f.children / db.children 共用：推 1 起子 ID 表；文件/空目录为空表
void 推子项表(lua_State *L, const Lua上下文 &上下文, std::int32_t ID) {
    const 存储::数据库内存 &库 = *上下文.环境->库;
    lua_newtable(L);
    if (!有效行(库, ID) || 上下文.环境->子链 == nullptr) {
        return;
    }
    const 索引::父目录子链索引 &子链 = *上下文.环境->子链;
    std::int32_t 子 = 子链.取首子ID(ID);
    std::size_t 步 = 0;
    const std::size_t 上限 = 库.槽数() + 1;
    int 序号 = 0;
    while (子 != -1 && 步 < 上限) {
        ++步;
        if (有效行(库, 子) && 库.取父索引(子) == ID) {
            lua_pushinteger(L, static_cast<lua_Integer>(子));
            lua_rawseti(L, -2, ++序号);
        }
        子 = 子链.取下一兄弟(子);
    }
}

int 子项计数(const Lua上下文 &上下文, std::int32_t ID) {
    const 存储::数据库内存 &库 = *上下文.环境->库;
    if (!有效行(库, ID) || 上下文.环境->子链 == nullptr) {
        return 0;
    }
    const 索引::父目录子链索引 &子链 = *上下文.环境->子链;
    std::int32_t 子 = 子链.取首子ID(ID);
    std::size_t 步 = 0;
    const std::size_t 上限 = 库.槽数() + 1;
    int 数 = 0;
    while (子 != -1 && 步 < 上限) {
        ++步;
        if (有效行(库, 子) && 库.取父索引(子) == ID) {
            ++数;
        }
        子 = 子链.取下一兄弟(子);
    }
    return 数;
}

// 遍历下一个有效行：位置 入/出（出 = 已消费的下标 + 1），位 出 = 当前下标
bool 取下一个有效行(const Lua上下文 &上下文, std::int32_t &位置, std::int32_t &ID,
                   std::int32_t &位) {
    const 存储::数据库内存 &库 = *上下文.环境->库;
    const 存储::默认查询顺序 *默认序 = 上下文.环境->默认查询序;
    if (默认序 != nullptr) {
        // 直读分段（按行号），不碰扁平视图：视图空闲会被释放，而插件遍历随时可能发生。
        const std::size_t 上限 = 默认序->条目总数();
        while (位置 >= 0 && static_cast<std::size_t>(位置) < 上限) {
            const std::int32_t 当前位 = 位置;
            const std::int32_t 值 = 默认序->按行号取(static_cast<std::size_t>(当前位));
            ++位置;
            if (值 >= 0 && 有效行(库, 值)) {
                ID = 值;
                位 = 当前位;
                return true;
            }
        }
        return false;
    }
    const std::int32_t 上限 = static_cast<std::int32_t>(库.槽数());
    while (位置 < 上限) {
        const std::int32_t 当前位 = 位置;
        ++位置;
        if (有效行(库, 当前位)) {
            ID = 当前位;
            位 = 当前位;
            return true;
        }
    }
    return false;
}

std::int32_t 统计有效行(Lua上下文 &上下文) {
    if (上下文.统计有效数 >= 0) {
        return 上下文.统计有效数;
    }
    std::int32_t 位置 = 0;
    std::int32_t ID = 0;
    std::int32_t 位 = 0;
    std::int32_t 数 = 0;
    while (取下一个有效行(上下文, 位置, ID, 位)) {
        ++数;
    }
    上下文.统计有效数 = 数;
    return 数;
}

// 通配符匹配器缓存（f.wildcard / db.find）：模式变化才重解析
匹配::条件匹配器 *确保通配匹配器(Lua上下文 &上下文, std::string_view 模式) {
    if (上下文.通配缓存 != nullptr && 上下文.通配模式 == 模式) {
        return 上下文.通配缓存.get();
    }
    上下文.通配缓存 = std::make_unique<匹配::条件匹配器>();
    上下文.通配模式.assign(模式);
    const 查询::搜索设置 *设置 = 上下文.环境->设置;
    const char 或符号 = 设置 != nullptr ? 设置->或 : '|';
    const char 且符号 = 设置 != nullptr ? 设置->且 : ' ';
    const bool 删首尾空 = 设置 != nullptr ? 设置->删搜索词首尾空 : true;
    上下文.通配缓存->解析(模式, 或符号, 且符号, 删首尾空, true);
    return 上下文.通配缓存.get();
}

std::uint32_t 通配掩码(const Lua上下文 &上下文) {
    return 上下文.环境->设置 != nullptr ? 上下文.环境->设置->通配符设置()
                                         : 匹配::搜索端默认掩码;
}

bool 通配匹配(Lua上下文 &上下文, std::int32_t ID, std::string_view 模式) {
    const 存储::数据库内存 &库 = *上下文.环境->库;
    std::string_view 名;
    if (!有效行(库, ID) || !取名(库, *上下文.环境->名字池, ID, 名) || 模式.empty()) {
        return false;
    }
    匹配::条件匹配器 *匹配器 = 确保通配匹配器(上下文, 模式);
    if (匹配器->取组数() == 0) {
        return false;
    }
    const std::size_t 槽 = static_cast<std::size_t>(库.取文件名索引(ID));
    const std::uint64_t 特征 = 上下文.环境->名字池->取特征(槽);
    return 匹配器->匹配单个(名, 特征, 通配掩码(上下文), nullptr, 0) >= 0;
}

// 正则缓存命中或新建；失败返回空（错误码/出错位置出参）。
// 结果槽一并带出：pcre2_match 的 match_data 不可传空（否则返回 PCRE2_ERROR_NULL）。
匹配::正则引擎 *取正则引擎(Lua上下文 &上下文, const std::string &模式, int &错误码,
                          std::size_t *出错位置 = nullptr,
                          匹配::正则搜索结果 **结果槽 = nullptr) {
    for (auto &项 : 上下文.正则缓存) {
        if (项->模式 == 模式) {
            if (结果槽 != nullptr) {
                *结果槽 = &项->结果;
            }
            return &项->引擎;
        }
    }
    if (上下文.正则缓存.size() >= 正则缓存上限) {
        上下文.正则缓存.clear();  // 旧源：超出整表清空重建
    }
    auto 项 = std::make_unique<Lua正则项>();
    项->模式 = 模式;
    if (!项->引擎.创建(模式, 匹配::正则选项_启用UTF模式, &错误码, 出错位置)) {
        return nullptr;
    }
    项->引擎.启用JIT();  // 失败不致命（回落解释器）
    项->结果.创建(项->引擎.原生());
    匹配::正则引擎 *引擎指针 = &项->引擎;
    if (结果槽 != nullptr) {
        *结果槽 = &项->结果;
    }
    上下文.正则缓存.push_back(std::move(项));
    return 引擎指针;
}

// ---------------------------------------------------------------------------
// 时间文本 ↔ 毫秒
// ---------------------------------------------------------------------------
bool 解析时间文本(std::string_view 文本, std::int64_t &毫秒) {
    int 年 = 0, 月 = 0, 日 = 0, 时 = 0, 分 = 0, 秒 = 0;
    const std::string 持有(文本);
    int 字段数 = std::sscanf(持有.c_str(), "%d-%d-%d %d:%d:%d", &年, &月, &日, &时, &分, &秒);
    if (字段数 == 3) {
        时 = 0;
        分 = 0;
        秒 = 0;
    } else if (字段数 != 6) {
        return false;
    }
    if (月 < 1 || 月 > 12 || 日 < 1 || 日 > 31 || 时 < 0 || 时 > 23 || 分 < 0 || 分 > 59 || 秒 < 0 ||
        秒 > 59) {
        return false;
    }
    const std::chrono::year_month_day 日期{std::chrono::year{年}, std::chrono::month{static_cast<unsigned>(月)},
                                            std::chrono::day{static_cast<unsigned>(日)}};
    if (!日期.ok()) {
        return false;
    }
    const std::int64_t 天数 =
        static_cast<std::int64_t>(std::chrono::sys_days{日期}.time_since_epoch().count());
    毫秒 = (天数 * 86400 + 时 * 3600 + 分 * 60 + 秒) * 1000;
    return true;
}

std::string 格式化时间(std::int64_t 毫秒) {
    // 旧源 Lua搜索:1376-1401:负毫秒一律按 0(1970-01-01),不做 floor 进 1969;
    // 年份钳制 [0,9999]:巨大毫秒值会算出 9 位年份,超出缓冲的输出会触发 CRT 无效参数
    // 处理器直接终止进程,必须钳住。
    if (毫秒 < 0) {
        毫秒 = 0;
    }
    const std::int64_t 秒 = 毫秒 / 1000;
    const std::int64_t 天 = 秒 / 86400;
    const std::int64_t 日内 = 秒 - 天 * 86400;
    const std::chrono::sys_days 日{std::chrono::days{天}};
    const std::chrono::year_month_day 日期{日};
    int 年 = static_cast<int>(日期.year().operator int());
    if (年 < 0) {
        年 = 0;
    }
    if (年 > 9999) {
        年 = 9999;
    }
    char 缓冲[64];
    std::snprintf(缓冲, sizeof(缓冲), "%04d-%02u-%02u %02d:%02d:%02d", 年,
                  static_cast<unsigned>(日期.month()), static_cast<unsigned>(日期.day()),
                  static_cast<int>(日内 / 3600), static_cast<int>((日内 % 3600) / 60),
                  static_cast<int>(日内 % 60));
    return 缓冲;
}

// 1024 进制 + 尾零修剪（"123 B" / "45.67 KB" / "1.23 GB"）
std::string 格式化大小(std::int64_t 字节) {
    if (字节 < 0) {
        字节 = 0;
    }
    static const char *单位[] = {"B", "KB", "MB", "GB", "TB", "PB", "EB"};
    // 旧源 Lua搜索:1414-1419:阈值取 1023.995 —— %.2f 下第一个会被显示成 "1024.00"
    // 的值,1048575(=1MB-1) 这类边界直接进位 "1 MB" 而非 "1024.00 KB";单位表到 EB(级封顶 6)。
    double 值 = static_cast<double>(字节);
    int 级 = 0;
    while (级 < 6 && 值 >= 1023.995) {
        值 /= 1024.0;
        ++级;
    }
    if (级 == 0) {
        char 缓冲[32];
        std::snprintf(缓冲, sizeof(缓冲), "%lld B", static_cast<long long>(字节));
        return 缓冲;
    }
    char 缓冲[64];
    std::snprintf(缓冲, sizeof(缓冲), "%.2f", 值);
    std::string 文本(缓冲);
    if (文本.find('.') != std::string::npos) {
        while (!文本.empty() && 文本.back() == '0') {
            文本.pop_back();
        }
        if (!文本.empty() && 文本.back() == '.') {
            文本.pop_back();
        }
    }
    文本.push_back(' ');
    文本.append(单位[级]);
    return 文本;
}

// ASCII 不区分大小写子串（空关键词为真）
bool ASCII包含(std::string_view 文本, std::string_view 关键词) {
    if (关键词.empty()) {
        return true;
    }
    auto 折 = [](char 字符) {
        return (字符 >= 'A' && 字符 <= 'Z') ? static_cast<char>(字符 + 32) : 字符;
    };
    if (关键词.size() > 文本.size()) {
        return false;
    }
    for (std::size_t i = 0; i + 关键词.size() <= 文本.size(); ++i) {
        std::size_t j = 0;
        for (; j < 关键词.size(); ++j) {
            if (折(文本[i + j]) != 折(关键词[j])) {
                break;
            }
        }
        if (j == 关键词.size()) {
            return true;
        }
    }
    return false;
}

// 盘类型：卷提供器枚举匹配盘符；无库/未登记返回 0
int 取盘类型(Lua上下文 &上下文, char 盘符) {
    if (上下文.卷提供器 == nullptr) {
        上下文.卷提供器 = 平台::创建卷提供器();
    }
    if (上下文.卷提供器 == nullptr) {
        return 0;
    }
    if (盘符 >= 'a' && 盘符 <= 'z') {
        盘符 = static_cast<char>(盘符 - 32);
    }
    for (const auto &卷 : 上下文.卷提供器->枚举卷()) {
        if (卷.盘符 == 盘符) {
            return 卷.类型;
        }
    }
    return 0;
}

// 当前绑定文件的盘符字母（根名首字符）
char 取盘符字母(const Lua上下文 &上下文, std::int32_t ID) {
    const std::int32_t 根 = 取根ID(*上下文.环境->库, ID);
    if (根 < 0) {
        return '\0';
    }
    std::string_view 名;
    if (!取名(*上下文.环境->库, *上下文.环境->名字池, 根, 名) || 名.empty()) {
        return '\0';
    }
    return 名.front();
}


int 推文件MD5(lua_State *L, Lua上下文 &上下文, std::int32_t ID) {
    const 宿主环境 &环境 = *上下文.环境;
    if (ID < 0 || 环境.库 == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    if (!有效行(*环境.库, ID)) {
        lua_pushnil(L);
        return 1;
    }
    if (环境.库->是否目录(ID)) {
        lua_pushnil(L);
        lua_pushstring(L, "isdir");
        return 2;
    }
    std::string 内容;
    bool 成功 = false;
    const auto 取消 = [&]() { return 已取消(上下文); };
    if (环境.读取限制 != nullptr) {
        成功 = 存储::取文件内容(*环境.库, *环境.名字池, *环境.读取限制, ID, 内容, 取消);
    } else if (环境.名字池 != nullptr) {
        std::string 路径;
        if (索引::取文件完整路径(*环境.库, *环境.名字池, ID, 路径)) {
            成功 = 平台::读取文件内容(路径,
                                      static_cast<std::size_t>(存储::文件读取限制::单次读取上限),
                                      内容, 取消);
        }
    }
    if (!成功) {
        lua_pushnil(L);
        lua_pushstring(L, "open");
        return 2;
    }
    lua_pushstring(L, 工具::计算MD5大写(std::string_view(内容)).c_str());
    return 1;
}

bool 取ID参数(lua_State *L, int 位置, std::int32_t &ID) {
    if (!lua_isinteger(L, 位置)) {
        return false;
    }
    const lua_Integer 值 = lua_tointeger(L, 位置);
    if (值 < std::numeric_limits<std::int32_t>::min() ||
        值 > std::numeric_limits<std::int32_t>::max()) {
        return false;
    }
    ID = static_cast<std::int32_t>(值);
    return true;
}

int 压ID(lua_State *L, std::int32_t ID) {
    lua_pushinteger(L, static_cast<lua_Integer>(ID));
    return 1;
}

bool 要求执行模式(lua_State *L, Lua上下文 *&上下文) {
    上下文 = 取上下文内部(L);
    if (上下文 == nullptr || 上下文->环境 == nullptr || 上下文->环境->库 == nullptr) {
        lua_pushnil(L);
        return false;
    }
    if (!上下文->执行模式) {
        luaL_error(L, "db 遍历接口仅执行模式(-4)可用");
        return false;
    }
    return true;
}

bool 遍历取消检查(Lua上下文 &上下文, std::int32_t ID, std::int32_t 索引) {
    ++上下文.遍历计数;
    if ((上下文.遍历计数 & 16383u) != 0) {
        return false;
    }
    if (已取消(上下文)) {
        return true;
    }
    if (上下文.环境 != nullptr && 上下文.环境->结果 != nullptr) {
        return 上下文.环境->结果->事件_搜索过程(
                   上下文.环境->搜索指纹, 上下文.环境->结果->m_用户输入.取内容(),
                   static_cast<std::size_t>(索引 < 0 ? 0 : 索引), ID) == -1;
    }
    return false;
}

bool 要求结果(Lua上下文 *&上下文) {
    return 上下文 != nullptr && 上下文->环境 != nullptr && 上下文->环境->结果 != nullptr;
}

// P1-26 旧源 Lua搜索:1580/:1601/:5773/:5863/:5894：SQL 聚合查询时 m_数组 是分组键，
// res 五个视图一律返回空值，防脚本把分组键当文件 ID。
bool 结果为聚合(Lua上下文 *上下文) {
    return 上下文->环境->结果->SQL_取是否聚合查询();
}


}  // namespace 迅捷搜::Lua脚本
