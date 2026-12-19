// 匹配/正则引擎.cpp
// 旧源：蜗牛模块 PCRE2:1676-1692 PCRE2_取匹配失败原因
// 错误表由 测试/tools/提取正则错误表.py 逐项提取（D-027 同款纪律），禁手改。
#include "正则引擎.h"

#include "正则错误表.h"

namespace 迅捷搜::匹配 {

const char* 取匹配失败原因(int 错误码) noexcept {
    if (错误码 >= 100) {  // 编译错误
        const std::size_t 序号 = static_cast<std::size_t>(错误码 - 100);
        if (序号 < 正则编译错误数) return 正则编译错误表[序号];
        return "";
    }
    if (错误码 < 0) {  // 匹配或 UTF 错误
        const std::size_t 序号 = static_cast<std::size_t>(-错误码);
        if (序号 < 正则匹配错误数) return 正则匹配错误表[序号];
        return "";
    }
    return "";  // 无效错误
}

}  // namespace 迅捷搜::匹配
