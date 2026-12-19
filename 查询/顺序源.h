// 查询/顺序源.h
// 搜索链的「候选扫描源」抽象：只要求 size() + operator[](序)，两者都是内联直取，
// 所以模板化后与直接读 std::vector 同速（不是 std::function 那种间接调用）。
//
// 为什么需要它（2026-12-14 内存治理）：
//   默认查询顺序的扁平视图 m_ID 有 19.5 MB（512 万行 × 4 B），它只是分段的副本。
//   搜索链原本要求「候选必须是一段连续 int32 数组」，所以每次搜索都逼着物化这份视图。
//   这里让扫描源可以直接指向分段（按行号取），视图就不再是搜索的必需品。
//
// 语义约定：
//   · 顺序源只读，调用方保证底层对象在本次扫描期间存活且不被改写（搜索全程持引擎读锁）；
//   · 数组顺序源 存裸指针，不要把临时容器交给它。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../存储/默认查询顺序.h"

namespace 迅捷搜::查询 {

// 已有连续数组（结果对象自有候选 / 阶段输出 / 收窄后的 SQL 源）
struct 数组顺序源 {
    const std::int32_t *数据 = nullptr;
    std::size_t 数量 = 0;

    std::size_t size() const noexcept { return 数量; }
    std::int32_t operator[](std::size_t 序) const noexcept { return 数据[序]; }

    template <class 访问>
    void 逐段访问(访问 &&回调) const {
        回调(数据, 数量);
    }

    static 数组顺序源 取(const std::vector<std::int32_t> &数组) noexcept {
        return {数组.data(), 数组.size()};
    }
};

// 直接读默认查询序的分段（不物化扁平视图）
struct 默认序顺序源 {
    const 存储::默认查询顺序 *对象 = nullptr;

    std::size_t size() const noexcept { return 对象 != nullptr ? 对象->条目总数() : 0; }
    std::int32_t operator[](std::size_t 序) const noexcept {
        return 对象 != nullptr ? 对象->按行号取(序) : -1;
    }

    template <class 访问>
    void 逐段访问(访问 &&回调) const {
        if (对象 != nullptr) {
            对象->逐段访问(回调);
        }
    }
};

// 多重搜索链的「阶段候选源」：同一个位置可能是结果对象自有的数组 / 上一阶段的输出 /
// 范围预过滤后的新数组，也可能是数据库默认序（首阶段、基准为默认序）。
// 前三者走 数组 分支，最后一种走 默认序 分支——分支在顺序遍历中恒定，预测器命中，
// 实测开销可忽略（见 同步空闲实测与修复单 第十七节）。
struct 阶段顺序源 {
    const std::vector<std::int32_t> *数组 = nullptr;
    const 存储::默认查询顺序 *默认序 = nullptr;

    std::size_t size() const noexcept {
        if (数组 != nullptr) {
            return 数组->size();
        }
        return 默认序 != nullptr ? 默认序->条目总数() : 0;
    }
    std::int32_t operator[](std::size_t 序) const noexcept {
        if (数组 != nullptr) {
            return (*数组)[序];
        }
        return 默认序 != nullptr ? 默认序->按行号取(序) : -1;
    }

    template <class 访问>
    void 逐段访问(访问 &&回调) const {
        if (数组 != nullptr) {
            回调(数组->data(), 数组->size());
            return;
        }
        if (默认序 != nullptr) {
            默认序->逐段访问(回调);
        }
    }
};

// 统一"按段顺序遍历"入口：三种顺序源都有 逐段访问；std::vector 没有，退回一次回调
//（它的 data()/size() 本身就是连续块）。搜索热路径只调这一处，避免逐项 operator[]。
template <class 源, class 访问>
void 顺序源逐段(const 源 &数据源, 访问 &&回调) {
    if constexpr (requires { 数据源.逐段访问(回调); }) {
        数据源.逐段访问(回调);
    } else {
        回调(数据源.data(), 数据源.size());
    }
}

}  // namespace 迅捷搜::查询