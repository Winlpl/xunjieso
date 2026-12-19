#include "评分回填.h"

#include "路径拼接.h"

#include <tbb/blocked_range.h>
#include <tbb/global_control.h>
#include <tbb/parallel_for.h>
#include <tbb/task_group.h>

#include <algorithm>
#include <thread>

namespace 迅捷搜::索引 {

void 回填文件评分(存储::数据库内存& 内存, const 存储::名字池& 名字,
                 const 评分::文件评分器& 评分器, std::size_t 起始索引, std::int64_t 当前时间,
                 int 线程数) {
    const std::int32_t 槽数 = static_cast<std::int32_t>(内存.槽数());
    const std::int32_t 起点 = static_cast<std::int32_t>(起始索引);
    if (起点 >= 槽数) {
        return;
    }
    // P2-20 / vpkg_枚举文件.cpp:1159-1175：原版用 global_control(建立索引线程数) 限流，
    // 并把评分放进 task_group，便于上层 reset/取消；这里保留同一并行上限与分组边界。
    if (线程数 <= 0) {
        const unsigned 硬件 = std::thread::hardware_concurrency();
        线程数 = 硬件 > 0 ? static_cast<int>(硬件) : 1;
    }
    tbb::global_control 并行限制(tbb::global_control::max_allowed_parallelism,
                                static_cast<std::size_t>(std::max(1, 线程数)));
    tbb::task_group 组;
    组.run([&] {
        // 每行只读父链/名字池并写自己的评分字段：按 ID 区间并行，写入行互不重叠。
        // 旧源 枚举_评分:556-756 的评分函数本身无共享可变状态。
        tbb::parallel_for(tbb::blocked_range<std::int32_t>(起点, 槽数, 32768),
                          [&](const tbb::blocked_range<std::int32_t>& 范围) {
                              // 路径/名缓冲区按 TBB 工作线程复用（旧源 每线程文件名缓冲区口径）。
                              std::string 路径;
                              std::string 名;
                              路径.reserve(260);
                              for (std::int32_t ID = 范围.begin(); ID < 范围.end(); ++ID) {
                                  if (内存.取有效行地址(ID) == nullptr) {
                                      continue;
                                  }
                                  if (!取完整路径(内存, 名字, ID, 路径) ||
                                      !取文件名(内存, 名字, ID, 名)) {
                                      continue;
                                  }
                                  const bool 目录 = 内存.是否目录(ID);
                                  const std::int64_t 修改时间 = 内存.取修改时间(ID);
                                  const std::int16_t 分 = 评分器.取文件评分(
                                      名, 路径, 目录, 修改时间, 当前时间);
                                  内存.置文件评分(ID, static_cast<std::int64_t>(分));
                              }
                          });
    });
    组.wait();
}

}  // namespace 迅捷搜::索引
