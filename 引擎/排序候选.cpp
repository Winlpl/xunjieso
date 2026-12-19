// 引擎/排序候选.cpp
// 旧源 数据库:5252 / :5429 / :6799-6893：按 26 个字段重建候选序（数据库_导出排序ID数组）。
#include "引擎对象.h"
#include "../结果/排序类型.h"
#include "../平台/平台.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

#include <oneapi/tbb/parallel_sort.h>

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

// SetSortField：按 26 个数据库字段重建候选序（旧源 数据库_导出排序ID数组）。
// 文本字段用 UTF-8 字节序；文件名/别名/父名称/根目录与所有平局键都用名字文本
// 自然序（SORT-002：与 单文件评估器::前于 同一比较器，见下方注释）。
std::vector<std::int32_t> 构建排序候选(xjs_engine* engine, 迅捷搜::结果::排序字段 字段,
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
        return 点 != std::string_view::npos && 点 + 1 < 名.size()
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
        int 子 = engine->索引->子链().取首子ID(ID);
        for (int i = 0; i < 1000000 && 子 >= 0; ++i) {
            if (库->取有效行地址(子) != nullptr && 是目录(子) == 要目录) ++数;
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

}  // namespace 迅捷搜::引擎
