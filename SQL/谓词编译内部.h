// SQL/谓词编译内部.h
// 谓词编译的常量折叠与列/函数解析：供 谓词编译.cpp 与 谓词编译_常量.cpp 共用。
#pragma once

#include "谓词.h"

#include "../公共/JSON读取.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace 迅捷搜::SQL::谓词编译内部 {

using 迅捷搜::公共::JSON值;

// LIKE 常量字面量的字符存在位图（`%`/`_` 跳过，`\x` 取字面 x）。
std::uint64_t LIKE常量特征(std::string_view 常量, bool 不区分大小写);

bool 编译列引用(const JSON值 &columnRef, 列类型 &列, std::string &错误);

谓词标量函数 函数名到谓词标量(std::string_view 名);

bool 取函数首列(const JSON值 *funcCall, 列类型 &列, std::string &错误);

bool 取函数第列(const JSON值 *node, std::size_t 序号, 列类型 &列, std::string &错误);

bool 编译常量(const JSON值 &aConst, 常量值 &出, std::string &错误);

bool 按列折叠常量(列类型 列, 常量值 &常量, std::string &错误);

bool 取时间常量值(const JSON值 &节点, std::int64_t &秒, std::string &错误,
                int *错误位置 = nullptr);

std::unique_ptr<谓词> 尝试编译日期截断等式(const JSON值 &表达式, std::string &错误,
                                       int &错误位置, bool &已识别);

bool 折叠标量常量(谓词标量函数 函数, 常量值 &常量, std::string &错误);

// 节点是否为 DATE / TIMESTAMP / TIMESTAMPTZ 字面量（TypeCast + 内层 A_Const）。
bool 是日期时间字面量(const JSON值 *节点);

bool 取LIKE转义模式(const JSON值 &rexpr, std::string &模式, std::string &错误,
                int &错误位置);

}  // namespace 迅捷搜::SQL::谓词编译内部
