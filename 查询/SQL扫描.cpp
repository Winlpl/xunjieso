// 查询/SQL扫描.cpp
// SQL 候选扫描：分段求值 WHERE、命中收集、内容片段定位与进度上报。
// 条件含文件内容 / 增量提交判据也在此（扫描与聚合前置共用）。
#include "SQL执行.h"
#include "SQL执行公共.h"
#include "SQL执行窄化.h"

#include "../SQL/数据库行取值.h"
#include "../SQL/谓词.h"
#include "../匹配/正则引擎.h"
#include "../平台/线程池.h"
#include "../结果/搜索结果集.h"
#include "文件名搜索.h"  // 任务检查间隔
#include "内容片段.h"    // 片段窗口/编码/边界只此一份（SQL 与内容谓词过滤共用）

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::查询 {
namespace {

constexpr std::size_t SQL增量段长 = 256;  // 旧源 :2971「一行候选=读一个文件正文，小块才有秒级手感」

// P1-15 旧源 vpkg_SQL查询.cpp:1940-2137：FileContent 命中时采集命中处上下文片段
// 并推给宿主（XJS_RESULT_EVENT_SNIPPET）。只在该事件注册后计算；片段总长受
// 结果对象的内容片段上限约束，关键词必须完整落在片段内。
bool 找内容命中(const SQL::谓词 &节点, std::string_view 内容, bool 只看替换,
                std::size_t &命中起, std::size_t &命中长) {
    // 否定类没有可定位的正向词：NOT LIKE / NOT (FileContent ...) 即使因 OR 其它分支
    // 整行命中，也不能把被否定的词当成命中片段推给宿主。
    if (节点.类型 == SQL::谓词类型::非) return false;
    const bool 折叠标量 = 节点.函数 == SQL::谓词标量函数::小写 ||
                          节点.函数 == SQL::谓词标量函数::大写;
    if (节点.类型 == SQL::谓词类型::比较 && 节点.列 == SQL::列类型::文件内容 &&
        !节点.右列有效 &&
        (节点.函数 == SQL::谓词标量函数::无 || 折叠标量)) {
        const auto 折字符 = [](char 字符) -> char {
            return (字符 >= 'A' && 字符 <= 'Z') ? static_cast<char>(字符 + 32) : 字符;
        };
        const auto 查找 = [&](std::string_view 文本, std::string_view 词, bool 不分大小写) -> bool {
            if (词.empty() || 词.size() > 文本.size()) return false;
            for (std::size_t 起 = 0; 起 + 词.size() <= 文本.size(); ++起) {
                std::size_t 位 = 0;
                while (位 < 词.size()) {
                    const char 左 = 文本[起 + 位];
                    const char 右 = 词[位];
                    if (不分大小写 ? (折字符(左) != 折字符(右)) : (左 != 右)) break;
                    ++位;
                }
                if (位 == 词.size()) {
                    命中起 = 起;
                    命中长 = 词.size();
                    return true;
                }
            }
            return false;
        };

        if (节点.运算 == SQL::比较运算::等于) {
            // LOWER/UPPER 的常量在编译期已折叠；直接对原始正文做 ASCII 不分大小写查找，
            // 偏移与原始字节一致，不必为每个命中复制整份正文（大文件全程折叠是纯浪费）。
            return 查找(内容, 节点.常量.文本, 折叠标量);
        }
        if (节点.运算 == SQL::比较运算::模糊匹配 ||
            节点.运算 == SQL::比较运算::模糊匹配不区分大小写) {
            // 原版取模式里最长的非 %/_ 字面段定位；这里用编译期通配模式的
            // 最长非 *? 段，语义同源。编译期模式里的反斜杠是转义符（LIKE 的
            // `\\`/`\*`/`\?` 与多字节转义），必须按字面解码后再定位，不能把
            // 反斜杠本身当成正文、也不能把转义后的 * / ? 当成通配分隔符。
            const std::string_view 模式 = 节点.通配模式;
            std::string 最好段;
            std::string 当前段;
            for (std::size_t i = 0; i < 模式.size(); ++i) {
                const char c = 模式[i];
                if (c == '\\' && i + 1 < 模式.size()) {
                    当前段.push_back(模式[++i]);
                    continue;
                }
                if (c == '*' || c == '?') {
                    if (当前段.size() > 最好段.size()) 最好段.swap(当前段);
                    当前段.clear();
                    continue;
                }
                当前段.push_back(c);
            }
            if (当前段.size() > 最好段.size()) 最好段.swap(当前段);
            if (最好段.empty()) return false;
            return 查找(内容, 最好段,
                       折叠标量 || 节点.运算 == SQL::比较运算::模糊匹配不区分大小写);
        }
        if ((节点.运算 == SQL::比较运算::正则匹配 ||
             节点.运算 == SQL::比较运算::正则匹配不区分大小写) &&
            节点.正则 != nullptr && 节点.正则->是否已创建()) {
            // 正则走的是已编译的匹配器（LOWER/UPPER 的正则常量在编译期折叠）；
            // 这里只给正文做一份折叠副本，普通比较不再复制。
            std::string 折叠副本;
            std::string_view 搜索内容 = 内容;
            if (折叠标量) {
                折叠副本.assign(内容.data(), 内容.size());
                const bool 小写 = 节点.函数 == SQL::谓词标量函数::小写;
                for (char &字符 : 折叠副本) {
                    if (字符 >= 'A' && 字符 <= 'Z' && 小写) 字符 = static_cast<char>(字符 + 32);
                    else if (字符 >= 'a' && 字符 <= 'z' && !小写) 字符 = static_cast<char>(字符 - 32);
                }
                搜索内容 = 折叠副本;
            }
            迅捷搜::匹配::正则搜索结果 结果;
            结果.创建(节点.正则->原生());
            if (!结果.是否已创建()) return false;
            if (节点.正则->匹配(搜索内容, 0, 迅捷搜::匹配::正则匹配选项_默认, &结果) < 0) {
                return false;
            }
            const std::size_t 起 = 结果.取开始位置(0);
            const std::size_t 止 = 结果.取结束位置(0);
            if (起 >= 止 || 止 > 搜索内容.size()) return false;
            命中起 = 起;
            命中长 = 止 - 起;
            return true;
        }
        return false;
    }
    if (只看替换) return false;
    for (const SQL::谓词 &子 : 节点.子) {
        if (找内容命中(子, 内容, false, 命中起, 命中长)) return true;
    }
    return false;
}

// 片段开关的“结构预检”：只认 找内容命中 真正能定位的节点（直接 FileContent 比较/
// LIKE/正则、AND/OR 一棵子树）。否定、列对列、子查询、CASE 子条件都不在此列 ——
// 预检为假时不要打开正文读取，否则普通文件名 SQL 每命中一行都要白读一个文件。
bool 条件有可定位内容命中(const SQL::谓词 &节点) {
    if (节点.类型 == SQL::谓词类型::非) return false;
    if (节点.类型 == SQL::谓词类型::比较 && 节点.列 == SQL::列类型::文件内容 &&
        !节点.右列有效 &&
        (节点.函数 == SQL::谓词标量函数::无 ||
         节点.函数 == SQL::谓词标量函数::小写 ||
         节点.函数 == SQL::谓词标量函数::大写)) {
        switch (节点.运算) {
            case SQL::比较运算::等于:
            case SQL::比较运算::模糊匹配:
            case SQL::比较运算::模糊匹配不区分大小写:
            case SQL::比较运算::正则匹配:
            case SQL::比较运算::正则匹配不区分大小写:
                return true;
            default:
                return false;
        }
    }
    for (const SQL::谓词 &子 : 节点.子) {
        if (条件有可定位内容命中(子)) return true;
    }
    return false;
}

void 推送SQL内容片段(const SQL执行环境 &环境, const 并行搜索参数 &参数,
                 SQL::数据库行取值 &行, std::int32_t ID) {
    if (环境.结果对象 == nullptr || !环境.结果对象->有片段回调()) return;
    if (参数.m_SQL编译.条件 == nullptr) return;
    if (!条件有可定位内容命中(*参数.m_SQL编译.条件)) return;
    const std::string_view 内容 = 行.取文本(SQL::列类型::文件内容);
    if (内容.empty()) return;
    std::size_t 命中起 = 0, 命中长 = 0;
    if (!找内容命中(*参数.m_SQL编译.条件, 内容, false, 命中起, 命中长)) return;

    // 窗口裁剪 / 行首约束 / 三档编码转换 / 字符边界 / 二进制拒绝统一由正式模块处理；
    // 这里只负责从 SQL 谓词树定位命中区间，避免再维护第二套片段算法。
    ::迅捷搜::查询::推送内容片段(*环境.结果对象, 参数.m_搜索指纹, ID, 内容,
                static_cast<std::int64_t>(命中起),
                static_cast<std::int64_t>(命中起 + 命中长));
}

// 段扫描：[段首,段尾) 逐行求值 WHERE，命中 ID 收进 段命中（保候选顺序）
void 扫描一段(const SQL执行环境 &环境, 并行搜索参数 &参数, std::size_t 段首, std::size_t 段尾,
              const std::vector<std::int32_t> &候选, std::vector<std::int32_t> &段命中) {
    // D-232：改用线程本地行取值缓存（取SQL线程行）——增量模式段长 256，4.7M 候选
    // 要构造 1.8 万次 数据库行取值（内部多个 string 缓冲反复分配）。
    SQL::数据库行取值 &行 = 取SQL线程行(环境);
    行.置取消([&]() { return 执行已放弃(环境, 参数); });
    const SQL::谓词 *条件 = 参数.m_SQL编译.条件.get();
    const bool 要片段 = 环境.结果对象 != nullptr && 环境.结果对象->有片段回调() &&
                        条件 != nullptr && 条件有可定位内容命中(*条件);
    const std::size_t 数量 = 候选.size();
    for (std::size_t i = 段首; i < 段尾 && i < 数量; ++i) {
        if ((i & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) {
            return;  // 检查点：放弃即收（旧源 :2875 每 16384 行查取消）
        }
        const std::int32_t ID = 候选[i];
        if (!环境.库->取有效行地址(ID)) {
            continue;  // 候选里的悬空行（默认序墓碑压缩前的窗口）
        }
        行.置ID(ID);
        if (SQL::求值(*条件, 行)) {
            段命中.push_back(ID);
            if (要片段) 推送SQL内容片段(环境, 参数, 行, ID);
        }
    }
}

}  // namespace

bool 定位SQL内容命中(const SQL::谓词 &条件, std::string_view 内容, std::size_t &命中起,
                 std::size_t &命中长) {
    return 找内容命中(条件, 内容, false, 命中起, 命中长);
}

// WHERE 表达式树中是否引用 文件内容 列（增量分段判据；片段开关另用可定位预检）
bool 条件含文件内容(const SQL::谓词 &节点) {
    // 列信息不只在比较/集合/范围/空测试上：x IN (SELECT ...) 等子查询节点、
    // CASE WHEN 的 子条件 也可能带 文件内容 列。按节点字段统一判，避免漏掉整条增量链。
    if (节点.列 == SQL::列类型::文件内容) return true;
    if (节点.右列有效 && 节点.右列 == SQL::列类型::文件内容) return true;
    // COALESCE/NULLIF 的列参数与 IN/ANY 子查询的 SELECT 目标列都可能指向 文件内容，
    // 漏掉它们会让「预扫 WHERE 不读正文」的判据失效（大小预过滤的预扫会白读盘）。
    if (节点.参数列有效 && 节点.参数列 == SQL::列类型::文件内容) return true;
    if (节点.子查询目标列 == SQL::列类型::文件内容) return true;
    if (节点.子条件 && 条件含文件内容(*节点.子条件)) return true;
    for (const SQL::谓词 &子 : 节点.子) {
        if (条件含文件内容(子)) return true;
    }
    return false;
}

bool SQL可增量提交(const 并行搜索参数 &参数) {
    // 旧源 :2838/:2842/:2846 三道门
    if (!参数.m_允许增量提交) return false;
    if (参数.m_SQL编译.条件 == nullptr) return false;
    if (参数.m_SQL聚合.是否聚合查询) return false;
    if (!参数.m_SQL计划.排序.empty() || 参数.m_SQL计划.限制数量 >= 0 || 参数.m_SQL计划.偏移数量 > 0) {
        return false;  // ORDER BY/DISTINCT/LIMIT/OFFSET 全归"需要后处理"，一律不开
    }
    // WHERE 表达式树中存在 文件内容 列才值得分段（旧源 :2846-2853）
    return 条件含文件内容(*参数.m_SQL编译.条件);
}

bool SQL执行扫描(并行搜索参数 &参数, const SQL执行环境 &环境,
                 const std::vector<std::int32_t> &候选ID数组,
                 std::vector<std::int32_t> &返回ID数组) {
    if (参数.m_SQL编译.条件 == nullptr || 环境.库 == nullptr || 环境.名字池 == nullptr) {
        return false;
    }
    bool 全库候选 = 候选ID数组.empty() && 参数.m_SQL空候选表示全库;
    if (候选ID数组.empty() && !全库候选) {
        返回ID数组.clear();
        return true;
    }
    // 全库候选同样先做索引窄化（Path/ParentID/ID/文件名等约束直接产出 ID 升序候选）；
    // 无约束可窄时保持原全库块扫。
    std::vector<std::int32_t> 全库收窄存储;
    const std::vector<std::int32_t> *全库收窄 = nullptr;
    if (全库候选 &&
        尝试窄化全库(*参数.m_SQL编译.条件, *环境.库, *环境.名字池, 环境.根表, 环境.子链,
                    全库收窄存储, 环境.池, 环境.组)) {
        全库候选 = false;
        全库收窄 = &全库收窄存储;
        if (全库收窄->empty()) {
            返回ID数组.clear();
            return true;
        }
    }
    if (全库候选) {
        // 顶层 SQL 的 FROM alltable：不建 4.7M ID 数组，直接按行区块扫描。
        const std::size_t 槽数 = 环境.库->槽数();
        const SQL::谓词 *条件 = 参数.m_SQL编译.条件.get();
        const bool 读正文 = 条件含文件内容(*条件);
        const bool 报进度 = 读正文 && 环境.结果对象 != nullptr && 环境.结果对象->有进度回调();
        std::atomic<std::size_t> 已处理{0};
        /* 全库直扫分支原先只返回值，漏了与 `扫描一段` 同款的片段推送：
           `SELECT * FROM alltable WHERE FileContent ...` 走的正是这里，宿主即使注册了
           SNIPPET 也一条都收不到（2026-11-25 用户反馈“能搜索到但看不到内容片段”）。 */
        const bool 要片段 = 环境.结果对象 != nullptr && 环境.结果对象->有片段回调() &&
                            条件 != nullptr && 条件有可定位内容命中(*条件);
        auto 查一行 = [&环境, &参数, 条件, 要片段, &已处理, 报进度, 槽数](
                         const 存储::数据库内存 &, std::int32_t ID,
                         std::size_t 序, int) -> std::int32_t {
            if ((序 & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) {
                return -1;
            }
            if (报进度) {
                const std::size_t 完成 = 已处理.fetch_add(1, std::memory_order_relaxed) + 1;
                if (完成 % SQL进度步长 == 0) {
                    报告SQL执行进度(环境, 参数, 完成, 槽数, true);
                }
            }
            SQL::数据库行取值 &行 = 取SQL线程行(环境);
            行.置ID(ID);
            if (!SQL::求值(*条件, 行)) return 0;
            if (要片段) 推送SQL内容片段(环境, 参数, 行, ID);
            return 1;
        };
        返回ID数组.clear();
        const bool 增量 = 环境.结果对象 != nullptr && SQL可增量提交(参数);
        if (增量) {
            // 文件内容查询保留旧源边扫边出的回调；按 ID 段提交，进度用已处理 ID/总槽数。
            const std::size_t 段长 = SQL增量段长;
            for (std::size_t 段首 = 0; 段首 < 槽数; 段首 += 段长) {
                if (执行已放弃(环境, 参数)) {
                    返回ID数组.clear();
                    return false;
                }
                const std::size_t 段尾 = std::min(段首 + 段长, 槽数);
                std::vector<std::int32_t> 段命中;
                for (std::size_t ID = 段首; ID < 段尾; ++ID) {
                    if (环境.库->取有效行地址(static_cast<std::int32_t>(ID)) == nullptr) continue;
                    if (查一行(*环境.库, static_cast<std::int32_t>(ID), ID, 0) == 1) {
                        段命中.push_back(static_cast<std::int32_t>(ID));
                    }
                }
                返回ID数组.insert(返回ID数组.end(), 段命中.begin(), 段命中.end());
                if (!段命中.empty() &&
                    !环境.结果对象->追加部分结果(段命中, 参数.m_搜索指纹,
                                                 static_cast<std::int32_t>(段尾),
                                                 static_cast<std::int32_t>(槽数))) {
                    返回ID数组.clear();
                    return false;
                }
            }
            if (报进度) 报告SQL执行进度(环境, 参数, 槽数, 槽数, true);
            return true;
        }
        if (环境.池 != nullptr && 环境.组 != nullptr) {
            多线程扫描全库(*环境.库, *环境.池, *环境.组, 返回ID数组, 查一行);
            if (执行已放弃(环境, 参数) || 环境.组->是否已取消()) {
                返回ID数组.clear();
                return false;
            }
            if (报进度) 报告SQL执行进度(环境, 参数, 槽数, 槽数, true);
            return true;
        }
        for (std::size_t ID = 0; ID < 槽数; ++ID) {
            if (执行已放弃(环境, 参数)) {
                返回ID数组.clear();
                return false;
            }
            if (环境.库->取有效行地址(static_cast<std::int32_t>(ID)) == nullptr) continue;
            if (查一行(*环境.库, static_cast<std::int32_t>(ID), ID, 0) == 1) {
                返回ID数组.push_back(static_cast<std::int32_t>(ID));
            }
        }
        if (报进度) 报告SQL执行进度(环境, 参数, 槽数, 槽数, true);
        return true;
    }
    // 索引窄化（D-232：指针语义——无约束可窄时零拷贝直用原候选）
    std::vector<std::int32_t> 收窄存储;
    const std::vector<std::int32_t> &收窄 =
        全库收窄 != nullptr
            ? *全库收窄
            : *尝试窄化(*参数.m_SQL编译.条件, 候选ID数组, *环境.库, *环境.名字池, 环境.根表,
                        环境.子链, 环境.池, 环境.组, 收窄存储);
    返回ID数组.clear();
    返回ID数组.reserve(收窄.size());

    const SQL::谓词 *条件 = 参数.m_SQL编译.条件.get();
    const bool 读正文 = 条件含文件内容(*条件);
    const bool 报进度 = 读正文 && 环境.结果对象 != nullptr && 环境.结果对象->有进度回调();
    const std::size_t 候选总数 = 收窄.size();
    std::atomic<std::size_t> 已处理{0};
    const bool 增量 = 环境.结果对象 != nullptr && SQL可增量提交(参数);
    if (!增量) {
        // 旧源 SQL查询:2857-3027：非增量没有 256 段提交开销，直接对候选数组
        // 整体并行求值；命中按候选顺序回填，和原版「一段内 TBB 并行、命中写回原序」一致。
        if (环境.池 != nullptr && 环境.组 != nullptr) {
            const bool 要片段 = 环境.结果对象 != nullptr && 环境.结果对象->有片段回调() &&
                                条件 != nullptr && 条件有可定位内容命中(*条件);
            多线程扫描(*环境.库, *环境.池, *环境.组, 收窄, 返回ID数组,
                       [&环境, &参数, 条件, 要片段, &已处理, 报进度, 候选总数](
                           const 存储::数据库内存 &, std::int32_t ID,
                           std::size_t 序,
                           int) -> std::int32_t {
                           if ((序 & 任务检查间隔) == 0 && 执行已放弃(环境, 参数)) {
                               return -1;
                           }
                           if (报进度) {
                               const std::size_t 完成 =
                                   已处理.fetch_add(1, std::memory_order_relaxed) + 1;
                               if (完成 % SQL进度步长 == 0) {
                                   报告SQL执行进度(环境, 参数, 完成, 候选总数, true);
                               }
                           }
                           SQL::数据库行取值 &行 = 取SQL线程行(环境);
                           行.置ID(ID);
                           if (SQL::求值(*条件, 行)) {
                               if (要片段) 推送SQL内容片段(环境, 参数, 行, ID);
                               return 1;
                           }
                           return 0;
                       });
            if (执行已放弃(环境, 参数) || 环境.组->是否已取消()) {
                返回ID数组.clear();
                return false;
            }
            if (报进度) 报告SQL执行进度(环境, 参数, 候选总数, 候选总数, true);
            return true;
        }
        // 单测/无池环境：保留原来的串行扫描路径。
    }

    const std::size_t 段长 = 增量 ? SQL增量段长 : 收窄.size();
    bool 被取消 = false;

    for (std::size_t 段首 = 0; 段首 < 收窄.size(); 段首 += 段长) {
        if (执行已放弃(环境, 参数)) {
            被取消 = true;
            break;
        }
        const std::size_t 段尾 = std::min(段首 + 段长, 收窄.size());
        std::vector<std::int32_t> 段命中;
        扫描一段(环境, 参数, 段首, 段尾, 收窄, 段命中);
        if (执行已放弃(环境, 参数)) {
            被取消 = true;
            break;
        }
        返回ID数组.insert(返回ID数组.end(), 段命中.begin(), 段命中.end());
        if (增量 && !段命中.empty()) {
            // 旧源 :2998-3008 收集段命中 → 追加部分结果（假 = 按取消口径收尾）
            if (!环境.结果对象->追加部分结果(段命中, 参数.m_搜索指纹,
                                             static_cast<std::int32_t>(段尾),
                                             static_cast<std::int32_t>(收窄.size()))) {
                被取消 = true;
                break;
            }
        }
        if (报进度 && (段尾 % SQL进度步长 == 0 || 段尾 == 候选总数)) {
            报告SQL执行进度(环境, 参数, 段尾, 候选总数, true);
        }
        if (!增量) {
            break;  // 单段模式扫完即止
        }
    }
    if (报进度 && !被取消) {
        报告SQL执行进度(环境, 参数, 候选总数, 候选总数, true);
    }
    return !被取消;
}

}  // namespace 迅捷搜::查询
