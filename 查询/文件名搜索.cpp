// 查询/文件名搜索.cpp
#include "文件名搜索.h"

#include "../索引/路径拼接.h"
#include "搜索参数.h"

#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <optional>

namespace 迅捷搜::查询 {
namespace {

// 旧源 搜索查询:2451 `API全局静态.文件名缓冲区.取拷贝路径(内存长度, 假)`：
// 每线程一块路径缓冲，复用容量，避免每行都堆分配一次 std::string。
// thread_local + clear() 只清长度、不释放容量，扫几百万行也只有一块。
std::string &线程路径缓冲() {
    thread_local std::string 缓冲;
    return 缓冲;
}

// 旧源 数据库:650「文件名+别名」组合名缓冲：每线程一块，命中别名回退时
// 拼「文件名 空格 别名」不再逐行堆分配临时 std::string。
std::string &线程组合名缓冲() {
    thread_local std::string 缓冲;
    return 缓冲;
}

// 旧源 数据库:863-938「阶段1：按段并行扫文件名建命中位图」。
// 名字池按槽分段，每段独占一段位图字，段间无锁；最后按段 OR 合并成一张只读位图。
// 位图只表示“这个名字本身能过匹配器”，行层面仍会复验（含别名回退/类型筛选），
// 因此它只做加速，不改变结果语义。
std::optional<算法::位图> 建名命中位图(const 存储::名字池 &名字池, 平台::线程池 &池,
                                       平台::任务组 &组, const 文件名搜索参数 &参数) {
    const std::size_t 槽数 = 名字池.成员数();
    if (槽数 == 0) {
        return std::nullopt;
    }
    std::size_t 段数 = static_cast<std::size_t>(池.取线程数());
    if (段数 == 0) {
        段数 = 1;
    }
    // 段宽按 64 位对齐：相邻段不共用一个位图字 → 各段直接写同一张结果位图里互不相交的的字，
    // 无需每段一份再 OR 合并（旧写法分配 段数×字数 字，32 线程×2M 名≈8MB 瞬态；
    // 单份只需 字数 字≈250KB，且省掉 段数×字数 次合并）。
    const std::size_t 段宽 =
        ((槽数 + 段数 - 1) / 段数 + 算法::位图字位数 - 1) / 算法::位图字位数 * 算法::位图字位数;
    算法::位图 结果(槽数);
    std::atomic<bool> 已取消{false};

    平台::并行循环(池, 组, 0, 段数, [&](std::size_t 段号) {
        const std::size_t 起 = 段号 * 段宽;
        const std::size_t 止 = std::min(起 + 段宽, 槽数);
        const int 线程序号 = tbb::this_task_arena::current_thread_index();
        for (std::size_t 槽 = 起; 槽 < 止; ++槽) {
            if ((槽 & 任务检查间隔) == 0 && 参数.任务 != nullptr &&
                参数.任务->已放弃.load(std::memory_order_relaxed)) {
                已取消 = true;
                return;
            }
            if (!名字池.是否有效(槽)) {
                continue;
            }
            const std::uint64_t 特征 = 名字池.取特征(槽);
            if (参数.模式特征 != 0 && !算法::是否需要匹配(参数.模式特征, 特征)) {
                continue;
            }
            if (匹配单个名字(名字池.取文本(槽), 参数, 特征, 线程序号)) {
                结果.置位(槽);  // 各段字不相交，distinct vector 元素并发写无数据竞争
            }
        }
    });
    if (已取消.load(std::memory_order_relaxed)) {
        return std::nullopt;  // 取消时不用半成品位图（否则会漏掉未扫段的名字）
    }
    return 结果;
}

}  // namespace

bool 匹配单个名字(std::string_view 名, const 文件名搜索参数 &参数, std::uint64_t 文本特征,
                  int 线程序号) {
    if (名.empty() || 参数.目标 == 匹配目标类型::完整路径) {
        return false;  // 路径模式在 文件名行回调 里单走一条分支（要拼父链）
    }

    // 匹配目标切片（旧源 :2550 名称_取后缀点：UTF-8 续字节恒 >= 0x80，
    // 0x2E 只可能是真正的点，所以反向找最后一个 '.' 是安全的）
    std::string_view 比对 = 名;
    switch (参数.目标) {
        case 匹配目标类型::主文件名: {
            const std::size_t 点 = 名.find_last_of('.');
            比对 = (点 == std::string_view::npos) ? 名 : 名.substr(0, 点);
            break;
        }
        case 匹配目标类型::扩展名: {
            const std::size_t 点 = 名.find_last_of('.');
            if (点 == std::string_view::npos || 点 + 1 >= 名.size()) {
                比对 = std::string_view{};  // 旧源：无点名字的后缀=空串，仍参与条件匹配
                break;
            }
            比对 = 名.substr(点 + 1);
            break;
        }
        default:
            break;  // 自动 / 完整文件名 → 整个文件名
    }

    // 装配版（旧源 :2657 切片后调 搜索(...)）：条件匹配器 OR组×AND项 / PCRE2 正则
    if (参数.装配 != nullptr) {
        return 参数.装配->搜索(比对, 文本特征, static_cast<std::size_t>(线程序号));
    }

    // 旧源 :2464 调 搜索(搜索参数, 文件名指针, 文件名长度, 名称特征, 线程索引)
    if (参数.要片段) {
        return 匹配::通配匹配(比对, 参数.模式, 参数.掩码).命中;
    }
    return 匹配::通配是否匹配(比对, 参数.模式, 参数.掩码);
}

std::int32_t 文件名行回调(const 存储::数据库内存 &内存, const 存储::名字池 &名字池,
                           const 文件名搜索参数 &参数, std::int32_t ID,
                           const 存储::别名表 *别名, std::size_t 查询序号, int 线程序号,
                           const 算法::位图 *名命中预筛) {
    // 旧源 :2369 每 16383 次（位与(当前索引, 16383) == 0）检查放弃并报进度
    if (参数.任务 != nullptr && (查询序号 & 任务检查间隔) == 0) {
        if (参数.任务->已放弃.load(std::memory_order_relaxed)) {
            return -1;  // 停止：扫描层据此取消任务组
        }
        if (参数.任务->进度通知) {
            参数.任务->进度通知(ID);
        }
    }
    if (参数.过程通知 && (查询序号 & 任务检查间隔) == 0) {
        const int 过程动作 = 参数.过程通知(查询序号, ID);
        // P1-23：按 xunjieso.h:1223 的公开契约，1=预留值，等同 CONTINUE；只有 -1 才停止。
        if (过程动作 == -1) {
            if (参数.过程丢弃停止 != nullptr) {
                *参数.过程丢弃停止 = true;
            }
            return -1;  // 丢弃任务（用户改词/对象失效/STOP_DISCARD）
        }
    }

    // 旧源 :2405-2411 类型筛选（快照门：全部选中时整段跳过，不调 取文件类型）
    if (参数.选中类型 != nullptr && !参数.选中类型->是否选中全部() &&
        !参数.选中类型->取值(static_cast<std::uint8_t>(内存.取文件类型(ID)))) {
        return 0;
    }

    // 旧源 :2434-2453 路径模式：先做路径特征预筛，拼完整路径后整路匹配。
    // 预筛只否决“特征已证明不可能命中”的行；放行行仍走完整路径精判，结果语义不变。
    if (参数.目标 == 匹配目标类型::完整路径) {
        // D-317：锚目录子树位图只做“是否可能命中”的过滤，候选源顺序不变。
        // 对 c:\** / c:\* 这类锚目录下只剩 * 的模式，子树内除锚点外必然命中，
        // 可直接返回 1，跳过 2M+ 次父链拼路径。
        if (参数.路径候选位图 != nullptr) {
            if (ID < 0 || static_cast<std::size_t>(ID) >= 参数.路径候选位图->成员数() ||
                !参数.路径候选位图->取位(static_cast<std::size_t>(ID))) {
                return 0;
            }
            if (参数.路径候选全命中) {
                return 1;
            }
            if (!参数.路径尾部模式.empty()) {
                // 锚点目录前缀已由位图保证匹配；余下模式 "*<纯ASCII后缀>" 的匹配只取决于
                // 文件名结尾（前导 * 可跨目录层，后缀不含路径分隔符/通配符）。直接匹配文件名，
                // 免去子树内每行拼完整路径；容错掩码与原查询一致。
                const std::int32_t 文件索引 = 内存.取文件名索引(ID);
                if (文件索引 < 0 ||
                    static_cast<std::size_t>(文件索引) >= 名字池.成员数() ||
                    !名字池.是否有效(static_cast<std::size_t>(文件索引))) {
                    return 0;
                }
                const std::string_view 名 =
                    名字池.取文本(static_cast<std::size_t>(文件索引));
                // 纯 ASCII 名字 + 纯 ASCII 字面后缀：通配内核走单字节字面比较，拼音/全半角
                // 等容错不会介入；直接判后缀（区分大小写按掩码），避免每行进通配回溯器。
                bool 名纯ASCII = true;
                for (const char 字符 : 名) {
                    if (static_cast<unsigned char>(字符) >= 0x80) {
                        名纯ASCII = false;
                        break;
                    }
                }
                if (名纯ASCII && (参数.路径尾部掩码 & 匹配::掩码_英文缩写) == 0) {
                    const std::string_view 后缀 = 参数.路径尾部后缀;
                    if (名.size() < 后缀.size()) return 0;
                    const std::size_t 起点 = 名.size() - 后缀.size();
                    const bool 区分大小写 =
                        (参数.路径尾部掩码 & 匹配::掩码_区分大小写) != 0;
                    for (std::size_t i = 0; i < 后缀.size(); ++i) {
                        char 甲 = 名[起点 + i];
                        char 乙 = 后缀[i];
                        if (!区分大小写) {
                            if (甲 >= 'A' && 甲 <= 'Z') 甲 = static_cast<char>(甲 + 32);
                            if (乙 >= 'A' && 乙 <= 'Z') 乙 = static_cast<char>(乙 + 32);
                        }
                        if (甲 != 乙) return 0;
                    }
                    return 1;
                }
                return 匹配::通配是否匹配(名, 参数.路径尾部模式, 参数.路径尾部掩码) ? 1 : 0;
            }
        }
        // 旧源 路径预筛_是否拒绝（自底向上逐层特征比对）：只放行可能命中的行，
        // 免去为必不命中的行拼完整路径（D-085）。
        if (参数.装配 != nullptr && 参数.装配->路径预筛是否拒绝(内存, 名字池, ID)) {
            return 0;
        }
        std::string &缓冲 = 线程路径缓冲();
        if (!索引::取完整路径(内存, 名字池, ID, 缓冲)) {
            return 0;  // 父链断/成环/无效 ID
        }
        // 装配版交 装配->搜索（通配/正则同一入口）；路径预筛已在上方完成粗筛。
        if (参数.装配 != nullptr) {
            // 线程索引必须透传（同 :116/:239）：正则装配按线程槽复用 PCRE2 结果，
            // 硬编码 0 会让 TBB 并行扫描的多线程并发写同一槽（搜索执行.cpp:138 同警告）。
            return 参数.装配->搜索(缓冲, 0, static_cast<std::size_t>(线程序号)) ? 1 : 0;
        }
        return 匹配::通配是否匹配(缓冲, 参数.模式, 参数.掩码) ? 1 : 0;
    }

    const std::int32_t 文件索引 = 内存.取文件名索引(ID);
    if (文件索引 < 0) {
        return 0;  // 空行/未写名字
    }

    // 阶段1 名命中位图：位为 0 表示同一参数下这个名字必定不过匹配器，
    // 直接跳过整串匹配，只保留别名回退。位图覆盖不到（越界/NULL）时照旧现场匹配。
    const bool 名字可跳过 = 名命中预筛 != nullptr &&
                            static_cast<std::size_t>(文件索引) < 名命中预筛->成员数() &&
                            !名命中预筛->取位(static_cast<std::size_t>(文件索引));
    if (!名字可跳过) {
        // 特征预筛（旧源 搜索函数 内 名称特征 的用途）：模式字符集 ⊄ 名字字符集 → 必不命中
        if (参数.模式特征 != 0 &&
            !算法::是否需要匹配(参数.模式特征,
                                名字池.取特征(static_cast<std::size_t>(文件索引)))) {
            // 特征不命中时仍可能命中别名；不直接返回。
        } else {
            // 旧源 :2461 文件名_取文本指针 顺序读 —— 这里是 view，不拷贝
            const std::uint64_t 行特征 = 名字池.取特征(static_cast<std::size_t>(文件索引));
            if (匹配单个名字(名字池.取文本(static_cast<std::size_t>(文件索引)), 参数, 行特征,
                             线程序号)) {
                return 1;
            }
        }
    }

    // 旧源 :2468-2488 别名回退：非路径模式 且 别名功能开启 才走
    if (!参数.别名功能开启 || 别名 == nullptr) {
        return 0;
    }    // :2471 「ID < 别名位图上限」才可能命中；:2473 位图 1 bit/ID 预筛；:2475 才查溢出表
    std::int32_t 别名槽 = -1;
    if (!别名->取(ID, 别名槽) || 别名槽 < 0) {
        return 0;
    }
    // :2482 别名指针同样顺序读，再匹配一次；阶段1 位图可先筛掉必定不命中的别名
    //（位图位=0 ⇒ 该别名文本单独必不命中）。
    const bool 别名可跳过 = 名命中预筛 != nullptr &&
                            static_cast<std::size_t>(别名槽) < 名命中预筛->成员数() &&
                            !名命中预筛->取位(static_cast<std::size_t>(别名槽));
    if (!别名可跳过 &&
        匹配单个名字(名字池.取文本(static_cast<std::size_t>(别名槽)), 参数,
                     名字池.取特征(static_cast<std::size_t>(别名槽)), 线程序号)) {
        return 1;
    }
    // P1-22 旧源 数据库:744/:1021/:1154「文件名+别名」组合：拼「文件名 空格 别名」
    // 再匹配一次（特征取两者并集）。只支持通配符（旧源 __尝试搜索文件名和别名 首行判定）。
    // 旧源 数据库:920 明注「[文件名+别名]组合命中不看这张位图」——位图只对
    // 单名匹配生效，组合串命中不能因别名文本单独不命中而被跳过（否则「文件名 一词命中 +
    // 别名 一词命中」的组合行在位图路径下全部漏报）。
    if (参数.装配 != nullptr && 参数.装配->m_搜索类型 == 搜索类型::通配符) {
        std::string &组合名 = 线程组合名缓冲();
        组合名.clear();
        组合名.append(名字池.取文本(static_cast<std::size_t>(文件索引)));
        组合名.push_back(' ');
        组合名.append(名字池.取文本(static_cast<std::size_t>(别名槽)));
        const std::uint64_t 组合特征 =
            名字池.取特征(static_cast<std::size_t>(文件索引)) |
            名字池.取特征(static_cast<std::size_t>(别名槽));
        if (参数.装配->搜索(组合名, 组合特征, static_cast<std::size_t>(线程序号))) {
            return 1;
        }
    }
    return 0;
}

template <class 顺序源>
std::size_t 文件名搜索(const 存储::数据库内存 &内存, const 存储::名字池 &名字池,
                       平台::线程池 &池, 平台::任务组 &组,
                       const 顺序源 &查询ID数组,
                       std::vector<std::int32_t> &返回ID数组, const 文件名搜索参数 &参数,
                       const 存储::别名表 *别名) {
    const bool 走位图路径 = 走位图(查询ID数组.size(), 内存.槽数(), 内存.空闲ID数());
    std::optional<算法::位图> 名命中预筛;
    if (走位图路径 && 参数.目标 != 匹配目标类型::完整路径) {
        名命中预筛 = 建名命中位图(名字池, 池, 组, 参数);
    }
    const 算法::位图 *预筛 = 名命中预筛 ? &*名命中预筛 : nullptr;
    const 行查询函数 行查询 =
        [&内存, &名字池, &参数, 别名, 预筛](const 存储::数据库内存 &库, std::int32_t ID,
                                         std::size_t 序, int 线程序号) {
            return 文件名行回调(库, 名字池, 参数, ID, 别名, 序, 线程序号, 预筛);
        };
    std::size_t 命中 = 0;
    if (走位图路径) {
        命中 = 多线程扫描_位图(内存, 池, 组, 查询ID数组, 返回ID数组, 行查询);
    } else {
        命中 = 多线程扫描(内存, 池, 组, 查询ID数组, 返回ID数组, 行查询);
    }
    return 命中;
}

template <class 顺序源>
std::size_t 文件名搜索_带兜底(const 存储::数据库内存 &内存, const 存储::名字池 &名字池,
                              平台::线程池 &池, 平台::任务组 &组,
                              const 顺序源 &查询ID数组,
                              std::vector<std::int32_t> &返回ID数组, 文件名搜索参数 &参数,
                              并行搜索参数 &装配参数, const 存储::别名表 *别名) {
    // 旧源 :783 第一趟
    std::size_t 命中 = 文件名搜索(内存, 名字池, 池, 组, 查询ID数组, 返回ID数组, 参数, 别名);
    // :784-787 兜底门：0 命中且需要同音兜底 → 切兜底趟再扫一趟（输出覆盖首趟）
    if (命中 == 0 && 装配参数.是否需要同音兜底重扫()) {
        装配参数.进入同音兜底趟();
        命中 = 文件名搜索(内存, 名字池, 池, 组, 查询ID数组, 返回ID数组, 参数, 别名);
    }
    return 命中;
}

// 显式实例化：三种顺序源
template std::size_t 文件名搜索<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const std::vector<std::int32_t> &, std::vector<std::int32_t> &, const 文件名搜索参数 &,
    const 存储::别名表 *);
template std::size_t 文件名搜索<数组顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 数组顺序源 &, std::vector<std::int32_t> &, const 文件名搜索参数 &, const 存储::别名表 *);
template std::size_t 文件名搜索<默认序顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 默认序顺序源 &, std::vector<std::int32_t> &, const 文件名搜索参数 &,
    const 存储::别名表 *);

template std::size_t 文件名搜索_带兜底<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const std::vector<std::int32_t> &, std::vector<std::int32_t> &, 文件名搜索参数 &,
    并行搜索参数 &, const 存储::别名表 *);
template std::size_t 文件名搜索_带兜底<数组顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 数组顺序源 &, std::vector<std::int32_t> &, 文件名搜索参数 &, 并行搜索参数 &,
    const 存储::别名表 *);
template std::size_t 文件名搜索_带兜底<默认序顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 默认序顺序源 &, std::vector<std::int32_t> &, 文件名搜索参数 &, 并行搜索参数 &,
    const 存储::别名表 *);

template std::size_t 文件名搜索<阶段顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 阶段顺序源 &, std::vector<std::int32_t> &, const 文件名搜索参数 &,
    const 存储::别名表 *);
template std::size_t 文件名搜索_带兜底<阶段顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 阶段顺序源 &, std::vector<std::int32_t> &, 文件名搜索参数 &, 并行搜索参数 &,
    const 存储::别名表 *);

}  // namespace 迅捷搜::查询
