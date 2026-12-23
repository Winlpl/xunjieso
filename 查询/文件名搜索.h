// 查询/文件名搜索.h
// 旧源：搜索查询:2354 `遍历查询函数.搜索函数`（每行回调，注释「1=成功,0=失败,-1=停止」）
//       :2455-2492 文件名分支：从行里读 文件名索引 → 取长度/特征/文本指针（注释「按顺序读取, 更快呢」）
//                   → 调 搜索(...) → 未命中且在非路径模式、别名功能开启时，用别名再匹配一次
//       :2550 `名称_取后缀点`（匹配目标切片用，UTF-8 续字节恒 >= 0x80，反向找 '.' 安全）
//       :2434-2453 路径分支：路径特征预筛 → 拷贝完整路径 → 整路匹配
//
// 本层支持「完整路径 / 完整文件名 / 主文件名 / 扩展名」四种匹配目标。
// 完整路径按父链拼串（索引/路径拼接.cpp），并在拼串前做路径特征预筛（D-085 已复刻）。
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "../查询/多重搜索解析.h"
#include "../算法/位图.h"
#include "../算法/文本特征.h"
#include "../匹配/匹配掩码.h"
#include "../匹配/通配内核.h"
#include "../平台/线程池.h"
#include "../存储/别名表.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "搜索执行.h"

namespace 迅捷搜::查询 {

// 旧源 :2369 每 16383 次（位与(当前索引, 16383) == 0）做一次放弃检查与进度通知
inline constexpr std::size_t 任务检查间隔 = 16383;

// 搜索任务控制：放弃标志 + 进度通知。
// 放弃是跨线程可见的原子量；进度通知是调用方回调（为空则跳过，省掉一次间接调用）。
// 行回调返回 -1 表示停止，扫描层据此取消整个任务组（平台::任务组::停止执行）。
struct 搜索任务控制 {
    std::atomic<bool> 已放弃{false};
    std::function<void(std::int32_t ID)> 进度通知{};
};

// 旧源 自定义参数_当前选中类型（调用方局部快照，逐行免锁读）。
// 文件类型字段是 1 字节 → 256 个取值，位图一位一类型。
struct 类型筛选 {
    static constexpr std::size_t 类型数 = 256;

    算法::位图 选中{类型数, true};
    bool 全部选中 = true;

    void 全选() noexcept {
        选中.重置(类型数, true);
        全部选中 = true;
    }
    void 全不选() noexcept {
        选中.重置(类型数, false);
        全部选中 = false;
    }
    void 置(std::uint8_t 类型, bool 值 = true) noexcept {
        if (全部选中) {
            // 从「全部」切换到「勾选若干」：先清空再置位，否则其余 255 位仍是 1，
            // 表现为「只勾了一个却什么都命中」。
            选中.重置(类型数, false);
            全部选中 = false;
        }
        选中.置位(类型, 值);
    }
    // 旧源 :2405「不是"全部" 才需要筛选」
    [[nodiscard]] bool 是否选中全部() const noexcept { return 全部选中; }
    // 旧源 :2407 当前选中类型.取值(文件类型) —— 是集合判定，不是相等
    [[nodiscard]] bool 取值(std::uint8_t 类型) const noexcept {
        return 全部选中 || (类型 < 类型数 && 选中.取位(类型));
    }
};

// 前置声明：装配版参数（旧源 并行搜索参数）——完整定义在 搜索参数.h
class 并行搜索参数;

// 旧源 并行搜索参数 在「文件名匹配」上的最小切片
struct 文件名搜索参数 {
    std::string_view 模式{};                       // 已规范化的搜索词（UTF-8）
    std::uint32_t 掩码 = 匹配::搜索端默认掩码;     // 搜索端默认掩码（xunjieso.h:366-380 十位）
    匹配目标类型 目标 = 匹配目标类型::完整文件名;  // 自动/完整路径/完整文件名/主文件名/扩展名
    bool 要片段 = false;                           // 只需要判定时关掉，省一趟贪心定位
    bool 别名功能开启 = true;                      // 旧源 :2468 搜索参数.m_别名功能开启
    const 类型筛选 *选中类型 = nullptr;            // nullptr 或 全部选中 → 跳过类型筛选
    // 旧源 搜索函数 内的特征预筛：文件名建池时已算好特征，这里先做集合包含判定，
    // 必定不命中就直接跳过，省掉整串匹配。0 表示不预筛（调用方未算）。
    std::uint64_t 模式特征 = 0;
    // 旧源 :2369 每 16383 次检查一次放弃 / 发进度；nullptr 表示不检查
    const 搜索任务控制 *任务 = nullptr;
    // 旧源 搜索查询:2369-2385：同一个检查点里调用 XJS_RESULT_EVENT_PROCESS，
    // 返回 -1=丢弃本轮，1=停止但保留已搜结果（STOP_KEEP），0=继续。
    std::function<int(std::size_t 当前索引, std::int32_t ID)> 过程通知;
    bool *过程保留停止 = nullptr;
    bool *过程丢弃停止 = nullptr;
    // 装配版（旧源 :2616 遍历查询函数.搜索 的完整口径：通配=条件匹配器 OR组×AND项，
    // 正则=PCRE2 每线程槽）。非空时切片后交 装配->搜索() 判定，本结构的 模式/掩码 不再使用。
    const 并行搜索参数 *装配 = nullptr;
    // D-317 路径锚定预筛：只在“通配符路径模式”下由 搜索函数 填。
    // 位图=锚目录子树的 ID 集合；它只是过滤器，候选源仍保持默认查询序/排序候选序，
    // 因此不会像旧的“路径候选替换”那样把结果顺序改成子树 DFS 序。
    // 全命中=模式在锚目录下只剩 * / **（子树内任何非锚路径都必然匹配），可跳过拼完整路径。
    const 算法::位图 *路径候选位图 = nullptr;
    bool 路径候选全命中 = false;
    // 路径锚点为目录前缀且余下模式为「* + 纯 ASCII 无通配后缀」时，锚子树内行等价于
    // 匹配文件名尾后缀（前导 * 可吞掉所有目录层），可直接判文件名，免去拼完整路径。
    // 空=未启用；掩码与查询一致，保证拼音/全半角等容错口径不变。
    std::string 路径尾部模式;
    std::string 路径尾部后缀;  // 路径尾部模式的 "*" 之后纯 ASCII 后缀（快速 ASCII 比较用）
    std::uint32_t 路径尾部掩码 = 匹配::搜索端默认掩码;
};

// 对单个文件名做一次匹配（按 匹配目标 切片；装配参数非空时交其判定）。
// 文本特征=名字池特征（装配路径的条件匹配器组级预筛用，0=无特征退化为真实匹配）。
// 完整路径模式返回 false：要拼父链，文件名行回调 里单走一条分支。
bool 匹配单个名字(std::string_view 名, const 文件名搜索参数 &参数,
                  std::uint64_t 文本特征 = 0, int 线程序号 = 0);

// 旧源 :2455-2492 的文件名分支（含 :2468-2488 别名回退）。
// 全程 string_view：名字池取文本零拷贝，通配内核吃 string_view，中间不构造 std::string。
// 别名表可为 nullptr（表不存在或未加载时按无别名处理）。
// 名命中预筛：旧源 数据库:863-938 两段扫描的第一段结果。
// 非空时位图位=1 表示该名字已通过同一匹配参数；为 0 的行可跳过整串匹配。
// 调用方保证位图覆盖名字池槽位；nullptr = 不预筛（稀疏路径/路径模式）。
std::int32_t 文件名行回调(const 存储::数据库内存 &内存, const 存储::名字池 &名字池,
                           const 文件名搜索参数 &参数, std::int32_t ID,
                           const 存储::别名表 *别名 = nullptr, std::size_t 查询序号 = 0,
                           int 线程序号 = 0, const 算法::位图 *名命中预筛 = nullptr);

// 端到端：查询数组 + 并行扫描（稀疏直查 / 位图回填按密度自动选）→ 命中 ID
// 顺序源模板同 多线程扫描：std::vector 与 数组顺序源 / 默认序顺序源 都可用，
// 现有调用点无需改动；定义在 .cpp，末尾显式实例化三种源。
template <class 顺序源>
std::size_t 文件名搜索(const 存储::数据库内存 &内存, const 存储::名字池 &名字池,
                       平台::线程池 &池, 平台::任务组 &组,
                       const 顺序源 &查询ID数组,
                       std::vector<std::int32_t> &返回ID数组, const 文件名搜索参数 &参数,
                       const 存储::别名表 *别名 = nullptr);

// 旧源 数据库:771-790 `多线程查询_文件名_缓存友好EX` 的两趟外壳：
// 单趟 0 命中且 参数.装配.是否需要同音兜底重扫() → 进入同音兜底趟 再扫一趟
//（两趟输出数组/参数全同，重扫覆盖首趟）。多重搜索链各阶段直调单趟（文件名搜索），不走本函数。
template <class 顺序源>
std::size_t 文件名搜索_带兜底(const 存储::数据库内存 &内存, const 存储::名字池 &名字池,
                              平台::线程池 &池, 平台::任务组 &组,
                              const 顺序源 &查询ID数组,
                              std::vector<std::int32_t> &返回ID数组, 文件名搜索参数 &参数,
                              并行搜索参数 &装配参数, const 存储::别名表 *别名 = nullptr);

extern template std::size_t 文件名搜索<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const std::vector<std::int32_t> &, std::vector<std::int32_t> &, const 文件名搜索参数 &,
    const 存储::别名表 *);
extern template std::size_t 文件名搜索<数组顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 数组顺序源 &, std::vector<std::int32_t> &, const 文件名搜索参数 &, const 存储::别名表 *);
extern template std::size_t 文件名搜索<默认序顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 默认序顺序源 &, std::vector<std::int32_t> &, const 文件名搜索参数 &,
    const 存储::别名表 *);

extern template std::size_t 文件名搜索_带兜底<std::vector<std::int32_t>>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const std::vector<std::int32_t> &, std::vector<std::int32_t> &, 文件名搜索参数 &,
    并行搜索参数 &, const 存储::别名表 *);
extern template std::size_t 文件名搜索_带兜底<数组顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 数组顺序源 &, std::vector<std::int32_t> &, 文件名搜索参数 &, 并行搜索参数 &,
    const 存储::别名表 *);
extern template std::size_t 文件名搜索_带兜底<默认序顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 默认序顺序源 &, std::vector<std::int32_t> &, 文件名搜索参数 &, 并行搜索参数 &,
    const 存储::别名表 *);

extern template std::size_t 文件名搜索<阶段顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 阶段顺序源 &, std::vector<std::int32_t> &, const 文件名搜索参数 &,
    const 存储::别名表 *);
extern template std::size_t 文件名搜索_带兜底<阶段顺序源>(
    const 存储::数据库内存 &, const 存储::名字池 &, 平台::线程池 &, 平台::任务组 &,
    const 阶段顺序源 &, std::vector<std::int32_t> &, 文件名搜索参数 &, 并行搜索参数 &,
    const 存储::别名表 *);

}  // namespace 迅捷搜::查询
