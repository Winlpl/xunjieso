// 查询/SQL执行窄化.h
// SQL 执行层的索引窄化入口；只被 SQL 执行实现使用。
#pragma once

#include "SQL执行.h"

#include <cstdint>
#include <vector>

namespace 迅捷搜::SQL {
struct 谓词;
}  // namespace 迅捷搜::SQL

namespace 迅捷搜::存储 {
class 数据库内存;
class 名字池;
}  // namespace 迅捷搜::存储

namespace 迅捷搜::平台 {
class 线程池;
class 任务组;
}  // namespace 迅捷搜::平台

namespace 迅捷搜::查询 {

// 收窄候选：ID / 父目录 ID 等值、Path/ParentPath 等值、Path/ParentPath LIKE 目录前缀子树。
// 返回指针语义：有约束时指向 收窄输出，无约束时直接指向 候选；调用方不得解引用空指针。
// 输出严格保持候选顺序，WHERE 扫描仍全量复验（窄化只做超集过滤）。
const std::vector<std::int32_t>* 尝试窄化(const SQL::谓词 &条件,
                                          const std::vector<std::int32_t> &候选,
                                          const 存储::数据库内存 &库,
                                          const 存储::名字池 &名字池,
                                          const 索引::根ID表 *根表,
                                          const 索引::父目录子链索引 *子链,
                                          平台::线程池 *池, 平台::任务组 *组,
                                          std::vector<std::int32_t> &收窄输出);

// 全库候选（无候选数组的顶层 SQL）版本的索引窄化：约束与 尝试窄化 同源，直接产出按 ID
// 升序的收窄候选（与全库直扫的顺序一致）。无约束可窄 / 解析失败返回 false（退回全库扫）；
// 返回 true 时 收窄输出 可能为空（恒假），调用方按空候选直接得空结果。
bool 尝试窄化全库(const SQL::谓词 &条件, const 存储::数据库内存 &库, const 存储::名字池 &名字池,
                  const 索引::根ID表 *根表, const 索引::父目录子链索引 *子链,
                  std::vector<std::int32_t> &收窄输出,
                  平台::线程池 *池 = nullptr, 平台::任务组 *组 = nullptr);

}  // namespace 迅捷搜::查询
