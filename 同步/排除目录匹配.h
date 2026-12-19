// 同步/排除目录匹配.h
// D-411：排除目录命中判定是同步消费者与重扫对账共用的唯一一份口径。
// 旧源 数据库_排除目录_是否命中：逐条前缀比较，边界必须是分隔符；
// Windows 盘符/路径 ASCII 字母不区分大小写，POSIX 按文件系统区分。
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../平台/平台.h"

namespace 迅捷搜::同步 {

inline bool 排除目录路径命中(const std::vector<std::string>& 排除目录,
                          std::string_view 路径) {
    if (路径.empty()) {
        return false;
    }
    for (const auto& 排除 : 排除目录) {
        if (排除.empty() || 路径.size() < 排除.size()) {
            continue;
        }
        bool 匹配 = true;
        for (std::size_t i = 0; i < 排除.size(); ++i) {
            char 甲 = 路径[i];
            char 乙 = 排除[i];
            if (迅捷搜::平台::默认路径大小写不敏感()) {
                甲 = static_cast<char>(甲 >= 'A' && 甲 <= 'Z' ? 甲 - 'A' + 'a' : 甲);
                乙 = static_cast<char>(乙 >= 'A' && 乙 <= 'Z' ? 乙 - 'A' + 'a' : 乙);
            }
            if (甲 != 乙) {
                匹配 = false;
                break;
            }
        }
        if (!匹配) {
            continue;
        }
        if (路径.size() == 排除.size()) {
            return true;
        }
        // 前缀本身以分隔符结尾（典型：排除根 "/"）时，后续任意子路径都在子树内；
        // 不能再拿 路径[排除.size()] 当边界（"/" 后第一字符是 'h'，会被误判为不命中）。
        if (迅捷搜::平台::是路径分隔符(排除.back())) {
            return true;
        }
        const char 边界 = 路径[排除.size()];
        if (迅捷搜::平台::是路径分隔符(边界)) {
            return true;
        }
    }
    return false;
}

}  // namespace 迅捷搜::同步
