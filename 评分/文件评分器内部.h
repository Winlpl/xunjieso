// 评分/文件评分器内部.h
// 文件评分器各 TU 共用的字节工具、关键词匹配出口与路径算法入口。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace 迅捷搜::评分 {

using 扩展名分表 = std::unordered_map<std::string, std::int32_t>;

inline char 到大写(char 字符) noexcept {
    return (字符 >= 'a' && 字符 <= 'z') ? static_cast<char>(字符 - 'a' + 'A') : 字符;
}

inline char 到小写字符(char 字符) noexcept {
    return (字符 >= 'A' && 字符 <= 'Z') ? static_cast<char>(字符 - 'A' + 'a') : 字符;
}

inline std::string 到小写(std::string_view 文本) {
    std::string 结果(文本);
    for (char& 字符 : 结果) {
        字符 = 到小写字符(字符);
    }
    return 结果;
}

// 关键词 AC 匹配：词表在实现文件内单次构建，接口不暴露匹配器类型。
std::int32_t 文件名关键词得分(std::string_view 文本);
std::int32_t 路径关键词得分(std::string_view 文本);

// 旧 CFileScorer::CalculatePathScore（文件名算法 + 长度梯度 + 路径关键词 + 目录段随机性）。
std::int32_t 路径算法评分(std::string_view 路径, const 扩展名分表& 扩展名表);

}  // namespace 迅捷搜::评分
