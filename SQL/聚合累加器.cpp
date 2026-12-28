// SQL/聚合累加器.cpp
// 聚合累加器：COUNT/SUM/AVG/MIN/MAX 与 COUNT(DISTINCT) 去重。
// 从 聚合.cpp 拆出：含 int64 溢出保护，只依赖行取值与聚合项定义。
#include "聚合.h"

#include "../工具/文本编码.h"

#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace 迅捷搜::SQL {

namespace {

bool 累加整数和(std::int64_t& 和, std::int64_t 值) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    std::int64_t 结果 = 0;
    if (__builtin_add_overflow(和, 值, &结果)) {
        和 = 值 > 0 ? std::numeric_limits<std::int64_t>::max()
                    : std::numeric_limits<std::int64_t>::min();
        return true;
    }
    和 = 结果;
    return false;
#else
    if (值 > 0 && 和 > std::numeric_limits<std::int64_t>::max() - 值) {
        和 = std::numeric_limits<std::int64_t>::max();
        return true;
    }
    if (值 < 0 && 和 < std::numeric_limits<std::int64_t>::min() - 值) {
        和 = std::numeric_limits<std::int64_t>::min();
        return true;
    }
    和 += 值;
    return false;
#endif
}

}  // namespace

聚合累加器::聚合累加器(const 聚合项 &项) : m_项(项) {}

bool 聚合累加器::添加(const 行取值 &行) {
    // FILTER (WHERE ...)：条件为真才计入本聚合（UNKNOWN/假 跳过，但行仍属于该组）。
    // 未写 FILTER 时 过滤条件 为空，空指针判断是每行一次的固定开销。
    if (m_项.过滤条件 != nullptr && !求值(*m_项.过滤条件, 行, nullptr)) return true;
    // 自定义字段无值 = SQL NULL：所有聚合忽略 NULL（COUNT(*) 目标为星号不受影响）。
    // 返回值表示“本行是否计入组统计”：非 DISTINCT 的 NULL 行仍是组成员；
    // DISTINCT 只按新值计数（旧源空文本跳过口径），NULL 不参与去重集合。
    if (!m_项.目标为星号 && m_项.目标列 != 列类型::未知 && 行.是空值(m_项.目标列)) {
        return !m_项.是否DISTINCT;
    }
    // COUNT(DISTINCT) 去重：重复值直接跳过，不参与计数与数值累计。
    // 旧源 SQL查询:3621-3641 文本视图为空也跳过（不计入去重集合）。
    if (m_项.是否DISTINCT) {
        if (是否文本列(m_项.目标列)) {
            const std::string_view 文本 = 行.取文本(m_项.目标列);
            if (文本.empty() && !是自定义列(m_项.目标列)) {
                return false;
            }
            if (!m_文本集.emplace(std::string{文本}).second) {
                return false;
            }
        } else if (是否浮点列(m_项.目标列)) {
            const double 原始值 = 行.取浮点(m_项.目标列);
            const double 值 = 原始值 == 0.0 ? 0.0 : 原始值;  // SQL 中 -0.0 与 0.0 同值
            std::string 键(sizeof(double), '\0');
            std::memcpy(键.data(), &值, sizeof(double));
            if (!m_文本集.emplace(std::move(键)).second) {
                return false;
            }
        } else {
            const std::int64_t 值 = 行.取整数(m_项.目标列);
            if (!m_整数集.emplace(值).second) {
                return false;
            }
        }
    }

    ++m_计数;
    if (m_项.函数 == 聚合函数::计数) {
        return true;  // count(*) / count(列) 都按出现次数计，不做数值累计
    }
    if (m_项.目标为星号) {
        return true;  // 非法组合（sum(*)），解析期已拒
    }
    /* 组内文件名长度：MAXLEN/MINLEN 只算长度；MAXLENFILE/MINLENFILE 同时保留
       取到极值的文件名。文本列才允许，解析期已校验。 */
    if ((m_项.函数 == 聚合函数::最大长度 || m_项.函数 == 聚合函数::最小长度 ||
         m_项.函数 == 聚合函数::最大长度文件 || m_项.函数 == 聚合函数::最小长度文件) &&
        是否文本列(m_项.目标列)) {
        const std::string_view 文本 = 行.取文本(m_项.目标列);
        const std::int64_t 长度 = static_cast<std::int64_t>(工具::UTF8字符数(文本));
        const bool 取大 = m_项.函数 == 聚合函数::最大长度 ||
                          m_项.函数 == 聚合函数::最大长度文件;
        if (!m_有值 || (取大 ? 长度 > m_最大 : 长度 < m_最小)) {
            m_最大 = 长度;
            m_最小 = 长度;
            if (m_项.函数 == 聚合函数::最大长度文件 || m_项.函数 == 聚合函数::最小长度文件) {
                m_文本值.assign(文本);
                m_有文本值 = true;
            }
        }
        m_有值 = true;
        return true;
    }
    // 文本列 MIN/MAX：HAVING 文本常量与聚合对聚合需要文本聚合值。
    if ((m_项.函数 == 聚合函数::最小 || m_项.函数 == 聚合函数::最大) &&
        是否文本列(m_项.目标列)) {
        const std::string_view 文本 = 行.取文本(m_项.目标列);
        if (!m_有文本值 ||
            (m_项.函数 == 聚合函数::最小 ? 文本 < m_文本值 : 文本 > m_文本值)) {
            m_文本值.assign(文本);
            m_有文本值 = true;
        }
        m_有值 = true;
        return true;
    }

    // 自定义浮点字段：SUM/AVG/MIN/MAX 全程按 double 累加，避免整数截断。
    if (是否浮点列(m_项.目标列)) {
        const double 值 = 行.取浮点(m_项.目标列);
        switch (m_项.函数) {
            case 聚合函数::求和:
            case 聚合函数::平均:
                m_浮点和 += 值;
                break;
            case 聚合函数::最小:
                if (!m_有值 || 值 < m_浮点最小) m_浮点最小 = 值;
                m_有值 = true;
                break;
            case 聚合函数::最大:
                if (!m_有值 || 值 > m_浮点最大) m_浮点最大 = 值;
                m_有值 = true;
                break;
            default:
                break;
        }
        return true;
    }
    // 旧源 rg_QiuZhi_QuShuZiLieZhi(8/9/10) = 库内原始 1601 秒（vpkg_SQL字段.cpp:536-546），
    // SUM/AVG/MIN/MAX 直接累加原始值，不做 1970 换算。
    const std::int64_t 值 = 行.取整数(m_项.目标列);
    switch (m_项.函数) {
        case 聚合函数::求和:
        case 聚合函数::平均:
            // B4：溢出检测累加，溢出置标记（取整数() 返回饱和值，查询层据此报错）。
            if (累加整数和(m_整数和, 值)) {
                m_整数和溢出 = true;
            }
            m_浮点和 += static_cast<double>(值);
            break;
        case 聚合函数::最小:
            if (!m_有值 || 值 < m_最小) m_最小 = 值;
            m_有值 = true;
            break;
        case 聚合函数::最大:
            if (!m_有值 || 值 > m_最大) m_最大 = 值;
            m_有值 = true;
            break;
        default:
            break;
    }
    return true;
}

std::int64_t 聚合累加器::取整数() const {
    switch (m_项.函数) {
        case 聚合函数::计数:
            return m_计数;
        case 聚合函数::求和:
            return m_整数和;
        case 聚合函数::最小:
            return m_有值 ? m_最小 : 0;
        case 聚合函数::最大:
            return m_有值 ? m_最大 : 0;
        case 聚合函数::最大长度:
            return m_有值 ? m_最大 : 0;
        case 聚合函数::最小长度:
            return m_有值 ? m_最小 : 0;
        case 聚合函数::最大长度文件:
            return m_有值 ? m_最大 : 0;
        case 聚合函数::最小长度文件:
            return m_有值 ? m_最小 : 0;
        case 聚合函数::平均:
            // 旧源 SQL查询后处理:556-563 / :604-611：AVG 输出 = 长整数求和 / 计数（整数除法）。
            // 参照版没有浮点 AVG，排序/HAVING 也都按这个截断值比较，这里照抄。
            return (m_计数 > 0) ? (m_整数和 / m_计数) : 0;
        default:
            return 0;
    }
}

double 聚合累加器::取浮点() const {
    const bool 浮点目标 = !m_项.目标为星号 && 是否浮点列(m_项.目标列);
    if (m_项.函数 == 聚合函数::平均) {
        return (m_计数 > 0) ? (m_浮点和 / static_cast<double>(m_计数)) : 0.0;
    }
    if (浮点目标) {
        if (m_项.函数 == 聚合函数::求和) return m_浮点和;
        if (m_项.函数 == 聚合函数::最小) return m_有值 ? m_浮点最小 : 0.0;
        if (m_项.函数 == 聚合函数::最大) return m_有值 ? m_浮点最大 : 0.0;
    }
    return static_cast<double>(取整数());
}

bool 聚合累加器::是文本聚合() const {
    return !m_项.目标为星号 && 是否文本列(m_项.目标列) &&
           (m_项.函数 == 聚合函数::最小 || m_项.函数 == 聚合函数::最大 ||
            m_项.函数 == 聚合函数::最大长度文件 || m_项.函数 == 聚合函数::最小长度文件);
}

std::string 聚合累加器::取文本值() const {
    if (是文本聚合()) return m_有文本值 ? m_文本值 : std::string{};
    return std::to_string(取整数());
}

}  // namespace 迅捷搜::SQL
