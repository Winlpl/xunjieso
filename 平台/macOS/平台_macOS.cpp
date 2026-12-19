// 平台/macOS/平台_macOS.cpp
// macOS 专有：机器标识来源与平台名。其余能力由 平台/Unix/平台_POSIX.cpp 提供。
// 机器标识 = 硬件 UUID（gethostuuid，和 Windows MachineGuid 同语义：稳定、随机器走），
// 不用随机数/主机名，避免重装或改 hostname 后机器标识漂移。
#include <cstddef>
#include <cstdio>
#include <string>

#include <mach/mach.h>
#include <unistd.h>
#include <uuid/uuid.h>

#include "../平台.h"

namespace 迅捷搜::平台 {

std::string 取机器标识() {
    uuid_t 标识{};
    struct timespec 等待{};
    if (::gethostuuid(标识, &等待) != 0) {
        return "?";  // 取不到硬件 UUID 时保持哨兵，不伪造一个会变的 ID
    }
    char 文本[37] = {};
    const auto 字节 = [&标识](std::size_t 序号) {
        return static_cast<unsigned>(标识[序号]);
    };
    std::snprintf(文本, sizeof(文本),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  字节(0), 字节(1), 字节(2), 字节(3), 字节(4), 字节(5), 字节(6), 字节(7),
                  字节(8), 字节(9), 字节(10), 字节(11), 字节(12), 字节(13), 字节(14), 字节(15));
    return 文本;
}

std::string_view 平台名() { return "macOS"; }

// ============================================================================
// 16. 进程内存（诊断用）
//   TASK_VM_INFO：phys_footprint 是活动监视器"内存"列的口径（最接近 Windows PrivateUsage），
//   resident_size 是驻留工作集。取不到就各项为 0（报告按"未提供"处理）。
// ============================================================================
进程内存 取进程内存占用() noexcept {
    task_vm_info 信息{};
    mach_msg_type_number_t 计数 = TASK_VM_INFO_COUNT;
    if (::task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&信息), &计数) !=
        KERN_SUCCESS) {
        return {};
    }
    进程内存 结果;
    结果.专用字节 = static_cast<std::size_t>(信息.phys_footprint);
    结果.工作集字节 = static_cast<std::size_t>(信息.resident_size);
    return 结果;
}

}  // namespace 迅捷搜::平台
