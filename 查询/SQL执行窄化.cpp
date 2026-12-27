// 查询/SQL执行窄化.cpp
// SQL 索引窄化：从 WHERE 谓词子树收集 ID / 父目录 ID / 路径 / 子树前缀 / 文件名槽约束，
// 把候选数组收窄成超集后再交给 WHERE 全量复验（旧源 SQL查询:3830-4052）。
#include "SQL执行窄化.h"

#include "../SQL/谓词.h"
#include "../算法/位图.h"
#include "../索引/文件路径索引.h"
#include "../平台/平台.h"
#include "../平台/线程池.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::查询 {

// ── 索引窄化：从谓词子树收集等值约束 ──
void 收集等值(const SQL::谓词 &条件, SQL::列类型 列, std::unordered_set<std::int64_t> &值集,
              bool &列出现) {
    switch (条件.类型) {
        case SQL::谓词类型::与:
            for (const SQL::谓词 &子 : 条件.子) 收集等值(子, 列, 值集, 列出现);
            return;
        case SQL::谓词类型::或:
            return;  // OR 分支里的谓词不是必要条件：id=5 OR size>100 不能只留 id=5
        case SQL::谓词类型::非:
            return;  // 否定子树不可窄化（NOT id=1 会反向，保守放行）
        case SQL::谓词类型::比较: {
            if (条件.列 != 列) return;
            // 只收「列 = 整数常量」这一种形态（IN 已编译成 集合 节点）。以下四类都不是
            // 必要条件，误收会把候选收窄成「列 == 常量」，其余行在窄化阶段就丢了，
            // 后续 WHERE 全量复验救不回来（结果静默少行，甚至语义反向）：
            //  · 运算非 等于：`id > 5` 的必要条件是「id ∈ (5, +∞)」，不是「id == 5」；
            //    `id <> 5` 更是完全反向。
            //  · 右列有效：列对列比较（id = parent_id），常量字段无意义。
            //  · 左侧带标量函数：LOWER/UPPER/MD5/LENGTH/SUBSTRING/COALESCE/NULLIF
            //    比较的是函数结果而非列本身。
            if (条件.运算 != SQL::比较运算::等于) return;
            if (条件.右列有效 || 条件.函数 != SQL::谓词标量函数::无) return;
            if (条件.常量.是文本 || 条件.常量.是空值 || 条件.常量.是浮点) return;
            值集.insert(条件.常量.整数);
            列出现 = true;
            return;
        }
        case SQL::谓词类型::集合: {
            if (条件.列 != 列) return;
            // IN (a,b) 是「或」集合（真命中），不能因为集合有 2 个值就判空；
            // 但左侧被标量函数包装 / 右操作数是列时同样不可窄化（理由同 比较 分支）。
            if (条件.右列有效 || 条件.函数 != SQL::谓词标量函数::无) return;
            if (条件.常量列表.empty()) return;
            // 只要有一个常量不是纯整数（浮点/文本/NULL），谓词可能匹配集合外的整数值
            //（如 id=2 与 2.0 相等），整条集合谓词放弃窄化，不能只收其余整数项。
            for (const SQL::常量值 &值 : 条件.常量列表) {
                if (值.是文本 || 值.是空值 || 值.是浮点) return;
            }
            for (const SQL::常量值 &值 : 条件.常量列表) 值集.insert(值.整数);
            列出现 = true;
            return;
        }
        default:
            return;
    }
}

// 文件名文本等值：`FName = '常量'` / `FName IN ('...')` 是必要约束。
// 编译期只收原文常量；解析成名字池槽号在窄化阶段做（一次二分，行扫描时变整数比较）。
void 收集文件名等值(const SQL::谓词 &条件, std::vector<std::string> &值列表, bool &出现,
                    bool &不可用) {
    switch (条件.类型) {
        case SQL::谓词类型::与:
            for (const SQL::谓词 &子 : 条件.子) 收集文件名等值(子, 值列表, 出现, 不可用);
            return;
        case SQL::谓词类型::或:
        case SQL::谓词类型::非:
            return;
        case SQL::谓词类型::比较: {
            if (条件.列 != SQL::列类型::文件名) return;
            if (条件.运算 != SQL::比较运算::等于) return;
            if (条件.右列有效 || 条件.函数 != SQL::谓词标量函数::无) return;
            if (!条件.常量.是文本 || 条件.常量.是空值) return;
            if (条件.常量.文本.empty()) {
                // 空文件名文本可能来自无名字槽的行，槽号集合无法表达"空串"，放弃这条优化
                不可用 = true;
                return;
            }
            值列表.push_back(条件.常量.文本);
            出现 = true;
            return;
        }
        case SQL::谓词类型::集合: {
            if (条件.列 != SQL::列类型::文件名) return;
            if (条件.右列有效 || 条件.函数 != SQL::谓词标量函数::无) return;
            if (条件.常量列表.empty()) return;
            std::vector<std::string> 本节点值;
            本节点值.reserve(条件.常量列表.size());
            for (const SQL::常量值 &值 : 条件.常量列表) {
                if (!值.是文本 || 值.是空值 || 值.文本.empty()) {
                    不可用 = true;
                    return;
                }
                本节点值.push_back(值.文本);
            }
            for (std::string &值 : 本节点值) 值列表.push_back(std::move(值));
            出现 = true;
            return;
        }
        default:
            return;
    }
}

// SQL LIKE 字面量前缀（旧源 SQL查询:4253-4290）：反斜杠转义下一字符为字面量，
// 遇未转义通配符停止。LIKE 求值侧会启用 * / ? 通配掩码（见 谓词编译.cpp 转通配），
// 因此未转义的 *、? 同样必须按通配符处理，不能当字面路径字符去等值解析。
// 无通配符即纯字面量（LIKE 退化为等值）。
struct LIKE前缀 {
    std::string 文本;
    bool 纯字面量 = false;
};

LIKE前缀 提取LIKE前缀(std::string_view 模式) {
    LIKE前缀 结果;
    结果.文本.reserve(模式.size());
    bool 有通配符 = false;
    for (std::size_t i = 0; i < 模式.size(); ++i) {
        const char 字符 = 模式[i];
        if (字符 == '\\') {
            if (i + 1 < 模式.size()) {
                结果.文本.push_back(模式[++i]);  // 转义后的 %/_/*/? 也是字面量
            }
            // 尾部孤立反斜杠：按空前缀处理（旧源同口径）
            continue;
        }
        if (字符 == '%' || 字符 == '_' || 字符 == '*' || 字符 == '?') {
            有通配符 = true;
            break;
        }
        结果.文本.push_back(字符);
    }
    结果.纯字面量 = !有通配符;
    return 结果;
}

std::string 规整SQL路径(std::string_view 原始) {
    std::string 路径(原始);
    // 旧源 规整路径常量：去掉尾部目录分隔符，盘符根 D:\ → D:；POSIX 根 "/" 保留。
    // Windows 形路径（盘符 / UNC）在 POSIX 上也按双分隔符处理，兼容读 Windows 库；
    // 原生 POSIX 路径只认 '/'，'\' 是合法文件名字符，不能裁掉。
    const bool 双分隔 = 迅捷搜::平台::是Windows形路径(路径);
    const std::size_t 最短 = 双分隔 ? 2 : 1;
    while (路径.size() > 最短 && 迅捷搜::平台::是路径分隔符(路径, 路径.back())) {
        路径.pop_back();
    }
    return 路径;
}

struct SQL窄化约束 {
    std::unordered_set<std::int64_t> ID值;
    std::unordered_set<std::int64_t> 父值;
    std::vector<std::string> 路径值;
    std::vector<std::string> 父路径值;
    std::string 子树前缀;
    SQL::列类型 子树列 = SQL::列类型::未知;
};

// 只沿 AND 必要路径收集；OR/NOT 分支不是必要条件，进入会让窄化漏行。
void 收集路径约束(const SQL::谓词 &条件, SQL窄化约束 &约束) {
    switch (条件.类型) {
        case SQL::谓词类型::与:
            for (const SQL::谓词 &子 : 条件.子) 收集路径约束(子, 约束);
            return;
        case SQL::谓词类型::或:
        case SQL::谓词类型::非:
            return;
        case SQL::谓词类型::比较:
            if (!条件.常量.是文本 || 条件.常量.是空值) return;
            if (条件.列 != SQL::列类型::文件路径 && 条件.列 != SQL::列类型::父路径) return;
            // LOWER/UPPER/SUBSTRING 等标量函数比较的是变换后的结果，不能用原始路径常量收窄。
            if (条件.函数 != SQL::谓词标量函数::无 || 条件.右列有效) return;
            if (条件.运算 == SQL::比较运算::等于) {
                if (条件.列 == SQL::列类型::文件路径) {
                    约束.路径值.push_back(规整SQL路径(条件.常量.文本));
                } else {
                    约束.父路径值.push_back(规整SQL路径(条件.常量.文本));
                }
                return;
            }
            if (条件.运算 != SQL::比较运算::模糊匹配) return;  // ILIKE 区分大小写解析会漏行
            if (约束.子树列 != SQL::列类型::未知) return;       // 旧源只收首个路径 LIKE
            {
                const LIKE前缀 前缀 = 提取LIKE前缀(条件.常量.文本);
                if (前缀.纯字面量) {
                    if (条件.列 == SQL::列类型::文件路径) {
                        约束.路径值.push_back(规整SQL路径(前缀.文本));
                    } else {
                        约束.父路径值.push_back(规整SQL路径(前缀.文本));
                    }
                } else if (前缀.文本.size() >= 3 && 迅捷搜::平台::是路径分隔符(前缀.文本, 前缀.文本.back())) {
                    约束.子树前缀 = 规整SQL路径(前缀.文本);
                    约束.子树列 = 条件.列;
                }
            }
            return;
        default:
            return;
    }
}

// 窄化准备结果：可窄化 / 无约束可窄 / 恒假（结果必为空）/ 放弃（解析失败，退回原候选）。
enum class 窄化准备结果 { 可窄化, 无约束, 恒假, 放弃 };

struct 窄化准备 {
    std::unordered_set<std::int64_t> ID值;
    std::unordered_set<std::int64_t> 父值;
    算法::位图 子树位图;
    算法::位图 父目录位图;
    std::vector<std::uint32_t> 文件名槽;
    bool 有ID约束 = false;
    bool 有父约束 = false;
    bool 用父目录位图 = false;
    bool 有子树约束 = false;
    bool 有文件名槽约束 = false;

    // 必要条件过滤：只做超集过滤，最终命中仍由 WHERE 全量复验决定。
    // 检查顺序按代价从低到高：行内整数槽/位图在前，逐行取父索引的哈希查找在最后，
    // 这样多约束合取时候选行不会白付随机读。
    bool 通过(const 存储::数据库内存 &库, std::int32_t ID) const {
        // 全库窄化从槽号 0..槽数-1 生成候选；空槽哨兵行（已删除 ID）不是有效行，
        // 不能在窄化阶段混入结果（后续 SQL 扫描默认可窄化候选全部来自有效行）。
        if (库.取有效行地址(ID) == nullptr) return false;
        if (有ID约束) {
            if (ID值.size() == 1) {
                if (static_cast<std::int64_t>(ID) != *ID值.begin()) return false;
            } else if (ID值.count(static_cast<std::int64_t>(ID)) == 0) {
                return false;
            }
        }
        if (有文件名槽约束) {
            // 空行哨兵 -2 / 越界槽转无符号后不会命中任何有效名字槽号。
            const std::uint32_t 槽 = static_cast<std::uint32_t>(库.取文件名索引(ID));
            if (文件名槽.size() == 1) {
                if (槽 != 文件名槽[0]) return false;
            } else if (!std::binary_search(文件名槽.begin(), 文件名槽.end(), 槽)) {
                return false;
            }
        }
        if (有子树约束 && (ID < 0 || static_cast<std::size_t>(ID) >= 子树位图.成员数() ||
                            !子树位图.取位(static_cast<std::size_t>(ID)))) {
            return false;
        }
        if (有父约束) {
            if (用父目录位图) {
                if (ID < 0 || static_cast<std::size_t>(ID) >= 父目录位图.成员数() ||
                    !父目录位图.取位(static_cast<std::size_t>(ID))) {
                    return false;
                }
            } else if (父值.count(static_cast<std::int64_t>(库.取父索引(ID))) == 0) {
                return false;
            }
        }
        return true;
    }
};

// 文件名常量 → 名字池槽号集合。
// 名字池有未归并排序尾部时同名可能另有槽，槽号集合会漏行 → 返回 false（本次不用该约束）。
// 池已完全归并时按文件名智能序二分 + 沿等值段走完（同 查找槽 口径），同名槽一个不漏。
bool 解析文件名槽(const 存储::名字池 &名字池, const std::vector<std::string> &值列表,
                  std::vector<std::uint32_t> &槽输出) {
    if (名字池.批末有待处理()) return false;
    const std::vector<std::uint32_t> &序列 = 名字池.排序序列();
    const auto 比较 = [&名字池](std::uint32_t 槽, std::string_view 目标) {
        return 存储::名字池::文件名排在前(目标, 名字池.取文本(槽));
    };
    槽输出.clear();
    for (const std::string &目标 : 值列表) {
        auto 位 = std::lower_bound(序列.begin(), 序列.end(), std::string_view(目标), 比较);
        while (位 != 序列.end() && 名字池.取文本(*位) == 目标) {
            槽输出.push_back(*位);
            ++位;
        }
    }
    std::sort(槽输出.begin(), 槽输出.end());
    槽输出.erase(std::unique(槽输出.begin(), 槽输出.end()), 槽输出.end());
    return true;
}

// 收集 + 解析全部必要条件约束。候选规模用于判断父目录位图是否值得建（全库传槽数）。
窄化准备结果 准备窄化(const SQL::谓词 &条件, const 存储::数据库内存 &库,
                      const 存储::名字池 &名字池, const 索引::根ID表 *根表,
                      const 索引::父目录子链索引 *子链, std::size_t 候选规模, bool 全库,
                      窄化准备 &准备) {
    准备 = 窄化准备{};
    SQL窄化约束 路径约束;
    收集等值(条件, SQL::列类型::ID, 准备.ID值, 准备.有ID约束);
    收集等值(条件, SQL::列类型::父目录ID, 准备.父值, 准备.有父约束);
    收集路径约束(条件, 路径约束);

    // Path/ParentPath 等值 → 行 ID / 父目录 ID；解析失败一律放弃窄化（原版绝不据此判空）。
    auto 解析路径 = [&](std::string_view 路径) -> std::int32_t {
        if (根表 == nullptr || 子链 == nullptr || 路径.empty()) return -1;
        return 索引::取文件路径ID(库, 名字池, *根表, *子链, 路径);
    };
    if (!路径约束.路径值.empty()) {
        std::int32_t 单值 = -1;
        for (const std::string &路径 : 路径约束.路径值) {
            const std::int32_t 解析 = 解析路径(路径);
            if (解析 < 0 || static_cast<std::size_t>(解析) >= 库.槽数()) return 窄化准备结果::放弃;
            if (单值 >= 0 && 单值 != 解析) {  // 同列合取冲突 → 恒假
                return 窄化准备结果::恒假;
            }
            单值 = 解析;
        }
        // 保留原有的 ID 约束：路径等值是另一条必要条件；两者取交集由扫描后的 WHERE 复验兜底，
        // 这里只把路径解析 ID 并入集合（超集过滤，不会漏行）。
        准备.ID值.insert(单值);
        准备.有ID约束 = true;
    }
    if (!路径约束.父路径值.empty()) {
        std::int64_t 单值 = -1;
        for (const std::string &路径 : 路径约束.父路径值) {
            const std::int32_t 解析 = 解析路径(路径);
            if (解析 < 0 || static_cast<std::size_t>(解析) >= 库.槽数()) return 窄化准备结果::放弃;
            if (单值 >= 0 && 单值 != 解析) {  // 同列合取冲突 → 恒假
                return 窄化准备结果::恒假;
            }
            单值 = 解析;
        }
        // 同上：保留原父约束集合，路径解析父 ID 只追加超集。
        准备.父值.insert(单值);
        准备.有父约束 = true;
    }

    // 文件名等值 → 名字池槽号集合（提前把逐行字符串比较转成整型比较）。
    // 先于位图构造解析：全库查询只要文件名槽就能用并行整型扫描出候选（约 10~30ms），
    // 不必为子树/父目录约束白建 4.7M 位图（大子树遍历动辄上百毫秒）。
    std::vector<std::string> 文件名值;
    bool 有文件名约束 = false;
    bool 文件名不可用 = false;
    收集文件名等值(条件, 文件名值, 有文件名约束, 文件名不可用);
    if (有文件名约束 && !文件名不可用) {
        std::vector<std::uint32_t> 槽集合;
        if (解析文件名槽(名字池, 文件名值, 槽集合)) {
            if (槽集合.empty()) return 窄化准备结果::恒假;  // 非空文件名在池里没有槽 → 无行可等
            准备.文件名槽 = std::move(槽集合);
            准备.有文件名槽约束 = true;
        }
    }

    // 全库 + 已有 ID 约束时结果集通常很小：直接按 ID 集合验证，跳过昂贵的子树/父目录位图。
    // 全库 + 文件名槽约束同理：文件名槽只命中少量行，父约束在 通过 里按命中行取父索引即可。
    const bool 跳过重位图 = 全库 && (准备.有ID约束 || 准备.有文件名槽约束);
    if (!路径约束.子树前缀.empty() && 路径约束.子树列 != SQL::列类型::未知 &&
        根表 != nullptr && 子链 != nullptr && !跳过重位图) {
        const std::int32_t 子树根ID = 解析路径(路径约束.子树前缀);
        // 解析失败只忽略本谓词，其他窄化照常；Path/ParentPath LIKE 不因此判空。
        if (子树根ID >= 0 && static_cast<std::size_t>(子树根ID) < 库.槽数()) {
            准备.子树位图.重置(库.槽数(), false);
            std::size_t 子树命中 = 0;
            索引::遍历目录下所有ID(库, *子链, 子树根ID, true, [&](std::int32_t ID) {
                准备.子树位图.置位(static_cast<std::size_t>(ID), true);
                ++子树命中;
                return 0;
            });
            // ParentPath LIKE '目录\%' 只收父路径以 目录\ 开头的项：深度 >= 2，
            // 因此把根的直接子项从位图里剔掉（旧源 子树最小深度 = 2）。
            if (路径约束.子树列 == SQL::列类型::父路径) {
                const std::size_t 走链上限 = 子链->走链上限();
                std::size_t 步数 = 0;
                std::int32_t 子ID = 子链->取首子ID(子树根ID);
                while (子ID != -1 && 步数++ < 走链上限) {
                    if (子ID >= 0 && static_cast<std::size_t>(子ID) < 库.槽数()) {
                        准备.子树位图.置位(static_cast<std::size_t>(子ID), false);
                    }
                    子ID = 子链->取下一兄弟(子ID);
                }
            }
            if (子树命中 > 0) 准备.有子树约束 = true;
        }
    }

    // 父目录约束：候选多时不再逐行取父索引（4.7M 随机行读约 200ms），
    // 改为沿父目录子链只走命中父目录的直接子项，标记成位图后按候选序过滤。
    // 负父 ID（-1 = 根行）无法沿子链枚举，仍交回 通过 里的逐行父索引比较。
    bool 父值含负 = false;
    for (const std::int64_t 父ID : 准备.父值) {
        if (父ID < 0) {
            父值含负 = true;
            break;
        }
    }
    if (准备.有父约束 && !父值含负 && 子链 != nullptr && 子链->槽总数() > 0 &&
        准备.父值.size() <= 64 && 候选规模 >= 1024 && !跳过重位图) {
        准备.父目录位图.重置(库.槽数(), false);
        const std::size_t 走链上限 = 库.槽数() + 1;
        for (const std::int64_t 父ID : 准备.父值) {
            if (父ID < 0 || static_cast<std::size_t>(父ID) >= 库.槽数()) continue;
            std::int32_t 子ID = 子链->取首子ID(static_cast<std::int32_t>(父ID));
            std::size_t 步数 = 0;
            while (子ID != -1 && 步数++ < 走链上限) {
                if (子ID >= 0 && static_cast<std::size_t>(子ID) < 库.槽数() &&
                    库.取父索引(子ID) == static_cast<std::int32_t>(父ID)) {
                    准备.父目录位图.置位(static_cast<std::size_t>(子ID), true);
                }
                子ID = 子链->取下一兄弟(子ID);
            }
        }
        准备.用父目录位图 = true;
    }

    // ID/父目录的集合语义：单个等值、多个等值（合取冲突由 WHERE 复验兜底）、IN 的多值都按成员过滤。
    // 这里不能因为集合有 2 个值就判空——IN (a,b) 是“或”集合，是真命中。
    if (!准备.有ID约束 && !准备.有父约束 && !准备.有子树约束 && !准备.有文件名槽约束) {
        return 窄化准备结果::无约束;
    }
    if (全库 && 准备.有父约束 && !准备.用父目录位图 && !准备.有ID约束 && !准备.有子树约束 &&
        !准备.有文件名槽约束) {
        // 全库只有大父值集合、没有子链位图：逐行哈希查找不如直接全库扫 + WHERE。
        return 窄化准备结果::无约束;
    }
    return 窄化准备结果::可窄化;
}

// 收窄候选：ID / 父目录 ID 等值、Path/ParentPath 等值、Path/ParentPath LIKE 目录前缀子树、
// 文件名等值槽号都是必要条件约束；输出严格保持候选顺序，WHERE 扫描时照常全量复验。
// 旧源 SQL查询:3830-4052 SQL索引窄化.尝试窄化候选。
// D-232：返回指针语义——命中约束时把结果填进 收窄输出 并指它；无约束可窄时直接指
// 入参 候选（旧实现三处 `return 候选` 按值拷贝整表，全库候选每次查询白搬 ~19MB）。
const std::vector<std::int32_t>* 尝试窄化(const SQL::谓词 &条件, const std::vector<std::int32_t> &候选,
                                          const 存储::数据库内存 &库, const 存储::名字池 &名字池,
                                          const 索引::根ID表 *根表, const 索引::父目录子链索引 *子链,
                                          平台::线程池 *池, 平台::任务组 *组,
                                          std::vector<std::int32_t> &收窄输出) {
    窄化准备 准备;
    const 窄化准备结果 结果 =
        准备窄化(条件, 库, 名字池, 根表, 子链, 候选.size(), false, 准备);
    if (结果 == 窄化准备结果::放弃 || 结果 == 窄化准备结果::无约束) return &候选;
    if (结果 == 窄化准备结果::恒假) {  // 同列合取冲突 → 恒假 = 空候选集（不得返回 nullptr）
        收窄输出.clear();
        return &收窄输出;
    }

    std::vector<std::int32_t> &收窄 = 收窄输出;
    收窄.clear();
    if (候选.size() >= 65536 && 池 != nullptr && 组 != nullptr) {
        // 4.7M 候选的逐项过滤单线程约 100ms；按段并行、段内保序，再按段序拼接。
        constexpr std::size_t 段数 = 64;
        const std::size_t 段长 = (候选.size() + 段数 - 1) / 段数;
        std::vector<std::vector<std::int32_t>> 段结果(段数);
        平台::并行循环(*池, *组, 0, 段数, [&](std::size_t 段号) {
            const std::size_t 起 = 段号 * 段长;
            const std::size_t 止 = std::min(起 + 段长, 候选.size());
            if (起 >= 止) return;
            auto &局部 = 段结果[段号];
            局部.reserve((止 - 起) / 64 + 1);
            for (std::size_t i = 起; i < 止; ++i) {
                if (准备.通过(库, 候选[i])) 局部.push_back(候选[i]);
            }
        });
        std::size_t 总数 = 0;
        for (const auto &段 : 段结果) 总数 += 段.size();
        收窄.reserve(总数);
        for (auto &段 : 段结果) {
            收窄.insert(收窄.end(), 段.begin(), 段.end());
        }
        return &收窄输出;
    }
    收窄.reserve(std::min<std::size_t>(候选.size(), 65536));
    for (std::int32_t ID : 候选) {
        if (准备.通过(库, ID)) 收窄.push_back(ID);
    }
    return &收窄输出;
}

// 全库候选（无候选数组的顶层 SQL）同样走索引窄化：从全库直接生成按 ID 升序的收窄候选，
// 输出顺序与全库直扫（ID 升序）一致；WHERE 仍全量复验。无约束可用 / 解析失败返回 false（走原全库扫）。
bool 尝试窄化全库(const SQL::谓词 &条件, const 存储::数据库内存 &库, const 存储::名字池 &名字池,
                  const 索引::根ID表 *根表, const 索引::父目录子链索引 *子链,
                  std::vector<std::int32_t> &收窄输出, 平台::线程池 *池, 平台::任务组 *组) {
    收窄输出.clear();
    const std::size_t 槽数 = 库.槽数();
    if (槽数 == 0) return false;
    窄化准备 准备;
    const 窄化准备结果 结果 = 准备窄化(条件, 库, 名字池, 根表, 子链, 槽数, true, 准备);
    if (结果 == 窄化准备结果::放弃 || 结果 == 窄化准备结果::无约束) return false;
    if (结果 == 窄化准备结果::恒假) return true;

    // ID 约束：值集通常很小，直接升序输出（与全库直扫结果顺序一致）。
    if (准备.有ID约束) {
        std::vector<std::int64_t> 排序ID(准备.ID值.begin(), 准备.ID值.end());
        std::sort(排序ID.begin(), 排序ID.end());
        for (const std::int64_t ID : 排序ID) {
            if (ID < 0 || static_cast<std::size_t>(ID) >= 槽数) continue;
            const std::int32_t 行ID = static_cast<std::int32_t>(ID);
            if (准备.通过(库, 行ID)) 收窄输出.push_back(行ID);
        }
        return true;
    }
    // 只有文件名槽约束：顺序扫行首的文件名索引（整数比较，不构造路径/取名字文本）。
    // 先于位图源判断：有文件名槽时子树/父目录位图已在准备阶段跳过，这里直接并行整型扫描。
    if (准备.有文件名槽约束) {
        if (槽数 >= 65536 && 池 != nullptr && 组 != nullptr) {
            // 全库 4.7M 行逐行读行首槽号单线程约 30ms：按段并行、段内保序，再按段序拼接。
            constexpr std::size_t 段数 = 64;
            const std::size_t 段长 = (槽数 + 段数 - 1) / 段数;
            std::vector<std::vector<std::int32_t>> 段结果(段数);
            平台::并行循环(*池, *组, 0, 段数, [&](std::size_t 段号) {
                const std::size_t 起 = 段号 * 段长;
                const std::size_t 止 = std::min(起 + 段长, 槽数);
                if (起 >= 止) return;
                auto &局部 = 段结果[段号];
                局部.reserve((止 - 起) / 64 + 1);
                for (std::size_t ID = 起; ID < 止; ++ID) {
                    const std::int32_t 行ID = static_cast<std::int32_t>(ID);
                    if (准备.通过(库, 行ID)) 局部.push_back(行ID);
                }
            });
            std::size_t 总数 = 0;
            for (const auto &段 : 段结果) 总数 += 段.size();
            收窄输出.reserve(总数);
            for (auto &段 : 段结果) {
                收窄输出.insert(收窄输出.end(), 段.begin(), 段.end());
            }
            return true;
        }
        for (std::size_t ID = 0; ID < 槽数; ++ID) {
            const std::int32_t 行ID = static_cast<std::int32_t>(ID);
            if (准备.通过(库, 行ID)) 收窄输出.push_back(行ID);
        }
        return true;
    }
    // 位图源（子树优先，其次父目录子链）→ 按位序（ID 升序）输出，其余约束在 通过 里取交集。
    const 算法::位图 *位图源 = nullptr;
    if (准备.有子树约束) {
        位图源 = &准备.子树位图;
    } else if (准备.有父约束 && 准备.用父目录位图) {
        位图源 = &准备.父目录位图;
    }
    if (位图源 != nullptr) {
        收窄输出.reserve(位图源->统计置位());
        const std::size_t 字数 = 位图源->字数();
        if (字数 > 0) {
            位图源->遍历置位(0, 字数 - 1, [&](std::size_t ID) {
                const std::int32_t 行ID = static_cast<std::int32_t>(ID);
                if (准备.通过(库, 行ID)) 收窄输出.push_back(行ID);
                return true;
            });
        }
        return true;
    }
    收窄输出.clear();
    return false;
}

}  // namespace 迅捷搜::查询