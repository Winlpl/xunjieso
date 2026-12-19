// 同步/重扫根路径.h
// D-411：重扫请求的根路径规范化是队列去重与后台对账共用的唯一口径。
#pragma once

#include <string>
#include <string_view>

#include "../平台/平台.h"

namespace 迅捷搜::同步 {

// 去掉尾部多余分隔符（根 "/" 保留）；不做 canonical 化/大小写折叠：
// POSIX 路径监听键按字节精确；Windows 的文件夹根溢出重扫也复用此口径（D-417）。
inline std::string 规范重扫根路径(std::string_view 根路径) {
    while (根路径.size() > 1 &&
           迅捷搜::平台::是路径分隔符(根路径.back())) {
        根路径.remove_suffix(1);
    }
    return std::string(根路径);
}

}  // namespace 迅捷搜::同步
