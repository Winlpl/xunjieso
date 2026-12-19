// 入口/入口_main.cpp
// 旧文件: src/main
// 阶段0：只落版本文本与进程级钩子；TBB 全局池启停、硬件码缓存由阶段3/8补。
#include "入口_main.h"

namespace 迅捷搜::入口 {
namespace {

// 提示词 2：旧工程版本 2026.8.27.1。版本资源(.rc)在阶段8随模块信息一起补，
// 此处常量与 .rc 保持同源，避免 xjs_GetVersion 出现两个口径。
const char* const 版本文本 = "2026.8.27.1";

}  // namespace

const char* 取版本文本() { return 版本文本; }

void 进程启动() {}

void 进程退出() {}

}  // namespace 迅捷搜::入口
