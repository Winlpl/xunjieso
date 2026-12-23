// 查询/单文件评估.cpp
#include "单文件评估.h"

#include "搜索函数.h"
#include "查询参数.h"

#include "../Lua/Lua搜索.h"
#include "../SQL/数据库行取值.h"
#include "../SQL/谓词.h"
#include "../结果/搜索结果集.h"
#include "../结果/排序类型.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../存储/别名表.h"
#include "../存储/文件内容读取.h"
#include "../匹配/正则引擎.h"
#include "../索引/父目录子链.h"
#include "../索引/文件路径索引.h"
#include "../平台/平台.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <string>
#include <string_view>

namespace 迅捷搜::查询 {

namespace {

// 单文件评估只需要“父链能否上溯到指定范围”，不查磁盘。
struct 内存父ID来源 final : 父ID来源 {
    const 存储::数据库内存 &库;
    explicit 内存父ID来源(const 存储::数据库内存 &库_) : 库(库_) {}
    bool ID是否有效(std::int32_t ID) const override { return ID >= 0 && 库.取有效行地址(ID) != nullptr; }
    bool ID在槽数内(std::int32_t ID) const override {
        return ID >= 0 && static_cast<std::size_t>(ID) < 库.槽数();
    }
    std::int32_t 取父目录ID(std::int32_t ID) const override { return 库.取父索引(ID); }
};

搜索类型 到搜索类型(关键词搜索类型 类型) noexcept {
    switch (类型) {
        case 关键词搜索类型::通配符: return 搜索类型::通配符;
        case 关键词搜索类型::正则: return 搜索类型::正则;
        case 关键词搜索类型::SQL语句: return 搜索类型::SQL语句;
        case 关键词搜索类型::Lua过滤: return 搜索类型::Lua过滤;
        case 关键词搜索类型::多重搜索: return 搜索类型::多重搜索;
        default: return 搜索类型::未知模式;
    }
}

void 装配Lua环境(Lua脚本::Lua搜索环境 &目标, const 搜索环境 &环境, std::int64_t 时间预算毫秒,
                 std::int32_t 搜索指纹) {
    目标.宿主.库 = 环境.库;
    目标.宿主.名字池 = 环境.名字池;
    目标.宿主.别名表 = 环境.别名表;
    目标.宿主.默认查询序 = 环境.默认查询序;
    目标.宿主.根表 = 环境.根表;
    目标.宿主.子链 = 环境.子链;
    目标.宿主.读取限制 = 环境.读取限制;
    目标.宿主.筛选器 = 环境.筛选器;
    目标.宿主.设置 = 环境.设置;
    目标.宿主.任务 = 环境.任务;
    目标.宿主.结果 = 环境.结果;
    目标.宿主.文件评分字段开启 = 环境.文件评分字段开启;
    目标.池 = 环境.池;
    目标.组 = 环境.组;
    目标.线程数 = 1;
    目标.时间预算毫秒 = 时间预算毫秒;
    目标.搜索指纹 = 搜索指纹;
    目标.宿主.搜索指纹 = 搜索指纹;
}

}  // namespace

单文件评估器::单文件评估器(const 搜索环境 &环境, std::string_view 搜索内容,
                          搜索类型 类型, 类型筛选 选中类型, 搜索设置 设置,
                          搜索筛选条件 筛选条件, std::int64_t Lua时间预算毫秒,
                          std::int32_t 搜索指纹)
    : m_环境(环境),
      m_类型(类型),
      m_设置(std::move(设置)),
      m_选中类型(std::move(选中类型)),
      m_事件筛选条件(std::move(筛选条件)),
      m_内容(搜索内容),
      m_Lua时间预算毫秒(Lua时间预算毫秒),
      m_搜索指纹(搜索指纹),
      m_结果(环境.结果) {
    m_环境.设置 = &m_设置;
    m_环境.筛选条件 = &m_事件筛选条件;
    m_当前别名功能开启 = m_环境.别名功能开启指针 != nullptr
                             ? *m_环境.别名功能开启指针
                             : m_环境.别名功能开启;
    m_环境.线程数 = 1;
    m_可用 = m_环境.库 != nullptr && m_环境.名字池 != nullptr && m_结果 != nullptr &&
             m_类型 != 搜索类型::Lua执行 && m_类型 != 搜索类型::未知模式;
    if (!m_可用) {
        return;
    }
    if (m_类型 == 搜索类型::多重搜索) {
        (void)初始化多重阶段();
    } else {
        m_普通已尝试 = true;
        m_普通可用 = 初始化普通参数();
    }
}

void 单文件评估器::刷新事件视图() const {
    // 旧源 搜索结果:2852-2856 / :2932-2936：
    // 范围条件与别名开关/位图上限每个事件都刷新；词/类型/编译产物才随指纹缓存。
    if (m_结果 == nullptr) {
        return;
    }
    const auto 筛选 = m_结果->m_用户输入.取搜索筛选副本();
    if (m_环境.库 != nullptr && m_环境.名字池 != nullptr &&
        m_环境.根表 != nullptr && m_环境.子链 != nullptr) {
        搜索筛选条件 新条件;
        新条件.内容包含 = 筛选.内容包含;
        新条件.置声明范围条数(筛选.搜索范围.size());
        for (const auto &条目 : 筛选.搜索范围) {
            const std::int32_t 范围ID = 索引::取文件路径ID(
                *m_环境.库, *m_环境.名字池, *m_环境.根表, *m_环境.子链, 条目.路径);
            if (范围ID >= 0) {
                新条件.添加搜索父ID(范围ID, 条目.递归子目录);
            }
        }
        m_事件筛选条件 = std::move(新条件);
    }
    m_当前别名功能开启 = m_环境.别名功能开启指针 != nullptr
                             ? *m_环境.别名功能开启指针
                             : m_环境.别名功能开启;
}

void 单文件评估器::应用事件快照(并行搜索参数 &参数) const {
    参数.m_别名功能开启 = m_当前别名功能开启;
    参数.m_别名位图上限 = m_环境.别名表 != nullptr
                             ? static_cast<std::int32_t>(m_环境.别名表->位图上限())
                             : 0;
    参数.m_设置快照.同音容错兜底趟 = m_设置.同音容错兜底趟;
    参数.刷新同音容错口径();
    参数.m_搜索筛选条件 = m_事件筛选条件;
    参数.m_是否有范围条件 = m_事件筛选条件.是否有范围条件();
}

bool 单文件评估器::初始化普通参数() const {
    if (m_普通参数) {
        return m_普通可用;
    }
    m_普通参数 = std::make_unique<并行搜索参数>();
    初始化输入 输入;
    输入.搜索内容 = m_内容;
    输入.搜索指纹 = 0;
    输入.线程数 = 1;
    输入.输入类型 = m_类型;
    输入.指定类型 = m_类型;
    输入.设置 = &m_设置;
    输入.筛选条件 = &m_事件筛选条件;
    输入.别名功能开启 = m_当前别名功能开启;
    输入.别名位图上限 = m_环境.别名表 != nullptr
                             ? static_cast<std::int32_t>(m_环境.别名表->位图上限())
                             : 0;
    输入.自定义字段 = m_环境.自定义字段;
    输入.匹配目标 = 匹配目标类型::自动;
    输入.按竞技场槽数放大 = false;
    输入.任务 = nullptr;
    std::string 错误;
    if (!m_普通参数->初始化(输入, 错误)) {
        m_普通参数.reset();
        m_普通可用 = false;
        return false;
    }
    m_普通可用 = true;
    return true;
}

bool 单文件评估器::初始化多重阶段() {
    m_多重已尝试 = true;
    std::vector<多重搜索阶段> 阶段列表;
    多重搜索错误 错误;
    if (解析多重搜索(m_内容, 阶段列表, 错误) <= 0) {
        m_多重可用 = false;
        return false;
    }
    m_多重阶段.clear();
    m_多重阶段.reserve(阶段列表.size());
    for (const auto &源阶段 : 阶段列表) {
        多重阶段 阶段;
        阶段.类型 = 源阶段.搜索类型;
        阶段.目标 = 源阶段.匹配目标;
        阶段.搜索词 = 源阶段.搜索词;
        if (阶段.类型 == 关键词搜索类型::未知模式 ||
            阶段.类型 == 关键词搜索类型::多重搜索) {
            m_多重可用 = false;
            return false;
        }
        if (阶段.类型 != 关键词搜索类型::Lua过滤) {
            阶段.参数 = std::make_unique<并行搜索参数>();
            初始化输入 输入;
            输入.搜索内容 = 阶段.搜索词;
            输入.搜索指纹 = 0;
            输入.线程数 = 1;
            输入.输入类型 = 到搜索类型(阶段.类型);
            输入.指定类型 = 输入.输入类型;
            输入.设置 = &m_设置;
            输入.筛选条件 = &m_事件筛选条件;
            输入.别名功能开启 = m_当前别名功能开启;
            输入.别名位图上限 = m_环境.别名表 != nullptr
                                     ? static_cast<std::int32_t>(m_环境.别名表->位图上限())
                                     : 0;
            输入.自定义字段 = m_环境.自定义字段;
            输入.匹配目标 = 阶段.目标;
            输入.按竞技场槽数放大 = false;
            输入.任务 = nullptr;
            std::string 错误信息;
            if (!阶段.参数->初始化(输入, 错误信息)) {
                m_多重可用 = false;
                return false;
            }
        }
        m_多重阶段.push_back(std::move(阶段));
    }
    m_多重可用 = !m_多重阶段.empty();
    return m_多重可用;
}

bool 单文件评估器::文件在搜索范围(std::int32_t ID) const {
    if (!m_事件筛选条件.是否有范围条件()) {
        return true;
    }
    内存父ID来源 来源(*m_环境.库);
    return m_事件筛选条件.搜索过程_是否允许搜索(来源, ID);
}

bool 单文件评估器::类型允许(std::int32_t ID) const {
    if (m_选中类型.是否选中全部()) {
        return true;
    }
    return m_选中类型.取值(static_cast<std::uint8_t>(m_环境.库->取文件类型(ID)));
}

单文件评估器::结论 单文件评估器::普通命中(std::int32_t ID) const {
    if (m_内容.empty()) {
        // 旧源 搜索结果:2811-2814：空词且未开启“显示所有文件”时，
        // 普通新建/重命名一律不评估、不入结果；开启时才走“全文件 + 类型筛选”。
        if (!m_设置.搜索词为空时显示所有文件) {
            return 结论::未命中;
        }
        return 类型允许(ID) ? 结论::命中 : 结论::未命中;
    }
    if (!m_普通已尝试) {
        m_普通已尝试 = true;
        m_普通可用 = 初始化普通参数();
    }
    if (!m_普通可用 || !m_普通参数) {
        return 结论::不可判定;
    }
    应用事件快照(*m_普通参数);
    文件名搜索参数 行参;
    行参.装配 = m_普通参数.get();
    行参.目标 = m_普通参数->m_匹配目标;
    行参.别名功能开启 = m_当前别名功能开启;
    行参.选中类型 = &m_选中类型;
    if (文件名行回调(*m_环境.库, *m_环境.名字池, 行参, ID,
                     m_环境.别名表, 0, 0, nullptr) != 1) {
        return 结论::未命中;
    }
    return 内容谓词命中(ID) ? 结论::命中 : 结论::未命中;
}

bool 单文件评估器::内容谓词命中(std::int32_t ID) const {
    // 旧源普通单文件分派走完整的 搜索函数，名称命中后还会叠加
    // 筛选条件里的“内容包含”正文谓词；Q-022 不能只按文件名判定。
    if (!m_普通参数 || !m_普通参数->m_内容谓词启用) {
        return true;
    }
    if (m_环境.读取限制 == nullptr || m_环境.库 == nullptr || m_环境.名字池 == nullptr) {
        return false;
    }
    thread_local std::string 内容;
    if (!存储::取文件内容(*m_环境.库, *m_环境.名字池, *m_环境.读取限制,
                          ID, 内容, [] { return false; })) {
        return false;  // 目录/超限/读失败：正文谓词视为不命中
    }
    匹配::正则搜索结果 槽;
    槽.创建(m_普通参数->m_内容谓词正则.原生());
    return m_普通参数->m_内容谓词正则.匹配(
               内容, 0, 匹配::正则匹配选项_禁用UTF检查, &槽) >= 0;
}

单文件评估器::结论 单文件评估器::SQL命中(std::int32_t ID) const {
    if (!m_普通已尝试) {
        m_普通已尝试 = true;
        m_普通可用 = 初始化普通参数();
    }
    if (!m_普通可用 || !m_普通参数 || m_普通参数->m_SQL编译失败) {
        return 结论::不可判定;
    }
    const SQL::SQL查询计划 &计划 = m_普通参数->m_SQL计划;
    // 旧源 同步SQL文件变化：聚合/DISTINCT/无WHERE/LIMIT/OFFSET 的单文件评估语义
    // 无法等价维护（无 WHERE 不是“空条件”，而是对全库恒真）；保持现状。
    if (m_普通参数->m_SQL聚合.是否聚合查询 || 计划.是否DISTINCT || !计划.是否存在WHERE ||
        计划.限制数量 >= 0 || 计划.偏移数量 > 0) {
        return 结论::不可判定;
    }
    if (!计划.条件) {
        return 结论::不可判定;
    }
    SQL::数据库行取值 行(*m_环境.库, *m_环境.名字池, m_环境.读取限制,
                        m_环境.别名表, m_环境.子链, m_环境.筛选器, m_环境.自定义字段);
    行.置ID(ID);
    return SQL::求值(*计划.条件, 行) ? 结论::命中 : 结论::未命中;
}

单文件评估器::结论 单文件评估器::Lua命中(std::int32_t ID) const {
    Lua脚本::Lua搜索环境 Lua环境;
    装配Lua环境(Lua环境, m_环境, m_Lua时间预算毫秒, 0);
    bool 匹配 = false;
    if (!Lua脚本::Lua单文件过滤(Lua环境, m_内容, ID, 匹配, nullptr)) {
        return 结论::未命中;  // 旧源 编译/运行错误/超时 = 该文件不匹配
    }
    return 匹配 ? 结论::命中 : 结论::未命中;
}

单文件评估器::结论 单文件评估器::阶段命中(多重阶段 &阶段, std::int32_t ID) const {
    if (阶段.类型 == 关键词搜索类型::Lua过滤) {
        Lua脚本::Lua搜索环境 Lua环境;
        装配Lua环境(Lua环境, m_环境, m_Lua时间预算毫秒, 0);
        bool 匹配 = false;
        if (!Lua脚本::Lua单文件过滤(Lua环境, 阶段.搜索词, ID, 匹配, nullptr)) {
            return 结论::未命中;
        }
        return 匹配 ? 结论::命中 : 结论::未命中;
    }
    if (!阶段.参数) {
        return 结论::不可判定;
    }
    应用事件快照(*阶段.参数);
    const 搜索类型 类型 = 阶段.参数->m_搜索类型;
    if (类型 == 搜索类型::SQL语句) {
        const SQL::SQL查询计划 &计划 = 阶段.参数->m_SQL计划;
        if (阶段.参数->m_SQL聚合.是否聚合查询 || 计划.是否DISTINCT || !计划.是否存在WHERE ||
            计划.限制数量 >= 0 || 计划.偏移数量 > 0 || !计划.条件) {
            return 结论::不可判定;
        }
        SQL::数据库行取值 行(*m_环境.库, *m_环境.名字池, m_环境.读取限制,
                            m_环境.别名表, m_环境.子链, m_环境.筛选器, m_环境.自定义字段);
        行.置ID(ID);
        return SQL::求值(*计划.条件, 行) ? 结论::命中 : 结论::未命中;
    }
    文件名搜索参数 行参;
    行参.装配 = 阶段.参数.get();
    行参.目标 = 阶段.参数->m_匹配目标;
    行参.别名功能开启 = m_当前别名功能开启;
    行参.选中类型 = &m_选中类型;
    return 文件名行回调(*m_环境.库, *m_环境.名字池, 行参, ID,
                         m_环境.别名表, 0, 0, nullptr) == 1
               ? 结论::命中
               : 结论::未命中;
}

单文件评估器::结论 单文件评估器::多重命中(std::int32_t ID) const {
    if (!m_多重已尝试) {
        m_普通已尝试 = true;
        m_普通可用 = false;
    }
    if (!m_多重可用 || m_多重阶段.empty()) {
        return 结论::不可判定;
    }
    if (!类型允许(ID)) {
        return 结论::未命中;
    }
    for (auto &阶段 : m_多重阶段) {
        const 结论 结果 = 阶段命中(阶段, ID);
        if (结果 == 结论::不可判定) {
            return 结论::不可判定;
        }
        if (结果 == 结论::未命中) {
            return 结论::未命中;
        }
    }
    return 结论::命中;
}

单文件评估器::结论 单文件评估器::评估(std::int32_t ID) const {
    if (!m_可用 || ID < 0 || !m_环境.库->取有效行地址(ID)) {
        return 结论::不可判定;
    }
    刷新事件视图();
    if (!文件在搜索范围(ID)) {
        return 结论::未命中;
    }
    if (m_类型 == 搜索类型::多重搜索) {
        return 多重命中(ID);
    }
    if (m_类型 == 搜索类型::SQL语句) {
        const 结论 结果 = SQL命中(ID);
        if (结果 == 结论::不可判定) {
            return 结论::不可判定;
        }
        return 结果;
    }
    if (m_类型 == 搜索类型::Lua过滤) {
        if (!类型允许(ID)) {
            return 结论::未命中;
        }
        return Lua命中(ID);
    }
    return 普通命中(ID);
}

bool 单文件评估器::可单文件评估() const {
    if (!m_可用 || m_类型 == 搜索类型::Lua执行) {
        return false;
    }
    if (m_类型 == 搜索类型::SQL语句) {
        if (!m_普通已尝试) {
            m_普通已尝试 = true;
            m_普通可用 = 初始化普通参数();
        }
        if (!m_普通可用 || !m_普通参数 || m_普通参数->m_SQL编译失败) {
            return false;
        }
        const SQL::SQL查询计划 &计划 = m_普通参数->m_SQL计划;
        return !m_普通参数->m_SQL聚合.是否聚合查询 && !计划.是否DISTINCT &&
               计划.是否存在WHERE && 计划.限制数量 < 0 && 计划.偏移数量 <= 0 && 计划.条件 != nullptr;
    }
    if (m_类型 == 搜索类型::多重搜索) {
        if (!m_多重可用 || m_多重阶段.empty()) {
            return false;
        }
        for (const auto &阶段 : m_多重阶段) {
            if (阶段.类型 == 关键词搜索类型::Lua过滤) {
                continue;
            }
            if (!阶段.参数 || 阶段.参数->m_SQL编译失败) {
                return false;
            }
            if (阶段.参数->m_搜索类型 == 搜索类型::SQL语句) {
                const SQL::SQL查询计划 &计划 = 阶段.参数->m_SQL计划;
                if (阶段.参数->m_SQL聚合.是否聚合查询 || 计划.是否DISTINCT ||
                    !计划.是否存在WHERE || 计划.限制数量 >= 0 || 计划.偏移数量 > 0 ||
                    计划.条件 == nullptr) {
                    return false;
                }
            }
        }
        return true;
    }
    return true;
}

bool 单文件评估器::前于(std::int32_t 甲, std::int32_t 乙) const {
    if (甲 == 乙) {
        return false;
    }
    if (m_结果 == nullptr) {
        return 甲 < 乙;
    }
    const auto 字段 = static_cast<结果::排序字段>(m_结果->m_当前排序字段);
    const bool 升序 = m_结果->m_排序_从小到大;
    // SORT-001：默认查询序的 前于 走名字池名次表；同步批末归并之前，刚入库的新名字
    // 名次还停在尾段近似值，命中这条捷径就会把同步行当成"最小"插到列表顶部。
    // 文件名/别名排序一律跳过捷径，走下面按名字文本比较的名字前于（Q-022 同口径）。
    const bool 名次可能过期 =
        字段 == 结果::排序字段::文件名 || 字段 == 结果::排序字段::别名;
    if (!名次可能过期 && m_结果->是否匹配默认查询() && m_环境.默认查询序 != nullptr) {
        return m_环境.默认查询序->是否前于(甲, 乙);
    }
    if (m_结果->是否乱序 || m_结果->结果直读默认) {
        return 甲 < 乙;
    }
    const auto *库 = m_环境.库;
    const auto *名字池 = m_环境.名字池;
    const auto 取名字 = [&](std::int32_t ID) -> std::string_view {
        const std::int32_t 槽 = 库->取文件名索引(ID);
        return 槽 >= 0 ? 名字池->取文本(static_cast<std::size_t>(槽)) : std::string_view{};
    };
    const auto 取父ID = [&](std::int32_t ID) { return 库->取父索引(ID); };
    const auto 是目录 = [&](std::int32_t ID) { return 库->是否目录(ID); };
    const auto 取别名文本 = [&](std::int32_t ID) -> std::string_view {
        if (m_环境.别名表 != nullptr) {
            std::int32_t 槽 = -1;
            if (m_环境.别名表->取(ID, 槽) && 槽 >= 0) {
                return 名字池->取文本(static_cast<std::size_t>(槽));
            }
        }
        return 取名字(ID);
    };
    // Q-022：名字池的“名次”在同步批末才归并，单文件插入发生在归并之前，
    // 新名字的名次可能还是尾段近似值。这里直接按名字文本比较，避免用过期名次
    // 把刚改名的行插到错误位置；文本比较口径与 名字池::文件名排在前 一致。
    const auto 名字前于 = [&](std::int32_t 左, std::int32_t 右) {
        const std::string_view 名左 = 字段 == 结果::排序字段::别名 ? 取别名文本(左) : 取名字(左);
        const std::string_view 名右 = 字段 == 结果::排序字段::别名 ? 取别名文本(右) : 取名字(右);
        if (名左 == 名右) return false;
        // 这里只给自然序 -1/+1；升/降序由末尾统一翻转（与 排序候选.cpp 的方向化名键同口径）。
        return 存储::名字池::文件名排在前(名左, 名右);
    };
    const auto 取层数 = [&](std::int32_t ID) {
        std::int32_t 当前 = ID;
        std::int32_t 深度 = 0;
        for (std::int32_t i = 0; i < 1024; ++i) {
            const std::int32_t 父 = 取父ID(当前);
            if (父 < 0 || 父 == 当前) break;
            当前 = 父;
            ++深度;
        }
        return 深度;
    };
    const auto 取根ID = [&](std::int32_t ID) {
        std::int32_t 当前 = ID;
        for (std::int32_t i = 0; i < 1024; ++i) {
            const std::int32_t 父 = 取父ID(当前);
            if (父 < 0 || 父 == 当前) return 当前;
            当前 = 父;
        }
        return 当前;
    };
    constexpr char 路径分隔 = 迅捷搜::平台::路径分隔符();
    const auto 比较路径 = [&](std::int32_t 左, std::int32_t 右, bool 只要父) -> int {
        std::array<std::string_view, 1024> 链左;
        std::array<std::string_view, 1024> 链右;
        std::size_t 左数 = 0, 右数 = 0;
        const auto 收集 = [&](std::int32_t ID, auto &链, std::size_t &数) {
            std::int32_t 当前 = 只要父 ? 取父ID(ID) : ID;
            if (当前 < 0 || (只要父 && 当前 == ID)) return;
            for (std::int32_t i = 0; i < 1024 && 当前 >= 0; ++i) {
                const std::string_view 名 = 取名字(当前);
                if (!名.empty() && 数 < 链.size()) 链[数++] = 名;
                const std::int32_t 父 = 取父ID(当前);
                if (父 < 0 || 父 == 当前) break;
                当前 = 父;
            }
        };
        收集(左, 链左, 左数);
        收集(右, 链右, 右数);
        const std::size_t 公共 = std::min(左数, 右数);
        for (std::size_t k = 0; k < 公共; ++k) {
            const std::string_view 名左 = 链左[左数 - 1 - k];
            const std::string_view 名右 = 链右[右数 - 1 - k];
            const std::size_t 近 = std::min(名左.size(), 名右.size());
            for (std::size_t j = 0; j < 近; ++j) {
                const unsigned char a = static_cast<unsigned char>(名左[j]);
                const unsigned char b = static_cast<unsigned char>(名右[j]);
                if (a != b) return a < b ? -1 : 1;
            }
            if (名左.size() != 名右.size()) {
                const unsigned char 下左 = 近 < 名左.size()
                    ? static_cast<unsigned char>(名左[近])
                    : (k + 1 < 左数 ? static_cast<unsigned char>(路径分隔) : 0);
                const unsigned char 下右 = 近 < 名右.size()
                    ? static_cast<unsigned char>(名右[近])
                    : (k + 1 < 右数 ? static_cast<unsigned char>(路径分隔) : 0);
                if (下左 != 下右) return 下左 < 下右 ? -1 : 1;
            }
        }
        if (左数 != 右数) return 左数 < 右数 ? -1 : 1;
        return 0;
    };
    const auto 取扩展名 = [&](std::int32_t ID) -> std::string_view {
        if (是目录(ID)) return {};
        const std::string_view 名 = 取名字(ID);
        const std::size_t 点 = 名.rfind('.');
        return 点 != std::string_view::npos && 点 > 0 && 点 + 1 < 名.size() ? 名.substr(点 + 1) : std::string_view{};
    };
    const auto 取主文件名 = [&](std::int32_t ID) -> std::string_view {
        const std::string_view 名 = 取名字(ID);
        if (是目录(ID)) return 名;
        const std::size_t 点 = 名.rfind('.');
        return 点 != std::string_view::npos ? 名.substr(0, 点) : 名;
    };
    const auto 取直接子项数 = [&](std::int32_t ID, bool 要目录) {
        std::int32_t 数 = 0;
        if (m_环境.子链 == nullptr || !是目录(ID)) return 数;
        std::int32_t 子 = m_环境.子链->取首子ID(ID);
        for (int i = 0; i < 1000000 && 子 >= 0; ++i) {
            if (库->取有效行地址(子) != nullptr && 是目录(子) == 要目录) ++数;
            子 = m_环境.子链->取下一兄弟(子);
        }
        return 数;
    };
    std::function<std::int64_t(std::int32_t, int, int)> 统计子项;
    统计子项 = [&](std::int32_t 目录ID, int 模式, int 深度) -> std::int64_t {
        if (m_环境.子链 == nullptr || 深度 > 500 || !是目录(目录ID)) return 0;
        std::int64_t 计数 = 0;
        std::size_t 走链步数 = 0;
        const std::size_t 走链上限 = 库->槽数() + 1;
        std::int32_t 子 = m_环境.子链->取首子ID(目录ID);
        while (子 >= 0 && 走链步数 < 走链上限) {
            ++走链步数;
            if (库->取有效行地址(子) == nullptr || 库->取父索引(子) != 目录ID) {
                子 = m_环境.子链->取下一兄弟(子);
                continue;
            }
            const bool 子为目录 = 是目录(子);
            if (子为目录) {
                if (模式 == 1 || 模式 == 2 || 模式 == 4) ++计数;
                if (模式 <= 2 && 深度 < 500) 计数 += 统计子项(子, 模式, 深度 + 1);
            } else if (模式 != 1 && 模式 != 4) {
                ++计数;
            }
            子 = m_环境.子链->取下一兄弟(子);
        }
        return 计数;
    };
    const auto 主键比较 = [&](std::int32_t 左, std::int32_t 右) -> int {
        const auto 比文本 = [](std::string_view A, std::string_view B) { return A.compare(B); };
        switch (字段) {
            case 结果::排序字段::文件名:
            case 结果::排序字段::别名:
                return 0;
            case 结果::排序字段::扩展名: return 比文本(取扩展名(左), 取扩展名(右));
            case 结果::排序字段::主文件名: return 比文本(取主文件名(左), 取主文件名(右));
            case 结果::排序字段::父名称:
            case 结果::排序字段::任何父名称: {
                const std::int32_t 父左 = 取父ID(左), 父右 = 取父ID(右);
                const std::string_view 名左 = 父左 >= 0 ? 取名字(父左) : std::string_view{};
                const std::string_view 名右 = 父右 >= 0 ? 取名字(父右) : std::string_view{};
                if (名左 == 名右) return 0;
                return 存储::名字池::文件名排在前(名左, 名右) ? -1 : 1;
            }
            case 结果::排序字段::父路径: return 比较路径(左, 右, true);
            case 结果::排序字段::文件路径: return 比较路径(左, 右, false);
            case 结果::排序字段::根目录: {
                const std::int32_t 根左 = 取根ID(左), 根右 = 取根ID(右);
                const std::string_view 名左 = 根左 >= 0 ? 取名字(根左) : std::string_view{};
                const std::string_view 名右 = 根右 >= 0 ? 取名字(根右) : std::string_view{};
                if (名左 == 名右) return 0;
                return 存储::名字池::文件名排在前(名左, 名右) ? -1 : 1;
            }
            case 结果::排序字段::文件评分: {
                const auto a = 库->取文件评分(左), b = 库->取文件评分(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::父索引: {
                const auto a = 取父ID(左), b = 取父ID(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::创建时间: {
                const auto a = 库->取创建时间(左), b = 库->取创建时间(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::修改时间: {
                const auto a = 库->取修改时间(左), b = 库->取修改时间(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::访问时间: {
                const auto a = 库->取访问时间(左), b = 库->取访问时间(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::文件大小: {
                const auto a = 库->取文件大小(左), b = 库->取文件大小(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::文件属性: {
                const auto a = 库->取文件属性(左), b = 库->取文件属性(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::文件类型: {
                const auto a = 库->取文件类型(左), b = 库->取文件类型(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::编号: return (左 > 右) - (左 < 右);
            case 结果::排序字段::是否为目录: {
                const auto a = 是目录(左), b = 是目录(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::文件编号: {
                const auto a = 库->取文件编号(左), b = 库->取文件编号(右);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::层数: return (取层数(左) > 取层数(右)) - (取层数(左) < 取层数(右));
            case 结果::排序字段::直接子文件数: {
                const auto a = 取直接子项数(左, false), b = 取直接子项数(右, false);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::直接子目录数: {
                const auto a = 取直接子项数(左, true), b = 取直接子项数(右, true);
                return (a > b) - (a < b);
            }
            case 结果::排序字段::子树文件数:
            case 结果::排序字段::子树目录数:
            case 结果::排序字段::子树条目数: {
                const int 模式 = 字段 == 结果::排序字段::子树文件数 ? 0
                               : 字段 == 结果::排序字段::子树目录数 ? 1 : 2;
                const auto a = 统计子项(左, 模式, 0), b = 统计子项(右, 模式, 0);
                return (a > b) - (a < b);
            }
            default: return 0;
        }
    };
    int 主 = 主键比较(甲, 乙);
    // SORT-002：别名列先按「有别名组恒前」分组（旧源 :5429，升降序都不翻转），
    // 与 排序候选.cpp 的 别名分组 同源；这里直接返回（不能交给末尾的升序翻转，
    // 否则降序时分组会被反转成无别名在前）。
    if (主 == 0 && 字段 == 结果::排序字段::别名) {
        const bool 甲有 = m_环境.别名表 != nullptr && m_环境.别名表->含(甲);
        const bool 乙有 = m_环境.别名表 != nullptr && m_环境.别名表->含(乙);
        if (甲有 != 乙有) return 甲有;
    }
    if (主 == 0) {
        const bool 目录甲 = 是目录(甲), 目录乙 = 是目录(乙);
        if (目录甲 != 目录乙) {
            // 自然序：非目录在前、目录在后；降序由末尾统一翻转成目录在前（与平局键目录位同口径）。
            主 = (目录甲 > 目录乙) - (目录甲 < 目录乙);
        } else {
            if (名字前于(甲, 乙)) {
                主 = -1;
            } else if (名字前于(乙, 甲)) {
                主 = 1;
            }
        }
    }
    if (主 != 0) {
        return 升序 ? (主 < 0) : (主 > 0);
    }
    return 甲 < 乙;
}

}  // namespace 迅捷搜::查询
