// 测试/断言.h
// 阶段 1～2 用的零依赖断言框架（GoogleTest 待第三方接入后再替换，见决策日志）。
#pragma once

#include <cstdio>
#include <cstring>
#include <string>

namespace 迅捷搜测试 {

inline int 断言总数 = 0;
inline int 失败数 = 0;

inline void 记录(bool 通过, const char* 表达式, const char* 文件, int 行号) {
    ++断言总数;
    if (!通过) {
        ++失败数;
        std::printf("[失败] %s:%d  %s\n", 文件, 行号, 表达式);
    }
}

inline int 汇总(const char* 名称) {
    std::printf("=== %s：%d 项断言，%d 项失败 ===\n", 名称, 断言总数, 失败数);
    return 失败数 == 0 ? 0 : 1;
}

}  // namespace 迅捷搜测试

#define 断言(表达式) ::迅捷搜测试::记录(static_cast<bool>(表达式), #表达式, __FILE__, __LINE__)
#define 断言相等(实际, 期望) \
    ::迅捷搜测试::记录((实际) == (期望), #实际 " == " #期望, __FILE__, __LINE__)
#define 断言字符串相等(实际, 期望) \
    ::迅捷搜测试::记录(std::string(实际) == std::string(期望), #实际 " == " #期望, __FILE__, __LINE__)
