// 查询/SQL执行公共.cpp
// 见 SQL执行公共.h。
#include "SQL执行公共.h"

#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../存储/文件读取限制.h"
#include "../存储/文件内容读取.h"
#include "../存储/文档抽取/文档文本提取.h"
#include "../存储/别名表.h"
#include "../SQL/常量数值.h"
#include "../筛选器/文件筛选器.h"
#include "../索引/文件路径索引.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"
#include "../平台/平台.h"
#include "../结果/搜索结果集.h"

#include <algorithm>
#include <atomic>
#include <memory>

namespace 迅捷搜::查询 {

// 任务是否被放弃（任务控制 + 指纹换代）
bool 执行已放弃(const SQL执行环境 &环境, const 并行搜索参数 &参数) {
    if (环境.任务 != nullptr && 环境.任务->已放弃.load(std::memory_order_relaxed)) return true;
    if (参数.m_任务 != nullptr && 参数.m_任务->已放弃.load(std::memory_order_relaxed)) return true;
    if (参数.m_停止查询 && 参数.m_停止查询()) return true;
    if (环境.停止查询 && 环境.停止查询()) return true;
    return false;
}

// 只依赖环境的取消口径（文件内容虚拟字段读取途中用；参数级停止查询在调用线程的行缓存上另设）
static bool 环境已放弃(const SQL执行环境 &环境) {
    if (环境.任务 != nullptr && 环境.任务->已放弃.load(std::memory_order_relaxed)) return true;
    return 环境.停止查询 && 环境.停止查询();
}

// SQL 并行扫描的每线程行取值缓存：数据库行取值带 4 个 string 缓冲，
// 逐行构造会反复分配；TBB 工作线程各持一份，只改 ID/缓存失效。
SQL::数据库行取值 &取SQL线程行(const SQL执行环境 &环境) {
    struct 线程缓存 {
        const 存储::数据库内存 *库 = nullptr;
        const 存储::名字池 *池 = nullptr;
        const 存储::文件读取限制 *限制 = nullptr;
        const 存储::别名表 *别名 = nullptr;
        const 筛选器::文件筛选器 *筛选器 = nullptr;
        const 存储::自定义字段集 *自定义字段 = nullptr;
        const 结果::搜索结果集 *回调结果 = nullptr;
        std::int32_t 搜索指纹 = 0;
        std::unique_ptr<SQL::数据库行取值> 行;
    };
    thread_local 线程缓存 缓存;
    if (缓存.库 != 环境.库 || 缓存.池 != 环境.名字池 || 缓存.限制 != 环境.读取限制 ||
        缓存.别名 != 环境.别名表 || 缓存.筛选器 != 环境.筛选器 ||
        缓存.自定义字段 != 环境.自定义字段 || 缓存.回调结果 != 环境.内容读取回调结果 ||
        缓存.搜索指纹 != 环境.搜索指纹 || !缓存.行) {
        缓存.库 = 环境.库;
        缓存.池 = 环境.名字池;
        缓存.限制 = 环境.读取限制;
        缓存.别名 = 环境.别名表;
        缓存.筛选器 = 环境.筛选器;
        缓存.自定义字段 = 环境.自定义字段;
        缓存.回调结果 = 环境.内容读取回调结果;
        缓存.搜索指纹 = 环境.搜索指纹;
        缓存.行 = std::make_unique<SQL::数据库行取值>(*环境.库, *环境.名字池, 环境.读取限制,
                                                     环境.别名表, 环境.子链, 环境.筛选器,
                                                     环境.自定义字段);
        装配行内容读取回调(*缓存.行, 环境);
    }
    缓存.行->置取消([&环境]() { return 环境已放弃(环境); });
    return *缓存.行;
}

int 触发即将读取文件内容回调(const 结果::搜索结果集 *结果对象, std::int32_t 搜索指纹,
                         std::int32_t ID, std::string_view 完整路径, std::int64_t 文件大小) {
    if (结果对象 == nullptr || !结果对象->有即将读取文件内容回调()) {
        return 0;
    }
    return 结果对象->事件_即将读取文件内容(搜索指纹, ID, 完整路径, 文件大小);
}

std::function<int(std::int32_t, std::string_view, std::int64_t)> 构造文件内容读取回调(
    const SQL执行环境 &环境) {
    const 结果::搜索结果集 *结果对象 = 环境.内容读取回调结果;
    if (结果对象 == nullptr || !结果对象->有即将读取文件内容回调()) {
        return {};
    }
    const std::int32_t 指纹 = 环境.搜索指纹;
    return [结果对象, 指纹](std::int32_t ID, std::string_view 完整路径, std::int64_t 文件大小) {
        return 结果对象->事件_即将读取文件内容(指纹, ID, 完整路径, 文件大小);
    };
}

std::function<void(std::int32_t, std::string_view, int, std::int64_t, std::int64_t)>
构造文件内容读取结果回调(const SQL执行环境 &环境) {
    const 结果::搜索结果集 *结果对象 = 环境.内容读取回调结果;
    if (结果对象 == nullptr || !结果对象->有读取文件内容后回调()) {
        return {};
    }
    const std::int32_t 指纹 = 环境.搜索指纹;
    return [结果对象, 指纹](std::int32_t ID, std::string_view 完整路径, int 状态,
                           std::int64_t 正文字节数, std::int64_t 耗时毫秒) {
        结果对象->事件_读取文件内容后(指纹, ID, 完整路径, 状态, 正文字节数, 耗时毫秒);
    };
}

void 装配行内容读取回调(SQL::数据库行取值 &行, const SQL执行环境 &环境) {
    auto 回调 = 构造文件内容读取回调(环境);
    if (回调) {
        行.置文件内容读取回调(std::move(回调));
    } else {
        行.清除文件内容读取回调();
    }
    auto 结果回调 = 构造文件内容读取结果回调(环境);
    if (结果回调) {
        行.置文件内容读取结果回调(std::move(结果回调));
    } else {
        行.清除文件内容读取结果回调();
    }
}

// SELECT DISTINCT 的投影键：按输出的真实值构造，不能用 ID（不同 ID 可能投影相同）。
// 长度前缀避免文本里出现分隔符造成不同行拼出同一个键。
std::string SQL投影去重键(const SQL::SQL查询计划 &计划, const SQL执行环境 &环境,
                            const 并行搜索参数 &参数, SQL::数据库行取值 &行,
                            std::int32_t ID) {
    if (计划.目标为星号 || 计划.目标列.empty()) return "#ID:" + std::to_string(ID);
    std::string 键;
    for (std::size_t 列序 = 0; 列序 < 计划.目标列.size(); ++列序) {
        const SQL::列类型 列 = 计划.目标列[列序];
        const SQL::标量函数 函数 =
            列序 < 计划.目标函数.size() ? 计划.目标函数[列序] : SQL::标量函数::无;
        const std::int64_t 参数1 = 列序 < 计划.目标参数1.size() ? 计划.目标参数1[列序] : 0;
        const std::int64_t 参数2 = 列序 < 计划.目标参数2.size() ? 计划.目标参数2[列序] : 0;
        static const std::string 空参数文本;
        const std::string &参数文本 =
            列序 < 计划.目标参数文本.size() ? 计划.目标参数文本[列序] : 空参数文本;
        const SQL::列类型 参数列 =
            列序 < 计划.目标参数列.size() ? 计划.目标参数列[列序] : SQL::列类型::未知;
        const SQL::目标条件分支 *分支 =
            列序 < 计划.目标条件.size() ? 计划.目标条件[列序].get() : nullptr;
        auto 加文本 = [&键](std::string_view 值) {
            键 += "T";
            键 += std::to_string(值.size());
            键 += ':';
            键.append(值.data(), 值.size());
            键 += ';';
        };
        auto 加整数 = [&键](std::int64_t 值) {
            键 += "I";
            键 += std::to_string(值);
            键 += ';';
        };
        auto 加空值 = [&键]() { 键 += "N;"; };
        auto 加浮点 = [&键](double 值) {
            if (值 == 0.0) 值 = 0.0;  // SQL 中 -0.0 与 0.0 同值，DISTINCT 不得分成两行
            char 缓冲[64];
            std::snprintf(缓冲, sizeof(缓冲), "F%.17g;", 值);
            键 += 缓冲;
        };
        const bool 自定义空 = SQL::是自定义列(列) && 行.是空值(列);
        if (自定义空 && 函数 != SQL::标量函数::合并空 && 函数 != SQL::标量函数::条件) {
            // NULLIF(自定义 NULL, 参数) 结果就是 NULL（与投影同口径），必须进空值键；
            // 不能因初始条件排除了 空值如果相等 而走到下面拿空串去比较。
            加空值();
            continue;
        }
        switch (函数) {
            case SQL::标量函数::长度:
            case SQL::标量函数::字节长度: {
                const std::string_view 文本 = 行.取文本(列);
                加整数(函数 == SQL::标量函数::长度
                           ? static_cast<std::int64_t>(工具::UTF8字符数(文本))
                           : static_cast<std::int64_t>(文本.size()));
                break;
            }
            case SQL::标量函数::MD5:
                if (列 == SQL::列类型::文件内容) 加文本(内容MD5(环境, 参数, ID));
                else {
                    const std::string_view 文本 = 行.取文本(列);
                    加文本(文本.empty() ? std::string_view{}
                                         : std::string_view{工具::计算MD5大写(文本)});
                }
                break;
            case SQL::标量函数::日期截断:
                加文本(SQL::截断时间文本(行.取时间原始秒(列),
                                         static_cast<SQL::时间截断单位>(参数1)));
                break;
            case SQL::标量函数::子串: {
                const std::string_view 文本 = 行.取文本(列);
                加文本(SQL::子串视图(文本, 参数1, 参数2));
                break;
            }
            case SQL::标量函数::合并空: {
                const std::string_view 文本 = 行.取文本(列);
                const bool 原始空 = SQL::是自定义列(列) ? 行.是空值(列) : 文本.empty();
                if (原始空) {
                    if (参数列 != SQL::列类型::未知) {
                        if (行.是空值(参数列)) 加空值();
                        else 加文本(行.取文本(参数列));
                    } else {
                        加文本(参数文本);
                    }
                } else {
                    加文本(文本);
                }
                break;
            }
            case SQL::标量函数::空值如果相等: {
                const std::string_view 文本 = 行.取文本(列);
                if (参数列 != SQL::列类型::未知) {
                    if (!行.是空值(参数列) && 文本 == 行.取文本(参数列)) 加空值();
                    else 加文本(文本);
                } else if (文本 == 参数文本) {
                    加空值();
                } else {
                    加文本(文本);
                }
                break;
            }
            case SQL::标量函数::条件:
                加文本(分支 == nullptr || 分支->条件 == nullptr
                           ? std::string_view{}
                           : (SQL::求值(*分支->条件, 行) ? std::string_view{分支->当值}
                                                        : std::string_view{分支->否则值}));
                break;
            case SQL::标量函数::类型转换:
                if (参数2 == 1) 加整数(行.取整数(列));
                else if (SQL::是否文本列(列)) 加文本(行.取文本(列));
                else if (SQL::是否浮点列(列)) 加文本(SQL::浮点数值文本(行.取浮点(列)));
                else 加文本(std::to_string(行.取整数(列)));
                break;
            case SQL::标量函数::小写:
            case SQL::标量函数::大写: {
                std::string 目标;
                平台::转换文本(行.取文本(列),
                            函数 == SQL::标量函数::小写 ? 1 : 2, 目标);
                加文本(目标);
                break;
            }
            case SQL::标量函数::大写子串: {
                std::string 目标;
                平台::转换文本(SQL::子串视图(行.取文本(列), 参数1, 参数2), 2, 目标);
                加文本(目标);
                break;
            }
            case SQL::标量函数::无:
            default:
                if (SQL::是自定义列(列) && 行.是空值(列)) {
                    加空值();
                } else if (SQL::是否浮点列(列)) {
                    加浮点(行.取浮点(列));
                } else if (SQL::是否文本列(列)) {
                    加文本(行.取文本(列));
                } else {
                    加整数(行.取整数(列));
                }
                break;
        }
    }
    return 键;
}

bool SQL投影含变换(const SQL::SQL查询计划 &计划) {
    for (SQL::标量函数 函数 : 计划.目标函数) {
        if (函数 != SQL::标量函数::无) return true;
    }
    for (const auto &分支 : 计划.目标条件) {
        if (分支 != nullptr) return true;
    }
    return false;
}

// 只认「单个 COUNT(*) 比较整数常量」这一种 HAVING 形态；其它谓词树（AND/OR/多聚合）
// 一律走泛型后处理。返回 true 时 运算/值 有效。
bool 单一计数HAVING(const SQL::聚合计划 &计划, SQL::比较运算 &运算,
                          std::int64_t &值, int &聚合索引) {
    const SQL::谓词 *条件 = 计划.HAVING.get();
    if (条件 == nullptr || 条件->类型 != SQL::谓词类型::比较 || !条件->是聚合 ||
        条件->右是聚合 || 条件->右列有效 || 条件->函数 != SQL::谓词标量函数::无 ||
        条件->子条件 != nullptr || !条件->子.empty() ||
        条件->常量.是文本 || 条件->常量.是浮点 ||
        条件->常量.是空值) {
        return false;
    }
    if (条件->聚合.函数 != SQL::聚合函数::计数 || !条件->聚合.目标为星号 ||
        条件->聚合.是否DISTINCT || 条件->聚合索引 < 0 ||
        static_cast<std::size_t>(条件->聚合索引) >= 计划.聚合.size()) {
        return false;
    }
    const SQL::聚合项 &被测 = 计划.聚合[static_cast<std::size_t>(条件->聚合索引)];
    if (被测.函数 != SQL::聚合函数::计数 || !被测.目标为星号 || 被测.是否DISTINCT ||
        被测.过滤条件 != nullptr) {
        return false;
    }
    运算 = 条件->运算;
    值 = 条件->常量.整数;
    聚合索引 = 条件->聚合索引;
    return true;
}

// 组的某个聚合值（HAVING/排序键用）：先按聚合函数+目标列定位，再走累加器/聚合值数组。
double 组聚合值(const SQL::SQL聚合分组项 &组, const std::vector<SQL::聚合累加器> &累加组,
                const SQL::聚合计划 &计划, const SQL::排序项 &键) {
    std::size_t 匹配 = 0;
    bool 命中 = false;
    if (键.聚合索引 >= 0 &&
        static_cast<std::size_t>(键.聚合索引) < 计划.聚合.size()) {
        匹配 = static_cast<std::size_t>(键.聚合索引);
        命中 = true;
    } else {
        for (std::size_t i = 0; i < 计划.聚合.size(); ++i) {
            const SQL::聚合项 &项 = 计划.聚合[i];
            if (项.函数 != 键.聚合) continue;
            if (项.目标为星号 != 键.聚合目标为星号) continue;
            if (!键.聚合目标为星号 && 项.目标列 != 键.聚合目标列) continue;
            if (项.是否DISTINCT != 键.聚合是否DISTINCT) continue;
            if (项.过滤条件 != nullptr) continue;
            匹配 = i;
            命中 = true;
            break;
        }
    }
    if (命中 && 匹配 < 累加组.size()) {
        const SQL::聚合项 &项 = 计划.聚合[匹配];
        // 自定义浮点列的 SUM/AVG/MIN/MAX 只写 m_浮点和/m_浮点极值，m_整数和/极值恒为 0；
        // 聚合排序必须走 取浮点，否则 ORDER BY SUM(小数) 会把所有组看成 0。
        if (!项.目标为星号 && 项.函数 != SQL::聚合函数::计数 &&
            SQL::是否浮点列(项.目标列)) {
            return 累加组[匹配].取浮点();
        }
        // 旧源 排序/HAVING 统一取 后处理_取聚合值_索引 的长整数值（AVG=整数除法）。
        return static_cast<double>(累加组[匹配].取整数());
    }
    if (命中 && 匹配 < 组.聚合值数组.size()) {
        return static_cast<double>(组.聚合值数组[匹配]);
    }
    // 无累加器：回退分组项旧源字段
    switch (键.聚合) {
        case SQL::聚合函数::计数: return static_cast<double>(组.计数);
        case SQL::聚合函数::求和: return static_cast<double>(组.求和值);
        case SQL::聚合函数::最小: return static_cast<double>(组.最小值);
        case SQL::聚合函数::最大: return static_cast<double>(组.最大值);
        default: return static_cast<double>(组.计数);
    }
}

// 旧源 数据库:7302 `数据库_取文件内容MD5`：目录/打不开/读失败返回空；
// 整文件流式读，不受 文件读取限制 的 2M 上限约束；读盘过程响应取消。
// 成功 用于分组聚合：空串不是合法 MD5 键（多个不同大小的不可读文件会错误并组），
// 分组路径遇成功=false 必须整行判无效；SELECT/WHERE/ORDER BY 仍按旧源输出空串。
std::string 内容MD5(const SQL执行环境 &环境, const 并行搜索参数 &参数, std::int32_t ID,
                    bool *成功) {
    if (成功 != nullptr) *成功 = false;
    if (环境.库 == nullptr || 环境.名字池 == nullptr || 环境.库->是否目录(ID)) {
        return {};
    }
    std::string 完整路径;
    if (!索引::取文件完整路径(*环境.库, *环境.名字池, ID, 完整路径)) {
        return {};
    }
    const auto 取消 = [&]() { return 执行已放弃(环境, 参数); };
    // Office 文档的 FileContent 是抽取后的正文（不是磁盘原始字节）：MD5(FileContent)
    // 的 SELECT/GROUP BY/ORDER BY 与 WHERE 谓词、Lua f.md5 必须同口径，统一走取文件内容。
    if (环境.读取限制 != nullptr) {
        const std::int32_t 文件名索引 = 环境.库->取文件名索引(ID);
        if (文件名索引 >= 0 && 环境.名字池->是否有效(static_cast<std::size_t>(文件名索引))) {
            const std::string_view 文件名 = 环境.名字池->取文本(static_cast<std::size_t>(文件名索引));
            if (存储::是文档文件名(文件名)) {
                std::string 内容;
                if (!存储::取文件内容(*环境.库, *环境.名字池, *环境.读取限制, ID, 内容, 取消)) {
                    return {};
                }
                if (成功 != nullptr) *成功 = true;
                return 工具::计算MD5大写(内容);
            }
        }
    }
    std::string 摘要;
    if (!平台::计算文件MD5(完整路径, 摘要, 取消)) {
        return {};
    }
    if (成功 != nullptr) *成功 = true;
    return 摘要;
}

bool 文本列可稳定视图(SQL::列类型 列) {
    switch (列) {
        case SQL::列类型::文件名:
        case SQL::列类型::主文件名:
        case SQL::列类型::扩展名:
            return true;
        default:
            return false;
    }
}

// D-236：单个排序项的键类别（0=整数 1=名字池稳定视图 2=拷贝字符串）。
// 列向缓存（构建排序键缓存）与行向流式 top-K 共用同一判定，避免两套口径漂移。
// P2-37：ORDER BY 文本列上的标量函数（lower/upper/md5/substr/coalesce/nullif）在旧源里
// 走数值排序分支，取的是该列的底层整数键（名字池排序序），函数值本身被丢弃；
// 只有 length/octet_length 这一类出整数的函数才真正用函数值。这里照旧源补名字池名次。
std::int64_t 文本列排序名次(SQL::数据库行取值 &行, const SQL执行环境 &环境,
                            std::int32_t ID, SQL::列类型 列) {
    std::int32_t 槽 = -1;
    if (列 == SQL::列类型::文件名) {
        槽 = 行.库().取文件名索引(ID);
    } else if (列 == SQL::列类型::父名称 || 列 == SQL::列类型::父路径 ||
               列 == SQL::列类型::任何父名称) {
        // 旧源 DouQuPaiXuZiDuanZhi case 4/5/6：都是父目录名次（5 任何父名称同款）
        const std::int32_t 父 = 行.库().取父索引(ID);
        if (父 >= 0) 槽 = 行.库().取文件名索引(父);
    } else if (列 == SQL::列类型::别名) {
        // 旧源 case 17：别名槽的名次
        std::int32_t 别名槽 = -1;
        if (环境.别名表 != nullptr && 环境.别名表->取(ID, 别名槽) && 别名槽 >= 0) {
            槽 = 别名槽;
        }
    } else if (列 == SQL::列类型::文件属性) {
        // 旧源 case 16：属性原始整数（Fattr 在本层是文本列，但排序走数值分支取原始值）
        return 行.库().取文件属性(ID);  // 缓存偏移直读，免每行字符串哈希查表
    }
    // 其余文本列（根目录/文件路径/主文件名/扩展名/文件内容）不在旧源 switch 内 → 恒 0（不排序）
    if (槽 < 0) return 0;
    if (环境.名字池 != nullptr) return 环境.名字池->取名次(static_cast<std::size_t>(槽));
    return 槽;
}

std::uint8_t 排序项类别(const SQL::排序项 &键) {
    // 旧源 rg_HouChuLi_PaiXu（vpkg_SQL查询后处理.cpp:1087-1166）：只有 length/octet_length
    // 真用函数值；其余一切函数值被丢弃——数值列取列原始值（DouQuPaiXuZiDuanZhi），文本列取
    // 名次/0（D-SQL-5：ORDER BY lower(size) 按大小排序、date_trunc('day',ModTime) 按原始秒排序）。
    // 无函数的文本列走文本视图比较。
    const bool 函数出整数 =
        键.函数 == SQL::标量函数::长度 || 键.函数 == SQL::标量函数::字节长度;
    if (键.函数 == SQL::标量函数::无 && SQL::是自定义列(键.列)) {
        const std::int32_t 类型 = SQL::自定义列类型值(键.列);
        if (类型 == 5 || 类型 == 6) return 3;
    }
    const bool 文本列丢函数值 =
        键.函数 != SQL::标量函数::无 && SQL::是否文本列(键.列) && !函数出整数 &&
        !SQL::是自定义列(键.列);
    if (函数出整数 || 文本列丢函数值 || !SQL::是否文本列(键.列)) {
        return 0;
    }
    if (键.函数 == SQL::标量函数::无 && 文本列可稳定视图(键.列)) {
        return 1;
    }
    return 2;
}

// 取一个排序项对某行的键值。共用给 列向缓存提取 与 行向流式 top-K。
void 取排序项键(SQL::数据库行取值 &行, const SQL执行环境 &环境, const 并行搜索参数 &参数,
                std::int32_t ID, const SQL::排序项 &键项, std::uint8_t 类别, 排序键值 &出,
                std::string *拷贝出) {
    if (类别 == 3) {
        出.浮点 = 行.取浮点(键项.列);
        return;
    }
    if (类别 == 0) {
        if (键项.函数 == SQL::标量函数::长度 || 键项.函数 == SQL::标量函数::字节长度) {
            const std::string_view 原始 = 行.取文本(键项.列);
            出.整数 = 键项.函数 == SQL::标量函数::长度
                          ? static_cast<std::int64_t>(工具::UTF8字符数(原始))
                          : static_cast<std::int64_t>(原始.size());
        } else if (键项.函数 != SQL::标量函数::无 && SQL::是否文本列(键项.列)) {
            出.整数 = 文本列排序名次(行, 环境, ID, 键项.列);
        } else {
            出.整数 = 行.取整数(键项.列);
        }
        return;
    }
    const std::string_view 原始 = 行.取文本(键项.列);
    if (类别 == 1) {
        出.视图 = 原始;
        return;
    }
    std::string &目标拷贝 = 拷贝出 != nullptr ? *拷贝出 : 出.拷贝;
    switch (键项.函数) {
        case SQL::标量函数::日期截断:
            // 旧源 GeShiHuaJieDuanShiJian 吃原始 1601 秒（函数值在排序中本被丢弃，
            // 本分支仅残留路径防口径漂移）
            目标拷贝 = SQL::截断时间文本(行.取时间原始秒(键项.列),
                                        static_cast<SQL::时间截断单位>(键项.参数1));
            break;
        case SQL::标量函数::子串: {
            const std::string_view 子 = SQL::子串视图(原始, 键项.参数1, 键项.参数2);
            目标拷贝.assign(子.data(), 子.size());
            break;
        }
        case SQL::标量函数::合并空: {
            // 自定义字符串列的 NULL 与合法空串是两回事，只有真 NULL 才回退参数文本。
            const bool 原始空 = SQL::是自定义列(键项.列) ? 行.是空值(键项.列) : 原始.empty();
            if (原始空) {
                目标拷贝 = 键项.参数文本;
            } else {
                目标拷贝.assign(原始.data(), 原始.size());
            }
            break;
        }
        case SQL::标量函数::空值如果相等: {
            const bool 原始空 = SQL::是自定义列(键项.列) && 行.是空值(键项.列);
            if (原始空 || 原始 == 键项.参数文本) {
                目标拷贝.clear();
            } else {
                目标拷贝.assign(原始.data(), 原始.size());
            }
            break;
        }
        case SQL::标量函数::MD5:
            if (键项.列 == SQL::列类型::文件内容) {
                目标拷贝 = 内容MD5(环境, 参数, ID);
            } else if (原始.empty()) {
                目标拷贝.clear();
            } else {
                目标拷贝 = 工具::计算MD5大写(原始);
            }
            break;
        case SQL::标量函数::小写:
        case SQL::标量函数::大写:
            平台::转换文本(原始, 键项.函数 == SQL::标量函数::小写 ? 1 : 2, 目标拷贝);
            break;
        case SQL::标量函数::大写子串:
            平台::转换文本(SQL::子串视图(原始, 键项.参数1, 键项.参数2), 2, 目标拷贝);
            break;
        default:
            目标拷贝.assign(原始.data(), 原始.size());
            break;
    }
}

bool 排序读文件内容(const std::vector<SQL::排序项> &排序) {
    for (const SQL::排序项 &键 : 排序) {
        if (!键.按聚合值 && 键.列 == SQL::列类型::文件内容) return true;
    }
    return false;
}

void 报告SQL执行进度(const SQL执行环境 &环境, const 并行搜索参数 &参数,
                    std::size_t 已扫描, std::size_t 候选总数, bool 读正文) {
    if (环境.结果对象 == nullptr || 候选总数 == 0) return;
    if (!环境.结果对象->有进度回调()) return;
    if (已扫描 > 候选总数) 已扫描 = 候选总数;
    const auto 上限 = static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max());
    环境.结果对象->事件_执行进度(
        参数.m_搜索指纹,
        static_cast<std::int32_t>(std::min(已扫描, 上限)),
        static_cast<std::int32_t>(std::min(候选总数, 上限)),
        读正文 ? 结果::搜索结果集::进度标记_读取文件内容 : 0);
}

// 成功=所有排序键已预提取，可并行排序；标量函数/拼接路径列逐行只计算一次并拷成 string。
bool 构建排序键缓存(const SQL执行环境 &环境, const 并行搜索参数 &参数,
                    const std::vector<std::int32_t> &ID数组,
                    const std::vector<SQL::排序项> &排序, std::vector<SQL排序键缓存> &缓存) {
    缓存.clear();
    缓存.reserve(排序.size());
    for (const SQL::排序项 &键 : 排序) {
        SQL排序键缓存 项;
        项.列 = 键.列;
        项.函数 = 键.函数;
        项.参数1 = 键.参数1;
        项.参数2 = 键.参数2;
        项.参数文本 = 键.参数文本;
        项.升序 = 键.升序;
        项.文本 = SQL::是否文本列(键.列) ||
                  (键.函数 == SQL::标量函数::MD5 || 键.函数 == SQL::标量函数::小写 ||
                   键.函数 == SQL::标量函数::大写 || 键.函数 == SQL::标量函数::日期截断 ||
                   键.函数 == SQL::标量函数::子串 || 键.函数 == SQL::标量函数::合并空 ||
                   键.函数 == SQL::标量函数::空值如果相等);
        项.类别 = 排序项类别(键);  // D-236：与行向流式 top-K 共用判定
        项.项定义 = 键;
        if (项.类别 == 1) {
            项.文本视图.resize(ID数组.size());
        } else if (项.类别 == 2) {
            项.文本拷贝.resize(ID数组.size());
        } else if (项.类别 == 3) {
            项.浮点.resize(ID数组.size());
        } else {
            项.整数.resize(ID数组.size());
        }
        缓存.push_back(std::move(项));
    }
    if (缓存.empty()) return true;

    const bool 报进度 = 排序读文件内容(排序) && 环境.结果对象 != nullptr &&
                        环境.结果对象->有进度回调();
    std::atomic<std::size_t> 已处理{0};
    const auto 提取一列 = [&](std::size_t 序) {
        SQL::数据库行取值 &行 = 取SQL线程行(环境);
        const std::int32_t ID = ID数组[序];
        行.置ID(ID);
        排序键值 键值;
        for (SQL排序键缓存 &键 : 缓存) {
            取排序项键(行, 环境, 参数, ID, 键.项定义, 键.类别, 键值);
            if (键.类别 == 0) {
                键.整数[序] = 键值.整数;
            } else if (键.类别 == 3) {
                键.浮点[序] = 键值.浮点;
            } else if (键.类别 == 1) {
                键.文本视图[序] = 键值.视图;
            } else {
                键.文本拷贝[序] = std::move(键值.拷贝);
            }
        }
        if (报进度) {
            const std::size_t 完成 = 已处理.fetch_add(1, std::memory_order_relaxed) + 1;
            if (完成 % SQL进度步长 == 0) {
                报告SQL执行进度(环境, 参数, 完成, ID数组.size(), true);
            }
        }
    };
    if (环境.池 != nullptr && 环境.组 != nullptr) {
        const std::size_t 数量 = ID数组.size();
        平台::并行循环(*环境.池, *环境.组, 0, 数量, 提取一列);
    } else {
        for (std::size_t i = 0; i < ID数组.size(); ++i) 提取一列(i);
    }
    if (报进度) {
        报告SQL执行进度(环境, 参数, ID数组.size(), ID数组.size(), true);
    }
    return true;
}

// 旧源 SQL字段:245 列类型是否整数分组键：只有
// FName/ParentName/ParentPath/RootDir 有稳定的底层整数 ID，可免字符串哈希；
// 数值/时间/FileType 列一律走文本键（原版对这些列返回假）。
bool 支持整数分组键(SQL::列类型 列) {
    if (!SQL::是否文本列(列)) return false;
    switch (列) {
        case SQL::列类型::文件名:
        case SQL::列类型::父名称:
        case SQL::列类型::父路径:
        case SQL::列类型::根目录:
            return true;
        default:
            return false;
    }
}

// 纯 COUNT(*)、无 HAVING / DISTINCT 的聚合组不需要每组建一条 聚合累加器 vector：
// 组成员数就是计数，组.计数已在并组时维护。4.7M 行按 FName 分组能省掉 1.4M 次
// 内层 vector 分配。
bool 可省略聚合累加器(const SQL::聚合计划 &计划) {
    if (计划.聚合.empty() || 计划.HAVING != nullptr) return false;
    for (const SQL::聚合项 &项 : 计划.聚合) {
        if (项.函数 != SQL::聚合函数::计数 || !项.目标为星号 || 项.是否DISTINCT ||
            项.过滤条件 != nullptr) {
            return false;
        }
    }
    return true;
}

}  // namespace 迅捷搜::查询
