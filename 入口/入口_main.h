// 入口/入口_main.h
// 旧文件: src/main（DLL 入口、全局类、TBB 池启停、硬件码）
#pragma once

namespace 迅捷搜::入口 {

// 模块版本文本，格式如 "2026.8.27.1"（与旧工程 文件搜索工具.vprj 的版本一致）
const char* 取版本文本();

// 进程级初始化/收尾（平台无关部分）；DllMain 在 平台/Windows/入口_Windows.cpp
void 进程启动();
void 进程退出();

}  // namespace 迅捷搜::入口
