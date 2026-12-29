// SQL/谓词编译.cpp
#include "谓词.h"
#include "谓词内部.h"
#include "谓词编译内部.h"

#include "AST工具.h"
#include "聚合.h"
#include "常量数值.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../公共/JSON读取.h"
#include "../匹配/通配内核.h"
#include "../匹配/正则引擎.h"
#include "../平台/平台.h"
#include "../算法/文本特征.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"
#include "../存储/自定义字段.h"

namespace 迅捷搜::SQL {

using AST::取对象;

using 迅捷搜::公共::JSON值;
using 迅捷搜::公共::JSON类型;

using AST::比不区分;
using AST::取数组元素;
using AST::取函数名末段;
using AST::取函数参数;
using AST::取sval;

namespace {

using namespace 谓词编译内部;

// 编译期错误位置跟踪：只记录最先命中的具体失败节点（最深优先），供 WHERE/HAVING 错误高亮。
struct 错误位置跟踪 {
    int 位置 = -1;
};

bool 编译节点(const JSON值 &节点, 谓词 &出, std::string &错误, bool 允许聚合 = false,
             错误位置跟踪 *跟踪 = nullptr);
bool 编译SubLink(const JSON值 &节点, 谓词 &出, std::string &错误, 错误位置跟踪 *跟踪 = nullptr);

void 记录位置(错误位置跟踪 *跟踪, int 位置) {
    if (跟踪 != nullptr && 跟踪->位置 < 0 && 位置 >= 0) {
        跟踪->位置 = 位置;
    }
}

// 取节点位置：AST 常把具体节点包在单键对象里（如 whereClause={"A_Expr":{...,"location":33}}），
// 先按正常节点取，取不到再解一层单键包装。
int 取节点位置(const JSON值 &节点) {
    const int 位置 = AST::取位置(&节点);
    if (位置 >= 0) return 位置;
    if (节点.类型 == JSON类型::对象 && 节点.对象值.size() == 1) {
        return AST::取位置(&节点.对象值[0]);
    }
    return -1;
}

bool 编译列引用带位置(const JSON值 &节点, 列类型 &列, std::string &错误, 错误位置跟踪 *跟踪) {
    if (编译列引用(节点, 列, 错误)) return true;
    记录位置(跟踪, AST::取位置(&节点));
    return false;
}

bool 编译常量带位置(const JSON值 &节点, 常量值 &常量, std::string &错误, 错误位置跟踪 *跟踪) {
    if (编译常量(节点, 常量, 错误)) return true;
    记录位置(跟踪, AST::取位置(&节点));
    return false;
}

bool 取函数首列带位置(const JSON值 *节点, 列类型 &列, std::string &错误, 错误位置跟踪 *跟踪) {
    if (取函数首列(节点, 列, 错误)) return true;
    const JSON值 *参数 = 取函数参数(节点, 0);
    int 位置 = 参数 != nullptr ? AST::取位置(参数) : -1;
    if (位置 < 0 && 节点 != nullptr) 位置 = AST::取位置(节点);
    记录位置(跟踪, 位置);
    return false;
}

bool 取函数第列带位置(const JSON值 *节点, std::size_t 序号, 列类型 &列, std::string &错误,
                   错误位置跟踪 *跟踪) {
    if (取函数第列(节点, 序号, 列, 错误)) return true;
    const JSON值 *参数 = 取函数参数(节点, 序号);
    int 位置 = 参数 != nullptr ? AST::取位置(参数) : -1;
    if (位置 < 0 && 节点 != nullptr) 位置 = AST::取位置(节点);
    记录位置(跟踪, 位置);
    return false;
}

bool 解析聚合函数项带位置(const JSON值 *节点, 聚合项 &出, std::string &错误,
                       错误位置跟踪 *跟踪) {
    int 位置 = -1;
    if (解析聚合函数项(节点, 出, 错误, &位置)) return true;
    记录位置(跟踪, 位置 >= 0 ? 位置 : (节点 != nullptr ? AST::取位置(节点) : -1));
    return false;
}

bool 编译AExpr(const JSON值 &a, 谓词 &出, std::string &错误, bool 允许聚合,
               错误位置跟踪 *跟踪) {
    // 同名局部 lambda 遮蔽内部工具函数，在原有调用点自动记录具体操作数位置，避免到处改调用。
    auto 编译列引用 = [&](const JSON值 &节点, 列类型 &列, std::string &局部错误) {
        return 编译列引用带位置(节点, 列, 局部错误, 跟踪);
    };
    auto 编译常量 = [&](const JSON值 &节点, 常量值 &常量, std::string &局部错误) {
        return 编译常量带位置(节点, 常量, 局部错误, 跟踪);
    };
    auto 取函数首列 = [&](const JSON值 *节点, 列类型 &列, std::string &局部错误) {
        return 取函数首列带位置(节点, 列, 局部错误, 跟踪);
    };
    auto 取函数第列 = [&](const JSON值 *节点, std::size_t 序号, 列类型 &列,
                        std::string &局部错误) {
        return 取函数第列带位置(节点, 序号, 列, 局部错误, 跟踪);
    };
    auto 解析聚合函数项 = [&](const JSON值 *节点, 聚合项 &聚合出, std::string &局部错误) {
        return 解析聚合函数项带位置(节点, 聚合出, 局部错误, 跟踪);
    };
    // 编译期语义错误的定位：显式记录出错的节点（节点包装/数组均可解）。
    auto 记位置 = [&](const JSON值 *节点) {
        记录位置(跟踪, 节点 != nullptr ? AST::取位置(节点) : -1);
    };
    const JSON值 *kind = a.取("kind");
    if (kind == nullptr) {
        错误 = "A_Expr 缺少 kind";
        return false;
    }
    const std::string_view k = kind->字符串;
    const JSON值 *nameArr = a.取("name");
    std::string_view 操作符 = 取数组元素(nameArr, 0) != nullptr ? 取sval(*取数组元素(nameArr, 0)) : std::string_view{};

    const JSON值 *lexpr = a.取("lexpr");
    const JSON值 *rexpr = a.取("rexpr");
    if (lexpr == nullptr || rexpr == nullptr) {
        错误 = "A_Expr 缺少左右操作数";
        return false;
    }
    // 聚合在右、非聚合在左时镜像，保证后续统一按“左聚合”处理。
    // 聚合函数只在 HAVING 模式（允许聚合）下被识别；WHERE 里仍按旧口径报错。
    auto 是聚合函数节点 = [&](const JSON值 *节点) {
        if (!允许聚合 || 节点 == nullptr) return false;
        const JSON值 *fc = 节点->取("FuncCall");
        return fc != nullptr && 函数名到聚合函数(取函数名末段(fc)) != 聚合函数::无;
    };
    const bool 左是聚合节点 = 是聚合函数节点(lexpr);
    if (!左是聚合节点 && 是聚合函数节点(rexpr)) {
        std::swap(lexpr, rexpr);
        // 常量在左的镜像逻辑在上面已经处理过；这里只需反转一次比较方向。
        if (操作符 == "<") 操作符 = ">";
        else if (操作符 == "<=") 操作符 = ">=";
        else if (操作符 == ">") 操作符 = "<";
        else if (操作符 == ">=") 操作符 = "<=";
    }

    // P2-36：常量在左（5 < Size）按镜像比较：交换左右并反转 < / <= / > / >=。
    // 仅限可镜像的比较操作符：LIKE/正则（~~ / ~ 等）交换会颠倒“模式↔主体”语义
    // （'a%' LIKE Name 被误改成 Name LIKE 'a%'），故这类保持原 operand 顺序、不交换。
    const bool 可镜像比较 = 操作符 == "=" || 操作符 == "<>" || 操作符 == "!=" ||
                          操作符 == "<" || 操作符 == "<=" || 操作符 == ">" || 操作符 == ">=";
    if (可镜像比较 &&
        (lexpr->取("A_Const") != nullptr || 是日期时间字面量(lexpr)) &&
        rexpr->取("A_Const") == nullptr && !是日期时间字面量(rexpr)) {
        std::swap(lexpr, rexpr);
        if (操作符 == "<") 操作符 = ">";
        else if (操作符 == "<=") 操作符 = ">=";
        else if (操作符 == ">") 操作符 = "<";
        else if (操作符 == ">=") 操作符 = "<=";
    }

    // 左侧是聚合值（HAVING）或列引用 / 标量函数（旧源 SQL查询:1101-1502）
    const JSON值 *左列 = lexpr->取("ColumnRef");
    if (const JSON值 *左函数 = lexpr->取("FuncCall");
        允许聚合 && 左函数 != nullptr && 函数名到聚合函数(取函数名末段(左函数)) != 聚合函数::无) {
        出.是聚合 = true;
        if (取对象(左函数, "agg_filter") != nullptr) {
            错误 = "HAVING 聚合不支持 FILTER";
            记位置(左函数);
            return false;
        }
        if (!解析聚合函数项(左函数, 出.聚合, 错误)) return false;
        if (k != "AEXPR_OP") {
            错误 = "HAVING 的聚合只支持比较运算";
            记位置(&a);
            return false;
        }
        出.类型 = 谓词类型::比较;
        if (操作符 == "=") 出.运算 = 比较运算::等于;
        else if (操作符 == "<>") 出.运算 = 比较运算::不等于;
        else if (操作符 == "<") 出.运算 = 比较运算::小于;
        else if (操作符 == "<=") 出.运算 = 比较运算::小于等于;
        else if (操作符 == ">") 出.运算 = 比较运算::大于;
        else if (操作符 == ">=") 出.运算 = 比较运算::大于等于;
        else {
            错误 = "HAVING 不支持的运算符: " + std::string(操作符);
            记位置(&a);
            return false;
        }
        if (是聚合函数节点(rexpr)) {
            出.右是聚合 = true;
            if (取对象(rexpr->取("FuncCall"), "agg_filter") != nullptr) {
                错误 = "HAVING 聚合不支持 FILTER";
                记位置(rexpr);
                return false;
            }
            if (!解析聚合函数项(rexpr->取("FuncCall"), 出.右聚合, 错误)) return false;
            return true;
        }
        if (const JSON值 *右列引用 = rexpr->取("ColumnRef"); 右列引用 != nullptr) {
            列类型 右列 = 列类型::未知;
            if (!编译列引用(*右列引用, 右列, 错误)) return false;
            出.右列 = 右列;
            出.右列有效 = true;
            return true;
        }
        if (const JSON值 *右常量 = rexpr->取("A_Const"); 右常量 != nullptr) {
            if (!编译常量(*右常量, 出.常量, 错误)) {
                记位置(右常量);
                return false;
            }
            const 聚合项 &项 = 出.聚合;
            // COUNT / 长度类聚合的结果恒为整数，不随目标列折叠；
            // 其余聚合（SUM/AVG/MIN/MAX）按目标列类型折叠文本常量。
            const bool 计数结果 =
                项.函数 == 聚合函数::计数 || 项.函数 == 聚合函数::最大长度 ||
                项.函数 == 聚合函数::最小长度 || 项.函数 == 聚合函数::最大长度文件 ||
                项.函数 == 聚合函数::最小长度文件;
            if (计数结果) {
                if (出.常量.是空值) {
                    错误 = "比较右侧不能是 NULL（请用 IS NULL / IS NOT NULL）";
                    记位置(右常量);
                    return false;
                }
                if (出.常量.是文本) {
                    std::int64_t 值 = 0;
                    const auto 结果 = std::from_chars(出.常量.文本.data(),
                                                      出.常量.文本.data() + 出.常量.文本.size(), 值);
                    if (结果.ec != std::errc() ||
                        结果.ptr != 出.常量.文本.data() + 出.常量.文本.size()) {
                        错误 = "整数常量不是合法数值: " + 出.常量.文本;
                        记位置(右常量);
                        return false;
                    }
                    出.常量.整数 = 值;
                    出.常量.是文本 = false;
                    出.常量.是浮点 = false;
                }
            } else if (!项.目标为星号 && 项.目标列 != 列类型::未知) {
                if (!按列折叠常量(项.目标列, 出.常量, 错误)) {
                    记位置(右常量);
                    return false;
                }
            } else if (出.常量.是空值) {
                错误 = "比较右侧不能是 NULL（请用 IS NULL / IS NOT NULL）";
                记位置(右常量);
                return false;
            }
            return true;
        }
        错误 = "HAVING 的聚合只能与聚合/列/常量比较";
        记位置(rexpr);
        return false;
    }
    谓词标量函数 标量 = 谓词标量函数::无;
    if (左列 != nullptr) {
        if (!编译列引用(*左列, 出.列, 错误)) {
            return false;
        }
        出.列是文本 = 是否文本列(出.列);
        出.列是时间 = 是否时间列(出.列);
    } else if (const JSON值 *左函数 = lexpr->取("FuncCall"); 左函数 != nullptr) {
        if (取对象(左函数, "over") != nullptr) {
            错误 = "窗口函数 OVER 暂不支持";
            记录位置(跟踪, AST::取位置(左函数));
            return false;
        }
        if (取对象(左函数, "agg_filter") != nullptr) {
            错误 = "标量函数不支持 FILTER";
            记录位置(跟踪, AST::取位置(左函数));
            return false;
        }
        标量 = 函数名到谓词标量(取函数名末段(左函数));
        if (标量 == 谓词标量函数::无) {
            if (取函数名末段(左函数) == "date_trunc") {
                if (const JSON值 *多余 = AST::取函数多余参数(左函数, 2)) {
                    错误 = "DATE_TRUNC 只支持两个参数";
                    记位置(多余);
                    记位置(左函数);
                    return false;
                }
            }
            错误 = "WHERE 不支持该标量函数: " + std::string(取函数名末段(左函数));
            记录位置(跟踪, AST::取位置(左函数));
            return false;
        }
        {
            std::size_t 最大参数数 = 1;
            if (标量 == 谓词标量函数::子串) 最大参数数 = 3;
            else if (标量 == 谓词标量函数::合并空 || 标量 == 谓词标量函数::空值如果相等) {
                最大参数数 = 2;
            }
            if (const JSON值 *多余 = AST::取函数多余参数(左函数, 最大参数数)) {
                if (标量 == 谓词标量函数::子串) {
                    错误 = "SUBSTRING 只支持最多三个参数";
                } else if (标量 == 谓词标量函数::合并空) {
                    错误 = "COALESCE 只支持两个参数";
                } else if (标量 == 谓词标量函数::空值如果相等) {
                    错误 = "NULLIF 只支持两个参数";
                } else {
                    错误 = "WHERE 标量函数 ";
                    错误 += 取函数名末段(左函数);
                    错误 += " 只支持一个参数";
                }
                记位置(多余);
                记位置(左函数);
                return false;
            }
        }
        if (!取函数首列(左函数, 出.列, 错误)) {
            return false;
        }
        出.列是文本 = 是否文本列(出.列);
        出.列是时间 = 是否时间列(出.列);
        出.函数 = 标量;
        if (标量 == 谓词标量函数::子串) {
            const JSON值 *a1 = 取函数参数(左函数, 1);
            const JSON值 *起点常量 = a1 == nullptr ? nullptr : a1->取("A_Const");
            std::int64_t 起点值 = 0;
            if (起点常量 == nullptr || !AST::取常量整数(起点常量, 起点值)) {
                错误 = "SUBSTRING 需要整数起点";
                记位置(起点常量 != nullptr ? 起点常量 : (a1 != nullptr ? a1 : 左函数));
                return false;
            }
            const JSON值 *a2 = 取函数参数(左函数, 2);
            const JSON值 *长度常量 = a2 == nullptr ? nullptr : a2->取("A_Const");
            const bool 有长度 = a2 != nullptr;
            std::int64_t 长度值 = 0;
            if (有长度) {
                if (长度常量 == nullptr || !AST::取常量整数(长度常量, 长度值) || 长度值 < 0) {
                    错误 = "SUBSTRING 长度必须是非负整数常量";
                    记位置(长度常量 != nullptr ? 长度常量 : a2);
                    return false;
                }
            }
            子串范围参数(起点值, 有长度, 长度值, 出.参数1, 出.参数2);
        } else if (标量 == 谓词标量函数::合并空 || 标量 == 谓词标量函数::空值如果相等) {
            const JSON值 *a1 = 取函数参数(左函数, 1);
            if (a1 != nullptr) {
                if (const JSON值 *常量 = a1->取("A_Const")) {
                    常量值 回退;
                    if (!编译常量(*常量, 回退, 错误)) {
                        记位置(a1);
                        return false;
                    }
                    出.参数文本 = std::move(回退.文本);
                } else if (const JSON值 *回退列 = a1->取("ColumnRef")) {
                    if (!编译列引用(*回退列, 出.参数列, 错误)) return false;
                    出.参数列有效 = true;
                } else {
                    错误 = "COALESCE/NULLIF 第二参数不支持";
                    记位置(a1);
                    return false;
                }
            }
        }
    } else if (const JSON值 *条件表达式 = lexpr->取("CaseExpr"); 条件表达式 != nullptr) {
        出.函数 = 谓词标量函数::条件;
        const JSON值 *条件们 = 条件表达式->取("args");
        // D-232：多分支 WHEN 必须报错而非静默只取第一支（旧源口径：不支持的构造不能
        // 静默放行）——静默时 `WHEN b THEN y` 落进 ELSE，用户拿到的是错值不是报错。
        if (条件们 != nullptr && 条件们->类型 == JSON类型::数组 && 条件们->数组.size() > 1) {
            错误 = "CASE WHEN 仅支持单分支（多 WHEN 不支持）";
            记位置(条件表达式);
            return false;
        }
        const JSON值 *第一条件 =
            (条件们 != nullptr && 条件们->类型 == JSON类型::数组 && !条件们->数组.empty())
                ? 条件们->数组[0].取("CaseWhen")
                : nullptr;
        const JSON值 *条件节点 = 第一条件 == nullptr ? nullptr : 第一条件->取("expr");
        if (条件节点 == nullptr) {
            错误 = "CASE WHEN 缺少条件";
            记位置(条件表达式);
            return false;
        }
        int 条件位置 = -1;
        auto 条件谓词 = 编译WHERE节点(*条件节点, 错误, 条件位置);
        if (!条件谓词) {
            错误 = "CASE WHEN 条件不支持: " + 错误;
            记录位置(跟踪, 条件位置);
            return false;
        }
        出.子条件 = std::shared_ptr<谓词>(std::move(条件谓词));
        常量值 当值;
        const JSON值 *结果节点 =
            第一条件 == nullptr ? nullptr : 第一条件->取("result");
        if (结果节点 != nullptr && 取对象(结果节点, "A_Const") == nullptr) {
            错误 = "CASE WHEN THEN 只支持常量结果";
            记位置(结果节点);
            return false;
        }
        const JSON值 *结果常量 = 结果节点 == nullptr ? nullptr : 结果节点->取("A_Const");
        if (结果常量 != nullptr) {
            if (!编译常量(*结果常量, 当值, 错误)) {
                记位置(结果节点);
                return false;
            }
            // 与 SELECT 投影和旧源 取常量文本 同口径：数值/布尔结果也转文本参与比较。
            出.参数文本 = std::move(当值.文本);
        }
        常量值 否则值;
        const JSON值 *否则节点 = 条件表达式->取("defresult");
        if (否则节点 != nullptr && 取对象(否则节点, "A_Const") == nullptr) {
            错误 = "CASE WHEN ELSE 只支持常量结果";
            记位置(否则节点);
            return false;
        }
        const JSON值 *否则常量 = 否则节点 == nullptr ? nullptr : 否则节点->取("A_Const");
        if (否则常量 != nullptr) {
            if (!编译常量(*否则常量, 否则值, 错误)) {
                记位置(否则节点);
                return false;
            }
            出.另一文本 = std::move(否则值.文本);
        }
    } else if (const JSON值 *类型转换 = lexpr->取("TypeCast"); 类型转换 != nullptr) {
        出.函数 = 谓词标量函数::类型转换;
        const JSON值 *参数列 = 类型转换->取("arg");
        const JSON值 *列引用 = 参数列 == nullptr ? nullptr : 参数列->取("ColumnRef");
        if (列引用 == nullptr) {
            错误 = "CAST 需要列参数";
            记位置(参数列 != nullptr ? 参数列 : 类型转换);
            return false;
        }
        // 不吞掉 编译列引用 的“未知列名”等具体错误，位置由 lambda 记录到列节点。
        if (!编译列引用(*列引用, 出.列, 错误)) return false;
        std::string_view 目标类型;
        const JSON值 *类型名 = 类型转换->取("typeName");
        const JSON值 *名们 = 类型名 == nullptr ? nullptr : 类型名->取("names");
        if (名们 != nullptr && 名们->类型 == JSON类型::数组 && !名们->数组.empty()) {
            const JSON值 *末名 = 名们->数组.back().取("String");
            if (末名 != nullptr) 目标类型 = 末名->取文本("sval");
        }
        if (目标类型.empty()) {
            错误 = "CAST 缺少目标类型";
            记位置(类型转换);
            return false;
        }
        // P2-36 / 旧源 SQL编译：CAST 仅支持整型族与文本族，其余目标类型拒绝。
        const bool 转整数 = (目标类型 == "bigint" || 目标类型 == "int8" ||
                             目标类型 == "integer" || 目标类型 == "int4" ||
                             目标类型 == "smallint" || 目标类型 == "int2" ||
                             目标类型 == "int" || 目标类型 == "int64");
        const bool 转文本 = (目标类型 == "text" || 目标类型 == "varchar" ||
                             目标类型 == "character" || 目标类型 == "char" ||
                             目标类型 == "bpchar" || 目标类型 == "nvarchar");
        if (!转整数 && !转文本) {
            错误 = "CAST 目标类型不支持: ";
            错误 += 目标类型;
            记位置(类型转换);
            return false;
        }
        // 文本列转整数需要逐值解析，解析失败必须报错；WHERE 求值端会统一取整数得到 0，
        // 等于把非法转换静默成合法值。与 SELECT 投影路径同口径，直接明确拒绝。
        if (转整数 && 是否文本列(出.列)) {
            错误 = "CAST 文本列为整数不支持，请先确认列内容为数值";
            记位置(列引用);
            return false;
        }
        出.参数2 = 转整数 ? 1 : 2;
    } else if (const JSON值 *合并 = lexpr->取("CoalesceExpr"); 合并 != nullptr) {
        出.函数 = 谓词标量函数::合并空;
        const JSON值 *合并参数 = 合并->取("args");
        if (合并参数 == nullptr || 合并参数->类型 != JSON类型::数组 ||
            合并参数->数组.size() < 2) {
            错误 = "COALESCE 至少需要两个参数";
            记位置(合并);
            return false;
        }
        if (合并参数->数组.size() > 2) {
            错误 = "COALESCE 暂只支持两个参数";
            记位置(&合并参数->数组[2]);
            记位置(合并);
            return false;
        }
        if (!取函数第列(合并, 0, 出.列, 错误)) return false;
        出.列是文本 = 是否文本列(出.列);
        出.列是时间 = 是否时间列(出.列);
        常量值 回退;
        const JSON值 *a1 = 取函数参数(合并, 1);
        if (a1 == nullptr) {
            错误 = "COALESCE 缺少第二参数";
            记位置(合并);
            return false;
        }
        if (const JSON值 *回退常量 = a1->取("A_Const")) {
            // 与 SELECT 投影和旧源 取常量文本 同口径：常量第二参不论文本/数值/布尔都转文本，
            // 否则 COALESCE(列, 0) 会静默退化成空串回退，与投影结果不一致。
            if (!编译常量(*回退常量, 回退, 错误)) {
                记位置(a1);
                return false;
            }
            出.参数文本 = std::move(回退.文本);
        } else if (const JSON值 *回退列 = a1->取("ColumnRef")) {
            // P2-36：COALESCE(列A, 列B) 第二参数为列引用时走列回退，不再当空串。
            if (!编译列引用(*回退列, 出.参数列, 错误)) return false;
            出.参数列有效 = true;
        } else {
            错误 = "COALESCE 第二参数不支持";
            记位置(a1);
            return false;
        }
    } else if (const JSON值 *空值 = lexpr->取("A_Expr"); 空值 != nullptr &&
               空值->取文本("kind") == "AEXPR_NULLIF") {
        出.函数 = 谓词标量函数::空值如果相等;
        const JSON值 *左 = 空值->取("lexpr");
        const JSON值 *左引用 = 左 == nullptr ? nullptr : 左->取("ColumnRef");
        if (左引用 == nullptr) {
            错误 = "NULLIF 第一参数不是列引用";
            记位置(左 != nullptr ? 左 : 空值);
            return false;
        }
        if (!编译列引用(*左引用, 出.列, 错误)) return false;
        出.列是文本 = 是否文本列(出.列);
        出.列是时间 = 是否时间列(出.列);
        常量值 等值;
        const JSON值 *右节点 = 空值->取("rexpr");
        if (右节点 == nullptr) {
            错误 = "NULLIF 缺少第二参数";
            记位置(空值);
            return false;
        }
        if (const JSON值 *右 = 右节点->取("A_Const")) {
            // 数值/布尔第二参同样按文本常量参与比较（旧源 取常量文本 / SELECT 投影口径）。
            if (!编译常量(*右, 等值, 错误)) {
                记位置(右节点);
                return false;
            }
            出.参数文本 = std::move(等值.文本);
        } else if (const JSON值 *右列 = 右节点->取("ColumnRef")) {
            // 旧源 SQL编译 支持 NULLIF(列, 列)：逐行取第二列文本与左列比较。
            if (!编译列引用(*右列, 出.参数列, 错误)) return false;
            出.参数列有效 = true;
        } else {
            错误 = "NULLIF 第二参数不支持";
            记位置(右节点);
            return false;
        }
    } else {
        错误 = "表达式左侧不是列引用";
        记位置(lexpr);
        return false;
    }
    // 文本标量函数只能作用于文本列：非文本列上取文本恒为空串，LOWER/LENGTH/MD5/
    // COALESCE/NULLIF 会静默返回错值（如 LENGTH(Size)=0），编译期直接拒绝。
    if (出.函数 == 谓词标量函数::小写 || 出.函数 == 谓词标量函数::大写 ||
        出.函数 == 谓词标量函数::MD5 || 出.函数 == 谓词标量函数::长度 ||
        出.函数 == 谓词标量函数::字节长度 || 出.函数 == 谓词标量函数::子串 ||
        出.函数 == 谓词标量函数::合并空 || 出.函数 == 谓词标量函数::空值如果相等) {
        if (!是否文本列(出.列)) {
            错误 = "WHERE 标量函数仅支持文本列";
            记位置(lexpr);
            return false;
        }
        if (出.函数 == 谓词标量函数::合并空 && 出.参数列有效 &&
            (!是否文本列(出.参数列) || 出.参数列 == 列类型::任何父名称)) {
            错误 = "COALESCE 第二参数列仅支持单值文本列";
            记位置(lexpr);
            return false;
        }
        if (出.函数 == 谓词标量函数::空值如果相等 && 出.参数列有效 &&
            (!是否文本列(出.参数列) || 出.参数列 == 列类型::任何父名称)) {
            错误 = "NULLIF 第二参数列仅支持单值文本列";
            记位置(lexpr);
            return false;
        }
    }

    if (k == "AEXPR_OP" && (操作符 == "~" || 操作符 == "~*" ||
                             操作符 == "!~" || 操作符 == "!~*")) {
        const bool 不区分 = (操作符 == "~*" || 操作符 == "!~*");
        const bool 取反 = (操作符 == "!~" || 操作符 == "!~*");
        const JSON值 *右常量 = rexpr->取("A_Const");
        if (右常量 == nullptr) {
            错误 = "正则运算右侧不是常量";
            记位置(rexpr);
            return false;
        }
        常量值 常量;
        if (!编译常量(*右常量, 常量, 错误)) {
            记位置(右常量);
            return false;
        }
        if (!折叠标量常量(出.函数, 常量, 错误)) {
            记位置(右常量);
            return false;
        }
        if (!常量.是文本) {
            错误 = "正则运算右侧必须是字符串";
            记位置(右常量);
            return false;
        }
        auto 正则 = std::make_shared<迅捷搜::匹配::正则引擎>();
        const std::uint32_t 选项 = 迅捷搜::匹配::正则选项_启用UTF模式 |
                                  (不区分 ? 迅捷搜::匹配::正则选项_忽略大小写 : 0u);
        int 编译错误码 = 0;
        std::size_t 出错位置 = 0;
        if (!正则->创建(常量.文本, 选项, &编译错误码, &出错位置)) {
            错误 = "正则表达式无效（位置 " + std::to_string(出错位置) + "）：" +
                  迅捷搜::匹配::取匹配失败原因(编译错误码);
            记位置(右常量);
            return false;
        }
        正则->启用JIT();
        出.类型 = 谓词类型::比较;
        出.运算 = 取反 ? (不区分 ? 比较运算::正则不匹配不区分大小写
                                 : 比较运算::正则不匹配)
                       : (不区分 ? 比较运算::正则匹配不区分大小写
                                 : 比较运算::正则匹配);
        出.常量 = 常量;
        出.正则 = std::move(正则);
        return true;
    }

    if (k == "AEXPR_OP") {
        if (操作符 == "=") {
            出.运算 = 比较运算::等于;
        } else if (操作符 == "<>") {
            出.运算 = 比较运算::不等于;
        } else if (操作符 == "<") {
            出.运算 = 比较运算::小于;
        } else if (操作符 == "<=") {
            出.运算 = 比较运算::小于等于;
        } else if (操作符 == ">") {
            出.运算 = 比较运算::大于;
        } else if (操作符 == ">=") {
            出.运算 = 比较运算::大于等于;
        } else {
            错误 = "不支持的运算符: " + std::string(操作符);
            记位置(&a);
            return false;
        }
        出.类型 = 谓词类型::比较;
        // 旧源 SQL查询:1041-1085：右侧也是列引用时走列对列比较；
        // 文本列按字节比较，AnyParent 按「自身名 + 父链」逐段比较。
        if (const JSON值 *右列引用 = rexpr->取("ColumnRef"); 右列引用 != nullptr) {
            // 列对列比较右侧只能是列引用，左侧标量函数必须真正参与求值；
            // 目前只支持 LOWER/UPPER（逐段折叠），其余函数直接拒绝而不是静默忽略。
            if (出.函数 != 谓词标量函数::无 && 出.函数 != 谓词标量函数::小写 &&
                出.函数 != 谓词标量函数::大写) {
                错误 = "列对列比较不支持该标量函数";
                记位置(lexpr);
                return false;
            }
            列类型 右列 = 列类型::未知;
            if (!编译列引用(*右列引用, 右列, 错误)) {
                return false;
            }
            const bool 左文本 = 是否文本列(出.列);
            const bool 右文本 = 是否文本列(右列);
            const bool 左时间 = 是否时间列(出.列);
            const bool 右时间 = 是否时间列(右列);
            const bool 左任意父 = (出.列 == 列类型::任何父名称);
            const bool 右任意父 = (右列 == 列类型::任何父名称);
            const auto 是布尔列 = [](列类型 列) {
                return 列 == 列类型::是否为目录 ||
                       (是自定义列(列) && 自定义列类型值(列) == 4);  // 4 = 字段类型_布尔
            };
            const bool 左布尔 = 是布尔列(出.列);
            const bool 右布尔 = 是布尔列(右列);
            if (左布尔 || 右布尔) {
                if (左布尔 != 右布尔) {
                    错误 = "布尔列只能与布尔列比较";
                    记位置(rexpr);
                    return false;
                }
                if (出.运算 != 比较运算::等于 && 出.运算 != 比较运算::不等于) {
                    错误 = "布尔列对列比较只支持 = / <>";
                    记位置(&a);
                    return false;
                }
            }
            // 时间域：内置时间列统一按 1970 秒比较；自定义 DATE/TIME/DATETIME 按各自存储原
            // 单位（天/当天毫秒/UTC 毫秒）。跨域列对列比较直接比原始整数会得到错误结果。
            const auto 时间域 = [](列类型 列) -> int {
                if (是自定义列(列)) {
                    switch (自定义列类型值(列)) {
                        case 7: return 2;  // DATE
                        case 8: return 3;  // TIME
                        case 9: return 4;  // DATETIME
                        default: return 0;
                    }
                }
                return 是否时间列(列) ? 1 : 0;
            };
            if (左时间 && 右时间 && 时间域(出.列) != 时间域(右列)) {
                错误 = "列对列比较两侧时间类型不兼容";
                记位置(rexpr);
                return false;
            }
            // AnyParent 与任意文本列可配对；其余必须同为文本/时间/整数类别。
            if (左任意父) {
                if (!右文本) {
                    错误 = "AnyParent 只能与文本列比较";
                    记位置(rexpr);
                    return false;
                }
            } else if (右任意父) {
                if (!左文本) {
                    错误 = "AnyParent 只能与文本列比较";
                    记位置(lexpr);
                    return false;
                }
            } else if (左文本 != 右文本 || 左时间 != 右时间 ||
                       (!左文本 && !右文本 && 左时间 != 右时间)) {
                错误 = "列对列比较两侧类型不兼容";
                记位置(rexpr);
                return false;
            }
            出.右列 = 右列;
            出.右列有效 = true;
            return true;
        }
        const JSON值 *右常量 = rexpr->取("A_Const");
        if (右常量 != nullptr) {
            if (!编译常量(*右常量, 出.常量, 错误)) {
                记位置(右常量);
                return false;
            }
            if (!按列折叠常量(出.列, 出.常量, 错误)) {
                记位置(右常量);
                记位置(rexpr);
                return false;
            }
            if (!折叠标量常量(出.函数, 出.常量, 错误)) {
                记位置(右常量);
                记位置(rexpr);
                return false;
            }
            return true;
        }
        // P1-16：时间列右侧 NOW()/CURRENT_DATE/INTERVAL/日期算术在编译期折叠。
        if (是否时间列(出.列) && 出.函数 == 谓词标量函数::无) {
            std::int64_t 时间常量 = 0;
            std::string 时间错误;
            int 时间错误位置 = -1;
            if (取时间常量值(*rexpr, 时间常量, 时间错误, &时间错误位置)) {
                出.常量 = 常量值{};
                出.常量.整数 = 时间常量;
                return true;
            }
            if (!时间错误.empty()) {
                错误 = 时间错误;
                记录位置(跟踪, 时间错误位置);
                记位置(rexpr);
                return false;
            }
        }
        错误 = "比较右侧不是常量";
        记位置(rexpr);
        return false;
    }

    if (k == "AEXPR_LIKE" || k == "AEXPR_ILIKE" || k == "AEXPR_NOT_LIKE" ||
        k == "AEXPR_NOT_ILIKE") {
        const bool 取反 = (k == "AEXPR_NOT_LIKE" || k == "AEXPR_NOT_ILIKE");
        const bool 不区分 = (k == "AEXPR_ILIKE" || k == "AEXPR_NOT_ILIKE");
        常量值 常量;
        const JSON值 *右常量 = rexpr->取("A_Const");
        const bool 默认反斜杠转义 = (右常量 != nullptr);
        if (右常量 != nullptr) {
            if (!编译常量(*右常量, 常量, 错误)) {
                记位置(右常量);
                return false;
            }
        } else {
            // P1-20：LIKE ... ESCAPE 在 AST 里是 rexpr=FuncCall(like_escape, 模式, 转义符)。
            std::string 转义模式;
            int 转义错误位置 = -1;
            if (!取LIKE转义模式(*rexpr, 转义模式, 错误, 转义错误位置)) {
                if (!错误.empty()) {
                    记录位置(跟踪, 转义错误位置);
                    记位置(rexpr);
                    return false;
                }
                错误 = "LIKE 右侧不是常量";
                记位置(rexpr);
                return false;
            }
            常量 = 常量值{};
            常量.是文本 = true;
            常量.文本 = std::move(转义模式);
        }
        if (!折叠标量常量(出.函数, 常量, 错误)) {
            记位置(右常量 != nullptr ? 右常量 : rexpr);
            记位置(rexpr);
            return false;
        }
        if (!常量.是文本) {
            错误 = "LIKE 右侧必须是字符串";
            记位置(右常量 != nullptr ? 右常量 : rexpr);
            return false;
        }
        if (默认反斜杠转义 && !常量.文本.empty()) {
            // PG LIKE 默认转义符为反斜杠：模式不能以未转义的反斜杠结尾（成对反斜杠是字面反斜杠）。
            std::size_t 尾反斜杠 = 0;
            for (std::size_t 尾位 = 常量.文本.size();
                 尾位 > 0 && 常量.文本[尾位 - 1] == '\\'; --尾位) {
                ++尾反斜杠;
            }
            if ((尾反斜杠 & 1u) != 0) {
                错误 = "LIKE 模式不能以未转义的反斜杠结尾";
                记位置(右常量 != nullptr ? 右常量 : rexpr);
                return false;
            }
        }
        谓词 内层;
        内层.类型 = 谓词类型::比较;
        内层.列 = 出.列;
        内层.函数 = 出.函数;
        内层.运算 = 不区分 ? 比较运算::模糊匹配不区分大小写 : 比较运算::模糊匹配;
        内层.常量 = 常量;
        内层.常量特征 = LIKE常量特征(常量.文本, 不区分);
        内层.通配模式 = 转通配(常量.文本);
        内层.通配掩码 = 掩码_星号 | 掩码_问号 | 掩码_反斜杠转义 |
                        (不区分 ? 0u : 掩码_区分大小写);
        if (内层.列 == 列类型::文件路径 || 内层.列 == 列类型::父路径 ||
            内层.列 == 列类型::任何父名称) {
            const std::string &模式文本 = 常量.文本;
            if (模式文本.size() >= 3 && 模式文本.front() == '%' && 模式文本.back() == '%') {
                bool 可分段 = true;
                for (std::size_t i = 1; i + 1 < 模式文本.size(); ++i) {
                    const char c = 模式文本[i];
                    // '/' 与 '\\' 都是路径分隔/转义相关字符：内层含分隔符时字面段可跨多个
                    // 路径段（POSIX 的 `%Users/name%` 会命中整条路径），逐段匹配会漏行，
                    // 必须退回完整路径精判。
                    if (c == '%' || c == '_' || c == '\\' || c == '/' || c == '*' || c == '?') {
                        可分段 = false;
                        break;
                    }
                }
                内层.路径组件模式有效 = 可分段;
            }
        }
        if (取反) {
            出.类型 = 谓词类型::非;
            出.子.clear();
            出.子.push_back(std::move(内层));
        } else {
            出 = std::move(内层);
        }
        return true;
    }

    if (k == "AEXPR_BETWEEN" || k == "AEXPR_NOT_BETWEEN" ||
        k == "AEXPR_BETWEEN_SYM" || k == "AEXPR_NOT_BETWEEN_SYM") {
        const bool 取反 = (k == "AEXPR_NOT_BETWEEN" || k == "AEXPR_NOT_BETWEEN_SYM");
        const bool 对称 = (k == "AEXPR_BETWEEN_SYM" || k == "AEXPR_NOT_BETWEEN_SYM");
        const JSON值 *列表 = rexpr->取("List");
        if (列表 == nullptr) {
            错误 = "BETWEEN 右侧不是列表";
            记位置(rexpr);
            return false;
        }
        const JSON值 *items = 列表->取("items");
        if (items == nullptr || items->类型 != JSON类型::数组 || items->数组.size() != 2) {
            错误 = "BETWEEN 需要两个边界";
            记位置(rexpr);
            return false;
        }
        常量值 下界;
        常量值 上界;
        for (std::size_t i = 0; i < 2; ++i) {
            const JSON值 *c = items->数组[i].取("A_Const");
            const JSON值 *边界 = c;
            if (边界 == nullptr && items->数组[i].取("TypeCast") != nullptr) {
                边界 = items->数组[i].取("TypeCast")->取("arg");
                边界 = 边界 != nullptr ? 边界->取("A_Const") : nullptr;
            }
            if (边界 == nullptr) {
                错误 = "BETWEEN 边界不是常量";
                记位置(&items->数组[i]);
                return false;
            }
            if (!编译常量(*边界, i == 0 ? 下界 : 上界, 错误)) {
                记位置(边界);
                记位置(&items->数组[i]);
                return false;
            }
            if (!按列折叠常量(出.列, i == 0 ? 下界 : 上界, 错误)) {
                记位置(边界);
                记位置(&items->数组[i]);
                return false;
            }
            if (!折叠标量常量(出.函数, i == 0 ? 下界 : 上界, 错误)) {
                记位置(边界);
                记位置(&items->数组[i]);
                return false;
            }
        }
        auto 造区间 = [&](const 常量值 &低, const 常量值 &高) {
            // 数值/时间列直接编译成单个范围谓词：每行只取一次列值、一次区间判定，
            // 不再解构为两个比较节点（与 bool 后处理里的 合并为范围 同语义，但不必等合并）。
            // 左侧带标量函数时范围求值不套函数，不能走快路径，回落成带函数的两段比较。
            if (!是否文本列(出.列) && !是否浮点列(出.列) && !低.是文本 && !高.是文本 &&
                !低.是空值 && !高.是空值 && !低.是浮点 && !高.是浮点 &&
                出.函数 == 谓词标量函数::无 && !出.是聚合 && !出.右是聚合) {
                谓词 范围;
                范围.类型 = 谓词类型::范围;
                范围.列 = 出.列;
                范围.列是文本 = 出.列是文本;
                范围.列是时间 = 出.列是时间;
                范围.范围有下界 = true;
                范围.范围有上界 = true;
                范围.范围含下界 = true;
                范围.范围含上界 = true;
                范围.常量列表.resize(2);
                范围.常量列表[0] = 低;
                范围.常量列表[1] = 高;
                return 范围;
            }
            const auto 复制标量 = [&](谓词 &节点) {
                节点.函数 = 出.函数;
                节点.参数1 = 出.参数1;
                节点.参数2 = 出.参数2;
                节点.参数文本 = 出.参数文本;
                节点.参数列 = 出.参数列;
                节点.参数列有效 = 出.参数列有效;
                节点.子条件 = 出.子条件;
                节点.另一文本 = 出.另一文本;
                节点.是聚合 = 出.是聚合;
                节点.聚合 = 出.聚合;
                节点.聚合索引 = 出.聚合索引;
                节点.右是聚合 = 出.右是聚合;
                节点.右聚合 = 出.右聚合;
                节点.右聚合索引 = 出.右聚合索引;
            };
            谓词 下;
            下.类型 = 谓词类型::比较;
            下.列 = 出.列;
            下.列是文本 = 出.列是文本;
            下.列是时间 = 出.列是时间;
            复制标量(下);
            下.运算 = 比较运算::大于等于;
            下.常量 = 低;
            谓词 上 = 下;
            上.运算 = 比较运算::小于等于;
            上.常量 = 高;
            谓词 合取;
            合取.类型 = 谓词类型::与;
            合取.子.push_back(std::move(下));
            合取.子.push_back(std::move(上));
            return 合取;
        };
        // D-232：编译期展开成比较合取，求值路径与普通比较一致。
        // P1-20：SYMMETRIC 是额外一路 OR（下界/上界呼唤），旧源 vpkg_SQL编译.cpp:1963-2002。
        谓词 正向 = 造区间(下界, 上界);
        if (对称) {
            谓词 反向 = 造区间(上界, 下界);
            谓词 或;
            或.类型 = 谓词类型::或;
            或.子.push_back(std::move(正向));
            或.子.push_back(std::move(反向));
            正向 = std::move(或);
        }
        if (取反) {
            出.类型 = 谓词类型::非;
            出.子.clear();
            出.子.push_back(std::move(正向));
        } else {
            出 = std::move(正向);
        }
        return true;
    }

    if (k == "AEXPR_DISTINCT" || k == "AEXPR_NOT_DISTINCT") {
        // 旧源 vpkg_SQL编译.cpp:1963-2002：只支持右侧 NULL 常量。
        // IS NOT DISTINCT FROM NULL == IS NULL；IS DISTINCT FROM NULL == IS NOT NULL。
        const JSON值 *右常量 = rexpr->取("A_Const");
        if (右常量 == nullptr || 右常量->取("isnull") == nullptr) {
            错误 = "IS DISTINCT FROM 右侧只支持 NULL 常量";
            记位置(rexpr);
            return false;
        }
        出.类型 = 谓词类型::空测试;
        出.空测试类型为空 = (k == "AEXPR_NOT_DISTINCT");
        return true;
    }

    if (k == "AEXPR_IN") {
        const bool 取反 = (操作符 == "<>");  // NOT IN 的 name 是 <>
        const JSON值 *列表 = rexpr->取("List");
        if (列表 == nullptr) {
            错误 = "IN 右侧不是列表";
            记位置(rexpr);
            return false;
        }
        const JSON值 *items = 列表->取("items");
        if (items == nullptr || items->类型 != JSON类型::数组) {
            错误 = "IN 列表为空";
            记位置(rexpr);
            return false;
        }
        谓词 内层;
        内层.类型 = 谓词类型::集合;
        内层.列 = 出.列;
        内层.列是文本 = 出.列是文本;
        // IN 左侧可能是 LOWER(Ext)/UPPER(Ext)：函数必须随列一起下传，
        // 否则 `lower(Ext) IN ('mp4')` 会退化成大小写敏感的 `Ext IN ('mp4')`。
        if (出.函数 != 谓词标量函数::无 && 出.函数 != 谓词标量函数::小写 &&
            出.函数 != 谓词标量函数::大写) {
            错误 = "IN 左侧只支持 LOWER/UPPER 标量函数";
            记位置(lexpr);
            return false;
        }
        内层.函数 = 出.函数;
        for (const JSON值 &项 : items->数组) {
            const JSON值 *c = 项.取("A_Const");
            if (c == nullptr && 是日期时间字面量(&项)) {
                const JSON值 *参数 = 项.取("TypeCast")->取("arg");
                c = 参数 != nullptr ? 参数->取("A_Const") : nullptr;
            }
            常量值 常量;
            if (c == nullptr) {
                错误 = "IN 列表含非常量";
                记位置(&项);
                return false;
            }
            if (!编译常量(*c, 常量, 错误)) {
                记位置(c);
                记位置(&项);
                return false;
            }
            // IN 列表允许 NULL（三值逻辑）：求值时跳过 NULL，不命中后由外层返回 UNKNOWN；
            // 不能把 NULL 交给 按列折叠常量 拒绝，也不能当空串/0 参与集合比较。
            if (常量.是空值) {
                内层.常量列表.push_back(std::move(常量));
                continue;
            }
            if (!按列折叠常量(出.列, 常量, 错误)) {
                记位置(&项);
                return false;
            }
            if (!折叠标量常量(内层.函数, 常量, 错误)) {
                记位置(&项);
                return false;
            }
            内层.常量列表.push_back(std::move(常量));
        }
        // 文本 IN（如 Ext IN ('jpg',...)）：编译期把常量排好序，全表扫描每行二分替代线性比较。
        if (是否文本列(内层.列)) {
            内层.文本IN有序.reserve(内层.常量列表.size());
            for (const 常量值 &文本常量 : 内层.常量列表) {
                if (文本常量.是空值) continue;
                内层.文本IN有序.push_back(文本常量.文本);
            }
            std::sort(内层.文本IN有序.begin(), 内层.文本IN有序.end());
        }
        if (取反) {
            出.类型 = 谓词类型::非;
            出.子.clear();
            出.子.push_back(std::move(内层));
        } else {
            出 = std::move(内层);
        }
        return true;
    }

    错误 = "不支持的表达式类型: " + std::string(k);
    return false;
}

// 把同一整数/时间列上的两个比较（>= 下界、< 上界等）融合成单个范围谓词。
// 编译期完成，运行期每行只取一次列值；语义与两个独立比较的 AND 完全一致。
bool 合并为范围(const 谓词 &甲, const 谓词 &乙, 谓词 &出) {
    if (甲.类型 != 谓词类型::比较 || 乙.类型 != 谓词类型::比较) return false;
    if (甲.是聚合 || 乙.是聚合 || 甲.右是聚合 || 乙.右是聚合) return false;
    if (甲.列 != 乙.列 || 甲.函数 != 谓词标量函数::无 || 乙.函数 != 谓词标量函数::无) return false;
    // 范围谓词运行期按整数/时间值比较（浮点列会被截断成整数，文本列走不到整数取值），
    // 这两类列不能走范围融合，按原来的两个比较节点逐行求值。
    if (是否文本列(甲.列) || 是否浮点列(甲.列)) return false;
    if (甲.右列有效 || 乙.右列有效) return false;
    if (甲.常量.是文本 || 乙.常量.是文本 || 甲.常量.是空值 || 乙.常量.是空值 ||
        甲.常量.是浮点 || 乙.常量.是浮点) {
        return false;
    }
    const auto 是边界运算 = [](比较运算 运算) {
        return 运算 == 比较运算::大于 || 运算 == 比较运算::大于等于 ||
               运算 == 比较运算::小于 || 运算 == 比较运算::小于等于;
    };
    // 两个节点都必须贡献区间边界；`Size > 10 AND Size = 5` 这类不能融合（融合会丢掉 =5 的恒假）。
    if (!是边界运算(甲.运算) || !是边界运算(乙.运算)) return false;
    bool 有下 = false, 有上 = false, 含下 = true, 含上 = true;
    std::int64_t 下 = 0, 上 = 0;
    const auto 吸收 = [&](const 谓词 &项) {
        const std::int64_t 值 = 项.常量.整数;
        switch (项.运算) {
            case 比较运算::大于:
            case 比较运算::大于等于: {
                const bool 含 = (项.运算 == 比较运算::大于等于);
                if (!有下 || 值 > 下 || (值 == 下 && !含)) {
                    下 = 值;
                    含下 = 含;
                }
                有下 = true;
                break;
            }
            case 比较运算::小于:
            case 比较运算::小于等于: {
                const bool 含 = (项.运算 == 比较运算::小于等于);
                if (!有上 || 值 < 上 || (值 == 上 && !含)) {
                    上 = 值;
                    含上 = 含;
                }
                有上 = true;
                break;
            }
            default:
                break;
        }
    };
    吸收(甲);
    吸收(乙);
    if (!有下 && !有上) return false;
    出 = 谓词{};
    出.类型 = 谓词类型::范围;
    出.列 = 甲.列;
    出.列是文本 = 甲.列是文本;
    出.列是时间 = 甲.列是时间;
    出.范围有下界 = 有下;
    出.范围有上界 = 有上;
    出.范围含下界 = 含下;
    出.范围含上界 = 含上;
    出.常量列表.resize(2);
    出.常量列表[0].整数 = 下;
    出.常量列表[1].整数 = 上;
    return true;
}

// 编译期代价估计：只用于 AND/OR 子项排序（稳定排序，代价相同保持 SQL 原顺序）。
// 目的：把便宜且筛选力强的数值列比较放前面，让 Path/Path-LIKE/FileContent/子树统计
// 这类重谓词只在短路未命中时才不执行，语义与顺序无关（谓词求值纯只读）。
int 列读取代价(列类型 列) {
    if (是自定义列(列)) return 2;
    switch (列) {
        case 列类型::文件内容: return 30;
        case 列类型::文件路径:
        case 列类型::父路径: return 6;
        case 列类型::任何父名称: return 5;
        case 列类型::根目录: return 4;
        case 列类型::层数: return 4;
        case 列类型::子树文件数:
        case 列类型::子树目录数:
        case 列类型::子树条目数: return 60;  // 每次求值都会遍历子树
        case 列类型::直接子文件数:
        case 列类型::直接子目录数: return 6;
        case 列类型::扩展名:
        case 列类型::主文件名:
        case 列类型::文件名:
        case 列类型::父名称:
        case 列类型::别名: return 2;
        default: return 1;
    }
}

int 谓词代价估计(const 谓词 &p) {
    switch (p.类型) {
        case 谓词类型::恒真:
        case 谓词类型::恒假:
            return 0;
        case 谓词类型::与:
        case 谓词类型::或: {
            int 总 = 1;
            for (const 谓词 &子 : p.子) {
                const int 子代 = 谓词代价估计(子);
                总 += 子代;
            }
            return 总 > 240 ? 240 : 总;
        }
        case 谓词类型::非:
            return 1 + (p.子.empty() ? 0 : 谓词代价估计(p.子.front()));
        case 谓词类型::存在子查询:
        case 谓词类型::集合子查询:
        case 谓词类型::任意子查询:
            return 2;  // 已物化，求值是集合查找
        case 谓词类型::空测试:
            return 1 + 列读取代价(p.列);
        case 谓词类型::范围:
            if (p.是聚合 || p.右是聚合) return 4;
            return p.列是文本 ? 3 : 1;
        case 谓词类型::比较:
        case 谓词类型::集合: {
            if (p.是聚合 || p.右是聚合) return 4;
            int 代 = 列读取代价(p.列);
            if (p.右列有效) return 代 + 列读取代价(p.右列);
            if (p.函数 != 谓词标量函数::无) {
                if (p.函数 == 谓词标量函数::MD5) 代 += 20;
                else if (p.函数 == 谓词标量函数::小写 || p.函数 == 谓词标量函数::大写) 代 += 2;
                else if (p.函数 == 谓词标量函数::长度 || p.函数 == 谓词标量函数::字节长度) 代 += 1;
                else 代 += 3;
            }
            if (p.类型 == 谓词类型::集合) return 代;
            if (p.运算 == 比较运算::模糊匹配 || p.运算 == 比较运算::模糊匹配不区分大小写) {
                return 代 + 2;
            }
            if (p.运算 == 比较运算::正则匹配 || p.运算 == 比较运算::正则匹配不区分大小写 ||
                p.运算 == 比较运算::正则不匹配 || p.运算 == 比较运算::正则不匹配不区分大小写) {
                return 代 + 8;
            }
            return 代;
        }
    }
    return 2;
}

bool 编译BoolExpr(const JSON值 &b, 谓词 &出, std::string &错误, bool 允许聚合,
                  错误位置跟踪 *跟踪) {
    const JSON值 *op = b.取("boolop");
    if (op == nullptr) {
        错误 = "BoolExpr 缺少 boolop";
        return false;
    }
    const std::string_view 名 = op->字符串;
    const JSON值 *args = b.取("args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.empty()) {
        错误 = "BoolExpr 参数为空";
        return false;
    }
    if (名 == "NOT_EXPR") {
        if (args->数组.size() != 1) {
            错误 = "NOT 只能有一个参数";
            return false;
        }
        出.类型 = 谓词类型::非;
        出.子.resize(1);
        return 编译节点(args->数组[0], 出.子[0], 错误, 允许聚合, 跟踪);
    }
    if (名 != "AND_EXPR" && 名 != "OR_EXPR") {
        错误 = "不支持的布尔运算: " + std::string(名);
        return false;
    }
    出.类型 = (名 == "AND_EXPR") ? 谓词类型::与 : 谓词类型::或;
    出.子.resize(args->数组.size());
    for (std::size_t i = 0; i < args->数组.size(); ++i) {
        if (!编译节点(args->数组[i], 出.子[i], 错误, 允许聚合, 跟踪)) {
            return false;
        }
    }
    if (出.类型 == 谓词类型::与) {
        // 日期区间最常见的 `ModTime >= 'A' AND ModTime < 'B'`：编译期融合为范围，
        // 全表扫描每行少一次列读取和一层比较分支（对 6M 行是实打实的扫描提速）。
        // 循环合并到不能再合并（三界以上的合取也能收成单个范围）。
        bool 有合并 = true;
        while (有合并) {
            有合并 = false;
            for (std::size_t i = 0; i < 出.子.size() && !有合并; ++i) {
                for (std::size_t j = i + 1; j < 出.子.size(); ++j) {
                    谓词 范围;
                    if (合并为范围(出.子[i], 出.子[j], 范围)) {
                        出.子[i] = std::move(范围);
                        出.子.erase(出.子.begin() + static_cast<std::ptrdiff_t>(j));
                        有合并 = true;
                        break;
                    }
                }
            }
        }
    }
    // 便宜谓词优先：稳定排序，代价相同保持 SQL 原来的书写顺序。
    std::stable_sort(出.子.begin(), 出.子.end(), [](const 谓词 &甲, const 谓词 &乙) {
        return 谓词代价估计(甲) < 谓词代价估计(乙);
    });
    return true;
}

bool 编译NullTest(const JSON值 &n, 谓词 &出, std::string &错误, 错误位置跟踪 *跟踪) {
    const JSON值 *arg = n.取("arg");
    if (arg == nullptr) {
        错误 = "NullTest 缺少 arg";
        return false;
    }
    const JSON值 *列引用 = arg->取("ColumnRef");
    if (列引用 == nullptr) {
        错误 = "IS NULL 左侧不是列引用";
        记录位置(跟踪, AST::取位置(arg));
        return false;
    }
    if (!编译列引用带位置(*列引用, 出.列, 错误, 跟踪)) {
        return false;
    }
    const JSON值 *类型 = n.取("nulltesttype");
    if (类型 == nullptr) {
        错误 = "NullTest 缺少类型";
        return false;
    }
    出.类型 = 谓词类型::空测试;
    出.空测试类型为空 = (类型->字符串 == "IS_NULL");
    return true;
}

// 裸列（布尔列）或裸常量
bool 编译节点(const JSON值 &节点, 谓词 &出, std::string &错误, bool 允许聚合,
             错误位置跟踪 *跟踪) {
    auto 编译列引用 = [&](const JSON值 &子节点, 列类型 &列, std::string &局部错误) {
        return 编译列引用带位置(子节点, 列, 局部错误, 跟踪);
    };
    auto 编译常量 = [&](const JSON值 &子节点, 常量值 &常量, std::string &局部错误) {
        return 编译常量带位置(子节点, 常量, 局部错误, 跟踪);
    };
    const int 本节点位置 = 取节点位置(节点);
    auto 失败 = [&]() {
        记录位置(跟踪, 本节点位置);
        return false;
    };
    if (const JSON值 *s = 节点.取("SubLink")) {
        if (编译SubLink(*s, 出, 错误, 跟踪)) return true;
        return 失败();
    }
    if (const JSON值 *a = 节点.取("A_Expr")) {
        bool 已识别截断 = false;
        int 截断位置 = -1;
        if (auto 截断 = 尝试编译日期截断等式(*a, 错误, 截断位置, 已识别截断);
            截断 != nullptr) {
            出 = std::move(*截断);
            return true;
        }
        if (已识别截断) {
            记录位置(跟踪, 截断位置);
            return false;
        }
        if (编译AExpr(*a, 出, 错误, 允许聚合, 跟踪)) return true;
        return 失败();
    }
    if (const JSON值 *b = 节点.取("BoolExpr")) {
        if (编译BoolExpr(*b, 出, 错误, 允许聚合, 跟踪)) return true;
        return 失败();
    }
    if (const JSON值 *n = 节点.取("NullTest")) {
        if (编译NullTest(*n, 出, 错误, 跟踪)) return true;
        return 失败();
    }
    if (const JSON值 *c = 节点.取("ColumnRef")) {
        // 形如 WHERE IsDir —— 等价于 IsDir = true
        列类型 列 = 列类型::未知;
        if (!编译列引用(*c, 列, 错误)) {
            return 失败();
        }
        出.类型 = 谓词类型::比较;
        出.列 = 列;
        出.运算 = 比较运算::等于;
        出.常量.是文本 = false;
        出.常量.整数 = 1;
        return true;
    }
    if (const JSON值 *k = 节点.取("A_Const")) {
        常量值 常量;
        if (!编译常量(*k, 常量, 错误)) {
            return 失败();
        }
        if (常量.是文本) {
            错误 = "WHERE 不能是字符串常量";
            return 失败();
        }
        const bool 为真 = 常量.是浮点 ? (常量.浮点 != 0.0) : (常量.整数 != 0);
        出.类型 = 为真 ? 谓词类型::恒真 : 谓词类型::恒假;
        return true;
    }
    错误 = "不支持的 WHERE 构造";
    return 失败();
}


// 旧源 SQL编译:4147-4209 子查询形态门禁：只读 WHERE 与 targetList，
// 其余子句一律拒绝，FROM 必须是单个无别名 alltable（拒绝别名即关闭相关子查询静默错果路径）。
bool 校验子查询形态(const JSON值 &select, std::string &错误, 错误位置跟踪 *跟踪) {
    auto 记 = [&](const JSON值 *节点) {
        记录位置(跟踪, 节点 != nullptr ? 取节点位置(*节点) : -1);
    };
    const JSON值 *op = select.取("op");
    if (op != nullptr && select.取文本("op") != "SETOP_NONE") {
        错误 = "子查询不支持 UNION/INTERSECT/EXCEPT 集合操作；请拆成多条查询";
        // 集合根自身无 targetList，沿左子树下探到最左叶子目标定位。
        const JSON值 *叶 = &select;
        while (const JSON值 *larg = 取对象(叶, "larg")) {
            const JSON值 *内层 = 取对象(larg, "SelectStmt");
            叶 = 内层 != nullptr ? 内层 : larg;
        }
        const JSON值 *目标 = 取对象(叶, "targetList");
        if (目标 != nullptr) 记(目标);
        if (跟踪 != nullptr && 跟踪->位置 < 0) {
            if (const JSON值 *来源 = 取对象(叶, "fromClause")) 记(来源);
        }
        if (跟踪 != nullptr && 跟踪->位置 < 0) 记(&select);
        return false;
    }
    if (const JSON值 *withClause = select.取("withClause")) {
        错误 = "子查询不支持 WITH/CTE";
        记(withClause);
        return false;
    }
    if (const JSON值 *groupClause = select.取("groupClause")) {
        错误 = "子查询不支持 GROUP BY；聚合请作为主查询";
        记(groupClause);
        return false;
    }
    if (const JSON值 *havingClause = select.取("havingClause")) {
        错误 = "子查询不支持 HAVING";
        记(havingClause);
        return false;
    }
    if (const JSON值 *limitCount = select.取("limitCount")) {
        错误 = "子查询不支持 LIMIT/OFFSET";
        记(limitCount);
        return false;
    }
    if (const JSON值 *limitOffset = select.取("limitOffset")) {
        错误 = "子查询不支持 LIMIT/OFFSET";
        记(limitOffset);
        return false;
    }
    if (const JSON值 *valuesLists = select.取("valuesLists")) {
        错误 = "子查询不支持 VALUES；请改用 IN 常量列表";
        记(valuesLists);
        return false;
    }
    const JSON值 *from = select.取("fromClause");
    if (from == nullptr || from->类型 != JSON类型::数组 || from->数组.size() != 1) {
        错误 = "子查询必须写 FROM alltable(单表引擎)";
        记(from != nullptr ? from : &select);
        return false;
    }
    const JSON值 *range = from->数组[0].取("RangeVar");
    if (range == nullptr) {
        错误 = "子查询 FROM 只支持普通表 alltable";
        记(&from->数组[0]);
        return false;
    }
    if (比不区分(range->取文本("relname"), "alltable") != 0) {
        错误 = "子查询只支持 FROM alltable";
        记(range);
        return false;
    }
    if (range->取("alias") != nullptr) {
        错误 = "子查询不支持表别名: 单表引擎无需别名，不支持相关子查询";
        记(range);
        return false;
    }
    return true;
}

// operName 末项（PG 把运算符包成 {String:{sval}} 数组）
std::string_view 取子查询操作符(const JSON值 &节点) {
    const JSON值 *opers = 节点.取("operName");
    if (opers == nullptr || opers->类型 != JSON类型::数组 || opers->数组.empty()) return {};
    return 取sval(opers->数组.back());
}

bool 编译SubLink(const JSON值 &节点, 谓词 &出, std::string &错误, 错误位置跟踪 *跟踪) {
    auto 记 = [&](const JSON值 *节点指针) {
        记录位置(跟踪, 节点指针 != nullptr ? 取节点位置(*节点指针) : -1);
    };
    const std::string_view 子查询类型 = 节点.取文本("subLinkType");
    const JSON值 *子select = 节点.取("subselect");
    const JSON值 *select = 子select != nullptr ? 子select->取("SelectStmt") : nullptr;
    if (select == nullptr) {
        错误 = "子查询路径不存在: subselect.SelectStmt";
        记(&节点);
        return false;
    }
    if (!校验子查询形态(*select, 错误, 跟踪)) {
        return false;
    }
    std::shared_ptr<谓词> 子条件 = std::make_shared<谓词>();
    if (const JSON值 *where = select->取("whereClause")) {
        if (!编译节点(*where, *子条件, 错误, false, 跟踪)) {
            return false;
        }
    } else {
        子条件->类型 = 谓词类型::恒真;
    }

    if (子查询类型 == "EXISTS_SUBLINK") {
        出.类型 = 谓词类型::存在子查询;
        出.子条件 = std::move(子条件);
        return true;
    }
    if (子查询类型 != "ANY_SUBLINK" && 子查询类型 != "ALL_SUBLINK") {
        错误 = "不支持的子查询类型: " + std::string(子查询类型);
        记(&节点);
        return false;
    }

    // 外部列 testexpr.ColumnRef
    const JSON值 *testexpr = 节点.取("testexpr");
    const JSON值 *外列 = testexpr != nullptr ? testexpr->取("ColumnRef") : nullptr;
    if (外列 == nullptr) {
        错误 = "子查询外部表达式不是列引用";
        记(testexpr != nullptr ? testexpr : &节点);
        return false;
    }
    列类型 外部列 = 列类型::未知;
    if (!编译列引用带位置(*外列, 外部列, 错误, 跟踪)) {
        return false;
    }
    // 子查询目标列 targetList[0].ResTarget.val.ColumnRef
    const JSON值 *targets = select->取("targetList");
    if (targets == nullptr || targets->类型 != JSON类型::数组 || targets->数组.empty()) {
        错误 = "子查询目标列缺失";
        记(targets != nullptr ? targets : select);
        return false;
    }
    if (targets->数组.size() > 1) {
        // ANY/ALL/IN 是标量子查询：返回多列会被静默忽略第二列起的目标，PG 也直接报错。
        错误 = "子查询只能返回一列";
        const JSON值 *第二目标 = targets->数组[1].取("ResTarget");
        const JSON值 *第二值 = 第二目标 != nullptr ? 第二目标->取("val") : nullptr;
        记(第二值 != nullptr ? 第二值 : &targets->数组[1]);
        return false;
    }
    const JSON值 *targetNode = targets->数组[0].取("ResTarget");
    const JSON值 *targetVal = targetNode != nullptr ? targetNode->取("val") : nullptr;
    const JSON值 *目标列节点 = targetVal != nullptr ? targetVal->取("ColumnRef") : nullptr;
    if (目标列节点 == nullptr) {
        错误 = "子查询目标不是列引用";
        记(targetVal != nullptr ? targetVal : (targets != nullptr ? targets : select));
        return false;
    }
    列类型 目标列 = 列类型::未知;
    if (!编译列引用带位置(*目标列节点, 目标列, 错误, 跟踪)) {
        return false;
    }
    if (是否文本列(外部列) != 是否文本列(目标列)) {
        错误 = "子查询值类型不匹配";
        记(targetVal != nullptr ? targetVal : select);
        return false;
    }

    const std::string_view 操作符 = 取子查询操作符(节点);
    出.列 = 外部列;
    出.子查询目标列 = 目标列;
    出.子查询目标为文本 = 是否文本列(目标列);
    出.子查询目标为浮点 = 是否浮点列(目标列);
    出.子条件 = std::move(子条件);
    if (操作符.empty()) {
        // IN / NOT IN：ANY_SUBLINK=IN，ALL_SUBLINK=NOT IN
        出.类型 = 谓词类型::集合子查询;
        出.子查询否定 = 子查询类型 == "ALL_SUBLINK";
        return true;
    }
    比较运算 运算 = 比较运算::等于;
    if (操作符 == "=") 运算 = 比较运算::等于;
    else if (操作符 == "<>" || 操作符 == "!=") 运算 = 比较运算::不等于;
    else if (操作符 == "<") 运算 = 比较运算::小于;
    else if (操作符 == "<=") 运算 = 比较运算::小于等于;
    else if (操作符 == ">") 运算 = 比较运算::大于;
    else if (操作符 == ">=") 运算 = 比较运算::大于等于;
    else {
        错误 = "ANY/ALL 不支持运算符: " + std::string(操作符);
        记(&节点);
        return false;
    }
    出.类型 = 谓词类型::任意子查询;
    出.运算 = 运算;
    出.子查询ALL = 子查询类型 == "ALL_SUBLINK";
    return true;
}

}  // namespace

// PG LIKE `%`/`_` → 通配 `*`/`?`。掩码：星号|问号（+区分大小写给 LIKE）
// 反斜杠是 PG LIKE 的转义符：`\\` 产生字面反斜杠，`\%`/`\_` 产生字面 %/_（不转成通配），
// 这样 Windows 路径 LIKE 'D:\\Work\\%' 才能真正按月录前缀匹配。
std::string 转通配(std::string_view 模式) {
    std::string 出;
    出.reserve(模式.size());
    for (std::size_t i = 0; i < 模式.size(); ++i) {
        const char c = 模式[i];
        if (c == '\\' && i + 1 < 模式.size()) {
            const char 下一 = 模式[++i];
            // 统一保留反斜杠：模式交给通配内核时置 掩码_反斜杠转义，内核按字面匹配下一字符。
            // 旧实现直接输出 下一：\_ 与 \% 恰好字面（_/% 不是通配元字符），但 \* / \? 会
            // 变成通配符——LIKE 'a\*b' 会误命中 axxb。保留 \ 后三种转义都单射。
            出.push_back('\\');
            出.push_back(下一);
            continue;
        }
        if (c == '%') {
            出.push_back('*');
        } else if (c == '_') {
            出.push_back('?');
        } else {
            出.push_back(c);
        }
    }
    return 出;
}

struct 列名项 {
    std::string_view 英文;
    std::string_view 中文;
    列类型 类型;
};

constexpr 列名项 列名表[] = {
    {"IsDir", "是否为目录", 列类型::是否为目录},
    {"FileType", "文件类型", 列类型::文件类型},
    {"FName", "文件名", 列类型::文件名},
    {"FNameNoExt", "主文件名", 列类型::主文件名},
    {"Depth", "层数", 列类型::层数},
    {"TreeFileCount", "子树文件数", 列类型::子树文件数},
    {"TreeDirCount", "子树目录数", 列类型::子树目录数},
    {"TreeItemCount", "子树条目数", 列类型::子树条目数},
    {"ChildFileCount", "直接子文件数", 列类型::直接子文件数},
    {"ChildDirCount", "直接子目录数", 列类型::直接子目录数},
    {"ParentName", "父名称", 列类型::父名称},
    {"AnyParent", "任何父名称", 列类型::任何父名称},
    {"ParentPath", "父路径", 列类型::父路径},
    {"RootDir", "根目录", 列类型::根目录},
    {"Size", "文件大小", 列类型::文件大小},
    {"ModTime", "修改时间", 列类型::修改时间},
    {"CreateTime", "创建时间", 列类型::创建时间},
    {"AccessTime", "访问时间", 列类型::访问时间},
    {"Score", "文件评分", 列类型::文件评分},
    {"Ext", "扩展名", 列类型::扩展名},
    {"Path", "文件路径", 列类型::文件路径},
    {"ID", "编号", 列类型::ID},
    {"ParentID", "父目录ID", 列类型::父目录ID},
    {"Fattr", "文件属性", 列类型::文件属性},
    {"Alias", "别名", 列类型::别名},
    {"FileContent", "文件内容", 列类型::文件内容},
    {"FileNumber", "文件编号", 列类型::文件编号},
    // D-424：旧库/SQL 字段表把 Frn 与 FileNumber 并列；当前引擎只有一份
    // 文件编号存储（Lua frn 访问器也直读 数据库内存::取文件编号），
    // 这里把 Frn 作为同一列的英文别名，避免 SELECT/WHERE Frn 报未知列。
    {"Frn", "文件编号", 列类型::文件编号},
};

namespace {
thread_local const 存储::自定义字段集 *g_列解析字段目录 = nullptr;
}

void 设置自定义字段解析目录(const 存储::自定义字段集 *目录) {
    g_列解析字段目录 = 目录;
}

const 存储::自定义字段集 *当前自定义字段解析目录() noexcept {
    return g_列解析字段目录;
}

列类型 列名到类型(std::string_view 列名) {
    for (const 列名项 &项 : 列名表) {
        if (比不区分(列名, 项.英文) == 0 || 比不区分(列名, 项.中文) == 0) {
            return 项.类型;
        }
    }
    if (g_列解析字段目录 != nullptr && !列名.empty()) {
        const std::string 名称(列名);
        if (const auto *字段 = g_列解析字段目录->按名称找(名称.c_str())) {
            return 合成自定义列(字段->代号, 字段->类型);
        }
    }
    return 列类型::未知;
}

std::string_view 列类型到列名(列类型 列) {
    for (const 列名项 &项 : 列名表) {
        if (项.类型 == 列) {
            return 项.英文;
        }
    }
    return {};
}

std::unique_ptr<谓词> 编译WHERE_自AST(const JSON值 &AST根, std::string &错误,
                                      int &错误字节位置) {
    错误.clear();
    错误字节位置 = -1;
    const JSON值 *stmts = AST根.取("stmts");
    const JSON值 *第一 = 取数组元素(stmts, 0);
    if (第一 == nullptr) {
        错误 = "AST 没有语句";
        return nullptr;
    }
    const JSON值 *stmt = 第一->取("stmt");
    if (stmt == nullptr) {
        错误 = "AST 语句缺少 stmt";
        return nullptr;
    }
    const JSON值 *select = stmt->取("SelectStmt");
    if (select == nullptr) {
        错误 = "只支持 SELECT 语句";
        错误字节位置 = AST::找首个位置(stmt);
        return nullptr;
    }
    const JSON值 *where = select->取("whereClause");
    if (where == nullptr) {
        auto 恒真 = std::make_unique<谓词>();
        恒真->类型 = 谓词类型::恒真;
        return 恒真;
    }
    auto 出 = std::make_unique<谓词>();
    错误位置跟踪 跟踪;
    if (!编译节点(*where, *出, 错误, false, &跟踪)) {
        // 优先用递归编译记录的具体失败节点（如未知列指向列名、常量错误指向字面量）；
        // 未记录时退回 old 口径：解开 whereClause 的单键包装再取 location。
        if (跟踪.位置 >= 0) {
            错误字节位置 = 跟踪.位置;
        } else {
            const JSON值 *定位 = where;
            if (定位->类型 == JSON类型::对象 && 定位->取("location") == nullptr &&
                定位->对象值.size() == 1) {
                定位 = &定位->对象值[0];
            }
            if (const JSON值 *位置 = 定位->取("location")) {
                错误字节位置 = static_cast<int>(位置->数字);
            }
        }
        return nullptr;
    }
    return 出;
}

std::unique_ptr<谓词> 编译WHERE(std::string_view ASTJSON, std::string &错误, int &错误字节位置) {
    错误.clear();
    错误字节位置 = -1;
    JSON值 根;
    std::string 解析错误;
    if (!迅捷搜::公共::解析JSON(ASTJSON, 根, 解析错误)) {
        错误 = "AST JSON 解析失败: " + 解析错误;
        return nullptr;
    }
    return 编译WHERE_自AST(根, 错误, 错误字节位置);
}

std::unique_ptr<谓词> 编译WHERE节点(const 公共::JSON值 &节点, std::string &错误,
                                   int &错误字节位置) {
    错误.clear();
    错误字节位置 = -1;
    std::unique_ptr<谓词> 结果 = std::make_unique<谓词>();
    错误位置跟踪 跟踪;
    if (!编译节点(节点, *结果, 错误, false, &跟踪)) {
        错误字节位置 = 跟踪.位置 >= 0 ? 跟踪.位置 : 取节点位置(节点);
        return nullptr;
    }
    return 结果;
}

std::unique_ptr<谓词> 编译HAVING节点(const 公共::JSON值 &节点, std::string &错误,
                                    int &错误字节位置) {
    错误.clear();
    错误字节位置 = -1;
    std::unique_ptr<谓词> 结果 = std::make_unique<谓词>();
    错误位置跟踪 跟踪;
    if (!编译节点(节点, *结果, 错误, true, &跟踪)) {
        错误字节位置 = 跟踪.位置 >= 0 ? 跟踪.位置 : 取节点位置(节点);
        return nullptr;
    }
    return 结果;
}

}  // namespace 迅捷搜::SQL
