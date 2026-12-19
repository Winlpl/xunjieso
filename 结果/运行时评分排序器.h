// 结果/运行时评分排序器.h
// 旧源：src/搜索结果:471-540（运行时评分字段 / 运行时评分排序器 的添加路径、添加后缀）
// 本层只落规则登记与查询；规则应用（按数据库路径/后缀重算复合评分序）等 8-A 数据库对象接通后补。
#pragma once

#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::结果 {

struct 运行时评分规则 {
    std::int64_t ID = 0;
    std::string 匹配值;
    std::int16_t 增减分数 = 0;
};

class 运行时评分排序器 {
public:
    // 旧源 m_ID.加(1)：从 0 起递增，返回本次规则 ID。
    int 添加路径(std::string_view 路径, std::int16_t 分数);
    int 添加后缀(std::string_view 后缀, std::int16_t 分数);

    // 旧源 :519-530：任一路径/后缀规则存在即需要二次排序。
    bool 是否需要二次排序() const;

    std::vector<运行时评分规则> 取路径规则() const;
    std::vector<运行时评分规则> 取后缀规则() const;

private:
    mutable std::shared_mutex m_锁;
    std::atomic<std::int64_t> m_ID{0};
    std::vector<运行时评分规则> m_路径数组;
    std::vector<运行时评分规则> m_后缀数组;
};

}  // namespace 迅捷搜::结果
