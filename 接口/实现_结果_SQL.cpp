// 接口/实现_结果_SQL.cpp
// result 导出面的 SQL 读回：字段/行/分组/统计列/排序键 + xjs_result_GetSQLJson。
//
// SQL 输出是 结果::搜索结果集 里的只读快照，导出函数只做下标越界校验与 JSON 拼装；
// 单独成 TU 的理由：这一族是 30+ 个薄导出，混在生命周期/Query 里看不出边界，
// 改「某列读什么」时要在 2,400 行里翻。字段类型/分页 helper 只被本族使用，随族搬。
#include "../xunjieso.h"

#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../SQL/SQL输出.h"
#include "../引擎/引擎对象.h"
#include "../结果/结果对象.h"
#include "结果_内部.h"
#include "接口公共.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;
using 迅捷搜::接口::结果可用;

int SQL字段类型(const 迅捷搜::SQL::SQL输出列表& 输出, int 列索引) {
    if (列索引 < 0 || static_cast<std::size_t>(列索引) >= 输出.字段值数组.size()) {
        return XJS_SQL_FIELD_UNKNOWN;
    }
    const std::size_t 下标 = static_cast<std::size_t>(列索引);
    if (下标 < 输出.字段类型.size() && 输出.字段类型[下标] > 0) {
        return 输出.字段类型[下标];
    }
    const auto& 列 = 输出.字段值数组[下标];
    if (列.empty()) {
        return XJS_SQL_FIELD_UNKNOWN;
    }
    for (const auto& 值 : 列) {
        if (std::holds_alternative<std::string>(值)) {
            return XJS_SQL_FIELD_TEXT;
        }
        if (std::holds_alternative<std::int32_t>(值)) {
            return XJS_SQL_FIELD_INT;
        }
        if (std::holds_alternative<std::int64_t>(值)) {
            return XJS_SQL_FIELD_INT64;
        }
        if (std::holds_alternative<double>(值)) {
            return XJS_SQL_FIELD_DOUBLE;
        }
    }
    return XJS_SQL_FIELD_UNKNOWN;
}

std::size_t SQL分页结束(std::size_t 总数, int 起始, int 限制) {
    if (起始 < 0) {
        return 0;
    }
    const std::size_t 起点 = static_cast<std::size_t>(起始);
    return std::min(总数, 起点 + static_cast<std::size_t>(限制));
}

}  // namespace

// ── 8-B result 第三批：SQL 输出读回（旧源 xunjieso.h:1663-1944）──

XJS_API int XJS_CALL xjs_result_GetSQLFieldCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    int 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        数量 = static_cast<int>(输出.字段数组.size());
    });
    return 数量;
}

XJS_API int XJS_CALL xjs_result_GetSQLRowCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    int 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        // 契约：数据行数即第一个字段数组的长度
        if (!输出.字段值数组.empty()) {
            数量 = static_cast<int>(输出.字段值数组.front().size());
        }
    });
    return 数量;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLFieldName(xjs_result* result, int fieldIndex) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    std::string 名称;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (fieldIndex >= 0 && static_cast<std::size_t>(fieldIndex) < 输出.字段数组.size()) {
            名称 = 输出.字段数组[static_cast<std::size_t>(fieldIndex)];
        }
    });
    return 置文本(名称);
}

XJS_API int XJS_CALL xjs_result_GetSQLFieldType(xjs_result* result, int fieldIndex) {
    if (!结果可用(result)) {
        return XJS_SQL_FIELD_UNKNOWN;
    }
    int 类型 = XJS_SQL_FIELD_UNKNOWN;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        类型 = SQL字段类型(输出, fieldIndex);
    });
    return 类型;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLTextValue(xjs_result* result, int fieldIndex,
                                                        int rowIndex) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    std::string 值;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (SQL字段类型(输出, fieldIndex) != XJS_SQL_FIELD_TEXT) {
            return;
        }
        const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(fieldIndex)];
        if (rowIndex >= 0 && static_cast<std::size_t>(rowIndex) < 列.size()) {
            if (const auto* 文本 = std::get_if<std::string>(&列[static_cast<std::size_t>(rowIndex)])) {
                值 = *文本;
            }
        }
    });
    return 置文本(值);
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLInt64Value(xjs_result* result, int fieldIndex,
                                                     int rowIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        const int 类型 = SQL字段类型(输出, fieldIndex);
        if (类型 != XJS_SQL_FIELD_INT64 && 类型 != XJS_SQL_FIELD_DATETIME &&
            类型 != XJS_SQL_FIELD_INT && 类型 != XJS_SQL_FIELD_BOOL &&
            类型 != XJS_SQL_FIELD_DATE && 类型 != XJS_SQL_FIELD_TIME) {
            return;
        }
        const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(fieldIndex)];
        if (rowIndex >= 0 && static_cast<std::size_t>(rowIndex) < 列.size()) {
            const auto& 单元 = 列[static_cast<std::size_t>(rowIndex)];
            if (const auto* 长整数 = std::get_if<std::int64_t>(&单元)) {
                值 = *长整数;
            } else if (const auto* 整数 = std::get_if<std::int32_t>(&单元)) {
                值 = static_cast<std::int64_t>(*整数);
            }
        }
    });
    return 值;
}

XJS_API int XJS_CALL xjs_result_GetSQLIntValue(xjs_result* result, int fieldIndex, int rowIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    int 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        const int 类型 = SQL字段类型(输出, fieldIndex);
        if (类型 != XJS_SQL_FIELD_INT && 类型 != XJS_SQL_FIELD_BOOL &&
            类型 != XJS_SQL_FIELD_DATE && 类型 != XJS_SQL_FIELD_TIME) {
            return;
        }
        const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(fieldIndex)];
        if (rowIndex >= 0 && static_cast<std::size_t>(rowIndex) < 列.size()) {
            if (const auto* 整数 =
                    std::get_if<std::int32_t>(&列[static_cast<std::size_t>(rowIndex)])) {
                值 = *整数;
            }
        }
    });
    return 值;
}

XJS_API int XJS_CALL xjs_result_GetSQLBoolValue(xjs_result* result, int fieldIndex, int rowIndex) {
    if (!结果可用(result)) {
        return FALSE;
    }
    int 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (SQL字段类型(输出, fieldIndex) != XJS_SQL_FIELD_BOOL) {
            return;
        }
        const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(fieldIndex)];
        if (rowIndex >= 0 && static_cast<std::size_t>(rowIndex) < 列.size()) {
            if (const auto* 整数 =
                    std::get_if<std::int32_t>(&列[static_cast<std::size_t>(rowIndex)])) {
                值 = *整数;
            }
        }
    });
    return 值 != 0 ? TRUE : FALSE;
}

XJS_API double XJS_CALL xjs_result_GetSQLDoubleValue(xjs_result* result, int fieldIndex,
                                                     int rowIndex) {
    if (!结果可用(result)) {
        return 0.0;
    }
    double 值 = 0.0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        const int 类型 = SQL字段类型(输出, fieldIndex);
        if (类型 != XJS_SQL_FIELD_DOUBLE && 类型 != XJS_SQL_FIELD_FLOAT &&
            类型 != XJS_SQL_FIELD_INT && 类型 != XJS_SQL_FIELD_INT64 &&
            类型 != XJS_SQL_FIELD_BOOL && 类型 != XJS_SQL_FIELD_DATE &&
            类型 != XJS_SQL_FIELD_TIME && 类型 != XJS_SQL_FIELD_DATETIME) {
            return;
        }
        const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(fieldIndex)];
        if (rowIndex >= 0 && static_cast<std::size_t>(rowIndex) < 列.size()) {
            const auto& 单元 = 列[static_cast<std::size_t>(rowIndex)];
            if (const auto* 浮 = std::get_if<double>(&单元)) {
                值 = *浮;
            } else if (const auto* 长整数 = std::get_if<std::int64_t>(&单元)) {
                值 = static_cast<double>(*长整数);
            } else if (const auto* 整数 = std::get_if<std::int32_t>(&单元)) {
                值 = static_cast<double>(*整数);
            }
        }
    });
    return 值;
}

XJS_API BOOL XJS_CALL xjs_result_GetSQLIsNull(xjs_result* result, int fieldIndex, int rowIndex) {
    if (!结果可用(result)) {
        return FALSE;
    }
    BOOL 为空 = FALSE;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (fieldIndex < 0 || static_cast<std::size_t>(fieldIndex) >= 输出.字段值数组.size()) {
            return;
        }
        const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(fieldIndex)];
        if (rowIndex >= 0 && static_cast<std::size_t>(rowIndex) < 列.size()) {
            为空 = std::holds_alternative<迅捷搜::SQL::SQL空值>(
                      列[static_cast<std::size_t>(rowIndex)])
                       ? TRUE
                       : FALSE;
        }
    });
    return 为空;
}

XJS_API int XJS_CALL xjs_result_GetSQLGroupCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    int 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        // 纯聚合内部保留一个汇总组用于累加，但对外分组数必须是 0（1 行、0 组）。
        数量 = 输出.纯聚合 ? 0 : static_cast<int>(输出.分组数组.size());
    });
    return 数量;
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupKeyInt64(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            值 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].分组键整数;
        }
    });
    return 值;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLGroupKeyText(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    std::string 值;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            // 旧源 API:6649-6671：分组键文本存的是多列 \x01 拼接哈希键，导出层必须先取第 0 列，
            // 单列/整数键（列数组为空）才回落到分组键文本。
            const auto& 组 = 输出.分组数组[static_cast<std::size_t>(groupIndex)];
            值.assign(组.键文本视图());
        }
    });
    return 置文本(值);
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupCountValue(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            值 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].计数;
        }
    });
    return 值;
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupSum(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            值 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].求和值;
        }
    });
    return 值;
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupMin(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            值 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].最小值;
        }
    });
    return 值;
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupMax(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            值 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].最大值;
        }
    });
    return 值;
}

XJS_API int XJS_CALL xjs_result_GetSQLGroupAggCount(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    int 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            数量 = static_cast<int>(
                输出.分组数组[static_cast<std::size_t>(groupIndex)].聚合值数组.size());
        }
    });
    return 数量;
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupAggValue(xjs_result* result, int groupIndex,
                                                        int aggIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex < 0 || static_cast<std::size_t>(groupIndex) >= 输出.分组数组.size()) {
            return;
        }
        const auto& 聚合值 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].聚合值数组;
        if (aggIndex >= 0 && static_cast<std::size_t>(aggIndex) < 聚合值.size()) {
            值 = 聚合值[static_cast<std::size_t>(aggIndex)];
        }
    });
    return 值;
}

XJS_API int XJS_CALL xjs_result_GetSQLGroupMemberCount(xjs_result* result, int groupIndex) {
    if (!结果可用(result)) {
        return 0;
    }
    int 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex >= 0 && static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            数量 = static_cast<int>(
                输出.分组数组[static_cast<std::size_t>(groupIndex)].组成员数());
        }
    });
    return 数量;
}

XJS_API const int* XJS_CALL xjs_result_GetSQLGroupMemberIds(xjs_result* result,
                                                           int groupIndex,
                                                           int* memberCount) {
    if (memberCount != nullptr) {
        *memberCount = 0;
    }
    if (!结果可用(result) || memberCount == nullptr) {
        return nullptr;
    }
    const int* 首地址 = nullptr;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex < 0 || static_cast<std::size_t>(groupIndex) >= 输出.分组数组.size()) {
            return;
        }
        const auto& 组 = 输出.分组数组[static_cast<std::size_t>(groupIndex)];
        const std::size_t 数量 = 组.组成员数();
        if (数量 == 0) {
            return;
        }
        *memberCount = static_cast<int>(数量);
        首地址 = 组.成员ID数组.empty() ? 组.成员ID小 : 组.成员ID数组.data();
    });
    return 首地址;
}

XJS_API BOOL XJS_CALL xjs_result_GetSQLGroupSummary(xjs_result* result, int groupIndex,
                                                   xjs_sql_group_summary* summary) {
    if (summary == nullptr) {
        return FALSE;
    }
    std::memset(summary, 0, sizeof(*summary));
    if (!结果可用(result)) {
        return FALSE;
    }
    BOOL 成功 = FALSE;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex < 0 || static_cast<std::size_t>(groupIndex) >= 输出.分组数组.size()) {
            return;
        }
        const auto& 组 = 输出.分组数组[static_cast<std::size_t>(groupIndex)];
        summary->key = 组.分组键整数;
        summary->keyText = 组.键文本C();
        summary->count = 组.计数;
        summary->sum = 组.求和值;
        summary->min = 组.最小值;
        summary->max = 组.最大值;
        summary->memberCount = static_cast<int>(组.组成员数());
        成功 = TRUE;
    });
    return 成功;
}

XJS_API int XJS_CALL xjs_result_GetSQLGroupBatch(xjs_result* result, int startGroup,
                                                 int maxGroups, xjs_sql_group_batch_row* rows) {
    if (rows == nullptr || maxGroups <= 0 || startGroup < 0 || !结果可用(result)) {
        return 0;
    }
    int 写入 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        const int 总数 = static_cast<int>(输出.分组数组.size());
        if (startGroup >= 总数) {
            return;
        }
        const int 止 = std::min(总数, startGroup + maxGroups);
        for (int i = startGroup; i < 止; ++i) {
            const auto& 组 = 输出.分组数组[static_cast<std::size_t>(i)];
            auto& 行 = rows[写入];
            std::memset(&行, 0, sizeof(行));
            行.key = 组.分组键整数;
            行.parentKey = 组.父组键整数;
            行.keyText = 组.键文本C();
            行.count = 组.计数;
            行.sum = 组.求和值;
            行.min = 组.最小值;
            行.max = 组.最大值;
            行.memberCount = static_cast<int>(组.组成员数());
            行.memberIds = 行.memberCount > 0
                               ? (组.成员ID数组.empty() ? 组.成员ID小 : 组.成员ID数组.data())
                               : nullptr;
            ++写入;
        }
    });
    return 写入;
}

XJS_API int XJS_CALL xjs_result_GetSQLGroupMemberId(xjs_result* result, int groupIndex,
                                                    int memberIndex) {
    if (!结果可用(result)) {
        return -1;
    }
    int 值 = -1;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex < 0 || static_cast<std::size_t>(groupIndex) >= 输出.分组数组.size()) {
            return;
        }
        const auto& 组 = 输出.分组数组[static_cast<std::size_t>(groupIndex)];
        if (memberIndex >= 0 && static_cast<std::size_t>(memberIndex) < 组.组成员数()) {
            值 = 组.组成员ID(static_cast<std::size_t>(memberIndex));
        }
    });
    return 值;
}

XJS_API int XJS_CALL xjs_result_GetSQLSortColumnCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    int 数量 = 0;
    result->对象.SQL_只读排序信息([&](const std::vector<std::string>& 列名,
                                       const std::vector<bool>&) {
        数量 = static_cast<int>(列名.size());
    });
    return 数量;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLSortColumnName(xjs_result* result, int sortIndex) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    std::string 名称;
    result->对象.SQL_只读排序信息([&](const std::vector<std::string>& 列名,
                                       const std::vector<bool>&) {
        if (sortIndex >= 0 && static_cast<std::size_t>(sortIndex) < 列名.size()) {
            名称 = 列名[static_cast<std::size_t>(sortIndex)];
        }
    });
    return 置文本(名称);
}

XJS_API int XJS_CALL xjs_result_GetSQLSortDescending(xjs_result* result, int sortIndex) {
    if (!结果可用(result)) {
        return XJS_SQL_SORT_ASC;
    }
    int 方向 = XJS_SQL_SORT_ASC;
    result->对象.SQL_只读排序信息([&](const std::vector<std::string>&,
                                       const std::vector<bool>& 倒序) {
        if (sortIndex >= 0 && static_cast<std::size_t>(sortIndex) < 倒序.size()) {
            方向 = 倒序[static_cast<std::size_t>(sortIndex)] ? XJS_SQL_SORT_DESC : XJS_SQL_SORT_ASC;
        }
    });
    return 方向;
}

// ── 8-B result 第四批：SQL 分组统计（旧源 xunjieso.h:1845-1917）──

namespace {

// 与 Lua/Lua宿主.cpp 的 分组统计键名 同一张表（22 项，只追加不改号）
constexpr const char* 分组统计键名[] = {
    "itemCount",      "fileCount",       "dirCount",          "totalSize",
    "maxSize",        "minSize",         "emptyFileCount",    "maxSizeFileId",
    "minModTime",     "maxModTime",      "maxModTimeFileId",  "minCreateTime",
    "maxCreateTime",  "minAccessTime",   "maxAccessTime",     "maxScore",
    "minScore",       "totalScore",      "ratedCount",        "hiddenOrSystemCount",
    "reparseCount",   "compressedOrEncryptedCount",
};

bool 统计项编号有效(int statId) {
    return statId >= 0 && statId < 迅捷搜::SQL::分组统计项::统计项数;
}

}  // namespace

XJS_API int XJS_CALL xjs_result_GetSQLGroupStatCount(xjs_result* result) {
    if (!结果可用(result)) {
        return 0;
    }
    return 迅捷搜::SQL::分组统计项::统计项数;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLGroupStatName(xjs_result* result, int statId) {
    if (!结果可用(result) || !统计项编号有效(statId)) {
        return 迅捷搜::公共::空文本;
    }
    return 分组统计键名[statId];
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupStat(xjs_result* result, int groupIndex,
                                                    int statId) {
    if (!结果可用(result) || !统计项编号有效(statId)) {
        return 0;
    }
    std::int64_t 值 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (groupIndex < 0 || static_cast<std::size_t>(groupIndex) >= 输出.分组数组.size()) {
            return;
        }
        const auto& 统计 = 输出.分组数组[static_cast<std::size_t>(groupIndex)].组统计;
        if (static_cast<std::size_t>(statId) < 统计.size()) {
            值 = 统计[static_cast<std::size_t>(statId)];
        }
    });
    return 值;
}

XJS_API BOOL XJS_CALL xjs_result_IsSQLGroupStatEnabled(xjs_result* result, int statId) {
    if (!结果可用(result) || !统计项编号有效(statId)) {
        return FALSE;
    }
    // 宿主紧凑分组视图明确不累加 22 项组统计（省 184B/组）：别让调用方误以为可读。
    if (result->对象.SQL_取紧凑聚合输出()) {
        return FALSE;
    }
    // 旧源 src/搜索结果:4976-5012：按依赖字段是否注册判可用。
    // 0~2 只吃必建的 文件类型 → 恒真；3~7 文件大小；8~10 修改时间；11~12 创建时间；
    // 13~14 访问时间；15~18 文件评分；19~21 文件属性。
    if (statId <= 2) {
        return TRUE;
    }
    const xjs_engine* 引擎 = result->引擎;
    if (引擎 == nullptr) {
        return FALSE;  // 未绑定引擎的独立结果对象：除三个计数外一律不可算
    }
    const char* 依赖字段 = nullptr;
    if (statId <= 7) {
        依赖字段 = "文件大小";
    } else if (statId <= 10) {
        依赖字段 = "修改时间";
    } else if (statId <= 12) {
        依赖字段 = "创建时间";
    } else if (statId <= 14) {
        依赖字段 = "访问时间";
    } else if (statId <= 18) {
        依赖字段 = "文件评分";
    } else {
        依赖字段 = "文件属性";
    }
    return 引擎->数据库字段表.取(依赖字段) != nullptr ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_SetSQLCompactGroupOutput(xjs_result* result, BOOL compact) {
    if (!结果可用(result)) {
        return FALSE;
    }
    result->对象.SQL_设置紧凑聚合输出(compact != FALSE);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_result_SetSQLCompactGroupNoProjection(xjs_result* result, BOOL noProjection) {
    if (!结果可用(result)) {
        return FALSE;
    }
    result->对象.SQL_设置紧凑无投影(noProjection != FALSE);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLFieldValues(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    return result->对象.SQL_释放字段值() ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLGroupKeys(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    return result->对象.SQL_释放分组键文本() ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLGroupBatch(xjs_result* result, int startGroup,
                                                      int maxGroups) {
    if (!结果可用(result) || startGroup < 0 || maxGroups <= 0) {
        return FALSE;
    }
    return result->对象.SQL_释放分组明细(startGroup, maxGroups) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLGroups(xjs_result* result) {
    if (!结果可用(result)) {
        return FALSE;
    }
    return result->对象.SQL_释放分组() ? TRUE : FALSE;
}

// 去重计数：旧源 `src/搜索结果:4859-4881`（哈希表成员数）
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupDistinctTextCount(xjs_result* result, int groupIndex) {
    if (!结果可用(result) || groupIndex < 0) {
        return 0;
    }
    std::int64_t 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            数量 = static_cast<std::int64_t>(
                输出.分组数组[static_cast<std::size_t>(groupIndex)].去重文本集合.size());
        }
    });
    return 数量;
}

XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupDistinctIntCount(xjs_result* result, int groupIndex) {
    if (!结果可用(result) || groupIndex < 0) {
        return 0;
    }
    std::int64_t 数量 = 0;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        if (static_cast<std::size_t>(groupIndex) < 输出.分组数组.size()) {
            数量 = static_cast<std::int64_t>(
                输出.分组数组[static_cast<std::size_t>(groupIndex)].去重整数集合.size());
        }
    });
    return 数量;
}

XJS_API const char* XJS_CALL xjs_result_GetSQLJson(xjs_result* result, int startRow, int maxRows) {
    if (!结果可用(result)) {
        return 迅捷搜::公共::空文本;
    }
    const int 实际起始 = startRow < 0 ? 0 : startRow;
    int 实际限制 = maxRows;
    if (实际限制 <= 0) {
        实际限制 = XJS_SQLJSON_ROWS_DEFAULT;
    }
    if (实际限制 > XJS_SQLJSON_ROWS_MAX) {
        实际限制 = XJS_SQLJSON_ROWS_MAX;
    }

    std::string JSON;
    result->对象.SQL_只读输出([&](const 迅捷搜::SQL::SQL输出列表& 输出) {
        const int 字段数 = static_cast<int>(输出.字段数组.size());
        const bool 聚合 = result->对象.SQL_取是否聚合查询();
        JSON.reserve(128 + static_cast<std::size_t>(std::max(0, 实际限制)) * 64);
        JSON += "{\"聚合\":";
        JSON += 聚合 ? "true" : "false";
        JSON += ",\"起始\":";
        JSON += std::to_string(实际起始);
        JSON += ",\"限制\":";
        JSON += std::to_string(实际限制);
        JSON += ",\"字段数量\":";
        JSON += std::to_string(字段数);
        JSON += ",\"字段\":[";
        for (int i = 0; i < 字段数; ++i) {
            if (i != 0) {
                JSON += ",";
            }
            JSON += "\"";
            JSON += JSON转义(输出.字段数组[static_cast<std::size_t>(i)]);
            JSON += "\"";
        }
        JSON += "],\"类型\":[";
        for (int i = 0; i < 字段数; ++i) {
            if (i != 0) {
                JSON += ",";
            }
            JSON += std::to_string(SQL字段类型(输出, i));
        }
        JSON += "]";

        /* 行序列化只留一份：非聚合结果和纯聚合（无 GROUP BY 的 COUNT/SUM）共用。
           纯聚合在引擎里是 1 行、0 组，不能因为走聚合分支就把这一行丢掉。 */
        auto 追加行JSON = [&](std::size_t 起始行, std::size_t 结束行) {
            bool 首行 = true;
            for (std::size_t ri = 起始行; ri < 结束行; ++ri) {
                if (!首行) {
                    JSON += ",";
                }
                首行 = false;
                JSON += "[";
                for (int ci = 0; ci < 字段数; ++ci) {
                    if (ci != 0) {
                        JSON += ",";
                    }
                    const auto& 列 = 输出.字段值数组[static_cast<std::size_t>(ci)];
                    if (ri >= 列.size()) {
                        JSON += "\"\"";  // 旧源：行缺值按空文本
                        continue;
                    }
                    const auto& 值 = 列[ri];
                    if (std::holds_alternative<迅捷搜::SQL::SQL空值>(值)) {
                        JSON += "null";
                    } else if (const auto* 文本 = std::get_if<std::string>(&值)) {
                        JSON += "\"";
                        JSON += JSON转义(*文本);
                        JSON += "\"";
                    } else if (const auto* 浮 = std::get_if<double>(&值)) {
                        char 缓冲[64];
                        std::snprintf(缓冲, sizeof(缓冲), "%.17g", *浮);
                        JSON += 缓冲;
                    } else if (const auto* 整数 = std::get_if<std::int32_t>(&值)) {
                        if (SQL字段类型(输出, ci) == XJS_SQL_FIELD_BOOL) {
                            JSON += *整数 != 0 ? "true" : "false";
                        } else {
                            JSON += std::to_string(*整数);
                        }
                    } else if (const auto* 长整数 = std::get_if<std::int64_t>(&值)) {
                        JSON += std::to_string(*长整数);
                    } else {
                        JSON += "\"\"";
                    }
                }
                JSON += "]";
            }
        };

        if (聚合) {
            /* 纯聚合 = 无 GROUP BY；引擎内部虽保留一个汇总组累加，但对外必须是
               “1 行、0 组”。字段值数组里那一行才是 COUNT/SUM/MIN/MAX 的数。
               有 GROUP BY 时仍只走分组数组，保持既有 分组 结构不变。 */
            const bool 纯聚合 = 输出.纯聚合 ||
                                (输出.分组数组.empty() && !输出.字段值数组.empty());
            const int 总数量 = 纯聚合
                                   ? static_cast<int>(输出.字段值数组.front().size())
                                   : static_cast<int>(输出.分组数组.size());
            const std::size_t 组数 = 纯聚合 ? 0 : 输出.分组数组.size();
            const std::size_t 结束 = std::min<std::size_t>(
                SQL分页结束(组数, 实际起始, 实际限制), 组数);
            JSON += ",\"总数量\":";
            JSON += std::to_string(总数量);
            JSON += ",\"分组\":[";
            bool 首组 = true;
            for (std::size_t gi = static_cast<std::size_t>(实际起始); gi < 结束; ++gi) {
                if (!首组) {
                    JSON += ",";
                }
                首组 = false;
                const auto& 组 = 输出.分组数组[gi];
                JSON += "{\"键整数\":";
                JSON += std::to_string(组.分组键整数);
                JSON += ",\"键文本\":\"";
                JSON += JSON转义(组.键文本视图());
                JSON += "\"";
                // 多列 GROUP BY：键文本只保留首列，完整各列值走 键 数组。
                if (组.分组键文本数组.size() > 1) {
                    JSON += ",\"键\":[";
                    for (std::size_t ki = 0; ki < 组.分组键文本数组.size(); ++ki) {
                        if (ki != 0) JSON += ",";
                        JSON += "\"";
                        JSON += JSON转义(组.分组键文本数组[ki]);
                        JSON += "\"";
                    }
                    JSON += "]";
                }
                JSON += ",\"计数\":";
                JSON += std::to_string(组.计数);
                JSON += ",\"求和\":";
                JSON += std::to_string(组.求和值);
                JSON += ",\"最小值\":";
                JSON += std::to_string(组.最小值);
                JSON += ",\"最大值\":";
                JSON += std::to_string(组.最大值);
                if (!组.聚合值数组.empty()) {
                    JSON += ",\"聚合值\":[";
                    for (std::size_t ai = 0; ai < 组.聚合值数组.size(); ++ai) {
                        if (ai != 0) {
                            JSON += ",";
                        }
                        const bool 文本有效 = ai < 组.聚合文本值数组.size() &&
                                             组.聚合文本值数组[ai].有效;
                        if (文本有效) {
                            JSON += "\"";
                            JSON += JSON转义(组.聚合文本值数组[ai].值);
                            JSON += "\"";
                        } else {
                            JSON += std::to_string(组.聚合值数组[ai]);
                        }
                    }
                    JSON += "]";
                } else if (输出.字段数组.size() > 组.分组键文本数组.size()) {
                    // 单 COUNT(*) 紧凑路径把聚合值只放在 计数，聚合值数组为空；
                    // 目标列多于分组键时至少有一个投影聚合，补回 [计数]，
                    // 否则 SELECT FileType, Ext, COUNT(*) AS c 的 c 列在分组里是空的。
                    JSON += ",\"聚合值\":[";
                    JSON += std::to_string(组.计数);
                    JSON += "]";
                }
                if (组.组成员数() > 0) {
                    JSON += ",\"成员数量\":";
                    JSON += std::to_string(组.组成员数());
                }
                if (!组.组统计.empty()) {
                    JSON += ",\"统计\":{";
                    for (std::size_t si = 0; si < 组.组统计.size() &&
                                           si < static_cast<std::size_t>(迅捷搜::SQL::分组统计项::统计项数);
                         ++si) {
                        if (si != 0) {
                            JSON += ",";
                        }
                        JSON += "\"";
                        JSON += 分组统计键名[si];
                        JSON += "\":";
                        JSON += std::to_string(组.组统计[si]);
                    }
                    JSON += "}";
                }
                JSON += "}";
            }
            JSON += "]";
            if (纯聚合) {
                JSON += ",\"行\":[";
                const std::size_t 结束行 = std::min<std::size_t>(
                    SQL分页结束(static_cast<std::size_t>(总数量), 实际起始, 实际限制),
                    static_cast<std::size_t>(总数量));
                追加行JSON(static_cast<std::size_t>(实际起始), 结束行);
                JSON += "]";
            }
        } else {
            const int 总数量 = 输出.字段值数组.empty()
                                   ? 0
                                   : static_cast<int>(输出.字段值数组.front().size());
            const std::size_t 结束 = std::min<std::size_t>(
                SQL分页结束(static_cast<std::size_t>(总数量), 实际起始, 实际限制),
                static_cast<std::size_t>(总数量));
            JSON += ",\"总数量\":";
            JSON += std::to_string(总数量);
            JSON += ",\"行\":[";
            追加行JSON(static_cast<std::size_t>(实际起始), 结束);
            JSON += "]";
        }
        JSON += "}";
    });
    return 置文本(JSON);
}
