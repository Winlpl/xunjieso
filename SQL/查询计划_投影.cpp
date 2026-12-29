// SQL/查询计划_投影.cpp
// 从 查询计划.cpp 拆出：SELECT 目标列表（星号/列/标量函数/CASE/CAST/COALESCE/NULLIF）。
#include "查询计划内部.h"
#include "常量数值.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

namespace 迅捷搜::SQL {

namespace 查询计划内部 {

bool 解析投影目标(const JSON值 &select, SQL查询计划 &输出, std::string &错误,
                 int &错误字节位置) {
    const bool 聚合分组查询 = 取对象(&select, "groupClause") != nullptr;
    auto 报列参数错 = [&](const 列参数读取结果 &诊断, std::string_view 说明,
                          const JSON值 *兜底节点) {
        switch (诊断.状态) {
            case 列参数读取结果::状态::未知列:
                错误 = "未知列名: " + 诊断.列名;
                break;
            case 列参数读取结果::状态::缺参数:
                错误 = std::string(说明) + "缺少参数";
                break;
            case 列参数读取结果::状态::不是列引用:
                错误 = std::string(说明) + "需要列引用参数";
                break;
            case 列参数读取结果::状态::列名为空:
                错误 = std::string(说明) + "列参数为空";
                break;
            case 列参数读取结果::状态::成功:
                break;
        }
        错误字节位置 = 诊断.位置 >= 0 ? 诊断.位置 : 取位置(兜底节点);
    };
    // SELECT * 判定（旧源 是否目标星号）
    // 实测 AST：SELECT * 的 val 是 ColumnRef{fields:[{A_Star:{}}]}，不是裸 A_Star
    if (const JSON值 *targets = 取对象(&select, "targetList")) {
        if (targets->类型 == JSON类型::数组) {
            for (const JSON值 &项 : targets->数组) {
                const JSON值 *res = 取对象(&项, "ResTarget");
                const JSON值 *val = 取对象(res, "val");
                if (val == nullptr) {
                    continue;
                }
                if (取对象(val, "A_Star") != nullptr) {
                    输出.目标为星号 = true;
                    continue;
                }
                const JSON值 *colRef = 取对象(val, "ColumnRef");
                const JSON值 *fields = 取对象(colRef, "fields");
                if (fields != nullptr && fields->类型 == JSON类型::数组 && !fields->数组.empty() &&
                    取对象(&fields->数组[0], "A_Star") != nullptr) {
                    输出.目标为星号 = true;
                    continue;
                }
                // 显式目标列（旧源 输出字段名数组）：ColumnRef 单名才收，表达式目标已由编译层拒绝
                if (fields != nullptr && fields->类型 == JSON类型::数组 && fields->数组.size() == 1 &&
                    fields->数组[0].类型 == JSON类型::对象) {
                    // fields[0] 是 {String:{sval:...}} 包裹层（同 D-066 A_Star 的形状认知）
                    const std::string_view 名 = 取对象(&fields->数组.back(), "String") != nullptr
                                                    ? 取对象(&fields->数组.back(), "String")->取文本("sval")
                                                    : fields->数组.back().取文本("sval");
                    const 列类型 列 = 列名到类型(名);
                    if (列 == 列类型::未知) {
                        错误 = "未知列名: ";
                        错误 += 名;
                        错误字节位置 = 取位置(val);
                        return false;
                    }
                    {
                        const std::string_view 别名 = res != nullptr ? res->取文本("name") : std::string_view{};
                        输出.目标列名.emplace_back(别名.empty() ? 名 : 别名);
                        输出.目标列.push_back(列);
                        输出.目标函数.push_back(标量函数::无);
                        输出.目标参数1.push_back(0);
                        输出.目标参数2.push_back(0);
                        输出.目标参数文本.emplace_back();
                        输出.目标参数列.push_back(列类型::未知);
                        输出.目标条件.emplace_back();
                    }
                    continue;
                }
                // SELECT 标量函数（LOWER/UPPER/MD5/LENGTH/OCTET_LENGTH）：底层仍是列引用，
                // 输出时按目标函数变换；旧源 SQL查询:1101-1502 求值_SELECT表达式文本。
                const JSON值 *函数节点 = 取对象(val, "FuncCall");
                if (函数节点 != nullptr) {
                    标量函数 函数 = 函数名到标量(取函数名末段(函数节点));
                    if (函数 == 标量函数::无) {
                        // 聚合函数由 解析聚合_自AST 负责；其它未知函数必须报错，不能静默 continue
                        // 让 SELECT 列表变空、查询退化成 0 行。
                        if (函数名到聚合函数(取函数名末段(函数节点)) != 聚合函数::无) continue;
                        错误 = "不支持的SELECT函数: ";
                        错误 += 取函数名末段(函数节点);
                        错误字节位置 = 取位置(val);
                        return false;
                    }
                    if (取对象(函数节点, "over") != nullptr) {
                        错误 = "窗口函数 OVER 暂不支持";
                        错误字节位置 = 取位置(val);
                        return false;
                    }
                    if (取对象(函数节点, "agg_filter") != nullptr) {
                        错误 = "标量函数不支持 FILTER";
                        错误字节位置 = 取位置(val);
                        return false;
                    }
                    {
                        std::size_t 最大参数数 = 1;
                        if (函数 == 标量函数::日期截断) 最大参数数 = 2;
                        else if (函数 == 标量函数::子串) 最大参数数 = 3;
                        else if (函数 == 标量函数::合并空 || 函数 == 标量函数::空值如果相等) {
                            最大参数数 = 2;
                        }
                        if (const JSON值 *多余 = 取函数多余参数(函数节点, 最大参数数)) {
                            if (函数 == 标量函数::日期截断) {
                                错误 = "DATE_TRUNC 只支持两个参数";
                            } else if (函数 == 标量函数::子串) {
                                错误 = "SUBSTRING 只支持最多三个参数";
                            } else if (函数 == 标量函数::合并空) {
                                错误 = "COALESCE 只支持两个参数";
                            } else if (函数 == 标量函数::空值如果相等) {
                                错误 = "NULLIF 只支持两个参数";
                            } else {
                                错误 = "标量函数 ";
                                错误 += 取函数名末段(函数节点);
                                错误 += " 只支持一个参数";
                            }
                            错误字节位置 = 取位置(多余);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                    }
                    列类型 列 = 列类型::未知;
                    int 文本列位置 = -1;
                    std::int64_t 参数1 = 0;
                    std::int64_t 参数2 = 0;
                    std::string 参数文本;
                    列类型 参数列 = 列类型::未知;
                    if (函数 == 标量函数::日期截断) {
                        const JSON值 *单位参数 = 取函数参数(函数节点, 0);
                        if (单位参数 == nullptr) {
                            错误 = "DATE_TRUNC 缺少单位参数";
                            错误字节位置 = 取位置(val);
                            return false;
                        }
                        const JSON值 *单位节点 = 取对象(单位参数, "A_Const");
                        if (单位节点 == nullptr || 取对象(单位节点, "sval") == nullptr) {
                            错误 = "DATE_TRUNC 单位必须是字符串常量";
                            错误字节位置 = 取位置(单位参数);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                        const std::string_view 单位文本 = 取常量文本(单位节点);
                        const 时间截断单位 单位 = 解析时间单位(单位文本);
                        if (单位 == 时间截断单位::无) {
                            错误 = "DATE_TRUNC 单位不支持: ";
                            错误 += 单位文本;
                            错误字节位置 = 取位置(单位参数);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                        const 列参数读取结果 目标列 = 读取列参数(函数节点, 1);
                        if (目标列.状态 != 列参数读取结果::状态::成功) {
                            报列参数错(目标列, "DATE_TRUNC 目标", val);
                            return false;
                        }
                        if (!是否时间列(目标列.列) || 是自定义时间列(目标列.列)) {
                            错误 = "DATE_TRUNC 目标必须是内置时间列(ModTime/CreateTime/AccessTime)";
                            错误字节位置 = 目标列.位置 >= 0 ? 目标列.位置 : 取位置(val);
                            return false;
                        }
                        文本列位置 = 目标列.位置;
                        列 = 目标列.列;
                        参数1 = static_cast<std::int64_t>(单位);
                    } else if (函数 == 标量函数::子串) {
                        const 列参数读取结果 目标列 = 读取列参数(函数节点, 0);
                        if (目标列.状态 != 列参数读取结果::状态::成功) {
                            报列参数错(目标列, "SUBSTRING 目标", val);
                            return false;
                        }
                        文本列位置 = 目标列.位置;
                        列 = 目标列.列;
                        std::int64_t 起点 = 0;
                        const JSON值 *起点参数 = 取函数参数(函数节点, 1);
                        const JSON值 *第一 = 取对象(起点参数, "A_Const");
                        if (第一 == nullptr || !取常量整数(第一, 起点)) {
                            错误 = "SUBSTRING 起点必须是整数常量";
                            错误字节位置 = 取位置(起点参数);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                        const JSON值 *长度参数 = 取函数参数(函数节点, 2);
                        const JSON值 *第二 = 取对象(长度参数, "A_Const");
                        std::int64_t 长度 = 0;
                        const bool 有长度 = 长度参数 != nullptr;
                        if (有长度 && (第二 == nullptr || !取常量整数(第二, 长度) || 长度 < 0)) {
                            错误 = "SUBSTRING 长度必须是非负整数常量";
                            错误字节位置 = 取位置(长度参数);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                        // SQL 的 SUBSTRING 从 1 开始；起点 <= 0 越界部分计入长度，
                        // 未给长度用 参数2=-1 表示到文尾（显式长度 0 不能混作到文尾）。
                        子串范围参数(起点, 有长度, 长度, 参数1, 参数2);
                    } else if (函数 == 标量函数::合并空 || 函数 == 标量函数::空值如果相等) {
                        const 列参数读取结果 首列 = 读取列参数(函数节点, 0);
                        if (首列.状态 != 列参数读取结果::状态::成功) {
                            报列参数错(首列, "COALESCE/NULLIF 第一参数", val);
                            return false;
                        }
                        文本列位置 = 首列.位置;
                        列 = 首列.列;
                        const JSON值 *第二节点 = 取函数参数(函数节点, 1);
                        if (第二节点 == nullptr) {
                            错误 = "COALESCE/NULLIF 缺少第二参数";
                            错误字节位置 = 取位置(val);
                            return false;
                        }
                        if (const JSON值 *第二 = 取对象(第二节点, "A_Const")) {
                            参数文本 = 取常量文本(第二);
                        } else {
                            const 列参数读取结果 第二列 = 读取列参数(函数节点, 1);
                            if (第二列.状态 == 列参数读取结果::状态::成功) {
                                参数列 = 第二列.列;
                                if (!是否文本列(参数列) || 参数列 == 列类型::任何父名称) {
                                    错误 = "COALESCE/NULLIF 第二参数列仅支持单值文本列";
                                    错误字节位置 = 第二列.位置 >= 0 ? 第二列.位置 : 取位置(val);
                                    return false;
                                }
                            } else if (第二列.状态 == 列参数读取结果::状态::未知列) {
                                报列参数错(第二列, "COALESCE/NULLIF 第二参数", val);
                                return false;
                            } else {
                                错误 = "COALESCE/NULLIF 第二参数不支持";
                                错误字节位置 = 第二列.位置 >= 0 ? 第二列.位置 : 取位置(val);
                                return false;
                            }
                        }
                    } else if (函数 == 标量函数::大写) {
                        // UPPER(SUBSTRING(文本列,1,1))：@分组:首字母 的 SELECT/ORDER BY 形态。
                        // 投影值仍按“首字符再大写”的口径填（参数2=取几个字符），
                        // 聚合查询的组名另由 聚合计划/分组键文本 给出。
                        const JSON值 *首参 = 取函数参数(函数节点, 0);
                        const JSON值 *内层 = 取对象(首参, "FuncCall");
                        const std::string_view 内名 =
                            内层 != nullptr ? 取函数名末段(内层) : std::string_view{};
                        if (内层 != nullptr && (内名 == "substring" || 内名 == "substr")) {
                            if (const JSON值 *多余 = 取函数多余参数(内层, 3)) {
                                错误 = "SUBSTRING 只支持最多三个参数";
                                错误字节位置 = 取位置(多余);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                                return false;
                            }
                            const 列参数读取结果 内列 = 读取列参数(内层, 0);
                            if (内列.状态 != 列参数读取结果::状态::成功) {
                                报列参数错(内列, "SUBSTRING 目标", val);
                                return false;
                            }
                            文本列位置 = 内列.位置;
                            列 = 内列.列;
                            std::int64_t 起点 = 0;
                            const JSON值 *起点参数 = 取函数参数(内层, 1);
                            const JSON值 *起点常量 = 取对象(起点参数, "A_Const");
                            if (起点常量 == nullptr || !取常量整数(起点常量, 起点)) {
                                错误 = "SUBSTRING 起点必须是整数常量";
                                错误字节位置 = 取位置(起点参数);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                                return false;
                            }
                            std::int64_t 长度 = 0;
                            const JSON值 *长度参数 = 取函数参数(内层, 2);
                            const JSON值 *长度常量 = 取对象(长度参数, "A_Const");
                            const bool 有长度 = 长度参数 != nullptr;
                            if (有长度 &&
                                (长度常量 == nullptr || !取常量整数(长度常量, 长度) || 长度 < 0)) {
                                错误 = "SUBSTRING 长度必须是非负整数常量";
                                错误字节位置 = 取位置(长度参数);
                                if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                                return false;
                            }
                            子串范围参数(起点, 有长度, 长度, 参数1, 参数2);
                            函数 = 标量函数::大写子串;
                        } else {
                            const 列参数读取结果 首列 = 读取列参数(函数节点, 0);
                            if (首列.状态 != 列参数读取结果::状态::成功) {
                                const std::string 说明 =
                                    "标量函数 " + std::string(取函数名末段(函数节点)) + " ";
                                报列参数错(首列, 说明, val);
                                return false;
                            }
                            文本列位置 = 首列.位置;
                            列 = 首列.列;
                        }
                    } else {
                        const 列参数读取结果 首列 = 读取列参数(函数节点, 0);
                        if (首列.状态 != 列参数读取结果::状态::成功) {
                            const std::string 说明 =
                                "标量函数 " + std::string(取函数名末段(函数节点)) + " ";
                            报列参数错(首列, 说明, val);
                            return false;
                        }
                        文本列位置 = 首列.位置;
                        列 = 首列.列;
                    }
                    // 其余标量函数均以文本列求值：非文本列上静默返回空串/0 会掩盖错用
                    // （例如 LOWER(Size) 恒空、LENGTH(Size) 恒 0），编译期直接拒绝。
                    if (函数 != 标量函数::日期截断 && !是否文本列(列)) {
                        错误 = "标量函数仅支持文本列: ";
                        错误 += 取函数名末段(函数节点);
                        错误字节位置 = 文本列位置 >= 0 ? 文本列位置 : 取位置(val);
                        return false;
                    }
                    const std::string_view 别名 = res != nullptr ? res->取文本("name") : std::string_view{};
                    // P2-36 / 旧源 SQL编译：无别名时函数列名统一 <函数名>_result。
                    const std::string 默认名 = std::string(取函数名末段(函数节点)) + "_result";
                    输出.目标列名.emplace_back(别名.empty() ? 默认名 : std::string{别名});
                    输出.目标列.push_back(列);
                    输出.目标函数.push_back(函数);
                    输出.目标参数1.push_back(参数1);
                    输出.目标参数2.push_back(参数2);
                    输出.目标参数文本.push_back(std::move(参数文本));
                    输出.目标参数列.push_back(参数列);
                    输出.目标条件.emplace_back();
                } else {
                    // 常量投影（SELECT 1 AS c）：当前执行层没有“不读文件、按行数生成常量”
                    // 的形态。过去会静默忽略目标、退化成返回全库真实文件行；这里明确拒绝，
                    // 避免把用户写的常量当成不存在。
                    if (取对象(val, "A_Const") != nullptr) {
                        错误 = "SELECT 常量目标暂不支持";
                        错误字节位置 = 取位置(val);
                        return false;
                    }
                    // CASE WHEN（旧源 SQL查询:1490-1500；只支持单 WHEN）
                    if (const JSON值 *条件表达式 = 取对象(val, "CaseExpr")) {
                        const JSON值 *条件们 = 取对象(条件表达式, "args");
                        // 多分支 CASE 作为“分组键”形态由 聚合计划 收成通用表达式树；
                        // 投影层不再先报 D-232，也不在这里重复求值。
                        // 非分组查询仍保持单分支口径（D-232 报错而非静默取第一支）。
                        if (条件们 != nullptr && 条件们->类型 == JSON类型::数组 &&
                            条件们->数组.size() > 1) {
                            if (聚合分组查询) continue;
                            错误 = "CASE WHEN 仅支持单分支（多 WHEN 不支持）";
                            错误字节位置 = 取位置(val);
                            return false;
                        }
                        const JSON值 *第一条件 =
                            (条件们 != nullptr && 条件们->类型 == JSON类型::数组 &&
                             !条件们->数组.empty())
                                ? 取对象(&条件们->数组[0], "CaseWhen")
                                : nullptr;
                        if (第一条件 == nullptr) continue;
                        const JSON值 *条件节点 = 取对象(第一条件, "expr");
                        if (条件节点 == nullptr) continue;
                        auto 分支 = std::make_unique<目标条件分支>();
                        std::string 条件错误;
                        int 条件位置 = -1;
                        分支->条件 = 编译WHERE节点(*条件节点, 条件错误, 条件位置);
                        if (!分支->条件) {
                            错误 = "CASE WHEN 条件不支持: " + 条件错误;
                            错误字节位置 = 条件位置 >= 0 ? 条件位置 : 取位置(val);
                            return false;
                        }
                        if (!聚合分组查询) {
                            const JSON值 *结果节点 = 取对象(第一条件, "result");
                            if (结果节点 != nullptr && 取对象(结果节点, "A_Const") == nullptr) {
                                错误 = "CASE WHEN THEN 只支持常量结果（非聚合查询）";
                                错误字节位置 = 取位置(结果节点);
                                return false;
                            }
                            const JSON值 *否则节点 = 取对象(条件表达式, "defresult");
                            if (否则节点 != nullptr && 取对象(否则节点, "A_Const") == nullptr) {
                                错误 = "CASE WHEN ELSE 只支持常量结果（非聚合查询）";
                                错误字节位置 = 取位置(否则节点);
                                return false;
                            }
                        }
                        const JSON值 *结果节点 = 取对象(第一条件, "result");
                        const JSON值 *结果常量节点 = 取对象(结果节点, "A_Const");
                        if (!取常量文本值(结果常量节点, 分支->当值)) {
                            错误 = "不支持的常量";
                            错误字节位置 = 取位置(结果节点);
                            return false;
                        }
                        const JSON值 *否则节点 = 取对象(条件表达式, "defresult");
                        const JSON值 *否则常量节点 = 取对象(否则节点, "A_Const");
                        if (!取常量文本值(否则常量节点, 分支->否则值)) {
                            错误 = "不支持的常量";
                            错误字节位置 = 取位置(否则节点);
                            return false;
                        }
                        const std::string_view 别名 =
                            res != nullptr ? res->取文本("name") : std::string_view{};
                        输出.目标列名.emplace_back(别名.empty() ? "CASE" : std::string{别名});
                        输出.目标列.push_back(列类型::未知);
                        输出.目标函数.push_back(标量函数::条件);
                        输出.目标参数1.push_back(0);
                        输出.目标参数2.push_back(0);
                        输出.目标参数文本.emplace_back();
                        输出.目标参数列.push_back(列类型::未知);
                        输出.目标条件.push_back(std::move(分支));
                        continue;
                    }
                    // CAST(列 AS 类型)（旧源 SQL查询:1502 段；当前只做文本/整数两种输出）
                    if (const JSON值 *类型转换 = 取对象(val, "TypeCast")) {
                        const JSON值 *参数列 = 取对象(类型转换, "arg");
                        const 列参数读取结果 源列 = 读取列节点(参数列);
                        if (源列.状态 != 列参数读取结果::状态::成功) {
                            报列参数错(源列, "CAST 第一参数", val);
                            return false;
                        }
                        const 列类型 列 = 源列.列;
                        const JSON值 *类型名 = 取对象(类型转换, "typeName");
                        const JSON值 *名们 = 取对象(类型名, "names");
                        std::string_view 目标类型;
                        if (名们 != nullptr && 名们->类型 == JSON类型::数组 && !名们->数组.empty()) {
                            const JSON值 *末名 = 取对象(&名们->数组.back(), "String");
                            if (末名 != nullptr) 目标类型 = 末名->取文本("sval");
                        }
                        const bool 转整数 =
                            目标类型 == "bigint" || 目标类型 == "int8" ||
                            目标类型 == "integer" || 目标类型 == "int4" ||
                            目标类型 == "smallint" || 目标类型 == "int2" ||
                            目标类型 == "int" || 目标类型 == "int64";
                        const bool 转文本 =
                            目标类型 == "text" || 目标类型 == "varchar" ||
                            目标类型 == "character" || 目标类型 == "char" ||
                            目标类型 == "bpchar" || 目标类型 == "nvarchar";
                        if (!转整数 && !转文本) {
                            错误 = "CAST 目标类型不支持: ";
                            错误 += 目标类型;
                            错误字节位置 = 取位置(类型名);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                        if (转整数 && 是否文本列(列)) {
                            // 文本列转整数需要逐值解析，解析失败必须报错；当前实现会
                            // 统一返回 0，等于把非法转换静默成合法值。这里先明确拒绝。
                            错误 = "CAST 文本列为整数不支持，请先确认列内容为数值";
                            错误字节位置 = 源列.位置 >= 0 ? 源列.位置 : 取位置(val);
                            return false;
                        }
                        const std::string_view 别名 =
                            res != nullptr ? res->取文本("name") : std::string_view{};
                        std::string 默认名 = "CAST(";
                        默认名 += 列类型到列名(列);
                        默认名 += 转整数 ? " AS BIGINT)" : " AS TEXT)";
                        输出.目标列名.emplace_back(别名.empty() ? 默认名 : std::string{别名});
                        输出.目标列.push_back(列);
                        输出.目标函数.push_back(标量函数::类型转换);
                        输出.目标参数1.push_back(0);
                        输出.目标参数2.push_back(转整数 ? 1 : 2);
                        输出.目标参数文本.emplace_back();
                        输出.目标参数列.push_back(列类型::未知);
                        输出.目标条件.emplace_back();
                        continue;
                    }
                    // PostgreSQL 把 COALESCE 解析成 CoalesceExpr，把 NULLIF 解析成
                    // A_Expr{kind:AEXPR_NULLIF}，不是 FuncCall。
                    const JSON值 *合并 = 取对象(val, "CoalesceExpr");
                    const JSON值 *空值 = 取对象(val, "A_Expr");
                    标量函数 函数 = 标量函数::无;
                    列类型 列 = 列类型::未知;
                    int 文本列位置 = -1;
                    std::string 参数文本;
                    列类型 参数列 = 列类型::未知;
                    if (合并 != nullptr) {
                        函数 = 标量函数::合并空;
                        const JSON值 *合并参数 = 取对象(合并, "args");
                        if (合并参数 == nullptr || 合并参数->类型 != JSON类型::数组 ||
                            合并参数->数组.size() < 2) {
                            错误 = "COALESCE 至少需要两个参数";
                            错误字节位置 = 取位置(val);
                            return false;
                        }
                        if (合并参数->数组.size() > 2) {
                            错误 = "COALESCE 暂只支持两个参数";
                            错误字节位置 = 取位置(&合并参数->数组[2]);
                            if (错误字节位置 < 0) 错误字节位置 = 取位置(val);
                            return false;
                        }
                        const 列参数读取结果 首列 = 读取列参数(合并, 0);
                        if (首列.状态 != 列参数读取结果::状态::成功) {
                            报列参数错(首列, "COALESCE 第一参数", val);
                            return false;
                        }
                        文本列位置 = 首列.位置;
                        列 = 首列.列;
                        const JSON值 *第二节点 = 取函数参数(合并, 1);
                        if (第二节点 == nullptr) {
                            错误 = "COALESCE 缺少第二参数";
                            错误字节位置 = 取位置(val);
                            return false;
                        }
                        if (const JSON值 *第二 = 取对象(第二节点, "A_Const")) {
                            if (!取常量文本值(第二, 参数文本)) {
                                错误 = "不支持的常量";
                                错误字节位置 = 取位置(第二节点);
                                return false;
                            }
                        } else {
                            const 列参数读取结果 第二列 = 读取列参数(合并, 1);
                            if (第二列.状态 == 列参数读取结果::状态::成功) {
                                参数列 = 第二列.列;
                                if (!是否文本列(参数列) || 参数列 == 列类型::任何父名称) {
                                    错误 = "COALESCE 第二参数列仅支持单值文本列";
                                    错误字节位置 = 第二列.位置 >= 0 ? 第二列.位置 : 取位置(val);
                                    return false;
                                }
                            } else if (第二列.状态 == 列参数读取结果::状态::未知列) {
                                报列参数错(第二列, "COALESCE 第二参数", val);
                                return false;
                            } else {
                                错误 = "COALESCE 第二参数不支持";
                                错误字节位置 = 第二列.位置 >= 0 ? 第二列.位置 : 取位置(val);
                                return false;
                            }
                        }
                    } else if (空值 != nullptr &&
                               空值->取文本("kind") == "AEXPR_NULLIF") {
                        函数 = 标量函数::空值如果相等;
                        const JSON值 *左 = 取对象(空值, "lexpr");
                        const 列参数读取结果 左列 = 读取列节点(左);
                        if (左列.状态 != 列参数读取结果::状态::成功) {
                            报列参数错(左列, "NULLIF 第一参数", val);
                            return false;
                        }
                        文本列位置 = 左列.位置;
                        列 = 左列.列;
                        const JSON值 *右节点 = 取对象(空值, "rexpr");
                        if (右节点 == nullptr) {
                            错误 = "NULLIF 缺少第二参数";
                            错误字节位置 = 取位置(val);
                            return false;
                        }
                        if (const JSON值 *右 = 取对象(右节点, "A_Const")) {
                            if (!取常量文本值(右, 参数文本)) {
                                错误 = "不支持的常量";
                                错误字节位置 = 取位置(右节点);
                                return false;
                            }
                        } else {
                            const 列参数读取结果 右列 = 读取列节点(右节点);
                            if (右列.状态 == 列参数读取结果::状态::成功) {
                                参数列 = 右列.列;
                                if (!是否文本列(参数列) || 参数列 == 列类型::任何父名称) {
                                    错误 = "NULLIF 第二参数列仅支持单值文本列";
                                    错误字节位置 = 右列.位置 >= 0 ? 右列.位置 : 取位置(val);
                                    return false;
                                }
                            } else if (右列.状态 == 列参数读取结果::状态::未知列) {
                                报列参数错(右列, "NULLIF 第二参数", val);
                                return false;
                            } else {
                                错误 = "NULLIF 第二参数不支持";
                                错误字节位置 = 右列.位置 >= 0 ? 右列.位置 : 取位置(val);
                                return false;
                            }
                        }
                    }
                    if (函数 == 标量函数::无) {
                        /* 走到这里 = 没有命中任何受支持的投影形态（算术运算、一元负号、
                           多段列名、子查询等）。不能静默 continue：那会让目标列消失，
                           整条查询退化成“返回原始文件行”。明确拒绝，和常量目标同口径。 */
                        错误 = "SELECT 表达式目标暂不支持";
                        if (const JSON值 *运算 = 取对象(val, "A_Expr")) {
                            const JSON值 *名们 = 取对象(运算, "name");
                            if (名们 != nullptr && 名们->类型 == JSON类型::数组 && !名们->数组.empty()) {
                                const JSON值 *名 = 取对象(&名们->数组[0], "String");
                                if (名 != nullptr) {
                                    const std::string_view op = 名->取文本("sval");
                                    if (!op.empty()) {
                                        错误 += "（运算符 ";
                                        错误 += op;
                                        错误 += "）";
                                    }
                                }
                            }
                        }
                        错误字节位置 = 取位置(val);
                        return false;
                    }
                    // 非文本列的 COALESCE/NULLIF 仅表达式分组键支持（聚合表达式按原类型求值）；
                    // 普通投影/WHERE 走文本求值会静默空串，编译期拒绝。
                    if (!是否文本列(列) && !聚合分组查询) {
                        错误 = 函数 == 标量函数::合并空 ? "COALESCE 仅支持文本列"
                                                       : "NULLIF 仅支持文本列";
                        错误字节位置 = 文本列位置 >= 0 ? 文本列位置 : 取位置(val);
                        return false;
                    }
                    std::string 默认名 =
                        函数 == 标量函数::合并空 ? "COALESCE(" : "NULLIF(";
                    默认名 += 列类型到列名(列);
                    默认名 += ',';
                    默认名 += 参数列 != 列类型::未知 ? std::string(列类型到列名(参数列))
                                                        : 参数文本;
                    默认名 += ')';
                    const std::string_view 别名 =
                        res != nullptr ? res->取文本("name") : std::string_view{};
                    输出.目标列名.emplace_back(别名.empty() ? 默认名 : std::string{别名});
                    输出.目标列.push_back(列);
                    输出.目标函数.push_back(函数);
                    输出.目标参数1.push_back(0);
                    输出.目标参数2.push_back(0);
                    输出.目标参数文本.push_back(std::move(参数文本));
                    输出.目标参数列.push_back(参数列);
                    输出.目标条件.emplace_back();
                }
            }
        }
    }
    return true;
}

}  // namespace 查询计划内部

}  // namespace 迅捷搜::SQL
