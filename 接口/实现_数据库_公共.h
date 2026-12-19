// 接口/实现_数据库_公共.h
// 数据库导出层各实现文件共用的行访问与路径定位小工具。
#pragma once

#include "../xunjieso.h"

#include <cstdint>
#include <string_view>

namespace 迅捷搜::接口::数据库实现 {

bool 行有效(xjs_engine* 引擎, int 文件ID);

std::int64_t 读行字段(xjs_engine* 引擎, int 文件ID, std::string_view 名称);

std::string_view 取行名(xjs_engine* 引擎, int 文件ID);

bool 是目录行(xjs_engine* 引擎, int 文件ID);

int 按路径查ID(xjs_engine* 引擎, std::string_view 路径, bool 忽略大小写);

}  // namespace 迅捷搜::接口::数据库实现
