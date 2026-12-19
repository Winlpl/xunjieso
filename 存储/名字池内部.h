// 存储/名字池内部.h
// 名字池拆分为多个实现文件后的共享常量与小工具；只给 存储/名字池*.cpp 使用。
#pragma once

#include "名字池.h"

#include <cstddef>
#include <memory>

namespace 迅捷搜::存储::名字池内部 {

// 块池承载的最大记录尺寸；超过它的记录走系统堆。
inline constexpr std::size_t 名字池最大块尺寸 = 128;

inline std::size_t 向上取偶(std::size_t 值) noexcept { return (值 + 1) & ~std::size_t{1}; }

// 构造/拷贝/导入三处共用的记录池工厂，定义在 名字池.cpp。
std::unique_ptr<迅捷搜::工具::多规格内存池> 创建记录池();

}  // namespace 迅捷搜::存储::名字池内部
