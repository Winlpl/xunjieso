// 查询/SQL后处理.cpp
// SQL 结果后处理：HAVING → 排序 → 去重 → 分页 → 填输出列，聚合/非聚合两条路径
// 共用同一套排序键预取与进度上报；入口 SQL统一后处理 由 SQL执行.cpp 调用。
#include "SQL后处理.h"

#include "SQL执行公共.h"
#include "SQL聚合执行.h"
#include "../SQL/常量数值.h"
#include "../SQL/数据库行取值.h"
#include "../SQL/谓词.h"
#include "../索引/文件路径索引.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"
#include "../结果/搜索结果集.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../筛选器/文件筛选器.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <limits>
#include <queue>
#include <unordered_map>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {

namespace {

void SQL后处理排序(并行搜索参数 &参数, const SQL执行环境 &环境,
                    std::vector<std::int32_t> &返回ID数组) {
    const SQL::SQL查询计划 &计划 = 参数.m_SQL计划;
    if (!计划.排序.empty()) {
        std::vector<SQL排序键缓存> 键缓存;
        // D-236：流式 top-K——LIMIT/OFFSET 明确且 K 不大时，逐段并行现算键 + 本地容量 K
        // 的最大堆，键只在"进堆"那一刻物化。全量键缓存（Path/函数列每行一个 string，
        // 4.7M 行 ≈ 450~530MB 瞬态）→ O(段数×K)；键计算仍并行，比较 O(N log K)。
        // 与旧全量路径等价：同键 tie-break 按候选序（等价稳定排序）。
        const std::size_t 需要K =
            (计划.限制数量 >= 0 && !参数.m_SQL聚合.是否DISTINCT)
                ? static_cast<std::size_t>(std::max<std::int64_t>(计划.偏移数量, 0)) +
                      static_cast<std::size_t>(计划.限制数量)
                : 0;
        struct 行排序键 {
            std::vector<std::uint8_t> 类别;
            std::vector<std::int64_t> 整数;
            std::vector<double> 浮点;
            std::vector<std::string_view> 视图;
            std::vector<std::string> 拷贝;
        };
        if (需要K > 0 && 需要K < 返回ID数组.size() &&
            需要K <= 返回ID数组.size() / 2 && 返回ID数组.size() >= 65536 &&
            环境.池 != nullptr && 环境.组 != nullptr) {
            const std::vector<SQL::排序项> &排序 = 计划.排序;
            const auto 键序符号 = [&排序](const 行排序键 &甲, const 行排序键 &乙) {
                // 各类别的值存在各自数组里（按出现顺序），必须用独立游标取——
                // 多键排序混合类别时直接按 k 索引会越界读到别的键值。
                std::size_t 甲整 = 0, 甲浮 = 0, 甲视 = 0, 甲拷 = 0;
                std::size_t 乙整 = 0, 乙浮 = 0, 乙视 = 0, 乙拷 = 0;
                for (std::size_t k = 0; k < 甲.类别.size(); ++k) {
                    if (k >= 乙.类别.size() || k >= 排序.size()) break;
                    const bool 升序 = 排序[k].升序;
                    const std::uint8_t 甲类 = 甲.类别[k];
                    const std::uint8_t 乙类 = 乙.类别[k];
                    int 比较值 = 0;
                    if (甲类 == 3 && 乙类 == 3) {
                        const double 值甲 = 甲.浮点[甲浮++];
                        const double 值乙 = 乙.浮点[乙浮++];
                        比较值 = (值甲 != 值乙) ? (值甲 < 值乙 ? -1 : 1) : 0;
                    } else if (甲类 == 0 && 乙类 == 0) {
                        const std::int64_t 值甲 = 甲.整数[甲整++];
                        const std::int64_t 值乙 = 乙.整数[乙整++];
                        比较值 = (值甲 != 值乙) ? (值甲 < 值乙 ? -1 : 1) : 0;
                    } else if (甲类 == 1 && 乙类 == 1) {
                        const std::string_view 值甲 = 甲.视图[甲视++];
                        const std::string_view 值乙 = 乙.视图[乙视++];
                        比较值 = (值甲 != 值乙) ? (值甲 < 值乙 ? -1 : 1) : 0;
                    } else if (甲类 == 2 && 乙类 == 2) {
                        const std::string &值甲 = 甲.拷贝[甲拷++];
                        const std::string &值乙 = 乙.拷贝[乙拷++];
                        比较值 = (值甲 != 值乙) ? (值甲 < 值乙 ? -1 : 1) : 0;
                    }
                    if (比较值 != 0) {
                        return 升序 ? 比较值 : -比较值;
                    }
                }
                return 0;
            };
            struct 堆项 {
                行排序键 键;
                std::int32_t ID = 0;
                std::size_t 序 = 0;
            };
            // D-237 实测修正：同键必须按候选序 tie-break 成全序。原实现只比键，段内堆用
            // 非严格比较淘汰同键行 → 淘汰对象随堆内部摆动，ORDER BY ... LIMIT 结果三次三样，
            // 也与旧实现（下标 tie-break 的稳定排序）不一致。
            const auto 堆项序 = [&键序符号](const 堆项 &甲, const 堆项 &乙) {
                const int 键比 = 键序符号(甲.键, 乙.键);
                if (键比 != 0) return 键比;
                return 甲.序 < 乙.序 ? -1 : (甲.序 > 乙.序 ? 1 : 0);
            };
            const auto 堆比较 = [&堆项序](const 堆项 &甲, const 堆项 &乙) {
                return 堆项序(甲, 乙) < 0;  // 堆顶 = 当前最差（rank 最大）
            };
            std::vector<std::uint8_t> 类别表;
            类别表.reserve(排序.size());
            std::size_t 拷贝键数 = 0;
            for (const SQL::排序项 &键项 : 排序) {
                const std::uint8_t 类别 = 排序项类别(键项);
                类别表.push_back(类别);
                if (类别 == 2) ++拷贝键数;
            }
            const std::size_t 块数 = std::min<std::size_t>(16, 返回ID数组.size());
            const std::size_t 段长 = (返回ID数组.size() + 块数 - 1) / 块数;
            std::vector<std::vector<堆项>> 段堆们(块数);
            const bool 报进度 = 排序读文件内容(排序) && 环境.结果对象 != nullptr &&
                                环境.结果对象->有进度回调();
            std::atomic<std::size_t> 已处理{0};
            平台::并行循环(*环境.池, *环境.组, 0, 块数, [&](std::size_t 块) {
                const std::size_t 首 = 块 * 段长;
                const std::size_t 尾 = std::min(首 + 段长, 返回ID数组.size());
                auto &堆 = 段堆们[块];
                SQL::数据库行取值 &行 = 取SQL线程行(环境);
                // 候选键缓冲跨行复用：6M 行逐行构造 5 个 vector 会产生上千万次堆分配/释放；
                // 只有真正进堆的 K 项才转移所有权，淘汰项与候选交换缓冲实现零分配复用。
                const auto 预留键容量 = [&排序](行排序键 &键) {
                    键.类别.reserve(排序.size());
                    键.整数.reserve(排序.size());
                    键.浮点.reserve(排序.size());
                    键.视图.reserve(排序.size());
                    键.拷贝.reserve(排序.size());
                };
                堆项 候选;
                预留键容量(候选.键);
                候选.键.拷贝.resize(拷贝键数);
                排序键值 键值;
                for (std::size_t 序号 = 首; 序号 < 尾; ++序号) {
                    候选.ID = 返回ID数组[序号];
                    候选.序 = 序号;
                    候选.键.类别.clear();
                    候选.键.整数.clear();
                    候选.键.浮点.clear();
                    候选.键.视图.clear();
                    // 拷贝键槽不 clear/缩容：每行原地 assign 复用已有缓冲，6M 行不再逐行堆分配。
                    std::size_t 拷位 = 0;
                    行.置ID(候选.ID);  // D-237：缺这一行 → 键恒为同一行的值，堆从不替换
                    for (std::size_t k = 0; k < 排序.size(); ++k) {
                        const std::uint8_t 类别 = 类别表[k];
                        候选.键.类别.push_back(类别);
                        if (类别 == 2) {
                            取排序项键(行, 环境, 参数, 候选.ID, 排序[k], 类别, 键值,
                                       &候选.键.拷贝[拷位++]);
                            continue;
                        }
                        取排序项键(行, 环境, 参数, 候选.ID, 排序[k], 类别, 键值);
                        if (类别 == 3) {
                            候选.键.浮点.push_back(键值.浮点);
                        } else if (类别 == 0) {
                            候选.键.整数.push_back(键值.整数);
                        } else {
                            候选.键.视图.push_back(键值.视图);
                        }
                    }
                    if (堆.size() < 需要K) {
                        堆.push_back(std::move(候选));
                        std::push_heap(堆.begin(), 堆.end(), 堆比较);
                        候选 = 堆项{};
                        预留键容量(候选.键);
                        候选.键.拷贝.resize(拷贝键数);
                    } else if (!堆.empty() && 堆项序(候选, 堆.front()) < 0) {
                        std::pop_heap(堆.begin(), 堆.end(), 堆比较);
                        std::swap(候选, 堆.back());  // 候选拿回淘汰项的容量，下一行零分配复用
                        std::push_heap(堆.begin(), 堆.end(), 堆比较);
                    }
                    if (报进度) {
                        const std::size_t 完成 =
                            已处理.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (完成 % SQL进度步长 == 0) {
                            报告SQL执行进度(环境, 参数, 完成, 返回ID数组.size(), true);
                        }
                    }
                }
                // 堆(顶=最差) → 升序输出：sort_heap 按 堆比较 弹出最大者在前 = 键序最差在前 → 再反转
                // sort_heap 按 rank 升序排成「好→差」，正好是归并要的段内顺序（无需反转）
                std::sort_heap(堆.begin(), 堆.end(), 堆比较);
            });
            if (报进度) {
                报告SQL执行进度(环境, 参数, 返回ID数组.size(), 返回ID数组.size(), true);
            }
            using 归并项 = std::pair<std::size_t, std::size_t>;  // 堆内下标、段号
            const auto 归并比较 = [&](const 归并项 &甲, const 归并项 &乙) {
                const 堆项 &甲项 = 段堆们[甲.second][甲.first];
                const 堆项 &乙项 = 段堆们[乙.second][乙.first];
                return 堆项序(乙项, 甲项) < 0;  // 反向：队顶 = 最好（全序，无同键歧义）
            };
            std::priority_queue<归并项, std::vector<归并项>, decltype(归并比较)> 队(归并比较);
            for (std::size_t 块 = 0; 块 < 块数; ++块) {
                if (!段堆们[块].empty()) 队.push({0, 块});
            }
            std::vector<std::int32_t> 顶;
            顶.reserve(需要K);
            while (顶.size() < 需要K && !队.empty()) {
                归并项 项 = 队.top();
                队.pop();
                顶.push_back(段堆们[项.second][项.first].ID);
                ++项.first;
                if (项.first < 段堆们[项.second].size()) {
                    队.push(项);
                }
            }
            返回ID数组.swap(顶);
        } else if (构建排序键缓存(环境, 参数, 返回ID数组, 计划.排序, 键缓存)) {
            // 旧源 :984-1021 预提取键后并行排序；keyset 已在扫描后、LIMIT 前完成，
            // 与旧源「ORDER BY 先于 LIMIT」的语义一致。下标作为最终 tie-break，
            // 使同键元素的相对顺序与候选顺序一致（等价稳定排序）。
            std::vector<int> 序(返回ID数组.size());
            for (std::size_t i = 0; i < 序.size(); ++i) 序[i] = static_cast<int>(i);
            const auto 比较 = [&键缓存](int 甲, int 乙) {
                for (const SQL排序键缓存 &键 : 键缓存) {
                    if (键.类别 == 3) {
                        const double 值甲 = 键.浮点[static_cast<std::size_t>(甲)];
                        const double 值乙 = 键.浮点[static_cast<std::size_t>(乙)];
                        if (值甲 != 值乙) return 键.升序 ? (值甲 < 值乙) : (值乙 < 值甲);
                    } else if (键.类别 == 0) {
                        const std::int64_t 值甲 = 键.整数[static_cast<std::size_t>(甲)];
                        const std::int64_t 值乙 = 键.整数[static_cast<std::size_t>(乙)];
                        if (值甲 != 值乙) return 键.升序 ? (值甲 < 值乙) : (值乙 < 值甲);
                    } else {
                        const std::string_view 值甲 =
                            键.文本视图.empty()
                                ? std::string_view{键.文本拷贝[static_cast<std::size_t>(甲)]}
                                : 键.文本视图[static_cast<std::size_t>(甲)];
                        const std::string_view 值乙 =
                            键.文本视图.empty()
                                ? std::string_view{键.文本拷贝[static_cast<std::size_t>(乙)]}
                                : 键.文本视图[static_cast<std::size_t>(乙)];
                        if (值甲 != 值乙) return 键.升序 ? (值甲 < 值乙) : (值乙 < 值甲);
                    }
                }
                return 甲 < 乙;
            };
            // LIMIT/OFFSET 明确且 K 不大时只做 top-K 部分排序：4.7M 行 ORDER BY ... LIMIT 100
            // 不再排全表；比较器的下标 tie-break 保证同键相对顺序与候选序一致。
            const std::size_t 需要 =
                (计划.限制数量 >= 0 && !参数.m_SQL聚合.是否DISTINCT)
                    ? static_cast<std::size_t>(std::max<std::int64_t>(计划.偏移数量, 0)) +
                          static_cast<std::size_t>(计划.限制数量)
                    : 0;
            if (需要 > 0 && 需要 < 序.size() && 需要 <= 序.size() / 2) {
                if (环境.池 != nullptr && 环境.组 != nullptr && 需要 <= 250000 &&
                    序.size() > 65536) {
                    // 并行分段 top-K：每段只保留最好的 K 个，再按段首做 K 路归并。
                    // 4.7M 全表 ORDER BY ... LIMIT 200000 不再由单线程做一次大 partial_sort。
                    const std::size_t 块数 = std::min<std::size_t>(16, 序.size());
                    const std::size_t 段长 = (序.size() + 块数 - 1) / 块数;
                    std::vector<std::vector<int>> 段(块数);
                    平台::并行循环(*环境.池, *环境.组, 0, 块数, [&](std::size_t 块) {
                        const std::size_t 首 = 块 * 段长;
                        const std::size_t 尾 = std::min(首 + 段长, 序.size());
                        if (首 >= 尾) return;
                        const std::size_t 取数 = std::min(需要, 尾 - 首);
                        std::partial_sort(序.begin() + static_cast<std::ptrdiff_t>(首),
                                          序.begin() + static_cast<std::ptrdiff_t>(首 + 取数),
                                          序.begin() + static_cast<std::ptrdiff_t>(尾), 比较);
                        段[块].assign(序.begin() + static_cast<std::ptrdiff_t>(首),
                                     序.begin() + static_cast<std::ptrdiff_t>(首 + 取数));
                    });
                    using 归并项 = std::pair<int, std::size_t>;  // 候选下标、段号
                    const auto 队比较 = [&比较](const 归并项 &甲, const 归并项 &乙) {
                        return 比较(乙.first, 甲.first);  // 反向：优先队列顶=最好
                    };
                    std::priority_queue<归并项, std::vector<归并项>, decltype(队比较)> 队(队比较);
                    for (std::size_t 块 = 0; 块 < 块数; ++块) {
                        if (!段[块].empty()) 队.push({段[块][0], 块});
                    }
                    std::vector<std::size_t> 位置(块数, 0);
                    std::vector<int> 顶;
                    顶.reserve(需要);
                    while (顶.size() < 需要 && !队.empty()) {
                        const 归并项 项 = 队.top();
                        队.pop();
                        顶.push_back(项.first);
                        const std::size_t 块 = 项.second;
                        if (++位置[块] < 段[块].size()) {
                            队.push({段[块][位置[块]], 块});
                        }
                    }
                    序.swap(顶);
                } else {
                    std::partial_sort(序.begin(),
                                      序.begin() + static_cast<std::ptrdiff_t>(需要),
                                      序.end(), 比较);
                    序.resize(需要);
                }
            } else if (环境.池 != nullptr && 环境.组 != nullptr) {
                平台::并行排序索引(*环境.池, *环境.组, 序, 比较);
            } else {
                std::sort(序.begin(), 序.end(), 比较);
            }
            std::vector<std::int32_t> 新数组;
            新数组.reserve(返回ID数组.size());
            for (int i : 序) 新数组.push_back(返回ID数组[static_cast<std::size_t>(i)]);
            返回ID数组.swap(新数组);
        } else {
            // 拼接文本列/标量函数键无法预存稳定 view：原地顺序排序（正确性优先）。
            SQL::数据库行取值 行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表, 环境.子链, 环境.筛选器, 环境.自定义字段);
            行.置取消([&]() { return 执行已放弃(环境, 参数); });
            const auto 取文本键 = [&](std::int32_t ID, const SQL::排序项 &键) -> std::string {
                行.置ID(ID);
                const std::string_view 原始 = 行.取文本(键.列);
                switch (键.函数) {
                    case SQL::标量函数::日期截断:
                        // 旧源 GeShiHuaJieDuanShiJian 吃原始 1601 秒（函数值在排序中本就被丢弃，
                        // 本分支仅残留路径防口径漂移）
                        return SQL::截断时间文本(
                            行.取时间原始秒(键.列), static_cast<SQL::时间截断单位>(键.参数1));
                    case SQL::标量函数::子串:
                        return std::string{SQL::子串视图(原始, 键.参数1, 键.参数2)};
                    case SQL::标量函数::合并空:
                        return 原始.empty() ? 键.参数文本
                                            : std::string{原始.data(), 原始.size()};
                    case SQL::标量函数::空值如果相等:
                        return 原始 == 键.参数文本 ? std::string{}
                                                   : std::string{原始.data(), 原始.size()};
                    case SQL::标量函数::MD5:
                        if (键.列 == SQL::列类型::文件内容) return 内容MD5(环境, 参数, ID);
                        return 原始.empty() ? std::string{} : 工具::计算MD5大写(原始);
                    case SQL::标量函数::小写:
                    case SQL::标量函数::大写: {
                        std::string 结果;
                        平台::转换文本(原始, 键.函数 == SQL::标量函数::小写 ? 1 : 2, 结果);
                        return 结果;
                    }
                    case SQL::标量函数::大写子串: {
                        std::string 结果;
                        平台::转换文本(SQL::子串视图(原始, 键.参数1, 键.参数2), 2, 结果);
                        return 结果;
                    }
                    case SQL::标量函数::长度:
                    case SQL::标量函数::字节长度:
                    case SQL::标量函数::无:
                    default:
                        return std::string{原始};
                }
            };
            const auto 取整数键 = [&](std::int32_t ID, const SQL::排序项 &键) -> std::int64_t {
                if (键.函数 == SQL::标量函数::长度 || 键.函数 == SQL::标量函数::字节长度) {
                    行.置ID(ID);
                    const std::string_view 原始 = 行.取文本(键.列);
                    return 键.函数 == SQL::标量函数::长度
                               ? static_cast<std::int64_t>(工具::UTF8字符数(原始))
                               : static_cast<std::int64_t>(原始.size());
                }
                行.置ID(ID);
                return 行.取整数(键.列);
            };
            std::stable_sort(返回ID数组.begin(), 返回ID数组.end(),
                             [&](std::int32_t 甲, std::int32_t 乙) {
                                 for (const SQL::排序项 &键 : 计划.排序) {
                                     if (键.函数 == SQL::标量函数::长度 ||
                                        键.函数 == SQL::标量函数::字节长度) {
                                        const std::int64_t 值甲 = 取整数键(甲, 键);
                                        const std::int64_t 值乙 = 取整数键(乙, 键);
                                        if (值甲 != 值乙) {
                                            return 键.升序 ? (值甲 < 值乙) : (值乙 < 值甲);
                                        }
                                    } else if (键.函数 != SQL::标量函数::无 ||
                                               SQL::是否文本列(键.列)) {
                                        // 标量函数结果/拼接路径列都是临时缓冲，必须拷成 string。
                                        const std::string 值甲 = 取文本键(甲, 键);
                                        const std::string 值乙 = 取文本键(乙, 键);
                                        if (值甲 != 值乙) {
                                            return 键.升序 ? (值甲 < 值乙) : (值乙 < 值甲);
                                        }
                                    } else {
                                        const std::int64_t 值甲 = 取整数键(甲, 键);
                                        const std::int64_t 值乙 = 取整数键(乙, 键);
                                        if (值甲 != 值乙) {
                                            return 键.升序 ? (值甲 < 值乙) : (值乙 < 值甲);
                                        }
                                    }
                                }
                                return false;
                             });
        }
    }

}

void SQL后处理去重(并行搜索参数 &参数, const SQL执行环境 &环境,
                    std::vector<std::int32_t> &返回ID数组) {
    const SQL::SQL查询计划 &计划 = 参数.m_SQL计划;
    // DISTINCT 在计划解析期并入聚合计划（D-068）；先按输出真实值去重，再分页。
    if (!参数.m_SQL聚合.是否DISTINCT) return;

    // 去重在排序之后执行：分页只需要前 offset+limit 个不同值，超过这个数量的行
    // 不可能影响输出。提前停止同时避免按 600 万行预分配去重容器。
    const std::size_t 最多输入 = 返回ID数组.size();
    std::size_t 需要去重数 = std::numeric_limits<std::size_t>::max();
    if (计划.限制数量 >= 0) {
        const std::size_t 偏移 =
            static_cast<std::size_t>(std::max<std::int64_t>(计划.偏移数量, 0));
        const std::size_t 限制 = static_cast<std::size_t>(计划.限制数量);
        if (限制 == 0) {
            返回ID数组.clear();
            return;
        }
        if (限制 <= std::numeric_limits<std::size_t>::max() - 偏移) {
            需要去重数 = 偏移 + 限制;
        }
    }
    const std::size_t 预留数 = std::min(最多输入, 需要去重数);

    std::vector<std::int32_t> 去重;
    去重.reserve(预留数);
    if (!计划.目标列.empty()) {
        if (SQL投影含变换(计划)) {
            // 目标含 LOWER/UPPER/LENGTH/MD5/DATE_TRUNC/SUBSTRING/COALESCE/CASE 等：
            // 必须按变换后的输出值比较，不能按底层列原值。键与集合操作共用。
            SQL::数据库行取值 去重行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表,
                                    环境.子链, 环境.筛选器, 环境.自定义字段);
            去重行.置取消([&]() { return 执行已放弃(环境, 参数); });
            std::unordered_set<std::string> 见过键;
            见过键.reserve(预留数);
            for (std::int32_t ID : 返回ID数组) {
                if (去重.size() >= 需要去重数) break;
                去重行.置ID(ID);
                std::string 键 = SQL投影去重键(计划, 环境, 参数, 去重行, ID);
                if (见过键.insert(std::move(键)).second) 去重.push_back(ID);
            }
        } else if (计划.目标列.size() == 1 &&
                   !SQL::是自定义列(计划.目标列[0]) &&
                   (支持整数分组键(计划.目标列[0]) ||
                    SQL::是否时间列(计划.目标列[0]) ||
                    (!SQL::是否文本列(计划.目标列[0]) &&
                     !SQL::是否浮点列(计划.目标列[0])))) {
            // 单列整数/时间/分组槽键：直接存 64 位整数，不再把每行的数字转成
            // 字符串后堆分配节点。语义与下方「类型标记 + 十进制值」逐键等价。
            const SQL::列类型 列 = 计划.目标列[0];
            const bool 是分组键 = 支持整数分组键(列);
            const bool 是时间 = !是分组键 && SQL::是否时间列(列);
            SQL::数据库行取值 去重行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表,
                                    环境.子链, 环境.筛选器, 环境.自定义字段);
            去重行.置取消([&]() { return 执行已放弃(环境, 参数); });
            std::unordered_set<std::int64_t> 见过整数键;
            见过整数键.reserve(预留数);
            for (std::int32_t ID : 返回ID数组) {
                if (去重.size() >= 需要去重数) break;
                去重行.置ID(ID);
                const std::int64_t 键 = 是分组键
                    ? 去重行.取整数分组键(列)
                    : (是时间 ? 去重行.取时间毫秒(列) : 去重行.取整数(列));
                if (见过整数键.insert(键).second) 去重.push_back(ID);
            }
        } else {
            // 纯裸列 DISTINCT 的快路径：逐列拼「类型标记 + 值」，不构造标量函数上下文。
            SQL::数据库行取值 去重行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表,
                                    环境.子链, 环境.筛选器, 环境.自定义字段);
            去重行.置取消([&]() { return 执行已放弃(环境, 参数); });
            std::unordered_set<std::string> 见过键;
            见过键.reserve(预留数);
            std::string 键;
            键.reserve(64);
            for (std::int32_t ID : 返回ID数组) {
                if (去重.size() >= 需要去重数) break;
                去重行.置ID(ID);
                键.clear();
                for (SQL::列类型 列 : 计划.目标列) {
                    if (SQL::是自定义列(列) && 去重行.是空值(列)) {
                        键 += "N;";
                    } else if (支持整数分组键(列)) {
                        键 += 'I';
                        键 += std::to_string(去重行.取整数分组键(列));
                    } else if (SQL::是否时间列(列)) {
                        键 += 'M';
                        键 += std::to_string(去重行.取时间毫秒(列));
                    } else if (SQL::是否浮点列(列)) {
                        // 与 SQL投影去重键 同口径：双精度按 %.17g 构造键，不能取整截断小数。
                        double 值 = 去重行.取浮点(列);
                        if (值 == 0.0) 值 = 0.0;
                        char 缓冲[64];
                        std::snprintf(缓冲, sizeof(缓冲), "F%.17g;", 值);
                        键 += 缓冲;
                    } else if (SQL::是否文本列(列)) {
                        const std::string_view 值 = 去重行.取文本(列);
                        键 += 'T';
                        键 += std::to_string(值.size());
                        键 += ':';
                        键.append(值.begin(), 值.end());
                    } else {
                        键 += 'N';
                        键 += std::to_string(去重行.取整数(列));
                    }
                }
                // 这里必须复制键：键缓冲预留在 64 字节并逐行复用，move 进集合会让
                // 每个节点各自保留 64 字节容量，百万级 DISTINCT 会白白多占上百 MB。
                if (见过键.insert(键).second) 去重.push_back(ID);
            }
        }
    } else {
        // SELECT DISTINCT *：单表 alltable 的 * 含唯一 ID/Path，JOIN 在解析期已拒绝
        // （查询计划_形态.cpp），UNION ALL 的重复行也共享同一 ID。因此按 ID 去重
        // 与全列键在可达 SQL 面上等价；不物化全列投影，避免百万级键的内存开销。
        std::unordered_set<std::int32_t> 见过的ID;
        见过的ID.reserve(预留数);
        for (std::int32_t ID : 返回ID数组) {
            if (去重.size() >= 需要去重数) break;
            if (见过的ID.insert(ID).second) 去重.push_back(ID);
        }
    }
    返回ID数组.swap(去重);
}

void SQL应用分页(并行搜索参数 &参数, std::vector<std::int32_t> &返回ID数组) {
    const SQL::SQL查询计划 &计划 = 参数.m_SQL计划;
    // LIMIT/OFFSET
    if (计划.偏移数量 > 0 || 计划.限制数量 >= 0) {
        const std::size_t 偏移 = static_cast<std::size_t>(std::max<std::int64_t>(计划.偏移数量, 0));
        std::size_t 数量 = 返回ID数组.size();
        if (计划.限制数量 >= 0) 数量 = std::min<std::size_t>(数量, static_cast<std::size_t>(计划.限制数量));
        std::vector<std::int32_t> 裁后;
        for (std::size_t i = 偏移; i < 返回ID数组.size() && 裁后.size() < 数量; ++i) {
            裁后.push_back(返回ID数组[i]);
        }
        返回ID数组.swap(裁后);
    }

}

void SQL填充输出列(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                    std::vector<std::int32_t> &返回ID数组) {
    const SQL::SQL查询计划 &计划 = 参数.m_SQL计划;
    // 列名填充（旧源 :99-141 后处理_填充列名输出）：非星号且目标列已解析时逐 ID 逐字段
    if (!计划.目标为星号 && !计划.目标列.empty()) {
        SQL::数据库行取值 行(*环境.库, *环境.名字池, 环境.读取限制, 环境.别名表, 环境.子链, 环境.筛选器, 环境.自定义字段);
        行.置取消([&]() { return 执行已放弃(环境, 参数); });
        for (std::size_t 列序 = 0; 列序 < 计划.目标列.size(); ++列序) {
            const SQL::列类型 列 = 计划.目标列[列序];
            const SQL::标量函数 函数 =
                列序 < 计划.目标函数.size() ? 计划.目标函数[列序] : SQL::标量函数::无;
            const std::int64_t 参数1 =
                列序 < 计划.目标参数1.size() ? 计划.目标参数1[列序] : 0;
            const std::int64_t 参数2 =
                列序 < 计划.目标参数2.size() ? 计划.目标参数2[列序] : 0;
            static const std::string 空参数文本;
            const std::string &参数文本 =
                列序 < 计划.目标参数文本.size() ? 计划.目标参数文本[列序]
                                                : 空参数文本;
            const SQL::列类型 参数列 =
                列序 < 计划.目标参数列.size() ? 计划.目标参数列[列序]
                                               : SQL::列类型::未知;
            const SQL::目标条件分支 *条件分支 =
                列序 < 计划.目标条件.size() ? 计划.目标条件[列序].get() : nullptr;
            const std::string 列名 = 列序 < 计划.目标列名.size()
                                         ? 计划.目标列名[列序]
                                         : std::string(SQL::列类型到列名(列));
            const std::size_t 列号 = 输出表.添加字段(列名);
            if (SQL::是自定义列(列) && 函数 == SQL::标量函数::无) {
                输出表.字段类型[列号] = SQL::自定义列类型值(列);
            }
            const bool 报进度 = 列 == SQL::列类型::文件内容 && 环境.结果对象 != nullptr &&
                                环境.结果对象->有进度回调();
            std::atomic<std::size_t> 已处理{0};
            for (std::int32_t ID : 返回ID数组) {
                行.置ID(ID);
                const bool 自定义空 = SQL::是自定义列(列) && 行.是空值(列);
                if (自定义空 && 函数 != SQL::标量函数::合并空 && 函数 != SQL::标量函数::条件) {
                    // NULLIF(自定义 NULL, 参数) 结果就是 NULL（与合并空/条件一样不能走空串比较），
                    // 否则会把 NULL 投影成普通空字符串（SQLIsNull 错判为假）。
                    输出表.字段值数组[列号].emplace_back(SQL::SQL空值{});
                } else switch (函数) {
                    case SQL::标量函数::长度:
                    case SQL::标量函数::字节长度: {
                        const std::string_view 文本 = 行.取文本(列);
                        const std::int64_t 值 = 函数 == SQL::标量函数::长度
                                                   ? static_cast<std::int64_t>(
                                                         工具::UTF8字符数(文本))
                                                   : static_cast<std::int64_t>(文本.size());
                        输出表.字段值数组[列号].emplace_back(值);
                        break;
                    }
                    case SQL::标量函数::MD5: {
                        if (列 == SQL::列类型::文件内容) {
                            输出表.字段值数组[列号].emplace_back(内容MD5(环境, 参数, ID));
                        } else {
                            const std::string_view 文本 = 行.取文本(列);
                            输出表.字段值数组[列号].emplace_back(
                                文本.empty() ? std::string{} : 工具::计算MD5大写(文本));
                        }
                        break;
                    }
                    case SQL::标量函数::日期截断: {
                        输出表.字段值数组[列号].emplace_back(SQL::截断时间文本(
                            行.取时间原始秒(列), static_cast<SQL::时间截断单位>(参数1)));
                        break;
                    }
                    case SQL::标量函数::子串: {
                        const std::string_view 文本 = 行.取文本(列);
                        输出表.字段值数组[列号].emplace_back(
                            std::string{SQL::子串视图(文本, 参数1, 参数2)});
                        break;
                    }
                    case SQL::标量函数::合并空: {
                        const std::string_view 文本 = 行.取文本(列);
                        // 自定义字符串空串是合法值，只有真正的 NULL 才回退参数文本。
                        const bool 原始空 = SQL::是自定义列(列) ? 行.是空值(列) : 文本.empty();
                        if (!原始空) {
                            输出表.字段值数组[列号].emplace_back(std::string{文本});
                        } else if (参数列 != SQL::列类型::未知) {
                            if (行.是空值(参数列)) {
                                输出表.字段值数组[列号].emplace_back(SQL::SQL空值{});
                            } else {
                                输出表.字段值数组[列号].emplace_back(
                                    std::string(行.取文本(参数列)));
                            }
                        } else {
                            输出表.字段值数组[列号].emplace_back(参数文本);
                        }
                        break;
                    }
                    case SQL::标量函数::空值如果相等: {
                        const std::string_view 文本 = 行.取文本(列);
                        bool 相等 = false;
                        if (参数列 != SQL::列类型::未知) {
                            相等 = !行.是空值(参数列) && 文本 == 行.取文本(参数列);
                        } else {
                            相等 = 文本 == 参数文本;
                        }
                        if (相等) {
                            输出表.字段值数组[列号].emplace_back(SQL::SQL空值{});
                        } else {
                            输出表.字段值数组[列号].emplace_back(std::string{文本});
                        }
                        break;
                    }
                    case SQL::标量函数::条件: {
                        if (条件分支 == nullptr || 条件分支->条件 == nullptr) {
                            输出表.字段值数组[列号].emplace_back(std::string{});
                        } else {
                            输出表.字段值数组[列号].emplace_back(
                                SQL::求值(*条件分支->条件, 行) ? 条件分支->当值
                                                              : 条件分支->否则值);
                        }
                        break;
                    }
                    case SQL::标量函数::类型转换: {
                        if (参数2 == 1) {
                            输出表.字段值数组[列号].emplace_back(行.取整数(列));
                        } else if (SQL::是否文本列(列)) {
                            输出表.字段值数组[列号].emplace_back(std::string(行.取文本(列)));
                        } else if (SQL::是否浮点列(列)) {
                            输出表.字段值数组[列号].emplace_back(
                                SQL::浮点数值文本(行.取浮点(列)));
                        } else {
                            // CAST(数值/时间列 AS TEXT)：取整数并转十进制文本。
                            // 行.取文本 只服务文本列，数值列返回空串，不能直接拼文本。
                            输出表.字段值数组[列号].emplace_back(
                                std::to_string(行.取整数(列)));
                        }
                        break;
                    }
                    case SQL::标量函数::小写:
                    case SQL::标量函数::大写: {
                        std::string 目标;
                        平台::转换文本(行.取文本(列),
                                    函数 == SQL::标量函数::小写 ? 1 : 2, 目标);
                        输出表.字段值数组[列号].emplace_back(std::move(目标));
                        break;
                    }
                    case SQL::标量函数::大写子串: {
                        std::string 目标;
                        平台::转换文本(SQL::子串视图(行.取文本(列), 参数1, 参数2), 2, 目标);
                        输出表.字段值数组[列号].emplace_back(std::move(目标));
                        break;
                    }
                    case SQL::标量函数::无:
                    default:
                        if (SQL::是自定义列(列) && 函数 == SQL::标量函数::无) {
                            if (行.是空值(列)) {
                                输出表.字段值数组[列号].emplace_back(SQL::SQL空值{});
                            } else {
                                const std::int32_t 类型 = SQL::自定义列类型值(列);
                                if (类型 == 1) {
                                    输出表.字段值数组[列号].emplace_back(
                                        std::string(行.取文本(列)));
                                } else if (类型 == 5 || 类型 == 6) {
                                    输出表.字段值数组[列号].emplace_back(行.取浮点(列));
                                } else if (类型 == 3 || 类型 == 9) {
                                    输出表.字段值数组[列号].emplace_back(
                                        static_cast<std::int64_t>(行.取整数(列)));
                                } else {
                                    输出表.字段值数组[列号].emplace_back(
                                        static_cast<std::int32_t>(行.取整数(列)));
                                }
                            }
                        } else if (SQL::是否文本列(列)) {
                            输出表.字段值数组[列号].emplace_back(std::string(行.取文本(列)));
                        } else if (SQL::是否时间列(列)) {
                            // P0-17（D-250）：普通列输出时间列同样必须走 13 位 Unix 毫秒，
                            // 不能落到 else 把库内 1601 原始秒直接当结果显示。
                            输出表.字段值数组[列号].emplace_back(行.取时间毫秒(列));
                        } else {
                            输出表.字段值数组[列号].emplace_back(行.取整数(列));
                        }
                        break;
                }
                if (报进度) {
                    const std::size_t 完成 =
                        已处理.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (完成 % SQL进度步长 == 0) {
                        报告SQL执行进度(环境, 参数, 完成, 返回ID数组.size(), true);
                    }
                }
            }
            if (报进度) {
                报告SQL执行进度(环境, 参数, 返回ID数组.size(), 返回ID数组.size(), true);
            }
        }
    }

}

bool SQL后处理非聚合(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                     std::vector<std::int32_t> &返回ID数组) {
    SQL后处理排序(参数, 环境, 返回ID数组);
    SQL后处理去重(参数, 环境, 返回ID数组);
    SQL应用分页(参数, 返回ID数组);
    SQL填充输出列(参数, 环境, 输出表, 返回ID数组);
    return true;
}


}  // namespace

bool SQL统一后处理(并行搜索参数 &参数, const SQL执行环境 &环境, SQL::SQL输出列表 &输出表,
                   std::vector<std::int32_t> &返回ID数组,
                   std::vector<std::vector<SQL::聚合累加器>> *组累加器, std::string &后处理错误) {
    后处理错误.clear();
    if (参数.m_SQL聚合.是否聚合查询) {
        return SQL后处理聚合(参数, 环境, 输出表, 返回ID数组, 组累加器);
    }
    return SQL后处理非聚合(参数, 环境, 输出表, 返回ID数组);
}


}  // namespace 迅捷搜::查询
