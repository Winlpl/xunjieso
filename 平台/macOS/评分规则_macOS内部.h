// 平台/macOS/评分规则_macOS内部.h
// macOS 评分规则表按“扩展名 / 前缀 / 路径”三段填充；只有 macOS 评分实现包含本头。
#pragma once

#include <string>
#include <unordered_set>

#include "../../评分/评分规则.h"

namespace 迅捷搜::评分 {

// macOS 规则表构建时用到的目录；引用 构建评分规则 的入参，生命周期只在本次构建内。
struct macOS评分上下文 {
    const std::string& 家;
    const std::string& 本地;
    const std::string& 应用;
    const std::string& 系统目录;
    const std::string& 公共数据;
};

// 本平台内置「已关联后缀」唯一一份：构建规则表与 枚举平台已关联后缀 共用。
const std::unordered_set<std::string>& 本平台已关联后缀();

void 填macOS扩展名表(评分规则表& 表);
void 填macOS前缀规则(评分规则表& 表, const macOS评分上下文& 上下文);
void 填macOS路径规则(评分规则表& 表, const macOS评分上下文& 上下文);
void 填macOS路径规则_外接卷(评分规则表& 表);

}  // namespace 迅捷搜::评分
