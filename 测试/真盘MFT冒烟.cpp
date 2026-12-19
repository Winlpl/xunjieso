// 测试/真盘MFT冒烟.cpp
// 手工冒烟：验证平台/Windows/卷MFT_Windows 能否在真盘上打开 $MFT、解出运行表、读出记录。
// 不进 ctest（需要管理员权限与真盘环境），构建后手工运行：xjs_mft_smoke C
#include "../索引/MFT记录.h"
#include "../平台/Windows/卷MFT_Windows.h"

#include <cstdio>
#include <cstring>
#include <string>

int wmain(int argc, wchar_t** argv) {
    const std::wstring 盘符 = argc > 1 ? argv[1] : L"C";
    迅捷搜::平台::Windows::MFT卷 卷;
    if (!卷.打开(盘符)) {
        std::printf("[失败] 打开 %ls 失败：%s\n", 盘符.c_str(), 卷.错误().c_str());
        return 1;
    }
    std::printf("[打开] %ls 簇=%u 记录=%u 总数=%zu\n", 盘符.c_str(), 卷.簇字节(), 卷.记录字节(),
                卷.记录总数());

    std::size_t 有效 = 0;
    std::size_t 目录数 = 0;
    std::size_t 文件名项 = 0;
    std::size_t 打印 = 0;
    const bool 跑完 = 卷.枚举([&](const 迅捷搜::索引::MFT记录& 记录, std::size_t 索引, std::size_t 总数) {
        if (索引 % 100000 == 0) {
            std::printf("[进度] %zu / %zu\n", 索引, 总数);
        }
        if (!记录.有效) {
            return true;
        }
        ++有效;
        if (记录.目录) {
            ++目录数;
        }
        文件名项 += 记录.属性.size();
        if (打印 < 15 && !记录.属性.empty()) {
            ++打印;
            std::printf("  #%lld %s size=%lld name=%s (父=%lld, 扩展=%d)\n",
                        static_cast<long long>(记录.文件编号), 记录.目录 ? "目录" : "文件",
                        static_cast<long long>(记录.文件大小), 记录.属性[0].文件名.c_str(),
                        static_cast<long long>(记录.属性[0].父目录编号), 记录.扩展记录 ? 1 : 0);
        }
        return 有效 < 300000;  // 冒烟上界：30 万条有效记录
    });
    std::printf("[结果] 跑完=%d 有效=%zu 目录=%zu 文件名项=%zu\n", 跑完 ? 1 : 0, 有效, 目录数, 文件名项);
    return 跑完 ? 0 : 2;
}
