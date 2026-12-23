// 引擎/排序候选.cpp
// 旧源 数据库:5252 / :5429 / :6799-6893：按 26 个字段重建候选序（数据库_导出排序ID数组）。
#include "引擎对象.h"
#include "../结果/排序类型.h"
#include "../平台/平台.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>
#include <oneapi/tbb/task_group.h>

namespace 迅捷搜::引擎 {

namespace {

// 按排序下标在原地重排：new[i] = old[下标[i]]（下标须是 0..N-1 的排列）。
// 沿环循环置换，省掉 行数×4B 的临时数组与一次整表搬移。
template <class 下标向量>
void 按排序下标原地重排(std::vector<std::int32_t> &数据, 下标向量 &下标) {
    const std::size_t 总数 = 数据.size();
    for (std::size_t 起 = 0; 起 < 总数; ++起) {
        if (static_cast<std::size_t>(下标[起]) == 起) {
            continue;  // 原位不动，或本环之前已处理（下标已复位成自身）
        }
        const std::int32_t 暂存 = 数据[起];
        std::size_t 位 = 起;
        while (true) {
            const std::size_t 源位 = static_cast<std::size_t>(下标[位]);
            下标[位] = static_cast<std::int32_t>(位);  // 环内已处理标记，外层不再重复置换
            if (源位 == 起) {
                break;
            }
            数据[位] = 数据[源位];
            位 = 源位;
        }
        数据[位] = 暂存;
    }
}

}  // namespace

namespace {

// 优化路径：所有可比较的整数/名次键都包含行号低 30 位（足够 10.7 亿行），
// 高 34 位放主键/平局键；排序后直接取低 30 位还原文件 ID，不再做一次原地置换。
constexpr std::uint32_t 编号位数 = 30;
constexpr std::uint64_t 编号掩码 = (std::uint64_t{1} << 编号位数) - 1;

struct 排序记录 {
    std::uint64_t 主;  // 方向化后的第一关键字（升序数值，直接无符号比较）
    std::uint64_t 次;  // (别名分组1 | 目录位1 | 名字方向键32 | 文件ID30)
};

static_assert(sizeof(排序记录) == 16);

inline std::uint64_t 编码有符号主键(std::int64_t 值, bool 升序) {
    const std::uint64_t 原 = static_cast<std::uint64_t>(值) ^ (std::uint64_t{1} << 63);
    return 升序 ? 原 : ~原;
}

inline std::uint32_t 方向化(std::uint32_t 升序键, bool 升序) {
    return 升序 ? 升序键 : ~升序键;
}

// 主键 + 次键排序：实测 624 万行 16B 记录上 TBB parallel_sort 全面快于
// 手写 MSD 分桶 + 基数排序，且代码更短、维护成本更低；次键已含目录位/名字序/文件ID。
void 按主次键排序(std::vector<排序记录>& 记录) {
    if (记录.size() < 2) return;
    tbb::parallel_sort(记录.begin(), 记录.end(), [](const 排序记录& 甲, const 排序记录& 乙) {
        if (甲.主 != 乙.主) return 甲.主 < 乙.主;
        return 甲.次 < 乙.次;
    });
}

}  // namespace

// SetSortField：按 26 个数据库字段重建候选序（旧源 数据库_导出排序ID数组）。
// 文本字段用 UTF-8 字节序；文件名/别名/父名称/根目录与所有平局键都用名字文本
// 自然序（SORT-002：与 单文件评估器::前于 同一比较器，见下方注释）。
static std::vector<std::int32_t> 构建排序候选_逐项比较(xjs_engine* engine, 迅捷搜::结果::排序字段 字段,
                                       bool 升序) {
    std::vector<std::int32_t> 结果;
    if (engine == nullptr || engine->数据库 == nullptr) {
        return 结果;
    }
    const auto* 库 = engine->数据库.get();
    const std::size_t 槽数 = 库->槽数();
    结果.reserve(库->记录数量());
    const auto 取名字 = [&](std::int32_t ID) -> std::string_view {
        const std::int32_t 槽 = 库->取文件名索引(ID);
        return 槽 >= 0 ? engine->文件名池.取文本(static_cast<std::size_t>(槽))
                       : std::string_view{};
    };
    const auto 取父ID = [&](std::int32_t ID) { return 库->取父索引(ID); };
    const auto 取父名 = [&](std::int32_t ID) -> std::string_view {
        const std::int32_t 父 = 取父ID(ID);
        return 父 >= 0 && 父 != ID ? 取名字(父) : std::string_view{};
    };
    const auto 是目录 = [&](std::int32_t ID) { return 库->是否目录(ID); };
    const auto 取层数 = [&](std::int32_t ID) {
        std::int32_t 当前 = ID;
        std::int32_t 深度 = 0;
        for (std::int32_t i = 0; i < 1024; ++i) {
            const std::int32_t 父 = 取父ID(当前);
            if (父 < 0 || 父 == 当前) break;
            当前 = 父;
            ++深度;
        }
        return 深度;
    };
    const auto 取根ID = [&](std::int32_t ID) {
        std::int32_t 当前 = ID;
        for (std::int32_t i = 0; i < 1024; ++i) {
            const std::int32_t 父 = 取父ID(当前);
            if (父 < 0 || 父 == 当前) return 当前;
            当前 = 父;
        }
        return 当前;
    };
    constexpr char 路径分隔 = 迅捷搜::平台::路径分隔符();
    // 原版路径族排序不预提取完整路径，比较器现场组合（数据库:5252）。
    // 这里不建任何 string：把两行的根→节点链放进栈上定长数组，按“名字 + 分隔符”
    // 逐字节模拟完整路径的 UTF-8 字典序；深度上限与原版一致 1024，零堆分配。
    const auto 比较路径 = [&](std::int32_t 甲, std::int32_t 乙, bool 只要父) -> int {
        std::array<std::string_view, 1024> 链甲;
        std::array<std::string_view, 1024> 链乙;
        std::size_t 甲数 = 0, 乙数 = 0;
        const auto 收集 = [&](std::int32_t ID, auto& 链, std::size_t& 数) {
            std::int32_t 当前 = 只要父 ? 取父ID(ID) : ID;
            if (当前 < 0 || (只要父 && 当前 == ID)) return;
            for (std::int32_t i = 0; i < 1024 && 当前 >= 0; ++i) {
                const std::string_view 名 = 取名字(当前);
                if (!名.empty() && 数 < 链.size()) 链[数++] = 名;
                const std::int32_t 父 = 取父ID(当前);
                if (父 < 0 || 父 == 当前) break;
                当前 = 父;
            }
        };
        收集(甲, 链甲, 甲数);
        收集(乙, 链乙, 乙数);
        const std::size_t 公共 = 甲数 < 乙数 ? 甲数 : 乙数;
        for (std::size_t k = 0; k < 公共; ++k) {
            const std::string_view 名甲 = 链甲[甲数 - 1 - k];
            const std::string_view 名乙 = 链乙[乙数 - 1 - k];
            const std::size_t 近 = 名甲.size() < 名乙.size() ? 名甲.size() : 名乙.size();
            for (std::size_t j = 0; j < 近; ++j) {
                const unsigned char a = static_cast<unsigned char>(名甲[j]);
                const unsigned char b = static_cast<unsigned char>(名乙[j]);
                if (a != b) return a < b ? -1 : 1;
            }
            if (名甲.size() != 名乙.size()) {
                const unsigned char 下甲 =
                    近 < 名甲.size() ? static_cast<unsigned char>(名甲[近])
                                    : (k + 1 < 甲数 ? static_cast<unsigned char>(路径分隔) : 0);
                const unsigned char 下乙 =
                    近 < 名乙.size() ? static_cast<unsigned char>(名乙[近])
                                    : (k + 1 < 乙数 ? static_cast<unsigned char>(路径分隔) : 0);
                if (下甲 != 下乙) return 下甲 < 下乙 ? -1 : 1;
            }
        }
        if (甲数 != 乙数) return 甲数 < 乙数 ? -1 : 1;
        return 0;
    };
    const auto 取扩展名 = [&](std::int32_t ID) -> std::string_view {
        if (是目录(ID)) return {};
        const std::string_view 名 = 取名字(ID);
        const std::size_t 点 = 名.rfind('.');
        // 点在第 0 位（.gitignore 这类点开头的文件名）没有扩展名，与 xjs_db_GetFileExt/SQL Ext 同口径。
        return 点 != std::string_view::npos && 点 > 0 && 点 + 1 < 名.size()
                   ? 名.substr(点 + 1)
                   : std::string_view{};
    };
    const auto 取主文件名 = [&](std::int32_t ID) -> std::string_view {
        const std::string_view 名 = 取名字(ID);
        if (是目录(ID)) return 名;
        const std::size_t 点 = 名.rfind('.');
        return 点 != std::string_view::npos ? 名.substr(0, 点) : 名;
    };
    // SORT-002：名字键（含别名、父名称、根目录、全部平局）一律走文本自然序，与
    // 单文件评估器::前于 的 名字前于 同源。名字池名次（构建名次表）只在同步批归并
    // 前后与文本序分叉，符号/emoji 区间也不等价；候选序与差分插入必须同一比较器，
    // 否则二分定位错位（SORT-001 实测新文件落第 2/5/430 万行等随机位置）。
    const auto 取别名槽 = [&](std::int32_t ID) -> std::int32_t {
        std::int32_t 槽 = -1;
        return engine->别名索引.取(ID, 槽) ? 槽 : -1;
    };
    const auto 取别名文本 = [&](std::int32_t ID) -> std::string_view {
        const std::int32_t 槽 = 取别名槽(ID);
        if (槽 >= 0 && static_cast<std::size_t>(槽) < engine->文件名池.成员数()) {
            return engine->文件名池.取文本(static_cast<std::size_t>(槽));
        }
        return 取名字(ID);
    };
    const auto 有别名 = [&](std::int32_t ID) { return engine->别名索引.含(ID); };
    const auto 取直接子项数 = [&](std::int32_t ID, bool 要目录) {
        std::int32_t 数 = 0;
        if (engine->索引 == nullptr || !是目录(ID)) return 数;
        const std::size_t 走链上限 = 库->槽数() + 1;
        std::size_t 走链步数 = 0;
        std::int32_t 子 = engine->索引->子链().取首子ID(ID);
        while (子 >= 0 && 走链步数 < 走链上限) {
            ++走链步数;
            if (库->取有效行地址(子) != nullptr && 库->取父索引(子) == ID &&
                是目录(子) == 要目录) {
                ++数;
            }
            子 = engine->索引->子链().取下一兄弟(子);
        }
        return 数;
    };
    // 旧源 数据库:6799-6893 `数据库_统计子项数量`：0=子树文件, 1=子树目录,
    // 2=子树条目, 3=直接文件, 4=直接目录。排序键每行只取一次，比较器不再递归。
    std::function<std::int64_t(std::int32_t, int, int)> 统计子项;
    统计子项 = [&](std::int32_t 目录ID, int 模式, int 深度) -> std::int64_t {
        if (engine->索引 == nullptr || 深度 > 500 || !是目录(目录ID)) return 0;
        std::int64_t 计数 = 0;
        std::size_t 走链步数 = 0;
        const std::size_t 走链上限 = 库->槽数() + 1;
        std::int32_t 子 = engine->索引->子链().取首子ID(目录ID);
        while (子 >= 0 && 走链步数 < 走链上限) {
            ++走链步数;
            if (库->取有效行地址(子) == nullptr || 库->取父索引(子) != 目录ID) {
                子 = engine->索引->子链().取下一兄弟(子);
                continue;
            }
            const bool 子为目录 = 是目录(子);
            if (子为目录) {
                if (模式 == 1 || 模式 == 2 || 模式 == 4) ++计数;
                if (模式 <= 2 && 深度 < 500) 计数 += 统计子项(子, 模式, 深度 + 1);
            } else if (模式 != 1 && 模式 != 4) {
                ++计数;
            }
            子 = engine->索引->子链().取下一兄弟(子);
        }
        return 计数;
    };

    // 主键比较：文本字段用字节序；父名称/根目录用名字自然序；其余走整数键。
    const auto 主键比较 = [&](std::int32_t 甲, std::int32_t 乙) -> int {
        const auto 比文本 = [](std::string_view A, std::string_view B) {
            return A.compare(B);
        };
        switch (字段) {
            case 迅捷搜::结果::排序字段::文件名:
            case 迅捷搜::结果::排序字段::别名:
                return 0;  // 旧源 :5388/:5409 这两种排序只用 (目录权重|名字序号) 组合键
            case 迅捷搜::结果::排序字段::扩展名: return 比文本(取扩展名(甲), 取扩展名(乙));
            case 迅捷搜::结果::排序字段::主文件名: return 比文本(取主文件名(甲), 取主文件名(乙));
            case 迅捷搜::结果::排序字段::父名称:
            case 迅捷搜::结果::排序字段::任何父名称: {
                const std::string_view 名甲 = 取父名(甲);
                const std::string_view 名乙 = 取父名(乙);
                if (名甲 == 名乙) return 0;
                return 存储::名字池::文件名排在前(名甲, 名乙) ? -1 : 1;
            }
            case 迅捷搜::结果::排序字段::父路径: return 比较路径(甲, 乙, true);
            case 迅捷搜::结果::排序字段::文件路径: return 比较路径(甲, 乙, false);
            case 迅捷搜::结果::排序字段::根目录: {
                const std::int32_t 根甲 = 取根ID(甲), 根乙 = 取根ID(乙);
                const std::string_view 名甲 = 根甲 >= 0 ? 取名字(根甲) : std::string_view{};
                const std::string_view 名乙 = 根乙 >= 0 ? 取名字(根乙) : std::string_view{};
                if (名甲 == 名乙) return 0;
                return 存储::名字池::文件名排在前(名甲, 名乙) ? -1 : 1;
            }
            case 迅捷搜::结果::排序字段::文件评分: {
                const auto a = 库->取文件评分(甲), b = 库->取文件评分(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::父索引: {
                const auto a = 取父ID(甲), b = 取父ID(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::创建时间: {
                const auto a = 库->取创建时间(甲), b = 库->取创建时间(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::修改时间: {
                const auto a = 库->取修改时间(甲), b = 库->取修改时间(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::访问时间: {
                const auto a = 库->取访问时间(甲), b = 库->取访问时间(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::文件大小: {
                const auto a = 库->取文件大小(甲), b = 库->取文件大小(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::文件属性: {
                const auto a = 库->取文件属性(甲), b = 库->取文件属性(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::文件类型: {
                const auto a = 库->取文件类型(甲), b = 库->取文件类型(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::编号: return (甲 > 乙) - (甲 < 乙);
            case 迅捷搜::结果::排序字段::是否为目录: {
                const auto a = 是目录(甲), b = 是目录(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::文件编号: {
                const auto a = 库->取文件编号(甲), b = 库->取文件编号(乙);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::层数: return (取层数(甲) > 取层数(乙)) - (取层数(甲) < 取层数(乙));
            case 迅捷搜::结果::排序字段::直接子文件数: {
                const auto a = 取直接子项数(甲, false), b = 取直接子项数(乙, false);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::直接子目录数: {
                const auto a = 取直接子项数(甲, true), b = 取直接子项数(乙, true);
                return (a > b) - (a < b);
            }
            case 迅捷搜::结果::排序字段::子树文件数:
            case 迅捷搜::结果::排序字段::子树目录数:
            case 迅捷搜::结果::排序字段::子树条目数: {
                const int 模式 = 字段 == 迅捷搜::结果::排序字段::子树文件数 ? 0
                               : 字段 == 迅捷搜::结果::排序字段::子树目录数 ? 1 : 2;
                const auto a = 统计子项(甲, 模式, 0), b = 统计子项(乙, 模式, 0);
                return (a > b) - (a < b);
            }
            default: return 0;
        }
    };
    const auto 平局比较 = [&](std::int32_t 甲, std::int32_t 乙) -> int {
        // 别名列：有别名组恒前（旧源 :5429，升降序都不翻转），和 前于 的分组判定同源。
        if (字段 == 迅捷搜::结果::排序字段::别名) {
            const bool 甲有 = 有别名(甲), 乙有 = 有别名(乙);
            if (甲有 != 乙有) return 甲有 ? -1 : 1;
        }
        const bool d甲 = 是目录(甲), d乙 = 是目录(乙);
        if (d甲 != d乙) return 升序 ? ((d甲 > d乙) - (d甲 < d乙)) : ((d甲 < d乙) - (d甲 > d乙));
        const std::string_view 名甲 =
            字段 == 迅捷搜::结果::排序字段::别名 ? 取别名文本(甲) : 取名字(甲);
        const std::string_view 名乙 =
            字段 == 迅捷搜::结果::排序字段::别名 ? 取别名文本(乙) : 取名字(乙);
        if (名甲 != 名乙) {
            const bool 甲前 = 存储::名字池::文件名排在前(名甲, 名乙);
            return 升序 ? (甲前 ? -1 : 1) : (甲前 ? 1 : -1);
        }
        return (甲 > 乙) - (甲 < 乙);
    };
    for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(槽数); ++ID) {
        if (库->取有效行地址(ID) != nullptr) 结果.push_back(ID);
    }

    // 扩展名/主文件名是路径族里最常点的文本列。原版用零拷贝文本视图逐次比较；
    // 这里先把前 4 字节打成大端前缀（每行 4B，4.7M 行约 18MB），比较器绝大多数
    // 情况只比整数；前缀相等才回退取完整视图。语义仍是 UTF-8 字节序，内存远低于
    // 逐行保存 string_view/string。
    if ((字段 == 迅捷搜::结果::排序字段::扩展名 ||
         字段 == 迅捷搜::结果::排序字段::主文件名) && 结果.size() >= 1000) {
        const std::size_t 行数 = 结果.size();
        std::vector<std::uint32_t> 前缀(行数, 0);
        for (std::size_t 行 = 0; 行 < 行数; ++行) {
            const std::int32_t ID = 结果[行];
            const std::string_view 文本 =
                字段 == 迅捷搜::结果::排序字段::扩展名 ? 取扩展名(ID) : 取主文件名(ID);
            std::uint32_t 键 = 0;
            const std::size_t 取数 = 文本.size() < 4 ? 文本.size() : 4;
            for (std::size_t i = 0; i < 取数; ++i) {
                键 |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(文本[i]))
                      << (24 - 8 * i);
            }
            前缀[行] = 键;
        }
        std::vector<std::int32_t> 下标(行数);
        for (std::size_t 行 = 0; 行 < 行数; ++行) 下标[行] = static_cast<std::int32_t>(行);
        tbb::parallel_sort(下标.begin(), 下标.end(), [&](std::int32_t 左, std::int32_t 右) {
            const std::size_t 左位 = static_cast<std::size_t>(左);
            const std::size_t 右位 = static_cast<std::size_t>(右);
            if (前缀[左位] != 前缀[右位]) {
                return 升序 ? (前缀[左位] < 前缀[右位]) : (前缀[左位] > 前缀[右位]);
            }
            const std::int32_t 甲 = 结果[左位];
            const std::int32_t 乙 = 结果[右位];
            const std::string_view 文甲 =
                字段 == 迅捷搜::结果::排序字段::扩展名 ? 取扩展名(甲) : 取主文件名(甲);
            const std::string_view 文乙 =
                字段 == 迅捷搜::结果::排序字段::扩展名 ? 取扩展名(乙) : 取主文件名(乙);
            const int c = 文甲.compare(文乙);
            if (c != 0) return 升序 ? c < 0 : c > 0;
            return 平局比较(甲, 乙) < 0;
        });
        按排序下标原地重排(结果, 下标);
        return 结果;
    }

    // SORT-001：文件名排序必须与 单文件评估器::前于 的 名字前于 同源（文本自然序 + 目录权重），
    // 不能用名字池名次：名次在同步批末才归并，刚入库的新名字还停在尾段近似值，候选序会把
    // 它们排到列表顶部；名次与文本序在符号/emoji/目录权重上也会分叉，数组与差分插入各用
    // 一套比较器时二分必然错位（实测 新文件落在第 2/5/430 万行等随机位置）。
    // 名字视图先整体取一次（5M 行 ≈80MB 临时，排序结束即释放），比较器里不再随机读名字池。
    if (字段 == 迅捷搜::结果::排序字段::文件名) {
        const std::size_t 行数 = 结果.size();
        std::vector<std::uint8_t> 目录(行数, 0);
        std::vector<std::string_view> 名字表(行数);
        for (std::size_t 行 = 0; 行 < 行数; ++行) {
            const std::int32_t ID = 结果[行];
            目录[行] = 是目录(ID) ? 1 : 0;
            名字表[行] = 取名字(ID);
        }
        std::vector<std::int32_t> 下标(行数);
        for (std::size_t 行 = 0; 行 < 行数; ++行) 下标[行] = static_cast<std::int32_t>(行);
        tbb::parallel_sort(下标.begin(), 下标.end(), [&](std::int32_t 左, std::int32_t 右) {
            const std::size_t 左位 = static_cast<std::size_t>(左);
            const std::size_t 右位 = static_cast<std::size_t>(右);
            if (目录[左位] != 目录[右位]) {
                return 升序 ? (目录[左位] < 目录[右位]) : (目录[左位] > 目录[右位]);
            }
            const std::string_view 名甲 = 名字表[左位];
            const std::string_view 名乙 = 名字表[右位];
            if (名甲 == 名乙) return 结果[左位] < 结果[右位];
            const bool 名甲前 = 存储::名字池::文件名排在前(名甲, 名乙);
            return 升序 ? 名甲前 : !名甲前;
        });
        按排序下标原地重排(结果, 下标);
        return 结果;
    }

    // 原版 数据库_导出排序ID数组：先把主键/平局键提取到数组，再并行排序。
    // 旧实现把字段读取和路径组合全塞进比较器，4.7M 行 × n·log n 次比较会重复
    // 读同一字段/遍历同一子树；这里对数值/文件名/目录统计这类可一次取键的字段
    // 先提取，比较器只读数组。路径族文本仍保留现场组合（避免 4.7M 路径常驻内存）。
    const bool 可预提取 =
        字段 == 迅捷搜::结果::排序字段::文件名 ||
        字段 == 迅捷搜::结果::排序字段::别名 ||
        字段 == 迅捷搜::结果::排序字段::文件评分 ||
        字段 == 迅捷搜::结果::排序字段::父索引 ||
        字段 == 迅捷搜::结果::排序字段::创建时间 ||
        字段 == 迅捷搜::结果::排序字段::修改时间 ||
        字段 == 迅捷搜::结果::排序字段::访问时间 ||
        字段 == 迅捷搜::结果::排序字段::文件大小 ||
        字段 == 迅捷搜::结果::排序字段::文件属性 ||
        字段 == 迅捷搜::结果::排序字段::文件类型 ||
        字段 == 迅捷搜::结果::排序字段::编号 ||
        字段 == 迅捷搜::结果::排序字段::是否为目录 ||
        字段 == 迅捷搜::结果::排序字段::文件编号 ||
        字段 == 迅捷搜::结果::排序字段::层数 ||
        字段 == 迅捷搜::结果::排序字段::子树文件数 ||
        字段 == 迅捷搜::结果::排序字段::子树目录数 ||
        字段 == 迅捷搜::结果::排序字段::子树条目数 ||
        字段 == 迅捷搜::结果::排序字段::直接子文件数 ||
        字段 == 迅捷搜::结果::排序字段::直接子目录数;
    // 父名称/任何父名称/根目录走通用分支：主键是文本，塞不进 int64 主键数组，
    // 现场按 取父名/取名字 比较（与 前于 完全同源），这几列点得少，慢一点可接受。
    if (可预提取 && 结果.size() >= 1000) {
        const std::size_t 行数 = 结果.size();
        const bool 有主键 = 字段 != 迅捷搜::结果::排序字段::文件名 &&
                            字段 != 迅捷搜::结果::排序字段::别名 &&
                            字段 != 迅捷搜::结果::排序字段::扩展名 &&
                            字段 != 迅捷搜::结果::排序字段::主文件名;
        std::vector<std::int64_t> 主键(有主键 ? 行数 : 0, 0);
        // SORT-002：平局 = (目录权重, 名字文本) —— 不再用名字池名次。
        // 预取一次文本视图（5M 行 ≈80MB，排序结束释放），比较器零随机读名字池。
        std::vector<std::uint8_t> 目录(行数, 0);
        std::vector<std::string_view> 名字表(行数);
        std::vector<std::uint8_t> 别名分组(字段 == 迅捷搜::结果::排序字段::别名 ? 行数 : 0, 0);
        for (std::size_t 行 = 0; 行 < 行数; ++行) {
            const std::int32_t ID = 结果[行];
            目录[行] = 是目录(ID) ? 1 : 0;
            if (字段 == 迅捷搜::结果::排序字段::别名 && 有别名(ID)) {
                别名分组[行] = 1;
                名字表[行] = 取别名文本(ID);
            } else {
                名字表[行] = 取名字(ID);
            }
            switch (字段) {
                case 迅捷搜::结果::排序字段::文件评分: 主键[行] = 库->取文件评分(ID); break;
                case 迅捷搜::结果::排序字段::父索引: 主键[行] = 取父ID(ID); break;
                case 迅捷搜::结果::排序字段::创建时间: 主键[行] = 库->取创建时间(ID); break;
                case 迅捷搜::结果::排序字段::修改时间: 主键[行] = 库->取修改时间(ID); break;
                case 迅捷搜::结果::排序字段::访问时间: 主键[行] = 库->取访问时间(ID); break;
                case 迅捷搜::结果::排序字段::文件大小: 主键[行] = 库->取文件大小(ID); break;
                case 迅捷搜::结果::排序字段::文件属性: 主键[行] = 库->取文件属性(ID); break;
                case 迅捷搜::结果::排序字段::文件类型: 主键[行] = 库->取文件类型(ID); break;
                case 迅捷搜::结果::排序字段::编号: 主键[行] = ID; break;
                case 迅捷搜::结果::排序字段::是否为目录: 主键[行] = 是目录(ID) ? 1 : 0; break;
                case 迅捷搜::结果::排序字段::文件编号: 主键[行] = 库->取文件编号(ID); break;
                case 迅捷搜::结果::排序字段::层数: 主键[行] = 取层数(ID); break;
                case 迅捷搜::结果::排序字段::子树文件数: 主键[行] = 统计子项(ID, 0, 0); break;
                case 迅捷搜::结果::排序字段::子树目录数: 主键[行] = 统计子项(ID, 1, 0); break;
                case 迅捷搜::结果::排序字段::子树条目数: 主键[行] = 统计子项(ID, 2, 0); break;
                case 迅捷搜::结果::排序字段::直接子文件数: 主键[行] = 统计子项(ID, 3, 0); break;
                case 迅捷搜::结果::排序字段::直接子目录数: 主键[行] = 统计子项(ID, 4, 0); break;
                default: break;  // 文件名/别名/扩展名/主文件名按平局键或文本视图排序
            }
        }
        std::vector<std::int32_t> 下标(行数);
        for (std::size_t 行 = 0; 行 < 行数; ++行) 下标[行] = static_cast<std::int32_t>(行);
        tbb::parallel_sort(下标.begin(), 下标.end(), [&](std::int32_t 左, std::int32_t 右) {
            const std::size_t 左位 = static_cast<std::size_t>(左);
            const std::size_t 右位 = static_cast<std::size_t>(右);
            if (!别名分组.empty() && 别名分组[左位] != 别名分组[右位]) {
                // 旧源 :5429 有别名组恒排前面（升降序都不翻转）
                return 别名分组[左位] != 0;
            }
            if (有主键 && 主键[左位] != 主键[右位]) {
                return 升序 ? (主键[左位] < 主键[右位]) : (主键[左位] > 主键[右位]);
            }
            if (目录[左位] != 目录[右位]) {
                return 升序 ? (目录[左位] < 目录[右位]) : (目录[左位] > 目录[右位]);
            }
            const std::string_view 名左 = 名字表[左位];
            const std::string_view 名右 = 名字表[右位];
            if (名左 != 名右) {
                const bool 左前 = 存储::名字池::文件名排在前(名左, 名右);
                return 升序 ? 左前 : !左前;
            }
            return 结果[左位] < 结果[右位];
        });
        按排序下标原地重排(结果, 下标);
        return 结果;
    }

    // 4.7M 行排序是点击表头的主延迟；比较器是纯读、无共享写入，走 oneTBB
    // 并行排序（旧源 `数据库_导出排序ID数组` 同口径的多线程排序）。
    // 平局比较使用 (目录权重, 名字文本序, ID) 构成全序，parallel_sort 的不稳定性不影响结果。
    tbb::parallel_sort(结果.begin(), 结果.end(), [&](std::int32_t 甲, std::int32_t 乙) {
        if (字段 == 迅捷搜::结果::排序字段::别名) {
            const bool 甲有 = 有别名(甲);
            const bool 乙有 = 有别名(乙);
            if (甲有 != 乙有) return 甲有;  // 有别名组恒前（旧源 :5429）
        }
        int c = 主键比较(甲, 乙);
        if (!升序) c = -c;
        if (c != 0) return c < 0;
        return 平局比较(甲, 乙) < 0;
    });
    return 结果;
}

// ============================================================================
// 优化路径：名字名次整数化 + 通用字段 TBB parallel_sort + 主文件名 MSD 分桶。
// 语义与上方 构建排序候选_逐项比较 完全等价（同一平局键/方向/别名分组）；
// 上方保留为 <1000 行小结果与极端槽数（超过 10.7 亿）的兜底实现。
// ============================================================================
std::vector<std::int32_t> 构建排序候选(xjs_engine* engine, 迅捷搜::结果::排序字段 字段,
                                       bool 升序) {
    if (engine == nullptr || engine->数据库 == nullptr) {
        return {};
    }
    const auto* 库 = engine->数据库.get();
    const std::size_t 槽数 = 库->槽数();
    if (槽数 >= (std::size_t{1} << 编号位数)) {
        return 构建排序候选_逐项比较(engine, 字段, 升序);
    }

    std::vector<std::int32_t> 原序;
    原序.reserve(库->记录数量());
    for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(槽数); ++ID) {
        if (库->取有效行地址(ID) != nullptr) {
            原序.push_back(ID);
        }
    }
    if (原序.size() < 1000) {
        return 构建排序候选_逐项比较(engine, 字段, 升序);
    }

    const auto& 池 = engine->文件名池;
    const std::size_t 名成员数 = 池.成员数();
    // 名字名次表：0=名字文本最大（降序自然序首位），越大文本越小；
    // 与 名字池::文件名排在前 完全同源（名字池一致性测试逐项校验）。
    // 载入路径用 新建_唯一 保留同文本的多个槽位；逐项比较器对同文本落到 ID 平局，
    // 这里必须把同文本槽折叠成同一文本序号，不能直接拿槽的插入名次当平局键。
    std::vector<std::int32_t> 名字序号(名成员数, -1);
    std::uint32_t 唯一名数 = 0;
    {
        池.构建名次表(名字序号);
        std::vector<std::uint32_t> 槽按名次(名成员数, UINT32_MAX);
        for (std::size_t 槽 = 0; 槽 < 名成员数; ++槽) {
            const std::int32_t 位次 = 名字序号[槽];
            if (位次 >= 0 && static_cast<std::size_t>(位次) < 名成员数) {
                槽按名次[static_cast<std::size_t>(位次)] = static_cast<std::uint32_t>(槽);
            }
        }
        // 原名次数组就地改写为压缩后的同文本序号：0=最大文本，-1=无效槽。
        std::fill(名字序号.begin(), 名字序号.end(), -1);
        std::string_view 上一文本;
        bool 有上一 = false;
        for (std::size_t 位次 = 0; 位次 < 名成员数; ++位次) {
            const std::uint32_t 槽 = 槽按名次[位次];
            if (槽 == UINT32_MAX) continue;
            const std::string_view 文本 = 池.取文本(槽);
            // 空文本槽与无效槽在逐项比较器里都取到空名字，必须使用同一个名字键（0）。
            if (文本.empty()) continue;
            if (!有上一 || 文本 != 上一文本) {
                上一文本 = 文本;
                有上一 = true;
                ++唯一名数;
            }
            名字序号[槽] = static_cast<std::int32_t>(唯一名数 - 1);
        }
    }

    // 自然序方向化键（越小越靠前）：名序翻成自然升序值再按升/降整体翻转。
    const auto 名键 = [&](std::int32_t 名槽) -> std::uint32_t {
        std::uint32_t 号 = 0;
        if (名槽 >= 0 && static_cast<std::size_t>(名槽) < 名字序号.size()) {
            const std::int32_t 序 = 名字序号[static_cast<std::size_t>(名槽)];
            if (序 >= 0) 号 = 唯一名数 - static_cast<std::uint32_t>(序);
        }
        return 方向化(号, 升序);
    };
    const auto 目录位 = [&](bool 是目录) -> std::uint32_t {
        return 升序 ? (是目录 ? 1u : 0u) : (是目录 ? 0u : 1u);
    };
    const auto 平局键 = [&](std::int32_t ID, bool 是目录, std::int32_t 名槽,
                           std::uint32_t 别名组) -> std::uint64_t {
        const std::uint32_t 名字键 = 名键(名槽);
        const std::uint32_t 目录键 = 目录位(是目录);
        return (static_cast<std::uint64_t>(别名组) << 63) |
               (static_cast<std::uint64_t>(目录键) << 62) |
               (static_cast<std::uint64_t>(名字键) << 编号位数) |
               static_cast<std::uint32_t>(ID);
    };
    const auto 输出记录 = [&](std::vector<排序记录>& 记录) -> std::vector<std::int32_t> {
        按主次键排序(记录);
        std::vector<std::int32_t> 结果(记录.size());
        for (std::size_t i = 0; i < 记录.size(); ++i) {
            结果[i] = static_cast<std::int32_t>(记录[i].次 & 编号掩码);
        }
        return 结果;
    };

    // ---- 文件名 / 别名：目录位 + 名字自然序 + ID，单 64 位键 TBB 并行排序 ----
    if (字段 == 迅捷搜::结果::排序字段::文件名 ||
        字段 == 迅捷搜::结果::排序字段::别名) {
        const bool 是别名 = 字段 == 迅捷搜::结果::排序字段::别名;
        std::vector<std::uint64_t> 键;
        键.reserve(原序.size());
        for (const std::int32_t ID : 原序) {
            bool 是目录 = false;
            std::int32_t 槽 = -1;
            std::int32_t 评分 = 0;
            if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
            std::uint32_t 别名组 = 0;
            std::int32_t 选择槽 = 槽;
            if (是别名) {
                const bool 有别名 = engine->别名索引.含(ID);
                std::int32_t 别名槽 = -1;
                if (engine->别名索引.取(ID, 别名槽)) {
                    if (别名槽 >= 0 && static_cast<std::size_t>(别名槽) < 名成员数) {
                        选择槽 = 别名槽;
                    }
                }
                别名组 = 有别名 ? 0u : 1u;
            }
            键.push_back(平局键(ID, 是目录, 选择槽, 别名组));
        }
        std::vector<std::int32_t>().swap(原序);
        std::vector<std::int32_t>().swap(名字序号);
        tbb::parallel_sort(键.begin(), 键.end());
        std::vector<std::int32_t> 结果(键.size());
        for (std::size_t i = 0; i < 键.size(); ++i) {
            结果[i] = static_cast<std::int32_t>(键[i] & 编号掩码);
        }
        return 结果;
    }

    // ---- 父名称 / 任何父名称 / 根目录：父/根名字名次作主键 ----
    if (字段 == 迅捷搜::结果::排序字段::父名称 ||
        字段 == 迅捷搜::结果::排序字段::任何父名称 ||
        字段 == 迅捷搜::结果::排序字段::根目录) {
        const bool 是根目录 = 字段 == 迅捷搜::结果::排序字段::根目录;
        std::vector<排序记录> 记录;
        记录.reserve(原序.size());
        if (!是根目录) {
            for (const std::int32_t ID : 原序) {
                bool 是目录 = false;
                std::int32_t 槽 = -1;
                std::int32_t 评分 = 0;
                if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
                const std::int32_t 父 = 库->取父索引(ID);
                std::int32_t 父槽 = -1;
                if (父 >= 0 && 父 != ID) {
                    父槽 = 库->取文件名索引(父);
                }
                记录.push_back({static_cast<std::uint64_t>(名键(父槽)),
                                平局键(ID, 是目录, 槽, 0)});
            }
        } else {
            // 根 ID 缓存：逐项比较的根是“最多上走 1024 步得到的祖先”，不是真正树根；
            // 超过 1024 层的后代不能用祖先缓存里的真根，因此同时缓存到终止点的精确深度
            // （<=1024 才缓存）；更深/成环节点走直接 1024 步兜底，保持结果完全一致。
            std::vector<std::int32_t> 根缓存(槽数, -1);
            std::vector<std::int32_t> 深度缓存(槽数, -1);  // -1 未知；-2 深链/环；>=0 精确深度
            const auto 直接取根 = [&](std::int32_t 起始) -> std::int32_t {
                std::int32_t 当前 = 起始;
                for (int i = 0; i < 1024; ++i) {
                    const std::int32_t 父 = 库->取父索引(当前);
                    if (父 < 0 || 父 == 当前) return 当前;
                    当前 = 父;
                }
                return 当前;
            };
            const auto 标深 = [&](std::int32_t 节点) {
                if (节点 >= 0 && static_cast<std::size_t>(节点) < 槽数) {
                    深度缓存[static_cast<std::size_t>(节点)] = -2;
                    根缓存[static_cast<std::size_t>(节点)] = -1;
                }
            };
            const auto 取根 = [&](std::int32_t ID) -> std::int32_t {
                if (ID < 0 || static_cast<std::size_t>(ID) >= 槽数) return 直接取根(ID);
                const std::size_t 起位 = static_cast<std::size_t>(ID);
                if (深度缓存[起位] >= 0) return 根缓存[起位];
                if (深度缓存[起位] == -2) return 直接取根(ID);
                std::array<std::int32_t, 1025> 链;
                std::size_t 数 = 0;
                std::int32_t 当前 = ID;
                for (;;) {
                    if (当前 >= 0 && static_cast<std::size_t>(当前) < 槽数) {
                        const std::size_t 位 = static_cast<std::size_t>(当前);
                        const std::int32_t 已深 = 深度缓存[位];
                        if (已深 >= 0) {
                            const std::int32_t 根 = 根缓存[位];
                            const std::int32_t 总深 =
                                static_cast<std::int32_t>(数) + 已深;
                            if (总深 <= 1024) {
                                for (std::size_t i = 数; i > 0; --i) {
                                    const std::int32_t 结点 = 链[i - 1];
                                    if (结点 >= 0 && static_cast<std::size_t>(结点) < 槽数) {
                                        const std::size_t 结位 = static_cast<std::size_t>(结点);
                                        深度缓存[结位] = 已深 + static_cast<std::int32_t>(数 - i + 1);
                                        根缓存[结位] = 根;
                                    }
                                }
                                return 根;
                            }
                            for (std::size_t i = 数; i > 0; --i) {
                                标深(链[i - 1]);
                            }
                            return 直接取根(ID);
                        }
                        if (已深 == -2) {
                            for (std::size_t i = 数; i > 0; --i) {
                                标深(链[i - 1]);
                            }
                            return 直接取根(ID);
                        }
                    }
                    if (数 >= 链.size()) {
                        for (std::size_t i = 数; i > 0; --i) {
                            标深(链[i - 1]);
                        }
                        return 直接取根(ID);
                    }
                    链[数++] = 当前;
                    const std::int32_t 父 = 库->取父索引(当前);
                    if (父 < 0 || 父 == 当前) {
                        std::int32_t 深 = 0;
                        for (std::size_t i = 数; i > 0; --i) {
                            const std::int32_t 结点 = 链[i - 1];
                            if (结点 >= 0 && static_cast<std::size_t>(结点) < 槽数) {
                                const std::size_t 结位 = static_cast<std::size_t>(结点);
                                深度缓存[结位] = 深;
                                根缓存[结位] = 当前;
                            }
                            ++深;
                        }
                        return 当前;
                    }
                    当前 = 父;
                }
            };
            for (const std::int32_t ID : 原序) {
                bool 是目录 = false;
                std::int32_t 槽 = -1;
                std::int32_t 评分 = 0;
                if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
                const std::int32_t 根 = 取根(ID);
                const std::int32_t 根槽 =
                    (根 >= 0 && static_cast<std::size_t>(根) < 槽数)
                        ? 库->取文件名索引(根)
                        : -1;
                记录.push_back({static_cast<std::uint64_t>(名键(根槽)),
                                平局键(ID, 是目录, 槽, 0)});
            }
        }
        std::vector<std::int32_t>().swap(原序);
        std::vector<std::int32_t>().swap(名字序号);
        return 输出记录(记录);
    }

    // ---- 主文件名：直接对前缀字节做 MSD 字符串基数分桶（无需去重 map/文本比较排序）----
    if (字段 == 迅捷搜::结果::排序字段::主文件名) {
        struct 主名记录 {
            std::uint64_t 次;    // 平局键（已含方向化目录位/名字自然序/ID，越小越靠前）
            std::uint32_t 槽;
            std::uint32_t 键长;  // 主文件名是自身名字的前缀长度
        };
        std::vector<主名记录> 记录;
        记录.reserve(原序.size());
        for (const std::int32_t ID : 原序) {
            bool 是目录 = false;
            std::int32_t 槽 = -1;
            std::int32_t 评分 = 0;
            if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
            std::uint32_t 键长 = 0;
            if (槽 >= 0 && static_cast<std::size_t>(槽) < 名成员数) {
                const std::string_view 名 = 池.取文本(static_cast<std::size_t>(槽));
                if (是目录) {
                    键长 = static_cast<std::uint32_t>(名.size());
                } else {
                    const std::size_t 点 = 名.rfind('.');
                    键长 = static_cast<std::uint32_t>(点 != std::string_view::npos ? 点 : 名.size());
                }
            }
            记录.push_back({平局键(ID, 是目录, 槽, 0), static_cast<std::uint32_t>(槽), 键长});
        }
        std::vector<std::int32_t>().swap(原序);
        std::vector<std::int32_t>().swap(名字序号);
        if (记录.empty()) return {};

        std::vector<主名记录> 临时(记录.size());
        const auto 取文本 = [&](std::uint32_t 槽) -> std::string_view {
            const std::int32_t 有符号槽 = static_cast<std::int32_t>(槽);
            if (有符号槽 < 0 || static_cast<std::size_t>(有符号槽) >= 名成员数) return {};
            return 池.取文本(static_cast<std::size_t>(有符号槽));
        };
        const auto 比较键 = [&](const 主名记录& 甲, const 主名记录& 乙) -> int {
            const std::string_view 甲文 = 取文本(甲.槽);
            const std::string_view 乙文 = 取文本(乙.槽);
            const std::size_t 甲长 = std::min<std::size_t>(甲.键长, 甲文.size());
            const std::size_t 乙长 = std::min<std::size_t>(乙.键长, 乙文.size());
            const std::size_t 比数 = 甲长 < 乙长 ? 甲长 : 乙长;
            if (比数 != 0) {
                const int 比较 = std::memcmp(甲文.data(), 乙文.data(), 比数);
                if (比较 != 0) return 比较 < 0 ? -1 : 1;
            }
            if (甲长 != 乙长) return 甲长 < 乙长 ? -1 : 1;
            return 0;
        };
        const auto 按次排 = [&](std::size_t 左, std::size_t 右) {
            const std::size_t 数量 = 右 - 左;
            if (数量 < 2) return;
            if (数量 < 32768) {
                std::sort(记录.begin() + static_cast<std::ptrdiff_t>(左),
                          记录.begin() + static_cast<std::ptrdiff_t>(右),
                          [](const 主名记录& 甲, const 主名记录& 乙) { return 甲.次 < 乙.次; });
                return;
            }
            主名记录* 源 = 记录.data() + 左;
            主名记录* 目标 = 临时.data() + 左;
            for (int 位移 = 0; 位移 < 64; 位移 += 8) {
                std::uint32_t 计数[256] = {};
                for (std::size_t i = 0; i < 数量; ++i) {
                    ++计数[(源[i].次 >> 位移) & 0xFFu];
                }
                std::size_t 起点[256];
                std::size_t 累计 = 0;
                for (int 桶 = 0; 桶 < 256; ++桶) {
                    起点[桶] = 累计;
                    累计 += 计数[桶];
                }
                for (std::size_t i = 0; i < 数量; ++i) {
                    const 主名记录 项 = 源[i];
                    const std::uint8_t 桶 = static_cast<std::uint8_t>((项.次 >> 位移) & 0xFFu);
                    目标[起点[桶]++] = 项;
                }
                std::swap(源, 目标);
            }
            if (源 != 记录.data() + 左) {
                std::memcpy(记录.data() + 左, 源, 数量 * sizeof(主名记录));
            }
        };

        // MSD 257 桶（0=字符串结束；1..256=下一字节+1）。单非空桶不搬移直接加深；
        // 大桶用 TBB task_group 并行，桶内递归到 <=64 后用比较排序收尾。
        auto 排序区 = [&](auto&& 自身, std::size_t 左, std::size_t 右, std::size_t 深度) -> void {
            std::size_t 数量 = 右 - 左;
            for (;;) {
                if (数量 <= 1) return;
                if (数量 <= 64) {
                    std::sort(记录.begin() + static_cast<std::ptrdiff_t>(左),
                              记录.begin() + static_cast<std::ptrdiff_t>(右),
                              [&](const 主名记录& 甲, const 主名记录& 乙) {
                                  const int 比较 = 比较键(甲, 乙);
                                  if (比较 != 0) return 升序 ? 比较 < 0 : 比较 > 0;
                                  return 甲.次 < 乙.次;
                              });
                    return;
                }
                std::uint32_t 计数[257] = {};
                for (std::size_t i = 左; i < 右; ++i) {
                    const 主名记录& 项 = 记录[i];
                    std::uint32_t 桶 = 0;
                    if (深度 < 项.键长) {
                        const std::string_view 文 = 取文本(项.槽);
                        if (深度 < 文.size()) {
                            桶 = static_cast<unsigned char>(文[深度]) + 1u;
                        }
                    }
                    ++计数[桶];
                }
                int 非空桶数 = 0;
                int 唯一非空桶 = -1;
                for (int 桶 = 0; 桶 < 257; ++桶) {
                    if (计数[桶] != 0) {
                        ++非空桶数;
                        唯一非空桶 = 桶;
                    }
                }
                if (非空桶数 == 1) {
                    if (唯一非空桶 == 0) {
                        按次排(左, 右);
                        return;
                    }
                    ++深度;
                    continue;
                }
                std::size_t 起点[257];
                std::size_t 游标[257];
                std::size_t 累计 = 左;
                if (升序) {
                    for (int 桶 = 0; 桶 < 257; ++桶) {
                        起点[桶] = 累计;
                        游标[桶] = 累计;
                        累计 += 计数[桶];
                    }
                } else {
                    for (int 桶 = 256; 桶 >= 0; --桶) {
                        起点[桶] = 累计;
                        游标[桶] = 累计;
                        累计 += 计数[桶];
                    }
                }
                for (std::size_t i = 左; i < 右; ++i) {
                    const 主名记录 项 = 记录[i];
                    std::uint32_t 桶 = 0;
                    if (深度 < 项.键长) {
                        const std::string_view 文 = 取文本(项.槽);
                        if (深度 < 文.size()) {
                            桶 = static_cast<unsigned char>(文[深度]) + 1u;
                        }
                    }
                    临时[游标[桶]++] = 项;
                }
                std::memcpy(记录.data() + 左, 临时.data() + 左, 数量 * sizeof(主名记录));
                if (计数[0] > 1) 按次排(起点[0], 起点[0] + 计数[0]);
                tbb::task_group 组;
                bool 有任务 = false;
                for (int 桶 = 1; 桶 < 257; ++桶) {
                    const std::size_t 桶数 = 计数[桶];
                    if (桶数 <= 1) continue;
                    const std::size_t 桶左 = 起点[桶];
                    const std::size_t 桶右 = 桶左 + 桶数;
                    if (桶数 >= 8192) {
                        const std::size_t 子深度 = 深度 + 1;
                        组.run([&, 桶左, 桶右, 子深度]() { 自身(自身, 桶左, 桶右, 子深度); });
                        有任务 = true;
                    } else {
                        自身(自身, 桶左, 桶右, 深度 + 1);
                    }
                }
                if (有任务) 组.wait();
                return;
            }
        };
        排序区(排序区, 0, 记录.size(), 0);
        std::vector<std::int32_t> 结果(记录.size());
        for (std::size_t i = 0; i < 记录.size(); ++i) {
            结果[i] = static_cast<std::int32_t>(记录[i].次 & 编号掩码);
        }
        return 结果;
    }

    // ---- 扩展名：按 UTF-8 字节序把唯一文本排名，再作数值主键 ----
    if (字段 == 迅捷搜::结果::排序字段::扩展名) {
        struct 唯一文本项 {
            std::string_view 文本;
            std::uint32_t 旧号;
        };
        std::unordered_map<std::string_view, std::uint32_t> 去重;
        去重.reserve(4096u);
        std::vector<唯一文本项> 唯一;
        唯一.reserve(1024u);
        std::vector<排序记录> 记录;
        记录.reserve(原序.size());
        const auto 取名字文本 = [&](std::int32_t 槽) -> std::string_view {
            if (槽 < 0 || static_cast<std::size_t>(槽) >= 名成员数) return {};
            return 池.取文本(static_cast<std::size_t>(槽));
        };
        for (const std::int32_t ID : 原序) {
            bool 是目录 = false;
            std::int32_t 槽 = -1;
            std::int32_t 评分 = 0;
            if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
            const std::string_view 名 = 取名字文本(槽);
            std::string_view 文本;
            if (!是目录) {
                const std::size_t 点 = 名.rfind('.');
                if (点 != std::string_view::npos && 点 > 0 && 点 + 1 < 名.size()) {
                    文本 = 名.substr(点 + 1);
                }
            }
            const std::uint32_t 新号 = static_cast<std::uint32_t>(唯一.size());
            const auto [迭代, 插入] = 去重.emplace(文本, 新号);
            if (插入) {
                唯一.push_back({文本, 新号});
            }
            记录.push_back({static_cast<std::uint64_t>(迭代->second),
                            平局键(ID, 是目录, 槽, 0)});
        }
        tbb::parallel_sort(唯一.begin(), 唯一.end(), [](const 唯一文本项& 甲, const 唯一文本项& 乙) {
            return 甲.文本 < 乙.文本;
        });
        std::vector<std::uint32_t> 旧到新(唯一.size());
        for (std::size_t i = 0; i < 唯一.size(); ++i) {
            旧到新[唯一[i].旧号] = static_cast<std::uint32_t>(i);
        }
        for (auto& 项 : 记录) {
            const std::uint64_t 名次值 = 旧到新[static_cast<std::size_t>(项.主)];
            项.主 = 升序 ? 名次值 : ~名次值;
        }
        std::unordered_map<std::string_view, std::uint32_t>().swap(去重);
        std::vector<唯一文本项>().swap(唯一);
        std::vector<std::uint32_t>().swap(旧到新);
        std::vector<std::int32_t>().swap(原序);
        std::vector<std::int32_t>().swap(名字序号);
        return 输出记录(记录);
    }

    // ---- 父路径 / 文件路径：目录完整路径缓存 ----
    if (字段 == 迅捷搜::结果::排序字段::父路径 ||
        字段 == 迅捷搜::结果::排序字段::文件路径) {
        const bool 是文件路径 = 字段 == 迅捷搜::结果::排序字段::文件路径;
        constexpr char 路径分隔 = 迅捷搜::平台::路径分隔符();
        std::vector<std::uint32_t> 路偏移(槽数, 0);
        std::vector<std::uint32_t> 路长度(槽数, UINT32_MAX);  // UINT32_MAX = 未建
        std::vector<char> 路池;
        std::vector<std::int32_t> 已建ID;

        const auto 建路径 = [&](std::int32_t ID) {
            if (ID < 0 || static_cast<std::size_t>(ID) >= 槽数) return;
            if (路长度[static_cast<std::size_t>(ID)] != UINT32_MAX) return;
            std::array<std::string_view, 1024> 链;
            std::size_t 数 = 0;
            std::int32_t 当前 = ID;
            // 逐项比较器最多收集 1024 个节点：文件路径含自身，因此父链最多取 1023 个；
            // 父路径不含自身，父链可取满 1024 个，避免深层路径在第 1024 层口径不一致。
            const std::int32_t 层限 = 是文件路径 ? 1023 : 1024;
            for (std::int32_t i = 0; i < 层限 && 当前 >= 0; ++i) {
                const std::int32_t 槽 = 库->取文件名索引(当前);
                const std::string_view 名 = (槽 >= 0 && static_cast<std::size_t>(槽) < 名成员数)
                                                ? 池.取文本(static_cast<std::size_t>(槽))
                                                : std::string_view{};
                if (!名.empty() && 数 < 链.size()) 链[数++] = 名;
                const std::int32_t 父 = 库->取父索引(当前);
                if (父 < 0 || 父 == 当前) break;
                当前 = 父;
            }
            std::size_t 总长 = 0;
            for (std::size_t i = 0; i < 数; ++i) {
                总长 += 链[i].size();
            }
            if (数 > 1) 总长 += 数 - 1;
            // 构建期间不定长 reserve：每次按当前长度精确扩容会造成 O(n^2) 复制，
            // 交给 std::vector 倍增扩容的均摊线性增长。
            const std::uint32_t 偏移 = static_cast<std::uint32_t>(路池.size());
            for (std::size_t i = 数; i > 0; --i) {
                if (i != 数) 路池.push_back(路径分隔);
                const std::string_view 名 = 链[i - 1];
                路池.insert(路池.end(), 名.data(), 名.data() + 名.size());
            }
            路偏移[static_cast<std::size_t>(ID)] = 偏移;
            路长度[static_cast<std::size_t>(ID)] = static_cast<std::uint32_t>(总长);
            已建ID.push_back(ID);
        };

        // 逐项比较器沿取父索引走链：越界父 ID 的取父索引固定返回 0、名字为空，
        // 因而其路径文本等价于 0 号根路径；路径族排序必须保留这一口径，不能直接当空路径。
        const auto 规范路径父 = [&](std::int32_t ID, std::int32_t 父) -> std::int32_t {
            if (父 >= 0 && 父 != ID && static_cast<std::size_t>(父) >= 槽数) return 0;
            return 父;
        };
        if (!是文件路径) {
            // 父路径：先为所有出现过的父目录建完整路径，再按 UTF-8 字节序排名作主键。
            for (const std::int32_t ID : 原序) {
                const std::int32_t 父 = 规范路径父(ID, 库->取父索引(ID));
                if (父 >= 0 && 父 != ID) 建路径(父);
            }
            struct 路径条目 {
                std::uint32_t 偏移;
                std::uint32_t 长度;
                std::int32_t ID;
            };
            std::vector<路径条目> 条目;
            条目.reserve(已建ID.size());
            for (const std::int32_t ID : 已建ID) {
                const std::uint32_t 长度 = 路长度[static_cast<std::size_t>(ID)];
                if (长度 == 0) continue;
                条目.push_back({路偏移[static_cast<std::size_t>(ID)], 长度, ID});
            }
            tbb::parallel_sort(条目.begin(), 条目.end(),
                               [&](const 路径条目& 甲, const 路径条目& 乙) {
                                   const std::string_view 左(路池.data() + 甲.偏移, 甲.长度);
                                   const std::string_view 右(路池.data() + 乙.偏移, 乙.长度);
                                   return 左 < 右;
                               });
            std::vector<std::int32_t> 路径名次(槽数, 0);
            std::uint32_t 当前名次 = 0;
            std::string_view 上一个;
            for (const auto& 项 : 条目) {
                const std::string_view 文本(路池.data() + 项.偏移, 项.长度);
                if (当前名次 == 0 || 文本 != 上一个) {
                    ++当前名次;
                    上一个 = 文本;
                }
                路径名次[static_cast<std::size_t>(项.ID)] = static_cast<std::int32_t>(当前名次);
            }
            std::vector<排序记录> 记录;
            记录.reserve(原序.size());
            for (const std::int32_t ID : 原序) {
                bool 是目录 = false;
                std::int32_t 槽 = -1;
                std::int32_t 评分 = 0;
                if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
                const std::int32_t 父 = 规范路径父(ID, 库->取父索引(ID));
                std::uint32_t 名次值 = 0;
                if (父 >= 0 && 父 != ID && static_cast<std::size_t>(父) < 槽数) {
                    名次值 = static_cast<std::uint32_t>(路径名次[static_cast<std::size_t>(父)]);
                }
                记录.push_back({升序 ? static_cast<std::uint64_t>(名次值)
                                      : ~static_cast<std::uint64_t>(名次值),
                                平局键(ID, 是目录, 槽, 0)});
            }
            std::vector<std::uint32_t>().swap(路偏移);
            std::vector<std::uint32_t>().swap(路长度);
            std::vector<char>().swap(路池);
            std::vector<std::int32_t>().swap(已建ID);
            std::vector<路径条目>().swap(条目);
            std::vector<std::int32_t>().swap(路径名次);
            std::vector<std::int32_t>().swap(原序);
            std::vector<std::int32_t>().swap(名字序号);
            return 输出记录(记录);
        }

        // 文件路径：每条记录保存父目录路径片段 + 自身名字槽；比较时拼接父路径 + 分隔符 + 名字，
        // 与逐项比较器的路径字节序完全一致。
        struct 文件路径项 {
            std::uint32_t 父偏移;
            std::uint32_t 父长度;
            std::uint32_t 名槽;
            std::uint32_t ID;
        };
        std::vector<文件路径项> 项;
        项.reserve(原序.size());
        for (const std::int32_t ID : 原序) {
            bool 是目录 = false;
            std::int32_t 槽 = -1;
            std::int32_t 评分 = 0;
            if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
            const std::int32_t 父 = 规范路径父(ID, 库->取父索引(ID));
            std::uint32_t 偏移 = 0;
            std::uint32_t 长度 = 0;
            if (父 >= 0 && 父 != ID) {
                建路径(父);
                if (static_cast<std::size_t>(父) < 槽数) {
                    偏移 = 路偏移[static_cast<std::size_t>(父)];
                    长度 = 路长度[static_cast<std::size_t>(父)];
                }
            }
            项.push_back({偏移, 长度, static_cast<std::uint32_t>(槽), static_cast<std::uint32_t>(ID)});
        }
        std::vector<std::uint32_t>().swap(路偏移);
        std::vector<std::uint32_t>().swap(路长度);
        std::vector<std::int32_t>().swap(已建ID);
        std::vector<std::int32_t>().swap(原序);

        const auto 取名字视图 = [&](std::uint32_t 槽) -> std::string_view {
            const std::int32_t 有符号槽 = static_cast<std::int32_t>(槽);
            if (有符号槽 < 0 || static_cast<std::size_t>(有符号槽) >= 名成员数) return {};
            return 池.取文本(static_cast<std::size_t>(有符号槽));
        };
        const auto 比较路径项 = [&](const 文件路径项& 甲, const 文件路径项& 乙) -> int {
            const char* 甲父 = 甲.父长度 != 0 ? 路池.data() + 甲.父偏移 : nullptr;
            const char* 乙父 = 乙.父长度 != 0 ? 路池.data() + 乙.父偏移 : nullptr;
            if (甲.父长度 == 乙.父长度) {
                if (甲.父长度 != 0 && 甲.父偏移 != 乙.父偏移) {
                    const int 父比较 = std::memcmp(甲父, 乙父, 甲.父长度);
                    if (父比较 != 0) return 父比较 < 0 ? -1 : 1;
                }
                // 父路径完全相等（绝大多数同目录行）：名字字节序即可决定全路径序。
                const std::string_view 甲名 = 取名字视图(甲.名槽);
                const std::string_view 乙名 = 取名字视图(乙.名槽);
                const int 比较 = 甲名.compare(乙名);
                return 比较 < 0 ? -1 : (比较 > 0 ? 1 : 0);
            }
            // 父长度不同：先比共同前缀；在前缀内分出大小就不必取名字（避免每次比较查名字池）。
            const std::size_t 公共长 = 甲.父长度 < 乙.父长度 ? 甲.父长度 : 乙.父长度;
            if (公共长 != 0) {
                const int 父比较 = std::memcmp(甲父, 乙父, 公共长);
                if (父比较 != 0) return 父比较 < 0 ? -1 : 1;
            }
            const std::string_view 甲名 = 取名字视图(甲.名槽);
            const std::string_view 乙名 = 取名字视图(乙.名槽);
            // 一个父路径是另一个的前缀（或极少数同前缀异长度）：按完整路径字节序拼段比较。
            struct 片段 {
                const char* 数据;
                std::size_t 长度;
            };
            片段 甲段[3];
            片段 乙段[3];
            int 甲段数 = 0;
            int 乙段数 = 0;
            if (甲.父长度 != 0) {
                甲段[甲段数++] = {甲父, 甲.父长度};
                if (!甲名.empty()) 甲段[甲段数++] = {&路径分隔, 1};
            }
            if (!甲名.empty()) 甲段[甲段数++] = {甲名.data(), 甲名.size()};
            if (乙.父长度 != 0) {
                乙段[乙段数++] = {乙父, 乙.父长度};
                if (!乙名.empty()) 乙段[乙段数++] = {&路径分隔, 1};
            }
            if (!乙名.empty()) 乙段[乙段数++] = {乙名.data(), 乙名.size()};
            int 甲段序 = 0;
            int 乙段序 = 0;
            std::size_t 甲段偏 = 0;
            std::size_t 乙段偏 = 0;
            while (甲段序 < 甲段数 && 乙段序 < 乙段数) {
                const std::size_t 甲剩 = 甲段[甲段序].长度 - 甲段偏;
                const std::size_t 乙剩 = 乙段[乙段序].长度 - 乙段偏;
                const std::size_t 比数 = 甲剩 < 乙剩 ? 甲剩 : 乙剩;
                const int 比较 = std::memcmp(甲段[甲段序].数据 + 甲段偏,
                                            乙段[乙段序].数据 + 乙段偏, 比数);
                if (比较 != 0) return 比较 < 0 ? -1 : 1;
                甲段偏 += 比数;
                乙段偏 += 比数;
                if (甲段偏 == 甲段[甲段序].长度) {
                    ++甲段序;
                    甲段偏 = 0;
                }
                if (乙段偏 == 乙段[乙段序].长度) {
                    ++乙段序;
                    乙段偏 = 0;
                }
            }
            if (甲段序 < 甲段数) return 1;
            if (乙段序 < 乙段数) return -1;
            return 0;
        };
        const auto 路径平局比较 = [&](const 文件路径项& 甲, const 文件路径项& 乙) -> int {
            const bool 甲目录 = 库->是否目录(static_cast<std::int32_t>(甲.ID));
            const bool 乙目录 = 库->是否目录(static_cast<std::int32_t>(乙.ID));
            if (甲目录 != 乙目录) {
                const int 比较 = 甲目录 == 乙目录 ? 0 : (甲目录 ? 1 : -1);
                return 升序 ? 比较 : -比较;
            }
            const std::int32_t 甲槽 = static_cast<std::int32_t>(甲.名槽);
            const std::int32_t 乙槽 = static_cast<std::int32_t>(乙.名槽);
            const std::uint32_t 甲键 = 名键(甲槽);
            const std::uint32_t 乙键 = 名键(乙槽);
            if (甲键 != 乙键) return 甲键 < 乙键 ? -1 : 1;
            if (甲.ID != 乙.ID) return 甲.ID < 乙.ID ? -1 : 1;
            return 0;
        };
        tbb::parallel_sort(项.begin(), 项.end(), [&](const 文件路径项& 甲, const 文件路径项& 乙) {
            const int 比较 = 比较路径项(甲, 乙);
            if (比较 != 0) return 升序 ? 比较 < 0 : 比较 > 0;
            return 路径平局比较(甲, 乙) < 0;
        });
        std::vector<std::int32_t> 结果(项.size());
        for (std::size_t i = 0; i < 项.size(); ++i) {
            结果[i] = static_cast<std::int32_t>(项[i].ID);
        }
        return 结果;
    }

    // ---- 其余数值字段：有符号/无符号 64 位主键 + 平局键分桶排序 ----
    std::int32_t 统计模式 = -1;
    if (字段 == 迅捷搜::结果::排序字段::子树文件数) 统计模式 = 0;
    else if (字段 == 迅捷搜::结果::排序字段::子树目录数) 统计模式 = 1;
    else if (字段 == 迅捷搜::结果::排序字段::子树条目数) 统计模式 = 2;
    const bool 直接查目录 = 字段 == 迅捷搜::结果::排序字段::直接子目录数;
    // 缓存项只保存“相对本目录的完整子树计数 + 最大目录距离”。
    // 逐项比较器的深度上限是 500：同一目录在祖先递归里以深度 d 计算出的截断结果，
    // 不能直接当作它作为顶层行（深度 0）的结果返回。只有满足
    // 当前深度 + 最大目录距离 <= 500 时缓存才完整可复用；受截断的调用不写缓存。
    struct 子树缓存项 {
        std::int64_t 计数 = -1;
        std::int32_t 最大目录距离 = 0;
    };
    struct 子树统计结果 {
        std::int64_t 计数 = 0;
        std::int32_t 最大目录距离 = 0;
        bool 完整 = true;
    };
    std::vector<子树缓存项> 统计缓存;
    // 递归实现与对外包装都必须留在函数作用域：包装/递归 lambda 按引用互持，
    // 若把 递归统计 放进 if 块，包装在块结束后调用会悬空引用并触发 bad_function_call。
    std::function<子树统计结果(std::int32_t, int)> 递归统计;
    std::function<std::int64_t(std::int32_t, int)> 取子树统计;
    // 走链上限必须留在 if 外：递归/包装 lambda 以 [&] 捕获它；若定义在 if 块内，
    // 出块后 lambda 仍按引用读取已结束生命周期的局部变量（macOS libc++ 实测读到 0）。
    const std::size_t 走链上限 = 槽数 + 1;
    if (统计模式 >= 0) {
        统计缓存.resize(槽数);
        递归统计 = [&](std::int32_t 目录ID, int 深度) -> 子树统计结果 {
            if (engine->索引 == nullptr || 深度 > 500 || !库->是否目录(目录ID)) return {};
            const bool 可缓存 = 目录ID >= 0 && static_cast<std::size_t>(目录ID) < 槽数;
            if (可缓存) {
                const 子树缓存项 &缓存 = 统计缓存[static_cast<std::size_t>(目录ID)];
                if (缓存.计数 >= 0 &&
                    static_cast<std::int64_t>(深度) + 缓存.最大目录距离 <= 500) {
                    return {缓存.计数, 缓存.最大目录距离, true};
                }
            }
            std::int64_t 计数 = 0;
            std::int32_t 最大目录距离 = 0;
            bool 完整 = true;
            std::size_t 走链步数 = 0;
            std::int32_t 子 = engine->索引->子链().取首子ID(目录ID);
            while (子 >= 0 && 走链步数 < 走链上限) {
                ++走链步数;
                if (库->取有效行地址(子) == nullptr || 库->取父索引(子) != 目录ID) {
                    子 = engine->索引->子链().取下一兄弟(子);
                    continue;
                }
                const bool 子为目录 = 库->是否目录(子);
                if (子为目录) {
                    if (统计模式 == 1 || 统计模式 == 2 || 统计模式 == 4) ++计数;
                    if (统计模式 <= 2 && 深度 < 500) {
                        const 子树统计结果 子结果 = 递归统计(子, 深度 + 1);
                        计数 += 子结果.计数;
                        if (!子结果.完整) 完整 = false;
                        最大目录距离 = std::max(最大目录距离, 子结果.最大目录距离 + 1);
                    } else {
                        // 到深度上限后不再向下展开；若存在子目录则结果可能截断，不能缓存。
                        if (统计模式 <= 2) 完整 = false;
                        最大目录距离 = std::max(最大目录距离, 1);
                    }
                } else if (统计模式 != 1 && 统计模式 != 4) {
                    ++计数;
                }
                子 = engine->索引->子链().取下一兄弟(子);
            }
            if (static_cast<std::int64_t>(深度) + 最大目录距离 > 500) 完整 = false;
            if (完整 && 可缓存) {
                统计缓存[static_cast<std::size_t>(目录ID)] = {计数, 最大目录距离};
            }
            return {计数, 最大目录距离, 完整};
        };
        取子树统计 = [&](std::int32_t 目录ID, int 深度) -> std::int64_t {
            return 递归统计(目录ID, 深度).计数;
        };
    }
    // 与旧源 数据库_统计子项数量 的直接文件(3)/直接目录(4) 分支一致：
    // 沿子链遍历并核对 取父索引(子)==ID（子链可能残留换父/删除的旧项）。
    const auto 取直接子项 = [&](std::int32_t ID, bool 要目录) -> std::int64_t {
        std::int64_t 数 = 0;
        if (engine->索引 == nullptr || !库->是否目录(ID)) return 数;
        const std::size_t 走链上限 = 库->槽数() + 1;
        std::size_t 走链步数 = 0;
        std::int32_t 子 = engine->索引->子链().取首子ID(ID);
        while (子 >= 0 && 走链步数 < 走链上限) {
            ++走链步数;
            if (库->取有效行地址(子) != nullptr && 库->取父索引(子) == ID &&
                库->是否目录(子) == 要目录) {
                ++数;
            }
            子 = engine->索引->子链().取下一兄弟(子);
        }
        return 数;
    };
    std::vector<std::int32_t> 层缓存;
    std::function<std::int32_t(std::int32_t)> 取层数;
    if (字段 == 迅捷搜::结果::排序字段::层数) {
        层缓存.assign(槽数, -1);
        取层数 = [&](std::int32_t ID) -> std::int32_t {
            if (ID < 0 || static_cast<std::size_t>(ID) >= 槽数) return 0;
            if (层缓存[static_cast<std::size_t>(ID)] >= 0) {
                return 层缓存[static_cast<std::size_t>(ID)];
            }
            std::array<std::int32_t, 1024> 链;
            std::size_t 数 = 0;
            std::int32_t 当前 = ID;
            std::int32_t 深 = 0;
            for (;;) {
                if (当前 >= 0 && static_cast<std::size_t>(当前) < 槽数 &&
                    层缓存[static_cast<std::size_t>(当前)] >= 0) {
                    const std::int64_t 总深 =
                        static_cast<std::int64_t>(数) + 层缓存[static_cast<std::size_t>(当前)];
                    if (总深 > 1024) {
                        // 逐项比较器最多只走 1024 层：再深一律返回 1024，且不缓存截断链。
                        return 1024;
                    }
                    深 = 层缓存[static_cast<std::size_t>(当前)] + 1;
                    break;
                }
                if (数 >= 链.size()) {
                    // 超过 1024 层（或异常环）：与逐项比较器一致直接返回 1024，
                    // 不写层缓存，避免把截断深度污染给不同祖先。
                    return 1024;
                }
                链[数++] = 当前;
                // 与逐项比较器一致：把当前结点交给取父索引（无效行会返回 0 并按结点 0 继续）。
                const std::int32_t 父 = 库->取父索引(当前);
                if (父 < 0 || 父 == 当前) {
                    深 = 0;
                    break;
                }
                当前 = 父;
            }
            for (std::size_t i = 数; i > 0; --i) {
                const std::int32_t 结点 = 链[i - 1];
                if (结点 >= 0 && static_cast<std::size_t>(结点) < 槽数) {
                    层缓存[static_cast<std::size_t>(结点)] = 深;
                }
                ++深;
            }
            return (ID >= 0 && static_cast<std::size_t>(ID) < 槽数)
                       ? 层缓存[static_cast<std::size_t>(ID)]
                       : 0;
        };
    }

    std::vector<排序记录> 记录;
    记录.reserve(原序.size());
    for (const std::int32_t ID : 原序) {
        bool 是目录 = false;
        std::int32_t 槽 = -1;
        std::int32_t 评分 = 0;
        if (!库->取默认序行信息(ID, 是目录, 槽, 评分)) continue;
        std::int64_t 值 = 0;
        switch (字段) {
            case 迅捷搜::结果::排序字段::文件评分: 值 = 评分; break;
            case 迅捷搜::结果::排序字段::父索引: 值 = 库->取父索引(ID); break;
            case 迅捷搜::结果::排序字段::创建时间: 值 = 库->取创建时间(ID); break;
            case 迅捷搜::结果::排序字段::修改时间: 值 = 库->取修改时间(ID); break;
            case 迅捷搜::结果::排序字段::访问时间: 值 = 库->取访问时间(ID); break;
            case 迅捷搜::结果::排序字段::文件大小: 值 = 库->取文件大小(ID); break;
            case 迅捷搜::结果::排序字段::文件属性: 值 = 库->取文件属性(ID); break;
            case 迅捷搜::结果::排序字段::文件类型: 值 = 库->取文件类型(ID); break;
            case 迅捷搜::结果::排序字段::编号: 值 = ID; break;
            case 迅捷搜::结果::排序字段::是否为目录: 值 = 是目录 ? 1 : 0; break;
            case 迅捷搜::结果::排序字段::文件编号: 值 = 库->取文件编号(ID); break;
            case 迅捷搜::结果::排序字段::层数: 值 = 取层数(ID); break;
            case 迅捷搜::结果::排序字段::子树文件数:
            case 迅捷搜::结果::排序字段::子树目录数:
            case 迅捷搜::结果::排序字段::子树条目数:
                值 = 取子树统计(ID, 0);
                break;
            case 迅捷搜::结果::排序字段::直接子文件数:
            case 迅捷搜::结果::排序字段::直接子目录数:
                值 = 取直接子项(ID, 直接查目录);
                break;
            default:
                return 构建排序候选_逐项比较(engine, 字段, 升序);
        }
        记录.push_back({编码有符号主键(值, 升序), 平局键(ID, 是目录, 槽, 0)});
    }
    std::vector<std::int32_t>().swap(原序);
    std::vector<std::int32_t>().swap(名字序号);
    std::vector<子树缓存项>().swap(统计缓存);
    std::vector<std::int32_t>().swap(层缓存);
    return 输出记录(记录);
}

}  // namespace 迅捷搜::引擎
