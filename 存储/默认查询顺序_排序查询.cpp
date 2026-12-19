// 存储/默认查询顺序_排序查询.cpp
// 默认序读取入口：惰性兜底构建、命中子集排序与顺序版按序拾取。
#include "默认查询顺序.h"
#include "默认查询顺序内部.h"

#include "../算法/位图.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>

namespace 迅捷搜::存储 {

const std::vector<std::int32_t> &默认查询顺序::取数组() {
    // 正常 Load 已完成反序列化/重建；这里只兜底空库、清库后或段损坏回退的路径。
    if (!m_已构建) {
        std::lock_guard<std::mutex> 锁(m_构建锁);  // 兜底构建串行化（旧源 :4474 双检）
        if (!m_已构建) {
            刷新();
        }
    }
    // 扁平视图惰性启用（2026-12-14）：生产读路径已全部改读分段，所以 m_ID 默认不驻留。
    // 真有人要它时，这里当场按段摊平一次。**调用方须持引擎写锁**：本分支改 m_ID，
    // 与其它 取数组() 读者互斥。生产路径已无调用者（搜索走顺序源、宿主直读/Lua/按序拾取
    // 走按行号取），只剩测试与诊断入口会走到这里。
    if (!m_视图启用) {
        m_视图启用 = true;
        std::size_t 总数 = 0;
        for (const auto &段 : m_段) {
            总数 += 段.size();
        }
        m_ID.clear();
        m_ID.reserve(总数);
        for (const auto &段 : m_段) {
            if (!段.empty()) {
                m_ID.insert(m_ID.end(), 段.begin(), 段.end());
            }
        }
        m_段脏.store(false, std::memory_order_release);
        // 与 同步视图() 同一口径：取数组 也是一次物化，必须刷新时间戳；
        // 否则紧接着的 空闲释放视图(60000) 会把这个刚建好的视图当成“从没物化过”立刻释放。
        m_上次物化毫秒.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count(),
                              std::memory_order_release);
    }
    return m_ID;
}

void 默认查询顺序::排序子集(std::vector<std::int32_t> &ID数组) const {
    if (ID数组.size() < 2 || m_源 == nullptr) {
        return;
    }
    // 与 刷新 同一套排序键，只对命中行取键：SQL 全表扫描后重排 10 万行，
    // 不再为首条 SQL 惰性构建 600 万行默认序（后者约 2.8s）。
    const bool 评分模式 = (m_排序字段 >= 0 ? m_排序字段 : 取默认排序字段()) == 0;
    const bool 升序 = m_排序字段 >= 0 ? m_排序方式 : 取默认排序方式();
    struct 键行 {
        std::uint64_t 键;
        std::int32_t ID;
    };
    std::vector<键行> 行(ID数组.size());
    // 键提取是随机行读（评分/目录位/名字序号分散在 150MB 行区与名字池），串行 13 万行
    // 光 cache miss 就 ~100ms；先并行取键，再排序，避免 SQL 命中集重排拖慢首屏。
    tbb::parallel_for(tbb::blocked_range<std::size_t>(0, ID数组.size()),
                      [&](const tbb::blocked_range<std::size_t> &区间) {
                          for (std::size_t i = 区间.begin(); i != 区间.end(); ++i) {
                              const std::int32_t ID = ID数组[i];
                              if (!m_源->行有效(ID)) {
                                  行[i] = 键行{~std::uint64_t{0}, ID};
                                  continue;
                              }
                              const std::uint64_t 平局 = 平局键(*m_源, ID);
                              const std::uint64_t 平局位 = 升序 ? 平局 : (平局键上限 - 平局);
                              std::uint64_t 键 = 平局位;
                              if (评分模式) {
                                  const std::int32_t 原始评分 = m_源->取评分(ID);
                                  const std::uint16_t 归一 = static_cast<std::uint16_t>(
                                      static_cast<std::int16_t>(原始评分) + 32768);
                                  const std::uint16_t 名次 =
                                      升序 ? 归一 : static_cast<std::uint16_t>(0xFFFF - 归一);
                                  键 = (static_cast<std::uint64_t>(名次) << 48) | 平局位;
                              }
                              行[i] = 键行{键, ID};
                          }
                      });
    const auto 比较 = [](const 键行 &甲, const 键行 &乙) { return 甲.键 < 乙.键; };
    if (行.size() >= 200000) {
        tbb::parallel_sort(行.begin(), 行.end(), 比较);
    } else {
        std::sort(行.begin(), 行.end(), 比较);
    }
    ID数组.clear();
    ID数组.reserve(行.size());
    for (const 键行 &项 : 行) {
        ID数组.push_back(项.ID);
    }
}

void 默认查询顺序::按序拾取(std::vector<std::int32_t> &ID数组) const {
    // 不读 m_ID：扁平视图可能已被空闲释放（空闲释放视图），事实源只有分段。
    // 按行号连续递增遍历时，按行号取 命中 thread_local 当前段，等价于顺序读数组。
    const std::size_t 总条数 = 条目总数();
    if (ID数组.size() < 2 || 总条数 == 0) {
        return;
    }
    // 位宽取槽数，不是入参最大 ID：入参可能混入幽灵 ID（远大于槽数），一条 ID=INT32_MAX
    // 就会申请 256MB 位图 —— 准备压实() 的注释里明确警告过同一个坑，这里此前没防。
    const std::size_t 位宽 = (m_源 != nullptr) ? m_源->槽数() : 0;
    if (位宽 == 0) {
        return;
    }
    // 位图标记命中集（槽数位图仅 槽数/8 字节，数百万槽 < 1MB，缓存驻留），再沿 m_ID
    // (默认序)顺序拾取：全程顺序读、无 排序子集 的每行随机取键与 parallel_sort。
    算法::位图 命中;
    命中.重置(位宽, false);
    for (const std::int32_t ID : ID数组) {
        if (ID >= 0 && static_cast<std::size_t>(ID) < 位宽) {
            命中.置位(static_cast<std::size_t>(ID), true);
        }
    }
    std::vector<std::int32_t> 拾取;
    拾取.reserve(ID数组.size());
    for (std::size_t 行号 = 0; 行号 < 总条数; ++行号) {
        const std::int32_t ID = 按行号取(行号);
        if (ID >= 0 && static_cast<std::size_t>(ID) < 位宽 &&
            命中.取位(static_cast<std::size_t>(ID))) {
            命中.置位(static_cast<std::size_t>(ID), false);
            拾取.push_back(ID);
        }
    }
    // 不在默认序内的新行（同步延迟插入、尚未归并）补到末尾，与 排序子集 兜底键口径一致。
    // 越界幽灵 ID 不可能出现在分段里，同样只能落在这里。
    for (const std::int32_t ID : ID数组) {
        if (ID < 0) {
            continue;
        }
        const std::size_t 下标 = static_cast<std::size_t>(ID);
        if (下标 >= 位宽) {
            拾取.push_back(ID);
            continue;
        }
        if (命中.取位(下标)) {
            命中.置位(下标, false);
            拾取.push_back(ID);
        }
    }
    ID数组.swap(拾取);
}

}  // namespace 迅捷搜::存储
