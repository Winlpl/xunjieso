// 测试/tools/USN线程冒烟.cpp
// 目的：在真盘上跑「USN 读数线程 → 分派器 → 队列」整链，验证线程循环/批处理/旧名配对不炸。
// 用法：xjs_usn_thread_smoke E   （需管理员：\\.\E: 卷句柄）
#include "../../平台/Windows/USN读数线程_Windows.h"
#include "../../同步/同步队列.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

int main(int argc, char** argv) {
    char 字母 = 'E';
    if (argc > 1 && argv[1] != nullptr && argv[1][0] != '\0') {
        字母 = argv[1][0];
    }

    迅捷搜::同步::同步队列 队列;
    迅捷搜::平台::Windows::USN读数线程 线程(字母, 队列);
    线程.启动();
    // 等待线程真正执行到 打开（最多 300ms），避免「刚启动就检查」的时序误判
    for (int 次数 = 0; 次数 < 150 && 线程.取打开状态() == 0; ++次数) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (线程.取打开状态() != 1) {
        std::printf("[打开] %c: 失败（需管理员权限）\n", 字母);
        线程.停止();
        return 2;
    }
    std::printf("[打开] %c: 成功，监听 3 秒...\n", 字母);
    std::this_thread::sleep_for(std::chrono::seconds(3));
    线程.停止();

    const auto 累 = 线程.取累计();
    std::printf("[批数] %zu\n", 累.批数);
    std::printf("[记录] %zu 已压入=%zu 未压入=%zu 解析失败=%zu 读错误=%zu 日志重建=%zu\n", 累.记录数,
                累.已压入, 累.未压入, 累.解析失败, 累.读错误, 累.日志重建);
    std::printf("[队列] %zu\n", 队列.数量());
    std::printf("[起点] %lld\n", static_cast<long long>(累.起点编号));
    std::printf("[结果] %s\n", 累.记录数 > 0 ? "通过" : "本批无记录");

    // 抽一条队首看字段映射（重命名/创建/修改都可能）
    auto 首 = 队列.弹出(-1);
    if (首.has_value()) {
        std::printf("[首条] 类型=%d 盘=%s 名=%s 旧名=%s 编号=%lld 父=%lld\n",
                    static_cast<int>(首->变化类型), 首->当前盘符.c_str(), 首->文件名.c_str(),
                    首->旧文件名.c_str(), static_cast<long long>(首->文件编号),
                    static_cast<long long>(首->父目录编号));
    }
    return 累.记录数 > 0 ? 0 : 3;
}
