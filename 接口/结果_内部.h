// 接口/结果_内部.h
// result 导出面跨 TU 共用的小件：句柄有效性判定 + 遍历/加载门禁。
// 主 TU / 图标 / 设置 / SQL 四个 TU 都要用；放这里，避免子 TU 反过来依赖主 TU 的符号。
#pragma once

struct xjs_engine;
struct xjs_result;

namespace 迅捷搜::接口 {

bool 结果可用(const xjs_result* 结果句柄);

// 遍历/加载中门禁：正在遍历且本线程不持写锁 → 置 60（加载中 35）并返回 true。
bool 结果拦截遍历中(xjs_engine* 引擎);

}  // namespace 迅捷搜::接口
