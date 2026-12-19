// 结果/图标队列.h
// 8-B 图标异步队列子结构：从 结果/结果对象.h 拆出的独立域。
// xjs_result 的图标域字段整体收进 结果::图标任务集（一域一结构），
// 字段名与原平铺成员一一对应；队列/锁/线程生命周期语义不变：
// 每结果对象一条消费线程，Destroy 先停线程、投递删除线程回收。
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// 图标线程已取到的真实 PNG。宿主每次重绘都会重新 GetFileIco；没有这份缓存就只能
// 再次入队并返回临时默认图标（目录行会一直显示文件夹，大图标也会一直糊）。
struct 图标结果键 {
    std::int32_t 搜索指纹 = 0;
    std::int32_t 文件ID = 0;
    std::int32_t 取图大小 = 0;
    bool operator<(const 图标结果键& 右) const {
        if (搜索指纹 != 右.搜索指纹) return 搜索指纹 < 右.搜索指纹;
        if (文件ID != 右.文件ID) return 文件ID < 右.文件ID;
        return 取图大小 < 右.取图大小;
    }
};

// 旧源 文件图标:357-470 图标队列对象：指纹 + 文件ID + 表项索引 + 图标大小 + 回调信息。
struct xjs_icon_task {
    std::int32_t 搜索指纹 = 0;
    std::int32_t 文件ID = 0;
    std::int32_t 表项索引 = 0;
    std::int32_t 图标大小 = 32;      // 宿主请求档，ICON_ASK/DRAW_ICON 回调原样回传
    std::int32_t 取图大小 = 32;      // 真正向平台图标提供器请求的像素；可大于宿主请求档
    std::string 回调信息;
};

namespace 迅捷搜::结果 {

struct 图标任务集 {
    // 8-B 图标异步队列：每结果对象一个消费线程；Destroy 先停线程再释放。
    std::mutex 队列锁;
    std::vector<xjs_icon_task> 队列;
    std::thread 线程;
    std::atomic<bool> 线程停止{false};
    // 已完成图标：按 (搜索指纹, 文件ID, 实际取图像素) 缓存，供宿主下一帧直接同步命中。
    std::mutex 结果锁;
    std::map<图标结果键, std::vector<unsigned char>> 结果缓存;
    // 真实图标已写入缓存、但宿主还没通过下一次 GetFileIco 取走。
    // 宿主 XjsGetRowIcon 的判定顺序是 GetFileIco → IsIconPending → 缓存位图：
    // 图标线程若在两步之间完成，队列已空、缓存已满，IsIconPending 会误报“不排队”，
    // 宿主就把临时默认图标永久缓存下来。这个集合让“就绪未取走”也算排队期，
    // GetFileIco 命中缓存时再消费掉标记。
    std::set<std::pair<std::int32_t, std::int32_t>> 已就绪未消费;
};

}  // namespace 迅捷搜::结果