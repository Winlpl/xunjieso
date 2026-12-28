// 查询/SQL聚合分组.cpp
// SQL 聚合分组入口：窄化候选 → 预扫/分组键块 → 并行填键 → 建上下文交给
// SQL聚合执行.cpp 的六条路径。与执行主文件分开，避免 SQL执行.cpp 继续膨胀。
#include "SQL聚合执行.h"
#include "SQL执行公共.h"
#include "SQL执行窄化.h"
#include "文件名搜索.h"

#include "../SQL/聚合.h"
#include "../SQL/数据库行取值.h"
#include "../SQL/谓词.h"
#include "../结果/搜索结果集.h"
#include "../工具/摘要.h"
#include "../平台/线程池.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace 迅捷搜::查询 {

// 大小唯一预过滤的安全边界：只认 COUNT(*) 且该 HAVING 条件明确排除“单行组”。
// 一个大小只出现一次，说明该文件不可能和别的文件同内容（同内容必同大小），
// 它的 MD5 组最多 1 行；只有 HAVING 会把这个单行组筛掉时，跳过读正文才是等价变换。
static bool 单成员组被HAVING排除(const SQL::聚合计划 &计划) {
    SQL::比较运算 运算 = SQL::比较运算::等于;
    std::int64_t 值 = 0;
    int 索引 = -1;
    if (!单一计数HAVING(计划, 运算, 值, 索引)) return false;
    if (索引 < 0 || static_cast<std::size_t>(索引) >= 计划.聚合.size()) return false;
    // 单行组的 COUNT(*) = 1。未知运算不跳过（宁可多读，不能少读）。
    switch (运算) {
        case SQL::比较运算::等于: return 1 != 值;
        case SQL::比较运算::不等于: return 1 == 值;
        case SQL::比较运算::小于: return !(1 < 值);
        case SQL::比较运算::小于等于: return !(1 <= 值);
        case SQL::比较运算::大于: return !(1 > 值);
        case SQL::比较运算::大于等于: return !(1 >= 值);
        default: return false;
    }
}

// 只有「单列 GROUP BY MD5(FileContent) + HAVING 排除单行组 + WHERE 不读正文」时可做：
// 先用索引里的文件大小做 32 位分桶统计候选，桶内只有一个成员时不读盘；
// 多成员桶仍照原路径算 MD5（碰撞只会多读，不会漏读）。
static bool 可按大小跳过单成员组(const 并行搜索参数 &参数) {
    const SQL::聚合计划 &计划 = 参数.m_SQL聚合;
    if (计划.分组.size() != 1 || 计划.分组[0].函数 != SQL::分组函数::MD5 ||
        计划.分组[0].列 != SQL::列类型::文件内容) {
        return false;
    }
    if (参数.m_SQL编译.条件 == nullptr || 条件含文件内容(*参数.m_SQL编译.条件)) {
        return false;  // 预扫 WHERE 本身不能读正文
    }
    return 单成员组被HAVING排除(计划);
}

// 表达式分组键统一由 SQL::求值表达式 计算（列/标量函数/CASE 同一棵树）；
// 这里不再为“首字母/大小区间”保留业务分支。

// D-236：数值/时间列的单列分组键（键 = 列整数值，经哈希稠密组，键域无界）。
// 让 GROUP BY Size/ModTime 走紧凑路径——否则每候选行背一个 104B 的 分组键结果
// （4.7M 行 ≈ 489MB 瞬态）。父目录ID 可能 -1（根行）排除；文件内容列排除（逐行读内容昂贵）。
// 文件类型是文本列（展示用类型名），不能走数值键：`取整数分组键` 对文本列返回 -1，
// 会把 GROUP BY FileType 的每一行都当无效键丢掉（静默 0 组）。
// 自定义字段作分组键时的文本键：浮点保留完整精度，整数十进制；文本列仍走原文本分支。
std::string 自定义分组键文本(const SQL::数据库行取值 &行, SQL::列类型 列) {
    if (SQL::是自定义列(列)) {
        const std::int32_t 类型 = SQL::自定义列类型值(列);
        if (类型 == 5 || 类型 == 6) {
            double 值 = 行.取浮点(列);
            if (值 == 0.0) 值 = 0.0;  // SQL 中 -0.0 与 0.0 同值，分组键不得拆成两组
            char 缓冲[64];
            const auto 结果 = std::to_chars(缓冲, 缓冲 + sizeof(缓冲), 值,
                                            std::chars_format::general,
                                            std::numeric_limits<double>::max_digits10);
            if (结果.ec == std::errc()) return std::string(缓冲, 结果.ptr);
            return "0";
        }
    }
    return std::to_string(行.取整数(列));
}

bool 支持数值分组键(SQL::列类型 列) {
    switch (列) {
        case SQL::列类型::是否为目录:
        case SQL::列类型::文件大小:
        case SQL::列类型::文件评分:
        case SQL::列类型::文件属性:
        case SQL::列类型::ID:
        case SQL::列类型::文件编号:
        case SQL::列类型::层数:
        case SQL::列类型::修改时间:
        case SQL::列类型::创建时间:
        case SQL::列类型::访问时间:
        case SQL::列类型::子树文件数:
        case SQL::列类型::子树目录数:
        case SQL::列类型::子树条目数:
        case SQL::列类型::直接子文件数:
        case SQL::列类型::直接子目录数:
            return true;
        default:
            return false;
    }
}
bool SQL执行聚合分组(并行搜索参数 &参数, const SQL执行环境 &环境,
                     const std::vector<std::int32_t> &原始候选ID数组, SQL::SQL输出列表 &输出,
                     std::vector<std::vector<SQL::聚合累加器>> *组累加器) {
    if (参数.m_SQL编译.条件 == nullptr || 环境.库 == nullptr || 环境.名字池 == nullptr) {
        return false;
    }
    if (组累加器 != nullptr) 组累加器->clear();
    输出.分组数组.clear();
    // ORDER BY + LIMIT 的分组会在后处理里裁到前 K 组；组统计延迟到裁剪后只算
    // 最终保留的组，避免为百万个最终不可见的分组各累加 22 项统计。
    输出.延迟组统计 = !参数.m_SQL聚合.分组.empty() &&
                       参数.m_SQL计划.限制数量 >= 0 && !参数.m_SQL计划.排序.empty();
    bool 全库候选 = 原始候选ID数组.empty() && 参数.m_SQL空候选表示全库;
    // 无 GROUP BY 的聚合恒输出 1 行（无匹配行 count=0 等），空候选不能早退成 0 行。
    const bool 全局无分组聚合 = 参数.m_SQL聚合.是否聚合查询 && 参数.m_SQL聚合.分组.empty();
    if (原始候选ID数组.empty() && !全库候选 && !全局无分组聚合) {
        return true;
    }
    // 与普通 SQL 扫描同口径先做索引窄化：Path/ParentPath/id/文件名 谓词能把候选收窄后，
    // GROUP BY 不再全表扫；WHERE 仍在阶段1全量复验。顶层全库同样尝试窄化，
    // 无约束可窄时才退回直接块扫槽位。
    // D-232：指针语义——无约束可窄时零拷贝直用原候选。
    std::vector<std::int32_t> 收窄存储;
    const std::vector<std::int32_t> *收窄 = &原始候选ID数组;
    if (全库候选) {
        if (尝试窄化全库(*参数.m_SQL编译.条件, *环境.库, *环境.名字池, 环境.根表, 环境.子链,
                        收窄存储, 环境.池, 环境.组)) {
            全库候选 = false;
            收窄 = &收窄存储;
            if (收窄->empty() && !全局无分组聚合) {
                return true;
            }
        }
    } else {
        收窄 = 尝试窄化(*参数.m_SQL编译.条件, 原始候选ID数组, *环境.库, *环境.名字池,
                         环境.根表, 环境.子链, 环境.池, 环境.组, 收窄存储);
        if (收窄->empty() && !全局无分组聚合) {
            return true;
        }
    }
    const std::size_t 候选数量 =
        全库候选 ? 环境.库->槽数() : 收窄->size();
    // D-237：紧凑键数组的"该行未产出键"哨兵。必须与真实键域（含负值）不相交——
    // 旧 -2 哨兵在允许负键后会把 WHERE 淘汰行当成分组 -2 的成员（实测 t2 输出乱序成员）。
    constexpr std::int64_t 无效分组键 = std::numeric_limits<std::int64_t>::min();
    auto 取候选ID = [&](std::size_t 序) -> std::int32_t {
        return 全库候选 ? static_cast<std::int32_t>(序) : (*收窄)[序];
    };
    const SQL::聚合计划 &计划 = 参数.m_SQL聚合;
    if (计划.分组.empty() && 计划.聚合.empty()) {
        return true;  // 非聚合查询无分组输出
    }
    const bool 省略聚合累加器 = 可省略聚合累加器(计划);

    const SQL::谓词 *条件 = 参数.m_SQL编译.条件.get();
    // D-236：数值/时间列单列分组并入整数键紧凑路径（键 = 列整数值，经哈希稠密组）。
    // 表达式键（首字母/条件）不是列值，不能走整数键：名字池槽号会被当成“首字母”。
    // 文件类型是文本列，但展示名称由类型字节经筛选器决定（仅 256 种）。这里把
    // 同显示名的类型字节归到同一个规范键，仍按文本名分组；空筛选器时全部跳过，
    // 与通用文本分组完全同口径，同时避免每行构造 104B 分组键结果。
    const bool 文件类型单键分组 = 计划.分组.size() == 1 &&
                                  计划.分组[0].函数 == SQL::分组函数::无 &&
                                  计划.分组[0].是裸列() &&
                                  计划.分组[0].列 == SQL::列类型::文件类型;
    std::array<std::uint16_t, 256> 文件类型规范键{};
    文件类型规范键.fill(0xFFFFu);
    if (文件类型单键分组 && 环境.筛选器 != nullptr) {
        // 一次共享读锁下复制 256 项名称快照，避免逐类型加锁期间配置热更新
        // 导致同一查询拿到混合代次名称、破坏“同显示名合并”的分组口径。
        std::array<std::string, 256> 类型名表;
        环境.筛选器->复制类型名称表(类型名表);
        for (std::size_t 类型 = 0; 类型 < 类型名表.size(); ++类型) {
            const std::string &名称 = 类型名表[类型];
            if (名称.empty()) continue;
            std::uint16_t 规范 = 0xFFFFu;
            for (std::size_t 之前 = 0; 之前 < 类型; ++之前) {
                if (文件类型规范键[之前] != 0xFFFFu && 类型名表[之前] == 名称) {
                    规范 = static_cast<std::uint16_t>(之前);
                    break;
                }
            }
            if (规范 == 0xFFFFu) 规范 = static_cast<std::uint16_t>(类型);
            文件类型规范键[类型] = 规范;
        }
    }
    const bool 整数键模式 = 计划.分组.size() == 1 &&
                           ((计划.分组[0].函数 == SQL::分组函数::无 &&
                             支持整数分组键(计划.分组[0].列)) ||
                            (计划.分组[0].函数 == SQL::分组函数::无 &&
                             支持数值分组键(计划.分组[0].列)) ||
                            文件类型单键分组);
    const bool 紧凑单键模式 =
        计划.分组.size() == 1 && 计划.分组[0].函数 == SQL::分组函数::无 &&
        (整数键模式 || 文本列可稳定视图(计划.分组[0].列));
    // 键槽界：只有「文件名」的键是名字池槽号（< 名字池成员数），可走稀疏直索引。
    // 父名称/父路径/根目录的键是行 ID（值域是库槽数，不是名字池成员数），
    // 旧实现误把名字池成员数当上界，父行 ID ≥ 成员数的行会被整行丢弃（GROUP BY 静默少组）。
    // 行 ID 键改走无界哈希后端（计数表 键槽界=false），不丢行；数值/时间键同样哈希。
    const bool 键槽界模式 = 计划.分组.size() == 1 && 计划.分组[0].列 == SQL::列类型::文件名;
    // 数值/时间列的单列分组也走整数键（哈希后端），键域无界。
    // 紧凑计数表只有「计数」一个标量，能直接承接 HAVING 的唯一形态：
    // HAVING 被测聚合就是 SELECT 里唯一的 COUNT(*)。其他聚合/多聚合仍走泛型。
    SQL::比较运算 计数HAVING运算 = SQL::比较运算::等于;
    std::int64_t 计数HAVING值 = 0;
    bool HAVING可紧凑计数 = true;
    if (计划.HAVING != nullptr) {
        int 计数索引 = -1;
        HAVING可紧凑计数 = 单一计数HAVING(计划, 计数HAVING运算, 计数HAVING值, 计数索引) &&
                          计数索引 == 0 && 计划.聚合.size() == 1;
        if (HAVING可紧凑计数 &&
            (计划.聚合[0].函数 != SQL::聚合函数::计数 || !计划.聚合[0].目标为星号 ||
             计划.聚合[0].是否DISTINCT || 计划.聚合[0].过滤条件 != nullptr)) {
            HAVING可紧凑计数 = false;
        }
    }
    // 计数 HAVING 的求值实现在 SQL聚合执行_紧凑计数.cpp（紧凑计数执行器），
    // 本文件只用 HAVING可紧凑计数 作门控；此处不再保留未使用的副本。
    // 纯 COUNT(*) 的单列整数分组 + ORDER BY/LIMIT：只建紧凑计数表，最终 K 组再
    // 物化为完整分组对象。覆盖全盘 GROUP BY FName 这类“几乎每个键唯一”的查询。
    bool 按分组键文本排序 = !参数.m_SQL计划.排序.empty() && 计划.分组.size() == 1 &&
                            计划.分组[0].函数 == SQL::分组函数::无 &&
                            计划.分组[0].列 == SQL::列类型::文件名;
    for (const SQL::排序项 &键 : 参数.m_SQL计划.排序) {
        if (键.按聚合值 || 键.列 != SQL::列类型::文件名) {
            按分组键文本排序 = false;
            break;
        }
    }
    auto 排序键匹配单一聚合 = [&](const SQL::排序项 &键) {
        if (!键.按聚合值) return !SQL::是否文本列(键.列);
        if (键.聚合索引 >= 0 &&
            static_cast<std::size_t>(键.聚合索引) < 参数.m_SQL聚合.聚合.size()) {
            const SQL::聚合项 &项 = 参数.m_SQL聚合.聚合[static_cast<std::size_t>(键.聚合索引)];
            return 项.过滤条件 == nullptr && 项.是否DISTINCT == 键.聚合是否DISTINCT;
        }
        for (const SQL::聚合项 &项 : 参数.m_SQL聚合.聚合) {
            if (项.函数 != 键.聚合) continue;
            if (项.目标为星号 != 键.聚合目标为星号) continue;
            if (!键.聚合目标为星号 && 项.目标列 != 键.聚合目标列) continue;
            if (项.是否DISTINCT != 键.聚合是否DISTINCT) continue;
            if (项.过滤条件 != nullptr) continue;
            return true;
        }
        return false;
    };
    bool 排序键可紧凑 = true;  // 无 ORDER BY 时无需比较器，天然可走紧凑路径
    for (const SQL::排序项 &键 : 参数.m_SQL计划.排序) {
        if (!排序键匹配单一聚合(键)) 排序键可紧凑 = false;
    }
    if (按分组键文本排序) 排序键可紧凑 = true;
    // D-236：紧凑计数/多聚合放宽"必须带 LIMIT"——扫描内存收益（8B/行 vs 104B/行）
    // 与 LIMIT 无关，无 LIMIT 时末端全量物化组对象（K=全部组），行为同口径。
    /* MAXLEN/MINLEN/…FILE 是 b180 新增的文本长度聚合，只有泛型累加器支持；
       紧凑计数/多聚合只存整数，不能走。 */
    auto 是长度聚合 = [](SQL::聚合函数 f) {
        return f == SQL::聚合函数::最大长度 || f == SQL::聚合函数::最小长度 ||
               f == SQL::聚合函数::最大长度文件 || f == SQL::聚合函数::最小长度文件;
    };
    // 紧凑路径只存整数标量：非 COUNT(*) 的聚合目标必须是内置非文本/非自定义列。
    // 文本 MIN/MAX 结果不是整数；自定义列可 NULL 且可能带浮点，必须走泛型累加器。
    auto 目标可紧凑整数聚合 = [](const SQL::聚合项 &项) {
        if (项.目标为星号) return false;
        return !SQL::是否文本列(项.目标列) && !SQL::是自定义列(项.目标列);
    };
    const bool 紧凑计数模式 =
        紧凑单键模式 && 整数键模式 && 排序键可紧凑 &&
        HAVING可紧凑计数 && 参数.m_SQL聚合.是否DISTINCT == false &&
        参数.m_SQL聚合.聚合.size() == 1 &&
        参数.m_SQL聚合.聚合[0].函数 != SQL::聚合函数::无 &&
        !是长度聚合(参数.m_SQL聚合.聚合[0].函数) &&
        (参数.m_SQL聚合.聚合[0].函数 == SQL::聚合函数::计数
             ? 参数.m_SQL聚合.聚合[0].目标为星号
             : 目标可紧凑整数聚合(参数.m_SQL聚合.聚合[0])) &&
        !参数.m_SQL聚合.聚合[0].是否DISTINCT &&
        参数.m_SQL聚合.聚合[0].过滤条件 == nullptr;
    bool 多聚合可紧凑 = 参数.m_SQL聚合.聚合.size() >= 2 && 参数.m_SQL聚合.聚合.size() <= 4;
    if (多聚合可紧凑) {
        for (const SQL::聚合项 &项 : 参数.m_SQL聚合.聚合) {
            if (项.函数 == SQL::聚合函数::无 || 项.是否DISTINCT ||
                项.过滤条件 != nullptr ||
                (项.函数 == SQL::聚合函数::计数 ? !项.目标为星号 : 项.目标为星号) ||
                是长度聚合(项.函数)) {
                多聚合可紧凑 = false;
                break;
            }
            // COUNT(列)/SUM/AVG/MIN/MAX 的目标：文本列（MIN/MAX 结果为文本、空串语义）
            // 与自定义列（可 NULL、浮点小数）都不能用紧凑整数状态表达。
            if (!项.目标为星号 &&
                (SQL::是否文本列(项.目标列) || SQL::是自定义列(项.目标列))) {
                多聚合可紧凑 = false;
                break;
            }
        }
    }
    const bool 紧凑多聚合模式 =
        紧凑单键模式 && 整数键模式 && 排序键可紧凑 &&
        参数.m_SQL聚合.HAVING == nullptr && 参数.m_SQL聚合.是否DISTINCT == false &&
        多聚合可紧凑;
    const bool 紧凑纯键模式 =
        紧凑单键模式 && 整数键模式 && 键槽界模式 && 按分组键文本排序 &&
        参数.m_SQL聚合.HAVING == nullptr && 参数.m_SQL聚合.是否DISTINCT == false &&
        参数.m_SQL聚合.聚合.empty() && 参数.m_SQL计划.限制数量 >= 0;
    // 紧凑计数/多聚合路径不内联并入组统计（轻量组无 22 项统计），但物化时已填组成员，
    // 统一延迟到后处理按成员补算（补算字段与内联并入完全一致，且这两模式门控非 DISTINCT）。
    // 否则无 ORDER BY+LIMIT 时 延迟组统计=false → 组统计恒零（GROUP BY IsDir + COUNT(*)）。
    if (!参数.m_SQL聚合.分组.empty() && (紧凑计数模式 || 紧凑多聚合模式)) {
        输出.延迟组统计 = true;
    }
    // 旧源 后处理_填充聚合输出字段：每个成员 ID 输出一行（聚合值在组内逐行重复），
    // 因此所有分组都必须保留全部成员；纯聚合查询也不例外。
    const std::size_t 块大小 = 16384;
    const std::size_t 块数 = (候选数量 + 块大小 - 1) / 块大小;
    std::vector<std::vector<分组键结果>> 块键(块数);
    std::vector<紧凑单键块> 紧凑块;
    const bool 全局无分组 = 计划.分组.empty();
    std::vector<std::vector<std::uint8_t>> 全局有效块;
    if (全局无分组) 全局有效块.resize(块数);
    // D-469：全局无分组且仅 COUNT(*)（无 HAVING）时，阶段1 过滤 WHERE 的同一趟并行
    // 顺手累加按块统计，聚合_全局无分组 按块序合并后跳过第二遍串行扫行。
    const bool 全局并行统计 =
        全局无分组 && 省略聚合累加器 && 环境.池 != nullptr && 环境.组 != nullptr && 块数 > 1;
    const bool 全局统计需明细 = !输出.延迟组统计 && !参数.m_SQL聚合.紧凑聚合输出;
    std::vector<全局块统计> 全局块统计数组;
    if (全局并行统计) 全局块统计数组.resize(块数);
    if (紧凑单键模式) 紧凑块.resize(块数);

    // 专用执行进度的分母/读正文标记：GROUP BY MD5(FileContent) 的读盘在阶段1，
    // 但该查询是聚合，SQL可增量提交=false，不会触发 PARTIAL；这里独立上报。
    bool 分组读正文 = false;
    for (const SQL::分组项 &项 : 计划.分组) {
        if (项.列 == SQL::列类型::文件内容) {
            分组读正文 = true;
            break;
        }
    }
    if (!分组读正文) {
        for (const SQL::聚合项 &项 : 计划.聚合) {
            if (!项.目标为星号 && 项.目标列 == SQL::列类型::文件内容) {
                分组读正文 = true;
                break;
            }
            if (项.过滤条件 != nullptr && 条件含文件内容(*项.过滤条件)) {
                分组读正文 = true;
                break;
            }
        }
    }
    const bool 读正文 = 条件含文件内容(*条件) || 分组读正文;
    const bool 报进度 = 读正文 && 环境.结果对象 != nullptr && 环境.结果对象->有进度回调();
    std::atomic<std::size_t> 已处理候选{0};
    const auto 记一行进度 = [&]() {
        if (!报进度) return;
        const std::size_t 完成 = 已处理候选.fetch_add(1, std::memory_order_relaxed) + 1;
        if (完成 % SQL进度步长 == 0) {
            报告SQL执行进度(环境, 参数, 完成, 候选数量, true);
        }
    };

    // 文件大小唯一预过滤（2026-11-25）：GROUP BY MD5(FileContent) + HAVING 排除单行组时，
    // 先用索引的 Size 统计候选。大小只出现一次 → 该成员不可能与别的文件同内容，
    // 其 MD5 组最多 1 行、注定被 HAVING 筛掉，阶段1无需读正文。
    // 只存 32 位大小指纹（4.7M 候选约 19MB）：同内容必同大小→同指纹；桶内只有一个
    // 就必无同大小候选，可安全跳过。不同大小碰撞同一指纹只会保守多读，不会少读。
    const bool 可按大小跳过 = 可按大小跳过单成员组(参数) && 环境.库->有文件大小字段();
    std::vector<std::uint32_t> 重复大小指纹;
    if (可按大小跳过) {
        std::vector<std::uint32_t> 候选大小指纹;
        候选大小指纹.reserve(候选数量);
        SQL::数据库行取值 &预扫行 = 取SQL线程行(环境);
        for (std::size_t 序 = 0; 序 < 候选数量; ++序) {
            if ((序 & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) return false;
            const std::int32_t ID = 取候选ID(序);
            if (!环境.库->取有效行地址(ID)) continue;
            预扫行.置ID(ID);
            if (SQL::求值(*条件, 预扫行)) {
                候选大小指纹.push_back(static_cast<std::uint32_t>(环境.库->取文件大小(ID)));
            }
        }
        std::sort(候选大小指纹.begin(), 候选大小指纹.end());
        for (std::size_t i = 0; i < 候选大小指纹.size();) {
            std::size_t j = i + 1;
            while (j < 候选大小指纹.size() && 候选大小指纹[j] == 候选大小指纹[i]) ++j;
            if (j - i > 1) 重复大小指纹.push_back(候选大小指纹[i]);
            i = j;
        }
        std::vector<std::uint32_t>().swap(候选大小指纹);  // 预扫峰值内存只留在统计阶段
    }

    // 阶段1：并行过滤 WHERE + 计算分组键。内容 MD5 的读盘也在这里并行；
    // 阶段2 建组：路径父键直出按组键哈希并行、组顺序不承诺首次出现序；
    // 其余聚合仍串行建组，组创建顺序按候选顺序，结果可复现。
    auto 取分组整数键 = [&](SQL::数据库行取值 &行, std::int32_t ID,
                             SQL::列类型 列) -> std::int64_t {
        if (列 == SQL::列类型::文件类型) {
            if (!文件类型单键分组 || 环境.筛选器 == nullptr) return 无效分组键;
            const auto 类型 = static_cast<std::uint8_t>(环境.库->取文件类型(ID));
            const std::uint16_t 规范 = 文件类型规范键[类型];
            return 规范 == 0xFFFFu ? 无效分组键 : static_cast<std::int64_t>(规范);
        }
        return 行.取整数分组键(列);
    };
    auto 处理块 = [&](std::size_t 块号) {
        const std::size_t 起 = 块号 * 块大小;
        const std::size_t 止 = std::min(起 + 块大小, 候选数量);
        if (全局无分组) {
            auto &有效 = 全局有效块[块号];
            有效.assign(止 - 起, std::uint8_t{0});
            SQL::数据库行取值 &行 = 取SQL线程行(环境);
            for (std::size_t i = 起; i < 止; ++i) {
                if (报进度) 记一行进度();
                const std::int32_t ID = 取候选ID(i);
                if (!环境.库->取有效行地址(ID)) continue;
                行.置ID(ID);
                if (!SQL::求值(*条件, 行)) continue;
                有效[i - 起] = 1;
                if (全局并行统计) 全局统计_并入行(全局块统计数组[块号], 行, ID, 全局统计需明细);
            }
            return;
        }
        if (紧凑单键模式) {
            auto &紧凑 = 紧凑块[块号];
            if (整数键模式) {
                紧凑.整数键.assign(止 - 起, 无效分组键);
            } else {
                紧凑.文本键.assign(止 - 起, std::string_view{});
            }
            SQL::数据库行取值 &行 = 取SQL线程行(环境);
            const SQL::分组项 &项 = 计划.分组[0];
            for (std::size_t i = 起; i < 止; ++i) {
                if (报进度) 记一行进度();
                const std::int32_t ID = 取候选ID(i);
                if (!环境.库->取有效行地址(ID)) continue;
                行.置ID(ID);
                if (!SQL::求值(*条件, 行)) continue;
                if (整数键模式) {
                    const std::int64_t 键 = 取分组整数键(行, ID, 项.列);
                    // 文件名/扩展名等文本键的 -1 是"无槽"，必须丢；父名称/父路径的 -1 是
                    // 父链到顶（盘符根）的合法键，组文本为空串，丢它会让根行整行消失。
                    if (键 < 0 && SQL::是否文本列(项.列) &&
                        项.列 != SQL::列类型::父名称 && 项.列 != SQL::列类型::父路径) continue;
                    紧凑.整数键[i - 起] = 键;
                } else {
                    const std::string_view 键 = 行.取文本(项.列);
                    if (键.empty()) continue;
                    紧凑.文本键[i - 起] = 键;
                }
            }
            return;
        }
        auto &键列 = 块键[块号];
        键列.resize(止 - 起);
        SQL::数据库行取值 &行 = 取SQL线程行(环境);
        for (std::size_t i = 起; i < 止; ++i) {
            if (报进度) 记一行进度();
            const std::int32_t ID = 取候选ID(i);
            if (!环境.库->取有效行地址(ID)) continue;
            行.置ID(ID);
            if (!SQL::求值(*条件, 行)) continue;
            分组键结果 &结果 = 键列[i - 起];
            结果.有效 = true;
            if (计划.分组.empty()) continue;

            if (整数键模式) {
                const SQL::分组项 &项 = 计划.分组[0];
                if (项.函数 == SQL::分组函数::DATE_TRUNC) {
                    // 旧源 JieDuanShiJianChuo 吃原始 1601 秒（内部换算本地民用取界）
                    结果.整数键 = SQL::截断时间秒(行.取时间原始秒(项.列), 项.单位);
                } else {
                    结果.整数键 = 取分组整数键(行, ID, 项.列);
                }
                if (结果.整数键 < 0 && 项.函数 == SQL::分组函数::无 && SQL::是否文本列(项.列)) {
                    结果.有效 = false;
                }
                continue;
            }

            if (计划.分组.size() == 1) {
                const SQL::分组项 &项 = 计划.分组[0];
                if (项.函数 == SQL::分组函数::DATE_TRUNC) {
                    // 旧源 GeShiHuaJieDuanShiJian 吃原始 1601 秒（本地民用格式化）
                    结果.文本键 = SQL::截断时间文本(行.取时间原始秒(项.列), 项.单位);
                } else if (项.函数 == SQL::分组函数::MD5) {
                    // 大小唯一预过滤：同内容必同大小（也必同指纹）；桶内只有一个
                    // 成员的 MD5 组最多 1 行，而 HAVING 已明确排除单行组，可直接跳过读盘。
                    if (可按大小跳过 &&
                        !std::binary_search(
                            重复大小指纹.begin(), 重复大小指纹.end(),
                            static_cast<std::uint32_t>(环境.库->取文件大小(ID)))) {
                        结果.有效 = false;
                        continue;
                    }
                    if (项.列 == SQL::列类型::文件内容) {
                        bool 哈希成功 = false;
                        结果.文本键 = 内容MD5(环境, 参数, ID, &哈希成功);
                        if (!哈希成功) {
                            // 空串是读失败哨兵，不是合法分组键；否则不同大小的不可读
                            // 文件会以空串并组，大小预过滤跳过唯一大小后会误删该组。
                            结果.有效 = false;
                            continue;
                        }
                    } else if (SQL::是自定义列(项.列) && 行.是空值(项.列)) {
                        结果.有效 = false;
                        continue;
                    } else {
                        结果.文本键 = 工具::计算MD5大写(行.取文本(项.列));
                    }
                } else if (项.是裸列() && SQL::是自定义列(项.列)) {
                    if (行.是空值(项.列)) {
                        结果.文本键.assign(自定义空分组键);
                    } else if (SQL::是否文本列(项.列)) {
                        结果.文本键.assign(行.取文本(项.列));
                    } else {
                        结果.文本键 = 自定义分组键文本(行, 项.列);
                    }
                } else if (项.是裸列() && SQL::是否文本列(项.列)) {
                    const std::string_view 文本 = 行.取文本(项.列);
                    if (文本.empty()) {
                        结果.有效 = false;  // 旧源无分组函数时空文本键跳过
                    } else if (文本列可稳定视图(项.列)) {
                        结果.文本视图 = 文本;
                        结果.有文本视图 = true;
                    } else {
                        结果.文本键.assign(文本.begin(), 文本.end());
                    }
                } else if (项.是裸列()) {
                    // 数值/时间列与多列路径同口径（旧源按文本值分组）：
                    // 时间列 = 原始 1601 秒（旧源 十进制(QuShuZiLieZhi)，vpkg_SQL查询.cpp:3144）
                    结果.文本键 = 自定义分组键文本(行, 项.列);
                } else {
                    // 通用表达式键（UPPER(SUBSTRING)/CASE/CAST/COALESCE 等）
                    SQL::表达式值 值 = SQL::求值表达式(项.键, 行);
                    if (!值.有效 || 值.文本.empty()) {
                        结果.有效 = false;
                    } else {
                        结果.文本键 = std::move(值.文本);
                    }
                }
                continue;
            }

            结果.列值.reserve(计划.分组.size());
            bool 全空 = true;
            bool 哈希有效 = true;
            for (std::size_t 列号 = 0; 列号 < 计划.分组.size(); ++列号) {
                const SQL::分组项 &项 = 计划.分组[列号];
                std::string 值;
                if (项.函数 == SQL::分组函数::DATE_TRUNC) {
                    // 旧源 GeShiHuaJieDuanShiJian 吃原始 1601 秒（本地民用格式化）
                    值 = SQL::截断时间文本(行.取时间原始秒(项.列), 项.单位);
                } else if (项.函数 == SQL::分组函数::MD5) {
                    if (项.列 == SQL::列类型::文件内容) {
                        bool 本次哈希成功 = false;
                        值 = 内容MD5(环境, 参数, ID, &本次哈希成功);
                        if (!本次哈希成功) 哈希有效 = false;  // 空串不是合法分组键
                    } else if (SQL::是自定义列(项.列) && 行.是空值(项.列)) {
                        哈希有效 = false;
                    } else {
                        值 = 工具::计算MD5大写(行.取文本(项.列));
                    }
                } else if (项.是裸列() && SQL::是自定义列(项.列)) {
                    if (行.是空值(项.列)) {
                        值.assign(自定义空分组键);
                    } else if (SQL::是否文本列(项.列)) {
                        值.assign(行.取文本(项.列));
                    } else {
                        值 = 自定义分组键文本(行, 项.列);
                    }
                } else if (项.是裸列() && SQL::是否文本列(项.列)) {
                    值.assign(行.取文本(项.列));
                } else if (项.是裸列()) {
                    值 = 自定义分组键文本(行, 项.列);
                } else {
                    SQL::表达式值 求值 = SQL::求值表达式(项.键, 行);
                    if (!求值.有效) 哈希有效 = false;
                    值 = std::move(求值.文本);
                }
                if (列号 != 0) 结果.文本键.push_back('\x01');
                结果.文本键 += 值;
                if (!值.empty()) 全空 = false;
                结果.列值.push_back(std::move(值));
            }
            // 旧源 vpkg_SQL查询.cpp:3236-3239：多列分组拼出的组合键为空 → 整行跳过。
            // 文件内容 MD5 读失败同样整行跳过，不能把空串当成一个分组列值。
            if (!哈希有效 || 全空) {
                结果.有效 = false;
                结果.文本键.clear();
                结果.列值.clear();
            }
        }
    };

    if (环境.池 != nullptr && 环境.组 != nullptr && 块数 > 1) {
        平台::并行循环(*环境.池, *环境.组, 0, 块数, 处理块);
    } else {
        for (std::size_t 块号 = 0; 块号 < 块数; ++块号) 处理块(块号);
    }
    if (执行已放弃(环境, 参数)) return false;
    if (报进度) {
        报告SQL执行进度(环境, 参数, 候选数量, 候选数量, true);
    }

    std::unordered_map<std::string, std::size_t> 文本键表;
    std::unordered_map<std::string_view, std::size_t> 视图键表;
    std::unordered_map<std::int64_t, std::size_t> 整数键表;
    // 分组表按候选规模预留：GROUP BY FName 会产生上百万组，默认桶数会反复 rehash，
    // 这是全库分组耗时的主要来源之一；文本键实际组数通常远小，预留上限压低内存。
    const std::size_t 整数键预留 =
        std::min<std::size_t>(候选数量, 文件类型单键分组 ? 256 : 1000000);  // D-236：桶 8MB
    const std::size_t 文本键预留 = std::min<std::size_t>(候选数量, 262144);
    整数键表.reserve(整数键预留);
    文本键表.reserve(文本键预留);
    视图键表.reserve(文本键预留);
    // 无 ORDER BY / 无 HAVING 时，分组输出顺序就是组的首次出现顺序，LIMIT/OFFSET 之外
    // 的新组永远不可能进入结果。此时只保留前 offset+limit 个组，避免为 4.7M 个
    // 单成员组分配分组对象（GROUP BY FName + LIMIT 10 的主热点）。
    const bool 可提前截断组 =
        参数.m_SQL计划.排序.empty() && 参数.m_SQL聚合.HAVING == nullptr &&
        参数.m_SQL计划.限制数量 >= 0;
    const std::size_t 允许组数 =
        可提前截断组
            ? static_cast<std::size_t>(std::max<std::int64_t>(参数.m_SQL计划.偏移数量, 0)) +
                  static_cast<std::size_t>(参数.m_SQL计划.限制数量)
            : static_cast<std::size_t>(-1);
    SQL::数据库行取值 &行 = 取SQL线程行(环境);

    聚合执行上下文 上下文{
        .参数 = 参数,
        .环境 = 环境,
        .输出 = 输出,
        .组累加器 = 组累加器,
        .计划 = 计划,
        .收窄 = 收窄,
        .全库候选 = 全库候选,
        .候选数量 = 候选数量,
        .块大小 = 块大小,
        .块数 = 块数,
        .块键 = 块键,
        .紧凑块 = 紧凑块,
        .全局有效块 = 全局有效块,
        .文本键表 = 文本键表,
        .视图键表 = 视图键表,
        .整数键表 = 整数键表,
        .整数键模式 = 整数键模式,
        .键槽界模式 = 键槽界模式,
        .省略聚合累加器 = 省略聚合累加器,
        .无效分组键 = 无效分组键,
        .允许组数 = 允许组数,
        .按分组键文本排序 = 按分组键文本排序,
        .行 = 行,
        .全局块统计表 = 全局并行统计 ? &全局块统计数组 : nullptr,
        .全局统计需明细 = 全局统计需明细,
    };
    if (全局无分组) {
        // 无 GROUP BY：对外是纯聚合（1 行、0 组）。内部汇总组仍保留给累加器使用，
        // 但输出层必须知道它不是 GROUP BY 分组，否则会把汇总组当分组返回。
        输出.纯聚合 = true;
        if (!聚合_全局无分组(上下文)) return false;
    } else if (紧凑纯键模式) {
        // 纯键/计数/多聚合三条紧凑路径自带完整结果，成功即结束；不跑公共收尾。
        return 聚合_紧凑纯键(上下文);
    } else if (紧凑计数模式) {
        return 聚合_紧凑计数(上下文);
    } else if (紧凑多聚合模式) {
        return 聚合_紧凑多聚合(上下文);
    } else if (紧凑单键模式) {
        if (!聚合_紧凑单键(上下文)) return false;
    } else {
        if (!聚合_泛型(上下文)) return false;
    }
    if (!聚合_收尾(上下文)) return false;
    return true;
}

}  // namespace 迅捷搜::查询
