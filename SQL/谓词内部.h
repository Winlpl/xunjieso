// SQL/谓词内部.h
// 谓词编译与谓词求值两个 TU 共用的小工具：LIKE 通配掩码与 %/_ → */? 转换。
// 掩码直接复用匹配内核的定义，避免两处常量各自漂移。
#pragma once

#include "../匹配/匹配掩码.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace 迅捷搜::SQL {

using 迅捷搜::匹配::掩码_反斜杠转义;
using 迅捷搜::匹配::掩码_区分大小写;
using 迅捷搜::匹配::掩码_星号;
using 迅捷搜::匹配::掩码_问号;

// PG LIKE `%`/`_` → 通配 `*`/`?`；反斜杠转义原样保留，由匹配掩码按字面处理。
std::string 转通配(std::string_view 模式);

}  // namespace 迅捷搜::SQL
