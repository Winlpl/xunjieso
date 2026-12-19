// 同步/同步类型.h
// 旧源：文件同步/同步队列:5-35（文件队列成员字段）、MFT:7（USN信息类）
//
// 拆出独立头：USN 记录解析（USN记录.h）与队列（同步队列.h）都需要这套类型，避免互相包含成环。
#pragma once

#include <cstdint>
#include <string>

namespace 迅捷搜::同步 {

// 旧源 分区监听类型
enum class 分区监听类型 : std::uint8_t {
    API = 0,
    USN = 1,
};

// 旧源 文件变化类型（1-4 与旧源一致；5 = 旧源 NTFS_硬链接）
enum class 文件变化类型 : std::uint8_t {
    未知 = 0,
    新建 = 1,
    删除 = 2,
    修改 = 3,
    重命名 = 4,
    NTFS_硬链接 = 5,
};

inline constexpr std::int32_t 属性_目录 = 0x10;

// 一条待同步事件（旧源 文件队列成员）
struct 同步事件 {
    分区监听类型 监听类型 = 分区监听类型::API;
    文件变化类型 变化类型 = 文件变化类型::未知;
    std::int32_t 文件属性 = 0;

    // API 监听：完整路径（旧源 API_新文件路径1 / API_旧文件路径2）
    std::string 新文件路径;
    std::string 旧文件路径;

    // USN 监听：盘符 "D:"、文件编号/父目录编号、当前名/旧名
    std::string 当前盘符;
    std::int64_t 文件编号 = 0;
    std::int64_t 父目录编号 = 0;
    // USN 重命名：旧名所在父目录编号（跨目录重命名时定位旧行，不能只看新父目录）
    std::int64_t 旧父目录编号 = 0;
    std::string 文件名;
    std::string 旧文件名;

    // 变化时间（100ns，1601 起 = FILETIME 原值；仅 USN 有。亚秒口径供弹出去抖窗口
    // 比较，落库兜底等整秒用法由使用方 /10000000 换算）与压入时刻（秒，单调时钟）
    std::int64_t 变化时间 = 0;
    double 压入时间 = 0.0;

    // 旧源 m_查询文件属性（压入时是否需要在同步线程现查属性）
    bool 查询文件属性 = true;
    // 旧源 m_合并了修改：压入侧把[修改]合并进[重命名]时置真
    bool 合并了修改 = false;
    // 启动瞬间 journal 终点之后的实时事件：单消费者优先弹出；
    // 旧断点回放的事件保持 false，仍按原顺序全部消费，不跳过补录。
    bool 实时 = false;

    bool 是否为目录() const noexcept { return (文件属性 & 属性_目录) != 0; }
};

}  // namespace 迅捷搜::同步
