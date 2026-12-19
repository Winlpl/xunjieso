// 公共/JSON文本.h
// 对外 JSON 文本的唯一转义实现（各层共用，禁止再各处抄一份）。
//
// 口径：只处理 JSON 字符串**内容**（首尾引号由调用方加）；UTF-8 多字节原样透传，
//       只转义 " \ 与控制字符（\b \f \n \r \t 用短转义，其余 <0x20 用 \u00xx）。
//       JSON 的 \/ 转义是可选的，这里不输出，保持与既有导出文本逐字节一致。
#pragma once

#include <string>
#include <string_view>

namespace 迅捷搜::公共 {

std::string JSON转义(std::string_view 文本);

}  // namespace 迅捷搜::公共
