// 查询/单文件评估.h
// Q-022：同步线程“新建 / 修改 / 重命名”的单文件增量复评估。
//
// 旧源：src/搜索结果:2774-2976（普通分派）、:2978-3171（SQL）、
//       :3172-3338（多重）、:3339-3605（Lua 过滤）。
// 本类只回答“这一个文件 ID 是否仍命中”，不改结果数组、不触发宿主回调；
// 结果对象负责增删、SQL 占位行和事件合并（结果/搜索结果集.*）。
//
// 锁序：调用方（同步消费者）持引擎写锁；本类不取引擎锁、不回调宿主。
#pragma once

#include "多重搜索解析.h"
#include "搜索参数.h"
#include "搜索函数.h"
#include "文件名搜索.h"

#include "../SQL/查询计划.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::结果 {
class 搜索结果集;
}

namespace 迅捷搜::查询 {

struct 搜索环境;

class 单文件评估器 {
public:
    enum class 结论 : std::int8_t {
        不可判定 = -1,  // 聚合/DISTINCT/无WHERE/LIMIT/OFFSET/Lua执行等：保持现状，不增不删
        未命中 = 0,
        命中 = 1,
    };

    // 环境/设置/筛选/类型均在构造时快照；内容为搜索词副本。
    // `选中类型` 从结果对象复制，`结果` 指针用于 Lua 宿主和排序键读取。
    单文件评估器(const 搜索环境 &环境, std::string_view 搜索内容,
                搜索类型 类型, 类型筛选 选中类型, 搜索设置 设置,
                搜索筛选条件 筛选条件, std::int64_t Lua时间预算毫秒,
                std::int32_t 搜索指纹 = 0);

    结论 评估(std::int32_t ID) const;
    // 当前结果排序字段/方向的严格弱序；结果对象按它二分插入。
    bool 前于(std::int32_t 甲, std::int32_t 乙) const;
    bool 可用() const noexcept { return m_可用; }
    std::int32_t 取搜索指纹() const noexcept { return m_搜索指纹; }
    bool 是SQL结果() const noexcept { return m_类型 == 搜索类型::SQL语句; }
    // 该结果能否按单文件维护（SQL 聚合/DISTINCT/无 WHERE/LIMIT、含此类阶段的多重 = 否）。
    bool 可单文件评估() const;

private:
    struct 多重阶段 {
        关键词搜索类型 类型 = 关键词搜索类型::未知模式;
        匹配目标类型 目标 = 匹配目标类型::自动;
        std::string 搜索词;
        mutable std::unique_ptr<并行搜索参数> 参数;
    };

    bool 初始化普通参数() const;
    bool 初始化多重阶段();
    void 刷新事件视图() const;
    void 应用事件快照(并行搜索参数 &参数) const;
    bool 文件在搜索范围(std::int32_t ID) const;
    bool 类型允许(std::int32_t ID) const;
    结论 普通命中(std::int32_t ID) const;
    bool 内容谓词命中(std::int32_t ID) const;
    结论 SQL命中(std::int32_t ID) const;
    结论 Lua命中(std::int32_t ID) const;
    结论 多重命中(std::int32_t ID) const;
    结论 阶段命中(多重阶段 &阶段, std::int32_t ID) const;
    std::string_view 排序文本(std::int32_t ID, SQL::列类型 列) const;

    搜索环境 m_环境;
    搜索类型 m_类型 = 搜索类型::通配符;
    搜索设置 m_设置;
    类型筛选 m_选中类型;
    mutable 搜索筛选条件 m_事件筛选条件;
    mutable bool m_当前别名功能开启 = false;
    std::string m_内容;
    std::int64_t m_Lua时间预算毫秒 = 0;
    std::int32_t m_搜索指纹 = 0;
    结果::搜索结果集 *m_结果 = nullptr;
    bool m_可用 = false;
    mutable bool m_普通已尝试 = false;
    mutable bool m_普通可用 = false;
    mutable std::unique_ptr<并行搜索参数> m_普通参数;
    mutable std::vector<多重阶段> m_多重阶段;
    mutable bool m_多重已尝试 = false;
    mutable bool m_多重可用 = false;
};

}  // namespace 迅捷搜::查询
