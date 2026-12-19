// 查询/多重搜索解析.h
// 旧源：搜索查询
//   :1361-1458  解析多重搜索（JSON 数组 → 阶段列表，含全部拒绝规则与错误文案）
//   :1460-1496  解析搜索模式
//   :1498-1526  解析匹配目标
//   :1528-1542  填错误信息
//   数据类型:90-108 关键词搜索类型（多重=-2 / Lua过滤=-3 / Lua执行=-4 / 未知=-100 / 通配符=0 / 正则=1 / SQL语句=2）
//   数据类型:111-121 匹配目标类型（自动=0 / 完整路径=1 / 完整文件名=2 / 主文件名=3 / 扩展名=4 / 未知=-100）
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::查询 {

enum class 关键词搜索类型 : std::int32_t {
    多重搜索 = -2,
    Lua过滤 = -3,
    Lua执行 = -4,
    未知模式 = -100,
    通配符 = 0,
    正则 = 1,
    SQL语句 = 2,
};

enum class 匹配目标类型 : std::int32_t {
    自动 = 0,
    完整路径 = 1,
    完整文件名 = 2,
    主文件名 = 3,
    扩展名 = 4,
    未知 = -100,
};

struct 多重搜索阶段 {
    关键词搜索类型 搜索类型 = 关键词搜索类型::通配符;
    std::string 搜索词;
    匹配目标类型 匹配目标 = 匹配目标类型::自动;
    std::string 排序字段;
    bool 排序升序 = false;
};

struct 多重搜索错误 {
    bool 有错误 = false;
    std::string 错误类型 = "多重搜索错误";
    std::string 错误信息;
    int 阶段 = 0;  // 1 起；0 = 与具体阶段无关
};

关键词搜索类型 解析搜索模式(std::string_view 模式文本) noexcept;
匹配目标类型 解析匹配目标(std::string_view 目标文本) noexcept;

// 返回阶段数(>=1)；-1 = 失败（错误写入 输出错误）
int 解析多重搜索(std::string_view JSON文本, std::vector<多重搜索阶段>& 阶段列表, 多重搜索错误& 输出错误);

}  // namespace 迅捷搜::查询
