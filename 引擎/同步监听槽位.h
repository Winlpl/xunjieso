// 引擎/同步监听槽位.h
// 单引擎的各盘/各根监听容器（2026-12-17 自 引擎对象.h 拆出；2026-12-17 改 pimpl 彻底去平台宏）。
// 具体容器由各平台后端 TU（引擎/Windows、引擎/Unix）的 同步监听槽位实现 定义；
// 业务/接口代码不直接摸这些容器：统一经 平台后端入口 与 分部同步诊断接口 访问。
#pragma once

#include <memory>

namespace 迅捷搜::引擎 {

struct 同步监听槽位实现;

struct 同步监听槽位 {
    同步监听槽位();
    ~同步监听槽位();
    同步监听槽位(const 同步监听槽位&) = delete;
    同步监听槽位& operator=(const 同步监听槽位&) = delete;

    std::unique_ptr<同步监听槽位实现> 实现;
};

}  // namespace 迅捷搜::引擎