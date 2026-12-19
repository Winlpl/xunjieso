// 查询/搜索函数.h
// 旧源：src/文件搜索:2418-2561 `搜索函数`（单阶段编排器：事件 → 分派 → 排序 → 内容过滤 → 收口）
//
// 这是宿主每一次搜索的唯一入口：多重搜索 / Lua 执行在编译参数之前就分流出去，
// 其余五种形态（文件名 / 完整路径 / Lua 过滤 / SQL / 默认查询）都走同一套「取扫描源 → 扫描 → 动态排序 → 内容过滤」。
#pragma once

#include "文件名搜索.h"
#include "评分排序器.h"
#include "搜索参数.h"
#include "SQL执行.h"

#include "../SQL/SQL输出.h"
#include "../存储/别名表.h"
#include "../存储/默认查询顺序.h"
#include "../存储/文件读取限制.h"
#include "../索引/父目录子链.h"
#include "../索引/根ID表.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace 迅捷搜::存储 {
class 自定义字段集;
}

namespace 迅捷搜::结果 {
class 搜索结果集;
}

namespace 迅捷搜::查询 {

// 单阶段编排环境（引擎层资源显式注入；锁序由调用方保证：全程引擎读锁）
struct 搜索环境 {
    const 存储::数据库内存 *库 = nullptr;
    const 存储::名字池 *名字池 = nullptr;
    const 存储::别名表 *别名表 = nullptr;
    const 存储::文件读取限制 *读取限制 = nullptr;      // 内容谓词趟要读正文
    const 筛选器::文件筛选器 *筛选器 = nullptr;        // FileType 文本列（用户自定义类型名表）
    const 存储::自定义字段集 *自定义字段 = nullptr;   // SQL 动态列目录（查询读锁内稳定）
    存储::默认查询顺序 *默认查询序 = nullptr;    // 匹配默认查询时零拷贝直读
    const 索引::根ID表 *根表 = nullptr;                 // 评分排序：路径 → ID 入口
    const 索引::父目录子链索引 *子链 = nullptr;         // 评分排序：子树 BFS
    平台::线程池 *池 = nullptr;
    平台::任务组 *组 = nullptr;
    结果::搜索结果集 *结果 = nullptr;
    const 搜索设置 *设置 = nullptr;
    const 搜索筛选条件 *筛选条件 = nullptr;  // 结果对象.用户输入.拷贝搜索条件 的产物
    const 搜索任务控制 *任务 = nullptr;
    运行时评分排序器 *评分器 = nullptr;               // 可空：无加分规则即空操作
    std::size_t 线程数 = 1;
    bool 文件评分字段开启 = true;                      // 旧源 字段偏移_文件评分 == -1 的等价开关
    bool 别名功能开启 = false;                          // P2-40：查询发起时的 数据库.m_别名功能开启 快照
    const bool *别名功能开启指针 = nullptr;             // Q-022：单文件评估每事件刷新别名开关（引擎字段）
};

// 旧源 :2418 搜索函数。真 = 走到收口（含被拦截 / 0 命中）；假 = 已触发失败事件。
// 多重搜索 / Lua 执行分支内部自行触发完成或失败事件后直接返回。
bool 搜索函数(const 搜索环境 &环境, std::string_view 搜索内容, std::int32_t 搜索指纹);

}  // namespace 迅捷搜::查询
