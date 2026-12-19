// 测试/导出冒烟_Linux.cpp
// POSIX 版 216 导出核对：dlopen 共享库 + dlsym 逐一命中，等价 Windows 导出冒烟。
#include <dlfcn.h>

#include <cstdio>

#include "导出名单.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("用法: xjs_export_smoke <libxunjieso.so>\n");
        return 2;
    }
    void* 模块 = ::dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (模块 == nullptr) {
        std::printf("[失败] dlopen: %s\n", ::dlerror());
        return 2;
    }
    int 失败 = 0;
    for (const char* 名称 : 迅捷搜测试::导出名单) {
        if (::dlsym(模块, 名称) == nullptr) {
            std::printf("[失败] 缺少导出 %s\n", 名称);
            ++失败;
        }
    }
    ::dlclose(模块);
    std::printf("=== 导出冒烟：%d 名，%d 名缺失 ===\n", 迅捷搜测试::导出名单数量, 失败);
    return 失败 == 0 ? 0 : 1;
}
