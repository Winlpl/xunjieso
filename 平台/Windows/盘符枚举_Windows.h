// 平台/Windows/盘符枚举_Windows.h
// 旧源：枚举文件:121-258（盘符枚举器.枚举分区）+ :181（MFT分区遍历类.开始遍历）
//
// 真盘入口：MFT卷($MFT 直读) → 索引/盘符枚举器(归一化+入库+父回填+评分回填)。
// 仅 Windows 编译；Linux/macOS 的对应入口在阶段 8 之前不提供（旧实现同样只有 Windows 路径）。
#pragma once

#include "../../索引/盘符枚举器.h"
#include "../../索引/U盘枚举器.h"
#include "../../存储/数据库内存.h"
#include "../../存储/名字池.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace 迅捷搜::平台::Windows {

// 枚举一个 NTFS 分区并入库。成功返回 true 并填 结果；
// 失败（打不开卷 / 读盘失败 / 用户停止）返回 false，错误() 留原因，且所有已写行已回滚。
// 流缓冲字节 / 在飞读取数：MFT 遍历参数覆盖，0 = 生产默认（流缓冲 16MB 选项值 / 在飞 4 路）。
bool 枚举分区_NTFS(迅捷搜::存储::数据库内存& 内存, 迅捷搜::存储::名字池& 名字,
                  迅捷搜::索引::索引集合& 索引, std::string_view 盘符字母,
                  const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                  迅捷搜::索引::盘符枚举结果& 结果, std::string& 错误,
                  const 迅捷搜::索引::盘符枚举器::枚举进度& 进度 = {},
                  std::uint32_t 流缓冲字节 = 0, int 在飞读取数 = 0);

// U 盘/软盘/读卡器（DRIVE_REMOVABLE）：自顶向下 FindFirstFile 遍历入库，文件编号用数据库路径托管号（含根行，D-460/D-461）。
// 旧源 U盘枚举（要求调用方已持有数据库写锁）。
bool 枚举分区_U盘(迅捷搜::存储::数据库内存& 内存, 迅捷搜::存储::名字池& 名字,
                 迅捷搜::索引::索引集合& 索引, char 盘符字母,
                 const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                 迅捷搜::索引::U盘枚举结果& 结果, std::string& 错误,
                 std::function<void(std::size_t)> 进度 = {});

}  // namespace 迅捷搜::平台::Windows
