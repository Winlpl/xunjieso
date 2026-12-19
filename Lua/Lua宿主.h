// Lua/Lua宿主.h
// 阶段 7-3：f 表 / db 表 / res 表的宿主实现（契约以 Lua脚本示例/Lua_API手册.md §4-§6 为准）
// 旧源：Lua搜索 的 装配环境(:2704-2900) 与各 宿主_* / f_* / db_* / res_* C 函数（:4177 起）。
//
// 分工：
//   - 本文件只做「Lua 栈 ↔ 引擎只读视图」的翻译，不含脚本形态判定与线程编排（见 Lua搜索.h）。
//   - 每个 VM 一份 Lua上下文（CC 回调从 LUA_REGISTRYINDEX 取，避免全局单例）。
//   - -3 过滤模式与 -4 执行模式共用 f 表；db 表在 -3 只装配「按 ID 只读」子集，
//     遍历/重绑类（count/ids/files/get/subtree/find/childcountex）仅 -4 装配。
//   - res 表仅 -4 装配（读当前结果对象）。
#pragma once

#include "../匹配/条件匹配器.h"
#include "../匹配/正则引擎.h"
#include "../平台/平台.h"  // 卷提供器：Lua上下文 用 unique_ptr 持有，必须完整类型

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

namespace 迅捷搜::存储 {
class 数据库内存;
class 名字池;
class 别名表;
class 默认查询顺序;
class 文件读取限制;
}  // namespace 迅捷搜::存储

namespace 迅捷搜::索引 {
class 根ID表;
class 父目录子链索引;
}  // namespace 迅捷搜::索引

namespace 迅捷搜::查询 {
struct 搜索设置;
struct 搜索任务控制;
}  // namespace 迅捷搜::查询

namespace 迅捷搜::结果 {
class 搜索结果集;
}

namespace 迅捷搜::筛选器 {
class 文件筛选器;
}

namespace 迅捷搜::Lua脚本 {

// 引擎只读视图的显式注入（锁序由调用方保证：全程引擎读锁）
struct 宿主环境 {
    const 存储::数据库内存 *库 = nullptr;
    const 存储::名字池 *名字池 = nullptr;
    const 存储::别名表 *别名表 = nullptr;
    const 存储::默认查询顺序 *默认查询序 = nullptr;  // 只读：取数组() 会被调用，故内部 const_cast（见 Lua宿主.cpp）
    const 索引::根ID表 *根表 = nullptr;
    const 索引::父目录子链索引 *子链 = nullptr;
    const 存储::文件读取限制 *读取限制 = nullptr;
    const 查询::搜索设置 *设置 = nullptr;
    const 查询::搜索任务控制 *任务 = nullptr;
    结果::搜索结果集 *结果 = nullptr;
    std::int32_t 搜索指纹 = 0;          // P2-38：取消检查按指纹比对（旧源 是否需要停止搜索(指纹)）
    const 筛选器::文件筛选器 *筛选器 = nullptr;  // FileType 文本列（用户自定义类型名表）
    bool 文件评分字段开启 = true;  // 旧源 字段偏移_文件评分 == -1 的等价开关
};

// db.match 的正则缓存项（每 VM 一份，无锁）
struct Lua正则项 {
    std::string 模式;
    匹配::正则引擎 引擎;
    匹配::正则搜索结果 结果;
};

// 每个 VM 一份的宿主上下文（Lua回调通过 registry 取到）
struct Lua上下文 {
    const 宿主环境 *环境 = nullptr;
    bool 执行模式 = false;

    // f 表重绑槽位（-3 每文件；-4 db.get/db.files/res.ids 重绑）
    std::int32_t 当前ID = -1;
    std::int32_t 当前索引 = 0;
    std::int32_t 当前总数 = 0;

    // 遍历游标（db.ids/db.files/db.find 共用；db.subtree 用独立缓冲）
    std::int32_t 遍历位置 = 0;
    std::size_t 遍历计数 = 0;  // P2-38：db/res 迭代每 16384 条做一次指纹取消检查
    std::int32_t 统计有效数 = -1;  // db.count 惰性缓存；-1 = 未统计
    std::vector<std::int32_t> 子树缓冲;
    std::vector<std::int32_t> 结果快照;

    // 通配符模式缓存（f.wildcard / db.find 共用，模式变化才重解析）
    std::unique_ptr<匹配::条件匹配器> 通配缓存;
    std::string 通配模式;

    // 正则缓存（上限 128，超出整表清空）
    std::vector<std::unique_ptr<Lua正则项>> 正则缓存;

    // output 文本列：每 VM 缓存上次写入的串/号，逐文件重复写同一标签不再进共享字典、不拿锁
    // 旧源 LuaVM上下文.输出_上次文本/输出_上次文本号
    std::string 输出上次文本;
    std::int64_t 输出上次文本号 = -1;

    // 盘类型查询（惰性创建）
    std::unique_ptr<平台::卷提供器> 卷提供器;

    // 错误统计（-3 多线程各自累计，收口时汇总）
    std::mutex 错误锁;
    std::string 首条错误;
    std::int32_t 错误次数 = 0;
    std::int32_t 超时次数 = 0;
};

// 注册 f/db 表（+执行模式的 res 表）与 print 替换；失败返回假（栈保持平衡）
bool 注册宿主表(lua_State *L, Lua上下文 *上下文);

// f 表重绑（不触发任何分配：只改上下文字段）
void 绑定当前文件(Lua上下文 &上下文, std::int32_t ID, std::int32_t 索引);

// 错误归类：旧源 记录运行错误（超时/内存超限计入超时次数，其余计入错误次数；首条保留）
void 记录错误(Lua上下文 &上下文, std::string_view 信息);
bool 是超时错误文本(std::string_view 信息);

// 取消检查（任务放弃 / 结果对象失效）
bool 已取消(const Lua上下文 &上下文);

}  // namespace 迅捷搜::Lua脚本
