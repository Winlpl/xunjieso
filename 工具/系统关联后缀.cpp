// 工具/系统关联后缀.cpp
// Windows 注册表实现已下沉 平台/Windows/平台_Windows_系统关联.cpp；
// 本文件只保留平台无关入口（POSIX 无系统关联后缀表，返回空表）。
#include "系统关联后缀.h"

#include "../平台/平台.h"

namespace 迅捷搜::工具 {

std::vector<std::string> 枚举系统已关联后缀() {
    return 迅捷搜::平台::枚举系统已关联后缀();
}

}  // namespace 迅捷搜::工具