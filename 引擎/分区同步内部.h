// 引擎/分区同步内部.h
// 分区同步公共逻辑与平台监听后端之间的内部契约（不进对外头）。
#pragma once

#include "引擎对象.h"

namespace 迅捷搜::引擎 {

// 监听丢事件后的根子树对账对象（Windows 文件夹根监听按需建；POSIX 启动同步即建）。
void 确保重扫对账对象(xjs_engine* 引擎);

// USN journal 被重建/覆盖后的整库清空与错误码处置（仅 Windows USN 读线程调用）。
void 同步恢复失败处置(xjs_engine* 引擎);

}  // namespace 迅捷搜::引擎