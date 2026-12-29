// SQL/查询计划内部.h
// 查询计划拆分后的跨文件契约：AST 常量/列引用读取、主查询形态校验、
// 集合节点、SELECT 子句（投影 / 排序与限量）解析。只在 SQL 查询计划实现内部使用。
#pragma once

#include "查询计划.h"

#include "AST工具.h"
#include "../公共/JSON读取.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace 迅捷搜::SQL::查询计划内部 {

using 公共::JSON类型;
using 公共::JSON值;
using AST::比不区分;
using AST::取对象;
using AST::取函数名末段;
using AST::取函数参数;
using AST::取函数多余参数;
using AST::取位置;

struct 列参数读取结果 {
    enum class 状态 { 成功, 缺参数, 不是列引用, 列名为空, 未知列 };
    状态 状态 = 状态::缺参数;
    列类型 列 = 列类型::未知;
    std::string 列名;
    int 位置 = -1;
};

bool 取常量整数(const JSON值 *常量节点, std::int64_t &值);
bool 取函数第列(const JSON值 *funcCall, std::size_t 序号, 列类型 &列);
bool 取函数首列(const JSON值 *funcCall, 列类型 &列);
列参数读取结果 读取列节点(const JSON值 *节点);
列参数读取结果 读取列参数(const JSON值 *调用节点, std::size_t 序号);
bool 取列引用类型(const JSON值 *node, 列类型 &列);
std::string_view 取常量文本(const JSON值 *常量节点);
标量函数 函数名到标量(std::string_view 名);
时间截断单位 解析时间单位(std::string_view 名);
bool 取日期截断参数(const JSON值 *funcCall, 列类型 &列, std::int64_t &单位);

bool 校验主查询形态(const JSON值 &select, std::string &错误, int &错误字节位置);
bool 解析集合节点(const JSON值 &select, SQL查询计划 &输出, std::string &错误,
                  int &错误字节位置);
bool 解析Select节点(const JSON值 &select, SQL查询计划 &输出, std::string &错误,
                   int &错误字节位置);
bool 解析投影目标(const JSON值 &select, SQL查询计划 &输出, std::string &错误,
                 int &错误字节位置);
bool 解析排序与限量(const JSON值 &select, SQL查询计划 &输出, std::string &错误,
                   int &错误字节位置);

}  // namespace 迅捷搜::SQL::查询计划内部
