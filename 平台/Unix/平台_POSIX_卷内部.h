// 平台/Unix/平台_POSIX_卷内部.h
// 卷枚举内部共享：目录遍历器需要判断当前目录是否为挂载点。
#pragma once

#include <string>
#include <unordered_set>

namespace 迅捷搜::平台 {

const std::unordered_set<std::string>& 取挂载点集合();

}  // namespace 迅捷搜::平台

