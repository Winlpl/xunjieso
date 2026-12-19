// 查询/多重搜索执行.h
// 旧源：src/文件搜索:2586-2717 `多重搜索函数` + :2563-2584 `取多重搜索查询顺序` +
//       :2719-2733 `多重搜索_触发失败`
// 链式搜索：解析 JSON 阶段列表 → 每阶段独立编译 → 以上一阶段输出为扫描源（双缓冲交换）→
// 仅末阶段允许增量提交 → 中间阶段 0 命中整链早退 → 最终结果 = 末阶段输出。
#pragma once

#include "搜索执行.h"
#include "搜索参数.h"
#include "文件名搜索.h"  // 类型筛选
#include "评分排序器.h"

#include "../SQL/SQL输出.h"
#include "../存储/别名表.h"
#include "../存储/数据库内存.h"
#include "../存储/文件读取限制.h"
#include "../存储/名字池.h"
#include "../存储/默认查询顺序.h"
#include "../索引/父目录子链.h"
#include "../索引/根ID表.h"

#include <functional>
#include <string>
#include <vector>

namespace 迅捷搜::结果 {
class 搜索结果集;
}

namespace 迅捷搜::筛选器 {
class 文件筛选器;
}

namespace 迅捷搜::存储 {
class 自定义字段集;
}

namespace 迅捷搜::查询 {

// 编排环境（引擎层资源的显式注入；锁序由调用方保证：全程引擎读锁）
struct 多重搜索环境 {
    const 存储::数据库内存 *库 = nullptr;
    const 存储::名字池 *名字池 = nullptr;
    const 存储::别名表 *别名表 = nullptr;
    const 存储::文件读取限制 *读取限制 = nullptr;
    const 筛选器::文件筛选器 *筛选器 = nullptr;   // FileType 文本列（用户自定义类型名表）
    const 存储::自定义字段集 *自定义字段 = nullptr; // SQL 自定义字段列目录（读锁内稳定）
    const 索引::根ID表 *根表 = nullptr;
    const 索引::父目录子链索引 *子链 = nullptr;
    平台::线程池 *池 = nullptr;
    平台::任务组 *组 = nullptr;
    结果::搜索结果集 *结果 = nullptr;
    // 数据库默认序对象：首阶段候选直接读它的分段（不物化扁平视图），
    // 末段表序输出也用它 按序拾取 回评分序。2026-12-14 起不再传扁平视图指针。
    存储::默认查询顺序 *默认查询序对象 = nullptr;
    const 搜索设置 *设置 = nullptr;
    const 搜索筛选条件 *筛选条件 = nullptr;  // P2-40：范围条件随每阶段复制，不能丢
    const 类型筛选 *选中类型 = nullptr;      // P2-40：选中类型快照随每阶段传入
    const 搜索任务控制 *任务 = nullptr;
    bool 别名功能开启 = false;  // P2-40：查询发起时的 数据库.m_别名功能开启 快照
    bool 文件评分字段开启 = false;  // 运行时评分排序守卫（字段未建则不加分重排）
    运行时评分排序器 *评分器 = nullptr;  // 旧源 :2710 末阶段动态评分排序
    std::size_t 线程数 = 1;
};

// 旧源 :2586 多重搜索函数。真=完成（含 0 命中）；假=已触发失败事件。
// 完成路径内部触发 [搜索完成] 事件并置完成指纹（旧源 :2714-2715）。
bool 多重搜索函数(const 多重搜索环境 &环境, std::string_view JSON文本, std::int32_t 搜索指纹);

}  // namespace 迅捷搜::查询
