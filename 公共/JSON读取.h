// 公共/JSON读取.h
// 用途：多重搜索 JSON（搜索查询:1361 解析多重搜索）与查询过滤配置的解析。
// 蜗牛模块只有 json（火山模块，非 C++），本项目需要一个零依赖、严格、一次解析的读取器。
// 约束：单次解析可分配；热路径（每文件/每行）不使用。
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::公共 {

enum class JSON类型 : std::uint8_t { 空, 布尔, 数字, 字符串, 数组, 对象 };

struct JSON值 {
    JSON类型 类型 = JSON类型::空;
    bool 布尔 = false;
    double 数字 = 0.0;
    // 数字记法：无小数/指数且落在 int64 范围内时保留整数原值（Lua 栈辅助 PushJson 依赖）
    bool 是整数 = false;
    std::int64_t 整数值 = 0;
    std::string 字符串;
    std::vector<JSON值> 数组;
    // 对象用「键数组 + 值数组」扁平表示：std::vector 允许不完整类型，避免成员对自身递归
    std::vector<std::string> 对象键;
    std::vector<JSON值> 对象值;

    // 对象取键（不存在返回 nullptr）
    const JSON值* 取(std::string_view 键) const;
    // 便捷：字符串值（不存在或类型不符返回空串）
    std::string_view 取文本(std::string_view 键) const;
    // 便捷：布尔值（不存在返回 默认值）
    bool 取布尔(std::string_view 键, bool 默认值) const;
};

// 严格解析：拒绝尾随内容、拒绝控制字符未转义、深度上限 64
bool 解析JSON(std::string_view 文本, JSON值& 根, std::string& 错误);

}  // namespace 迅捷搜::公共
