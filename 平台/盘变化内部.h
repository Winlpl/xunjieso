// 平台/盘变化内部.h
// 平台层内部接缝：各平台只提供“可能有盘变化”的信号源，盘符差异由 平台/盘变化.cpp
// 用 卷提供器::取卷位图 统一对账。业务层不 include 本头（只经 平台.h 的 盘变化监视器）。
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "平台.h"

namespace 迅捷搜::平台 {

// 盘变化信号源：实现只允许“置标志/唤醒”，不得在回调线程里扫描、读卷属性或等锁。
// 启动失败（平台不支持/无权限）时上层退回纯轮询，不视为致命错误。
class 盘变化信号源 {
public:
    virtual ~盘变化信号源() = default;
    virtual bool 启动(std::function<void()> 唤醒, std::string* 错误) = 0;
    virtual void 停止() = 0;
};

std::unique_ptr<盘变化信号源> 创建盘变化信号源();

// 纯函数：按旧/新位图差异产出盘变化事件（不含去抖，顺序为 A→Z）。
// 旧位图为 0 时视为“无基线”，只报新位图上的到达；移除事件的 类型值/根路径 留空。
std::vector<卷变化事件> 计算盘变化(std::uint32_t 旧位图, std::uint32_t 新位图,
                                    const std::vector<卷信息>& 当前卷);

// 测试/内部注入：用给定信号源与卷提供器构造监视器（生产代码只用 创建盘变化监视器()）。
std::unique_ptr<盘变化监视器> 创建盘变化监视器_注入(
    std::unique_ptr<盘变化信号源> 信号源, std::unique_ptr<卷提供器> 卷源);

}  // namespace 迅捷搜::平台
