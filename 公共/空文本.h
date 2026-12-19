// 公共/空文本.h
// ABI 契约要求：任何返回 const char* 的导出在失败时也必须返回可读空串，绝不返回 nullptr。
// 阶段0占位实现与后续所有失败路径统一引用本常量，避免各处重复字面量。
#pragma once

namespace 迅捷搜::公共 {

inline const char* const 空文本 = "";

}  // namespace 迅捷搜::公共
