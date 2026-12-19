// 存储/文件内容读取.h
// 旧源：数据库:7066-7137 `数据库_取文件内容视图`
//   「文件读取的黑白名单与大小限制（m_文件读取限制）在本方法收口，被拦时返回空视图」
// 判定顺序（逐条照搬）：是目录 → 空；库里记录的大小先挡一道（省一次不划算的路径拼接）→
//   名单判定 → 打开文件取盘上真实大小 → 再按真实大小判一次 → 整份读入。
#pragma once

#include "数据库内存.h"
#include "名字池.h"
#include "文件读取限制.h"

#include <cstdint>
#include <functional>
#include <string>

namespace 迅捷搜::存储 {

// 真=内容已读入（原样字节，UTF-8 不做任何转码）；假=目录/超限/黑白名单拒绝/打不开/读失败/取消。
// 失败时 内容 为空。热路径只在名称命中之后调用（每命中文件一次）。
bool 取文件内容(const 数据库内存& 库, const 名字池& 名字, const 文件读取限制& 限制,
              std::int32_t ID, std::string& 内容,
              const std::function<bool()>& 取消 = {});

}  // namespace 迅捷搜::存储
