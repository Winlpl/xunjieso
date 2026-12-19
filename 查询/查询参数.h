// 查询/查询参数.h
// 旧源：搜索查询
//   :1547-1653  `搜索筛选条件`（粗过滤：搜索父ID 数组 + 递归子目录 + 内容包含）
//   :1581-1652  `搜索过程_是否允许搜索`（父链上溯，迭代上限 500）
//   :1245-1259  `匹配目标_解析`（自动 → 按形态收敛成 完整路径 / 完整文件名）
//   :709-725    `查询参数_初始化` 通配符分支（'/'→'\' 规范化 + 匹配目标落地 + 是否查询文件路径）
//
// 大小 / 时间 / 属性 过滤：旧源 `搜索筛选条件` 里**没有**这些字段——它们由文件筛选器与
// SQL 谓词承担（阶段 6）。本模块不臆造补齐（见 决策日志 D-061）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "多重搜索解析.h"

namespace 迅捷搜::查询 {

// 旧源 `搜索指定父ID`
struct 搜索父ID {
    std::int32_t 父ID = -1;
    bool 递归子目录 = false;
};

// 旧源直接读 `文件数据库`；此处注入抽象，避免查询层依赖存储层实现
struct 父ID来源 {
    virtual ~父ID来源() = default;
    virtual bool ID是否有效(std::int32_t ID) const = 0;
    virtual bool ID在槽数内(std::int32_t ID) const = 0;
    virtual std::int32_t 取父目录ID(std::int32_t ID) const = 0;
};

class 搜索筛选条件 {
public:
    // 同 ID 同递归标志视为重复，返回假；ID <= -1 一律拒绝
    bool 添加搜索父ID(std::int32_t ID, bool 递归子目录);

    // 旧源 :1581。无条件（空数组）恒真；有递归项时才向上继续爬
    bool 搜索过程_是否允许搜索(const 父ID来源& 来源, std::int32_t ID) const noexcept;

    const std::vector<搜索父ID>& 搜索父ID数组() const noexcept { return m_搜索父ID; }
    bool 包含递归子目录() const noexcept { return m_包含递归子目录; }
    // 声明范围条数：调用方给了几条范围（不代表都解析到了）。0 = 本轮没声明范围。
    void 置声明范围条数(std::size_t 条数) noexcept { m_声明范围条数 = 条数; }
    std::size_t 声明范围条数() const noexcept { return m_声明范围条数; }
    // 声明了范围却一条都没解析到（离线盘/目录改名/大小写写法不一致）：本轮必须全拒，
    // 不能因为数组空就退化成"无范围=全库"（那是把用户的范围静默清掉）
    bool 范围不可满足() const noexcept { return m_声明范围条数 > 0 && m_搜索父ID.empty(); }
    bool 是否有范围条件() const noexcept { return !m_搜索父ID.empty() || 范围不可满足(); }

    // 范围覆盖全库快判：每个根目录都在搜索父ID中且递归 → 任意有效行必在某根子树内 →
    // 搜索过程_是否允许搜索 恒真，可跳过逐行父链上溯（O(根数) 代替 O(行数×深度) 随机读）。
    bool 覆盖全部根(const std::vector<std::int32_t> &根ID列表) const noexcept;

    std::string 内容包含;  // 空 = 不启用正文叠加过滤

private:
    std::vector<搜索父ID> m_搜索父ID;
    bool m_包含递归子目录 = false;
    std::size_t m_声明范围条数 = 0;
};

// 旧源 :1245。非自动 → 原样；自动 + 形态为路径 → 完整路径；否则 → 完整文件名
匹配目标类型 匹配目标_解析(匹配目标类型 指定, bool 形态为路径) noexcept;

// 旧源 :715。Windows 文件名不允许含 '/'，搜索词里的 '/' 只可能是分隔符
std::string 规范化搜索词(std::string_view 搜索词);

// 旧源 :717
constexpr bool 是否查询文件路径(匹配目标类型 目标) noexcept {
    return 目标 == 匹配目标类型::完整路径;
}

}  // namespace 迅捷搜::查询
