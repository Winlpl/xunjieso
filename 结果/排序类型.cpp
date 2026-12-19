// 结果/排序类型.cpp
#include "排序类型.h"

#include <array>

namespace 迅捷搜::结果 {
namespace {

constexpr std::array<std::string_view, 排序字段总数> 名称表 = {
    "文件评分",     "文件名",   "别名",         "文件夹",       "创建时间",
    "修改时间",     "访问时间", "文件大小",     "文件属性",     "文件类型",
    "扩展名",       "主文件名", "父名称",       "任何父名称",   "父路径",
    "文件路径",     "根目录",   "编号",         "是否为目录",   "文件编号",
    "层数",         "子树文件数", "子树目录数", "子树条目数",   "直接子文件数",
    "直接子目录数",
};

}  // namespace

std::string_view 排序名称(排序字段 字段) noexcept {
    const std::int32_t 序 = static_cast<std::int32_t>(字段);
    if (序 < 0 || 序 >= 排序字段总数) {
        return std::string_view{};
    }
    return 名称表[static_cast<std::size_t>(序)];
}

排序字段 取排序字段(std::string_view 名称) noexcept {
    for (std::size_t i = 0; i < 名称表.size(); ++i) {
        if (名称表[i] == 名称) {
            return static_cast<排序字段>(i);
        }
    }
    return 排序字段::文件评分;  // 旧源静默兜底
}

bool 是否内建字段(std::string_view 名称) noexcept {
    for (const auto& 项 : 名称表) {
        if (项 == 名称) {
            return true;
        }
    }
    return false;
}

bool 是否扩展字段(排序字段 字段) noexcept {
    const std::int32_t 序 = static_cast<std::int32_t>(字段);
    return 序 >= 10 && 序 <= 25;
}

bool 是否数值键字段(排序字段 字段) noexcept {
    switch (字段) {
        case 排序字段::父名称:
        case 排序字段::任何父名称:
        case 排序字段::根目录:
        case 排序字段::编号:
        case 排序字段::是否为目录:
        case 排序字段::文件编号:
        case 排序字段::层数:
        case 排序字段::子树文件数:
        case 排序字段::子树目录数:
        case 排序字段::子树条目数:
        case 排序字段::直接子文件数:
        case 排序字段::直接子目录数:
            return true;
        default:
            return false;
    }
}

bool 是否文本键字段(排序字段 字段) noexcept {
    switch (字段) {
        case 排序字段::扩展名:
        case 排序字段::主文件名:
        case 排序字段::父路径:
        case 排序字段::文件路径:
            return true;
        default:
            return false;
    }
}

bool 是否路径族字段(排序字段 字段) noexcept {
    switch (字段) {
        case 排序字段::父名称:
        case 排序字段::任何父名称:
        case 排序字段::父路径:
        case 排序字段::文件路径:
        case 排序字段::层数:
            return true;
        default:
            return false;
    }
}

bool 是否统计列字段(排序字段 字段) noexcept {
    switch (字段) {
        case 排序字段::子树文件数:
        case 排序字段::子树目录数:
        case 排序字段::子树条目数:
        case 排序字段::直接子文件数:
        case 排序字段::直接子目录数:
            return true;
        default:
            return false;
    }
}

}  // namespace 迅捷搜::结果
