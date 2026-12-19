// SQL/SQL输出.h
// 旧源：SQL/SQL数据类型:11-36（22 项分组统计编号，只追加不改号）
//       :458 起 `SQL输出列表类`（列名数组 / 列式字段值数组 / 分组数组）
//       `SQL聚合分组项`（分组键整数/文本 + 计数/求和/最小/最大 + 多聚合值数组 + 组统计22项）
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

namespace 迅捷搜::SQL {

// 旧源 SQL分组统计项：组统计数组下标（xjs_result_GetSQLGroupStat 的 statId、Lua sql.groupstat 项号）。
// 这批量与 SQL 里写没写 SUM/COUNT 无关——每个成员并入分组时都顺手累加，无 GROUP BY 的全局聚合也取得到。
namespace 分组统计项 {
inline constexpr std::int32_t 条目总数 = 0;        // itemCount 组内成员数(文件+目录)
inline constexpr std::int32_t 文件总数 = 1;        // fileCount
inline constexpr std::int32_t 目录总数 = 2;        // dirCount
inline constexpr std::int32_t 总字节 = 3;          // totalSize 只累加文件，目录一律不计入
inline constexpr std::int32_t 最大字节 = 4;        // maxSize 单个文件最大字节
inline constexpr std::int32_t 最小文件字节 = 5;    // minSize 单个文件最小字节(目录不参与)
inline constexpr std::int32_t 空文件数 = 6;        // emptyFileCount Size=0 的文件数
inline constexpr std::int32_t 最大文件ID = 7;      // maxSizeFileId -1=组内无文件
inline constexpr std::int32_t 最早修改 = 8;        // minModTime 13位Unix毫秒
inline constexpr std::int32_t 最晚修改 = 9;        // maxModTime
inline constexpr std::int32_t 最新修改文件ID = 10; // maxModTimeFileId -1=组内没有时间
inline constexpr std::int32_t 最早创建 = 11;
inline constexpr std::int32_t 最晚创建 = 12;
inline constexpr std::int32_t 最早访问 = 13;
inline constexpr std::int32_t 最晚访问 = 14;
inline constexpr std::int32_t 最高评分 = 15;       // maxScore 可为负
inline constexpr std::int32_t 最低评分 = 16;
inline constexpr std::int32_t 评分总和 = 17;
inline constexpr std::int32_t 已评分数 = 18;       // ratedCount 评分!=0 的成员数
inline constexpr std::int32_t 隐藏或系统数 = 19;   // hiddenOrSystemCount 属性含 H 或 S
inline constexpr std::int32_t 重解析点数 = 20;     // reparseCount 属性含 U
inline constexpr std::int32_t 压缩或加密数 = 21;   // compressedOrEncryptedCount 属性含 C 或 E
inline constexpr std::int32_t 统计项数 = 22;       // 槽位个数；新增只在尾部追加，不改号
}  // namespace 分组统计项

// 组统计 19/20/21 判定的库内 16 位压缩属性位（存储\文件属性压缩.cpp 的压缩属性表）。
// 并入路径与并行分块统计共用同一份定义，避免两处位值漂移。
namespace 组统计属性位 {
inline constexpr std::int32_t 隐藏 = 0x0004;  // H
inline constexpr std::int32_t 系统 = 0x0002;  // S
inline constexpr std::int32_t 重解析 = 0x2000;  // U
inline constexpr std::int32_t 压缩 = 0x0200;  // C
inline constexpr std::int32_t 加密 = 0x0400;  // E
}  // namespace 组统计属性位

// 组统计固定 22 槽：值数组按需分配。路径树等宿主紧凑分组只读计数/大小/成员，
// 57 万组若每组内联 22×int64 = 184B，光统计槽就约 107MB；惰性 vector 让空统计只占
// 32B（vector 头 + 项数），真正调用 xjs_result_GetSQLGroupStat 或 Lua groupstat 时才分配。
class 组统计容器 {
public:
    static constexpr std::size_t 槽数 = 分组统计项::统计项数;
    std::size_t size() const { return m_项数; }
    bool empty() const { return m_项数 == 0; }
    void assign(std::size_t 数量, std::int64_t 值) {
        m_值.assign(槽数, 值);
        m_项数 = 数量 > 槽数 ? 槽数 : 数量;
    }
    void resize(std::size_t 数量, std::int64_t 值 = 0) {
        const std::size_t 新数 = 数量 > 槽数 ? 槽数 : 数量;
        if (新数 > 0 && m_值.size() < 槽数) m_值.resize(槽数, 0);
        for (std::size_t i = m_项数; i < 新数; ++i) m_值[i] = 值;
        m_项数 = 新数;
    }
    std::int64_t &operator[](std::size_t 项) {
        if (项 >= 槽数) 项 = 槽数 - 1;   // 越界写入口不扩大数组；编号由调用方保证
        if (m_值.size() < 槽数) m_值.resize(槽数, 0);
        if (m_项数 <= 项) m_项数 = 项 + 1;
        return m_值[项];
    }
    const std::int64_t &operator[](std::size_t 项) const {
        static const std::int64_t 零 = 0;
        return 项 < m_值.size() ? m_值[项] : 零;
    }

private:
    std::vector<std::int64_t> m_值;
    std::size_t m_项数 = 0;
};
static_assert(sizeof(组统计容器) == 32, "空组统计只留 vector 头 + 项数，避免 184B 内联槽");

// 组内 DISTINCT 去重集合：绝大多数 GROUP BY 不带 DISTINCT，57 万组若每组内联两个
// unordered_set（MSVC 各 64B）会白挂约 75MB。改成惰性指针，只在真插入时分配。
template <typename T>
class 惰性去重集 {
public:
    using 容器 = std::unordered_set<T>;

    惰性去重集() = default;
    惰性去重集(const 惰性去重集 &其他) {
        if (其他.m_集) m_集 = std::make_unique<容器>(*其他.m_集);
    }
    惰性去重集 &operator=(const 惰性去重集 &其他) {
        if (this == &其他) return *this;
        if (其他.m_集) m_集 = std::make_unique<容器>(*其他.m_集);
        else m_集.reset();
        return *this;
    }
    惰性去重集(惰性去重集 &&) noexcept = default;
    惰性去重集 &operator=(惰性去重集 &&) noexcept = default;

    void insert(const T &值) {
        if (!m_集) m_集 = std::make_unique<容器>();
        m_集->insert(值);
    }
    std::size_t size() const { return m_集 ? m_集->size() : 0; }
    bool empty() const { return !m_集 || m_集->empty(); }
    void clear() {
        if (m_集) m_集->clear();
    }
    惰性去重集 &operator=(std::initializer_list<T> 值) {
        m_集 = std::make_unique<容器>(值);
        return *this;
    }

private:
    std::unique_ptr<容器> m_集;
};

// 文本聚合结果（MIN/MAX(文本列)）：和整数聚合值数组按下标对齐，避免每个分组都给
// 所有聚合项建一条空字符串；只有真正出现文本聚合的组才分配这个数组。
struct SQL聚合文本值 {
    std::string 值;
    bool 有效 = false;
};

// 旧源 `SQL聚合分组项`：通用 GROUP BY 分组状态（整数键/文本键/多聚合）
struct SQL聚合分组项 {
    std::int64_t 分组键整数 = -1;  // 整数分组键；文本键时=该组首个文件ID，用于UI显示
    // 路径父键直出专用：组的父组键（父目录行号的父行号）。建树时直接拿它当父节点，
    // 不必再让宿主对 58 万组跑一遍 xjs_db_GetParentDirectoryIds。
    std::int32_t 父组键整数 = -1;
    // 路径父键直出专用：组键文本直接指向名字池记录里的 NUL 结尾 UTF-8 文本，
    // 地址终身稳定；非空时优先于下面两条字符串字段，省掉 58 万组各建一条 std::string。
    const char* 键文本指针 = nullptr;
    std::string 分组键文本;        // 文本分组键；整数键时为空；多列时 \x01 拼接用于哈希比较
    std::vector<std::string> 分组键文本数组;  // 多列分组时各列独立文本值；单列为空
    std::int64_t 计数 = 0;
    std::int64_t 求和值 = 0;                                   // SUM/AVG 用
    std::int64_t 最小值 = 0x7FFFFFFFFFFFFFFFll;                // MIN 用
    std::int64_t 最大值 = (-0x7FFFFFFFFFFFFFFFll - 1);         // MAX 用
    std::vector<std::int64_t> 聚合值数组;                      // 多聚合时的结果数组（按聚合函数序）
    // 文本 MIN/MAX 的字符串结果，下标与 聚合值数组/计划聚合序一致；数值聚合项对应位置
    // 不建元素。只有出现文本聚合的组才分配，普通分组仍是空 vector。
    std::vector<SQL聚合文本值> 聚合文本值数组;
    std::vector<std::int32_t> 成员ID数组;
    // 绝大多数 GROUP BY 组的成员只有 1~3 个（例如按 FName 去重统计）。前 4 个
    // 直接放内联数组，超过 4 个才分配 vector；4.7M 行按 FName 分组可省掉上百万次
    // 小 vector 堆分配，同时保持“成员ID数组 非空即完整成员列表”的旧约定。
    std::int32_t 成员ID小[4] = {-1, -1, -1, -1};
    std::size_t 成员数 = 0;
    组统计容器 组统计;                          // 22 槽（分组统计项 编号）

    // 组键展示文本：优先名字池直指针，其次多列首列，最后单列字符串。
    std::string_view 键文本视图() const noexcept {
        if (键文本指针 != nullptr) return std::string_view(键文本指针);
        if (!分组键文本数组.empty() && !分组键文本数组.front().empty())
            return 分组键文本数组.front();
        return 分组键文本;
    }
    const char* 键文本C() const noexcept {
        if (键文本指针 != nullptr) return 键文本指针;
        if (!分组键文本数组.empty() && !分组键文本数组.front().empty())
            return 分组键文本数组.front().c_str();
        return 分组键文本.c_str();
    }

    std::size_t 组成员数() const {
        return 成员ID数组.empty() ? 成员数 : 成员ID数组.size();
    }
    std::int32_t 组成员ID(std::size_t 下标) const {
        return 成员ID数组.empty() ? 成员ID小[下标] : 成员ID数组[下标];
    }
    void 组添加成员(std::int32_t ID) {
        if (成员ID数组.empty()) {
            if (成员数 < 4) {
                成员ID小[成员数] = ID;
                ++成员数;
                return;
            }
            // 第 5 个成员到达：把内联的 4 个搬进 vector，之后都走 vector。
            // 路径树的组平均约 8~9 个成员；预留 12 个，避开 9~12 个成员组的一次扩容。
            成员ID数组.reserve(12);
            for (std::int32_t 值 : 成员ID小) 成员ID数组.push_back(值);
        }
        成员ID数组.push_back(ID);
        成员数 = 成员ID数组.size();
    }
    // 旧源 SQL数据类型:48-49：COUNT(DISTINCT 文本/数值列) 的组内去重集合；
    // 多聚合时多个 DISTINCT 聚合共用这两个集合（SQL查询:3714-3735 同款）。
    惰性去重集<std::string> 去重文本集合;
    惰性去重集<std::int64_t> 去重整数集合;

    // 旧源 `组统计并入`：每成员并入时顺手累加（无 GROUP BY 的全局聚合同款）
    void 组统计并入(bool 是目录, std::int64_t 大小, bool 有大小, std::int64_t 修改秒1970,
                    bool 有修改, std::int64_t 创建秒1970, bool 有创建, std::int64_t 访问秒1970,
                    bool 有访问, std::int32_t 评分, bool 有评分, std::int32_t 属性,
                    bool 有属性, std::int32_t ID);
};

// 自定义字段无值：SQL NULL（与 0 / 空串区分）
struct SQL空值 {};

// 输出字段值：整数 / 长整数 / 文本 / 浮点 / NULL（自定义字段扩展）
using SQL字段值 = std::variant<std::int32_t, std::int64_t, std::string, double, SQL空值>;

// 旧源 `SQL输出列表类`：列名 + 列式字段值 + 分组数组（与 m_数组 行对齐：插入/删除同步列式）
struct SQL输出列表 {
    std::vector<std::string> 字段数组;                  // 列名
    std::vector<std::int32_t> 字段类型;                 // 列类型（xjs_sql_field_type 同值；0=按值推断）
    std::vector<std::vector<SQL字段值>> 字段值数组;     // 按列存放，每列一条
    std::vector<SQL聚合分组项> 分组数组;                // 聚合查询的分组结果
    // 无 GROUP BY 的纯聚合（COUNT/SUM/MIN/MAX）：引擎内部仍保留一个汇总组用于累加，
    // 但对外语义是“1 行、0 组”。序列化与宿主据此走 `行`，不能把汇总组当分组输出。
    bool 纯聚合 = false;
    // ORDER BY + LIMIT 时分组只保留前 K 组；组统计可延迟到裁剪后再按最终组计算，
    // 避免为百万个最终被裁掉的分组逐行累加 22 项统计。
    bool 延迟组统计 = false;
    // 紧凑分组在扫描阶段已按 HAVING 过滤（无逐组累加器可复用），后处理不再二次过滤。
    bool 已应用HAVING = false;

    // 释放内存=假：只清元素，保留外层 vector 容量供同一轮内复用；
    // 释放内存=真：连外层容量一并归还。GROUP BY 可能产生百万级分组，
    // 分组数组的外层容量是上一轮查询峰值的主要常驻项，不能只 clear。
    void 清空(bool 释放内存 = false) {
        if (释放内存) {
            std::vector<std::string>().swap(字段数组);
            std::vector<std::int32_t>().swap(字段类型);
            std::vector<std::vector<SQL字段值>>().swap(字段值数组);
            std::vector<SQL聚合分组项>().swap(分组数组);
        } else {
            字段数组.clear();
            字段类型.clear();
            字段值数组.clear();
            分组数组.clear();
        }
        延迟组统计 = false;
        已应用HAVING = false;
        纯聚合 = false;
    }
    // 宿主分组视图（尤其 57 万组路径树）只读 SqlGroup*，不再需要按成员展开的
    // 列式字段值。保留列名与分组/成员，只把投影行释放掉；下一次查询会重新填。
    void 释放字段值() {
        std::vector<std::vector<SQL字段值>>().swap(字段值数组);
    }

    // 路径树建完后组键文本不再需要（树节点已持有段名）。57 万组每组一条
    // 完整路径的 std::string，释放后能还回数十 MB。
    void 释放分组键文本() {
        for (auto &组 : 分组数组) {
            组.键文本指针 = nullptr;
            std::string().swap(组.分组键文本);
            std::vector<std::string>().swap(组.分组键文本数组);
        }
    }

    // 路径树流式建树：名称/成员已经搬进树后，按批归还组键文本与成员数组；
    // 只保留计数/求和/极值，图表与预览组数仍可读。start/end 由调用方按组号夹好。
    void 释放分组明细(std::size_t start, std::size_t end) {
        if (start >= 分组数组.size()) return;
        end = std::min(end, 分组数组.size());
        for (std::size_t i = start; i < end; ++i) {
            auto &组 = 分组数组[i];
            组.键文本指针 = nullptr;
            std::string().swap(组.分组键文本);
            std::vector<std::string>().swap(组.分组键文本数组);
            std::vector<std::int32_t>().swap(组.成员ID数组);
            std::vector<std::int64_t>().swap(组.聚合值数组);
            组.成员数 = 0;
            for (auto &ID : 组.成员ID小) ID = -1;
        }
    }

    // 路径树已把成员 ID 搬进树：整块归还分组数组。每组固定 22 项统计容器，
    // 58 万组时这一块约 204MB；释放后宿主只按树节点展开，不再回读组统计。
    void 释放分组() {
        std::vector<std::vector<SQL字段值>>().swap(字段值数组);
        std::vector<SQL聚合分组项>().swap(分组数组);
    }
    bool 是否为空对象() const { return 字段数组.empty() && 分组数组.empty(); }
    // 结果收口前把外层容量压到实际组数：std::vector 的增长是翻倍的，57 万组会留下
    // 100 万容量的分组数组（约多挂 200MB），而这份结果要陪用户很久（直到下一次查询）。
    void 压实容量() {
        for (auto &列 : 字段值数组) 列.shrink_to_fit();
        分组数组.shrink_to_fit();
    }

    // 内存明细（D-238 估）：列式字段值/分组/列名 的容量字节；SQL字段值 内嵌串不逐条展开。
    std::size_t 内存占用字节() const noexcept {
        std::size_t b = 字段值数组.capacity() * sizeof(std::vector<SQL字段值>);
        for (const auto &列 : 字段值数组) b += 列.capacity() * sizeof(SQL字段值);
        b += 分组数组.capacity() * sizeof(SQL聚合分组项);
        for (const auto &名 : 字段数组) b += sizeof(std::string) + 名.capacity();
        return b;
    }

    // 旧源 :643 添加字段（返回列索引）
    std::size_t 添加字段(const std::string &名称) {
        字段数组.push_back(名称);
        字段类型.push_back(0);
        字段值数组.emplace_back();
        return 字段数组.size() - 1;
    }
    // 旧源 :588 插入成员（索引处，每列插入占位值，与 m_数组 行对齐）
    void 插入成员(std::size_t 行) {
        for (auto &列 : 字段值数组) {
            列.insert(列.begin() + static_cast<std::ptrdiff_t>(std::min(行, 列.size())),
                      SQL字段值{std::int32_t{0}});
        }
    }
    // 旧源 :614 删除成员
    void 删除成员(std::size_t 行) {
        for (auto &列 : 字段值数组) {
            if (行 < 列.size()) 列.erase(列.begin() + static_cast<std::ptrdiff_t>(行));
        }
    }
    // 旧源 :535 仅保留索引成员（批量删的镜像操作）
    void 仅保留索引成员(const std::vector<std::size_t> &索引) {
        for (auto &列 : 字段值数组) {
            std::vector<SQL字段值> 新列;
            新列.reserve(索引.size());
            for (std::size_t i : 索引) {
                if (i < 列.size()) 新列.push_back(std::move(列[i]));
            }
            列.swap(新列);
        }
    }
    // 旧源 rg_PiLiangShanChuSuoYinChengYuan（批量删除索引成员）：待删行号**升序**，
    // 每列单遍原地压实（写指针跳过待删下标），无临时向量、无整列重建。
    void 批量删除索引成员(const std::vector<std::size_t> &待删行号) {
        if (待删行号.empty() || 字段值数组.empty()) {
            return;
        }
        for (auto &列 : 字段值数组) {
            std::size_t 写 = 0;
            std::size_t 待删游标 = 0;
            for (std::size_t 读 = 0; 读 < 列.size(); ++读) {
                if (待删游标 < 待删行号.size() && 待删行号[待删游标] == 读) {
                    ++待删游标;  // 跳过待删行
                    continue;
                }
                if (写 != 读) {
                    列[写] = std::move(列[读]);
                }
                ++写;
            }
            列.resize(写);
        }
    }
};

}  // namespace 迅捷搜::SQL
