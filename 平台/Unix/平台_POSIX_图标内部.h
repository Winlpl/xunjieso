// 平台/Unix/平台_POSIX_图标内部.h
// 图标包与 Freedesktop 主题查找的窄接口；实现见 平台_POSIX_图标_主题.cpp。
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::平台 {

// 读取 8 字节 PNG 签名通过的图片；供 .desktop 的 Icon= 绝对路径与图标包共用。
bool 读PNG文件(const std::string& 路径, std::vector<unsigned char>& PNG);

// 按路径散列查“图标随数据走”的图标包；命中时写入 PNG。
bool 查图标包(std::string_view 路径, int 边长, std::vector<unsigned char>& PNG);

// 按“主题 × 根 × 尺寸 × 候选”查 Freedesktop PNG；命中时写入 PNG。
bool 查找Freedesktop图标(const std::vector<std::string>& 候选, const std::string& 类别,
                        int 期望, std::vector<unsigned char>& PNG);

}  // namespace 迅捷搜::平台
