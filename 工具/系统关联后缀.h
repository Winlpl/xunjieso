// 工具/系统关联后缀.h
// 旧 枚举_评分:383-432 初始化所有关联后缀 的注册表口径。
// 放在 工具/ 而不是 平台/Windows/：xjs_biz 静态库编它，单测与 DLL 都能用同一份实现，
// 不必给每个测试 target 再补 平台/Windows 源文件。
#pragma once

#include <string>
#include <vector>

namespace 迅捷搜::工具 {

// 返回系统已关联（带 shell\open\command）的后缀，小写、不含点。
// 非 Windows 平台返回空 → 评分器退回内置兜底表。
std::vector<std::string> 枚举系统已关联后缀();

}  // namespace 迅捷搜::工具
