// Lua/Lua宿主内部.h
// 表家族 TU 与主文件之间的内部契约：上下文取用、结果对象门禁、各表装配入口。
#pragma once

#include "Lua宿主.h"

#include "../存储/数据库内存.h"
#include "../存储/名字池.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace 迅捷搜::结果 {
class 搜索结果集;
}  // namespace 迅捷搜::结果

namespace 迅捷搜::匹配 {
class 条件匹配器;
class 正则引擎;
class 正则搜索结果;
}  // namespace 迅捷搜::匹配

namespace 迅捷搜::Lua脚本 {

// db.match 正则缓存上限（旧源口径：128 条，超出整表清空）
inline constexpr std::size_t 正则缓存上限 = 128;

extern char 上下文注册键;

Lua上下文 *取上下文内部(lua_State *L);
bool 取结果对象(Lua上下文 *上下文, 结果::搜索结果集 *&对象);

// 行/名字/路径/时间/磁盘的共用工具（f 与 db 两个表 TU 都依赖）
bool 有效行(const 存储::数据库内存 &库, std::int32_t ID);
int 取模式参数(lua_State *L, int 位置);
int 压文本(lua_State *L, std::string_view 文本, int 模式);
bool 取名(const 存储::数据库内存 &库, const 存储::名字池 &名字, std::int32_t ID,
         std::string_view &输出);
std::string_view 取后缀(std::string_view 文件名);
std::string_view 取主名(std::string_view 文件名);
std::int32_t 取根ID(const 存储::数据库内存 &库, std::int32_t ID, std::int32_t *深度 = nullptr);
int 取深度(const 存储::数据库内存 &库, std::int32_t ID);
bool 是否在子树下(const 存储::数据库内存 &库, std::int32_t ID, std::int32_t 目录ID);
int 相对层数(const 存储::数据库内存 &库, std::int32_t 目录ID, std::int32_t 文件ID);
void 推子项表(lua_State *L, const Lua上下文 &上下文, std::int32_t ID);
int 子项计数(const Lua上下文 &上下文, std::int32_t ID);
bool 取下一个有效行(const Lua上下文 &上下文, std::int32_t &位置, std::int32_t &ID,
                   std::int32_t &位);
std::int32_t 统计有效行(Lua上下文 &上下文);
std::uint32_t 通配掩码(const Lua上下文 &上下文);
bool 通配匹配(Lua上下文 &上下文, std::int32_t ID, std::string_view 模式);
匹配::条件匹配器 *确保通配匹配器(Lua上下文 &上下文, std::string_view 模式);
匹配::正则引擎 *取正则引擎(Lua上下文 &上下文, const std::string &模式, int &错误码,
                         std::size_t *出错位置, 匹配::正则搜索结果 **结果槽);
bool 解析时间文本(std::string_view 文本, std::int64_t &毫秒);
std::string 格式化时间(std::int64_t 毫秒);
std::string 格式化大小(std::int64_t 字节);
bool ASCII包含(std::string_view 文本, std::string_view 关键词);
int 取盘类型(Lua上下文 &上下文, char 盘符);
char 取盘符字母(const Lua上下文 &上下文, std::int32_t ID);
int 推文件MD5(lua_State *L, Lua上下文 &上下文, std::int32_t ID);
bool 取ID参数(lua_State *L, int 位置, std::int32_t &ID);
int 压ID(lua_State *L, std::int32_t ID);
bool 要求执行模式(lua_State *L, Lua上下文 *&上下文);
bool 遍历取消检查(Lua上下文 &上下文, std::int32_t ID, std::int32_t 索引);
bool 要求结果(Lua上下文 *&上下文);
bool 结果为聚合(Lua上下文 *上下文);

// 各表装配（只建表 + setglobal，模式闸门由调用方 注册宿主表 决定）
void 注册文件表(lua_State *L);
void 注册数据库表(lua_State *L, bool 执行模式);
void 注册结果表(lua_State *L);
void 注册SQL结果表(lua_State *L);
void 注册文件属性表(lua_State *L);
void 注册输出表(lua_State *L);

}  // namespace 迅捷搜::Lua脚本
