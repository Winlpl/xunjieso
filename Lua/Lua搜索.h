// Lua/Lua搜索.h
// 阶段 7-2：两种 Lua 搜索模式的分派与执行
//   - -3 过滤模式（旧源 Lua搜索参数.初始化 :2178-2374 / 置槽 :2396 / 评估 :2422）：
//     每线程一份 VM，逐文件重绑 f 表后调用过滤函数；脚本编译期失败=整趟失败，运行期单文件错误只计数。
//   - -4 执行模式（旧源 执行驱动 :2458-2529）：单 VM 单线程跑顶层 chunk，返回 ID 数组整体替换结果；
//     返回非表/无返回 = 空结果（不是错误）；ID 校验 0<=v<槽数 且 行有效；位图去重；顺序=脚本给序。
// 脚本形态检测（旧源 :2296-2331）：先试编译 `return function(f) return (<脚本>) end`，
// 失败再按原样编译（高级模式）；判定依据是语法事实，不做文本嗅探。
#pragma once

#include "Lua宿主.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::平台 {
class 线程池;
class 任务组;
}

namespace 迅捷搜::Lua脚本 {

struct Lua搜索环境 {
    宿主环境 宿主;
    平台::线程池 *池 = nullptr;
    平台::任务组 *组 = nullptr;
    std::size_t 线程数 = 1;               // 并行线程数（实际 VM 数按竞技场槽数放大）
    std::int64_t 时间预算毫秒 = 0;         // <=0 = 不限；-3 单文件预算 / -4 整趟预算
    std::int32_t 搜索指纹 = 0;
    // 旧源 Lua搜索:1464：每 16383 个候选调用一次 XJS_RESULT_EVENT_PROCESS。
    std::function<int(std::size_t 当前索引, std::int32_t ID)> 过程通知;
    bool *过程保留停止 = nullptr;
    bool *过程丢弃停止 = nullptr;
    // 旧源 文件搜索:2477 f.total=扫描源成员数（置输入总数在类型筛选之前）；类型筛选
    // 预过滤会缩小扫描源，此处传原扫描源成员数保持 f.total 口径。0 = 用 扫描源.size()。
    std::size_t 输入总数覆盖 = 0;
};

struct Lua搜索结果 {
    bool 成功 = false;
    std::string 错误信息;   // 首条错误（编译/运行）
    std::int32_t 出错行号 = 0;  // 从 "?:12: ..." 解析；0 = 无
    std::int32_t 错误次数 = 0;
    std::int32_t 超时次数 = 0;
};

// 旧源 解析行号 :2622：从 "?:12: ..." 提取行号；无则 0
std::int32_t 解析行号(std::string_view 信息);

// 旧源 脚本长度上限 :2202（64KB）
inline constexpr std::size_t 脚本长度上限 = 65536;

// -3 过滤：扫描源顺序产出命中（与 文件名搜索 同序语义）。成功=真（输出可为空）。
bool Lua过滤搜索(const Lua搜索环境 &环境, std::string_view 脚本,
                 const std::vector<std::int32_t> &扫描源, std::vector<std::int32_t> &输出,
                 Lua搜索结果 &结果);

// -4 执行：输出 = 脚本返回 ID 数组（校验+去重后的副本）。成功=真。
bool Lua执行搜索(const Lua搜索环境 &环境, std::string_view 脚本, std::vector<std::int32_t> &输出,
                Lua搜索结果 &结果);

// 7-6 单文件增量求值（旧源 src/搜索结果:3448-3471 Lua单文件评估）：
//   每个变化文件独立创建并装配 1 个 VM（线程数=1，不按竞技场槽数放大，同步线程逐事件调用），
//   重编译脚本并对该 ID 求一次过滤谓词。真=求值完成（匹配 给出谓词结果）；编译失败/运行错误/超时/ID 无效=假（按未命中处理）。
//   上下文 当前总数=0、当前索引=0，对齐旧源 `置槽(0, ID, ID指针, 0)` 的单文件口径。
bool Lua单文件过滤(const Lua搜索环境 &环境, std::string_view 脚本, std::int32_t ID,
                   bool &匹配, Lua搜索结果 *结果 = nullptr);

}  // namespace 迅捷搜::Lua脚本
