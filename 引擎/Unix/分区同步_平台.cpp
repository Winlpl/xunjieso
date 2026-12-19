// 引擎/Unix/分区同步_平台.cpp
// POSIX（Linux/macOS）监听后端：目录级变更监听器（2026-12-17 自 引擎对象_分区同步.cpp 拆出）。
#include "../分区同步后端.h"
#include "../分区同步内部.h"
#include "../同步监听槽位.h"

#include "../../xunjieso.h"
#include "../../平台/平台.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace 迅捷搜::引擎 {

struct 同步监听槽位实现 {
    // POSIX 目录级监听（inotify）；键是 同步监控盘 里的根路径（"/" 或绝对目录）。
    std::map<std::string, std::unique_ptr<迅捷搜::平台::变更监听器>> 同步监听数组;
};

同步监听槽位::同步监听槽位() : 实现(std::make_unique<同步监听槽位实现>()) {}
同步监听槽位::~同步监听槽位() = default;

bool 添加指定盘监听_平台(xjs_engine* 引擎, const std::string& 盘符) {
    std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
    if (引擎->同步监听.实现->同步监听数组.find(盘符) != 引擎->同步监听.实现->同步监听数组.end()) return true;
    if (迅捷搜::平台::路径是挂载点(盘符)) {
        引擎->同步卷根.insert(盘符);  // 卷根：卸载时的“根缺失重扫”不得清子树
    }
    auto 监听 = 迅捷搜::平台::创建变更监听器();
    if (!监听) return false;
    auto* 队列 = &引擎->同步事件队列;
    auto 回调 = [队列](const 迅捷搜::平台::变更事件& 变更) {
        if (变更.类型 == 迅捷搜::平台::变更类型::需要重扫) {
            // D-411：监听实现自报丢事件（inotify 溢出 / FSEvents 丢标志）。
            // 这不是行级变化：排队一个“根子树重新对账”，由独立后台线程执行。
            // 队列按根去重；这里绝不能再压一条“修改”冒充（只改一行补不回丢失区间）。
            (void)队列->压入重扫请求(变更.名称);
            return true;
        }
        迅捷搜::同步::同步事件 事件;
        事件.监听类型 = 迅捷搜::同步::分区监听类型::API;
        switch (变更.类型) {
            case 迅捷搜::平台::变更类型::新建:
                事件.变化类型 = 迅捷搜::同步::文件变化类型::新建;
                break;
            case 迅捷搜::平台::变更类型::删除:
                事件.变化类型 = 迅捷搜::同步::文件变化类型::删除;
                break;
            case 迅捷搜::平台::变更类型::修改:
                事件.变化类型 = 迅捷搜::同步::文件变化类型::修改;
                break;
            case 迅捷搜::平台::变更类型::重命名:
                事件.变化类型 = 迅捷搜::同步::文件变化类型::重命名;
                break;
            case 迅捷搜::平台::变更类型::硬链接:
                事件.变化类型 = 迅捷搜::同步::文件变化类型::NTFS_硬链接;
                break;
            default:
                事件.变化类型 = 迅捷搜::同步::文件变化类型::未知;
                break;
        }
        事件.文件属性 = static_cast<std::int32_t>(变更.属性);
        事件.文件编号 = static_cast<std::int64_t>(变更.文件编号);
        事件.新文件路径 = 变更.名称;
        事件.旧文件路径 = 变更.旧名称;
        队列->压入(std::move(事件));
        return true;
    };
    std::string 错误;
    if (!监听->启动路径(盘符, {}, 回调, &错误)) return false;
    引擎->同步监听.实现->同步监听数组.emplace(盘符, std::move(监听));
    return true;
}

void 停止同步盘线程_平台(xjs_engine* 引擎, const std::string& 盘符) {
    std::unique_ptr<迅捷搜::平台::变更监听器> 待停;
    {
        std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
        const auto 迭代 = 引擎->同步监听.实现->同步监听数组.find(盘符);
        if (迭代 != 引擎->同步监听.实现->同步监听数组.end()) {
            待停 = std::move(迭代->second);
            引擎->同步监听.实现->同步监听数组.erase(迭代);
        }
    }
    if (待停) {
        待停->停止();
    }
}

void 停止全部同步监听_平台(xjs_engine* 引擎) {
    std::vector<std::unique_ptr<迅捷搜::平台::变更监听器>> 待停;
    {
        std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
        for (auto& 项 : 引擎->同步监听.实现->同步监听数组) {
            待停.push_back(std::move(项.second));
        }
        引擎->同步监听.实现->同步监听数组.clear();
    }
    for (auto& 监听 : 待停) {
        if (监听) 监听->停止();
    }
}

void 槽位_查询监听状态(xjs_engine* 引擎, const std::string& 键, bool 目录, int 盘类型,
                       同步监听查询结果& 结果) {
    (void)目录;
    (void)盘类型;
    结果.监听 = 2;
    auto 项 = 引擎->同步监听.实现->同步监听数组.find(键);
    if (项 != 引擎->同步监听.实现->同步监听数组.end() && 项->second) {
        结果.运行 = 项->second->正在运行();
    }
}

bool 同步监听_卷运行中_平台(xjs_engine* 引擎, char 盘符字母) {
    (void)引擎;
    (void)盘符字母;
    return false;  // POSIX 无 USN 读数组
}

bool 同步监听_取USN诊断_平台(xjs_engine* 引擎, const std::string& 键, bool& 待补齐, bool 运行,
                             int 断点, int& 退出原因, int& 退出错误码) {
    (void)引擎; (void)键; (void)待补齐; (void)运行; (void)断点; (void)退出原因; (void)退出错误码;
    return false;
}

bool 同步盘权限不足判定_平台(const std::string& 键, bool 目录, int 盘类型, int 监听, bool 活动,
                             bool 运行, bool 当前管理员, bool 索引管理员) {
    (void)键; (void)目录; (void)盘类型; (void)监听; (void)活动; (void)运行;
    (void)当前管理员; (void)索引管理员;
    return false;
}

void 追加同步监听性能文本_平台(xjs_engine* 引擎, std::string& 文本, bool& 全部追平) {
    (void)引擎; (void)文本; (void)全部追平;
}

}  // namespace 迅捷搜::引擎