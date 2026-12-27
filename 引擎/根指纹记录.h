// 引擎/根指纹记录.h
// 根目录遍历指纹（附加数据子表“根目录指纹”：规范根键 -> GUID 文本）的唯一读写入口。
// 与“盘符数组”（USN 断点/监听清单）完全分离：指纹不参与自动恢复同步，仅随遍历更新。
#pragma once

#include <string>
#include <vector>

struct xjs_engine;

namespace 迅捷搜::引擎 {

// 根目录键规范化：与 xjs_db_GetRootFingerprint 入参共用同一口径。
// Windows 卷根 "c:"/"C:/"/"C:\\" 统一为 "C:"（盘符大写、去尾斜杠），目录根去尾斜杠；
// POSIX "/" 保持 "/"，其余绝对路径去尾斜杠。空串/非法输入返回空串。
std::string 根指纹规范键(const std::string& 根路径文本);

// 为本次遍历涉及的根重写新 GUID（内部自管 附加数据锁；调用方须在写库阶段/写锁内调用）。
// 清空原有数据=true 时先清空整张指纹表（全库重建后未再扫的根不保留旧指纹）；
// 清空原有数据=false（增量重扫指定根）只替换这些根的指纹，其它根保持不变。
void 根指纹_遍历重写(xjs_engine* 引擎, const std::vector<std::string>& 规范根键列表,
                     bool 清空原有数据);

// 读取根目录指纹；无记录返回空串。内部自管 附加数据锁，可在任意线程安全调用。
std::string 根指纹_取(xjs_engine* 引擎, const std::string& 规范根键);

}  // namespace 迅捷搜::引擎
