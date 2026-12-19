// 接口/接口公共.h
// xjs_* 导出层的公共出口工具：所有 ABI 文本返回值只从这里出去，保证生命周期口径一致。
//
// 口径（xunjieso.h 契约）：文本写入**本线程**的拷贝槽，有效到本线程下一次导出调用为止；
// 缓冲不可用或文本为空时返回 空文本 —— ABI 要求字符串返回值永不为 NULL。
//
// 纪律：新增导出禁止再自带一份 `置文本`（曾复制 5 份，签名/兜底值各写各的）。
#pragma once

#include <string_view>

namespace 迅捷搜::接口 {

const char* 置文本(std::string_view 文本);

}  // namespace 迅捷搜::接口
