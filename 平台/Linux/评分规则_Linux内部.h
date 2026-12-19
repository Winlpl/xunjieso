// 平台/Linux/评分规则_Linux内部.h
// Linux 评分规则拆分后的共享上下文与表构建入口。
#pragma once

#include <string>
#include <unordered_set>

#include "../../评分/评分规则.h"

namespace 迅捷搜::评分 {

// XDG user-dirs.dirs 解析结果；可指向 home 外（例如 /data/Downloads）。
struct XDG用户目录 {
    std::string 桌面;
    std::string 文档;
    std::string 图片;
    std::string 音乐;
    std::string 视频;
    std::string 下载;
    std::string 公共;
    std::string 模板;
};

// 一次构建内复用的路径上下文；成员均为调用方生命周期内的只读引用。
struct Linux评分上下文 {
    const 评分目录& 目录;
    const XDG用户目录& xdg;
    const std::string& 家;
    const std::string& 数据;
    const std::string& 缓存;
    const std::string& 配置;
    const std::string& 状态;
};

// 本平台内置「已关联后缀」唯一一份，构建规则表与枚举共用。
const std::unordered_set<std::string>& 本平台已关联后缀();

// 扩展名表、后缀加分表、默认已关联后缀。
void 填Linux扩展名表(评分规则表& 表);

// 前缀规则与段规则（表序 = 优先级）。
void 填Linux前缀规则(评分规则表& 表, const Linux评分上下文& 上下文);

// 通配路径规则（含外接 Windows 卷与 /home/* 其它用户）。
void 填Linux路径规则(评分规则表& 表, const Linux评分上下文& 上下文);

}  // namespace 迅捷搜::评分
