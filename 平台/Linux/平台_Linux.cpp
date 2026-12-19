// 平台/Linux/平台_Linux.cpp
// Linux 专有：机器标识来源与平台名。其余能力由 平台/Unix/平台_POSIX.cpp 提供。
#include <fstream>
#include <string>

#include "../平台.h"

namespace 迅捷搜::平台 {

std::string 取机器标识() {
    std::ifstream 文件("/etc/machine-id");
    std::string 值;
    if (文件 && std::getline(文件, 值) && !值.empty()) {
        return 值;
    }
    // 提示词第五节：失败返回哨兵 "?"（与 Windows 注册表读取失败同口径）
    return "?";
}

std::string_view 平台名() { return "Linux"; }

// ============================================================================
// 16. 进程内存（诊断用）
//   /proc/self/status：VmRSS = 常驻物理内存（工作集）；VmData = 私有数据段（近似"专用字节"）。
//   Linux 没有与 Windows PrivateUsage 完全等价的口径（映射文件的私有脏页分不清），
//   这里用 VmData 当近似值，报告里如实标注；读不到就各项为 0。
// ============================================================================
进程内存 取进程内存占用() noexcept {
    进程内存 结果;
    std::ifstream 文件("/proc/self/status");
    std::string 行;
    auto 取千字节 = [](const std::string& 内容, const char* 键) -> std::size_t {
        const std::string 前缀(键);
        if (内容.rfind(前缀, 0) != 0) {
            return 0;
        }
        std::size_t 数值 = 0;
        for (char 字符 : 内容) {
            if (字符 >= '0' && 字符 <= '9') {
                数值 = 数值 * 10 + static_cast<std::size_t>(字符 - '0');
            } else if (数值 != 0) {
                break;  // 数字段已结束（后面是 " kB"）
            }
        }
        return 数值 * 1024;  // kB → 字节
    };
    while (文件 && std::getline(文件, 行)) {
        if (结果.工作集字节 == 0) {
            结果.工作集字节 = 取千字节(行, "VmRSS:");
        }
        if (结果.专用字节 == 0) {
            结果.专用字节 = 取千字节(行, "VmData:");
        }
        if (结果.工作集字节 != 0 && 结果.专用字节 != 0) {
            break;
        }
    }
    return 结果;
}

}  // namespace 迅捷搜::平台
