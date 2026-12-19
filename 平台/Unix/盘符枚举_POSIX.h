// 平台/Unix/盘符枚举_POSIX.h
// D-152：POSIX 目录树 → 索引/盘符枚举器 的装配入口。
// 与 Windows 的 枚举分区_NTFS/U盘 对位：把「目录项流 → 归一化 → 入库 → 父回填 → 评分回填」
// 整条链复用到 POSIX，替代 ScanPath 里直接 std::filesystem 逐项写库的旁路。
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "../../存储/数据库内存.h"
#include "../../存储/名字池.h"
#include "../../索引/索引集合.h"
#include "../../索引/盘符枚举器.h"

namespace 迅捷搜::平台::Unix {

// 根路径为任意绝对目录（通常为 POSIX 卷根 "/" 或用户选择的目录）。
// 返回 true = 枚举并入库成功；false = 根不可打开/入库回滚/用户停止（结果里带原因）。
bool 枚举目录_POSIX(迅捷搜::存储::数据库内存& 内存, 迅捷搜::存储::名字池& 名字,
                   迅捷搜::索引::索引集合& 索引, std::string_view 根路径,
                   const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                   迅捷搜::索引::盘符枚举结果& 结果, std::string& 错误);

}  // namespace 迅捷搜::平台::Unix
