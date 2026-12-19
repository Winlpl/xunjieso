// 引擎/分区同步后端.h
// 分区同步的平台监听后端入口：主文件 引擎对象_分区同步.cpp 只做公共编排，
// Windows/POSIX 各自在 引擎/Windows/分区同步_平台.cpp / 引擎/Unix/分区同步_平台.cpp 实现。
#pragma once

#include "引擎对象.h"

namespace 迅捷搜::引擎 {

// 单盘/单根监听启停（键可能是 "X:" 盘符键，也可能是规范文件夹根）。
bool 添加指定盘监听_平台(xjs_engine* 引擎, const std::string& 键);
void 停止同步盘线程_平台(xjs_engine* 引擎, const std::string& 键);
void 停止全部同步监听_平台(xjs_engine* 引擎);

// 监听状态查询（调用方已持 引擎->同步状态锁；只读容器，不再加锁）。
void 槽位_查询监听状态(xjs_engine* 引擎, const std::string& 键, bool 目录, int 盘类型,
                       同步监听查询结果& 结果);

// 以下诊断入口语义与原 Windows/POSIX 分支一致；POSIX 返回空/假。
bool 同步监听_卷运行中_平台(xjs_engine* 引擎, char 盘符字母);
bool 同步监听_取USN诊断_平台(xjs_engine* 引擎, const std::string& 键, bool& 待补齐, bool 运行,
                             int 断点, int& 退出原因, int& 退出错误码);
bool 同步盘权限不足判定_平台(const std::string& 键, bool 目录, int 盘类型, int 监听, bool 活动,
                             bool 运行, bool 当前管理员, bool 索引管理员);
void 追加同步监听性能文本_平台(xjs_engine* 引擎, std::string& 文本, bool& 全部追平);

}  // namespace 迅捷搜::引擎