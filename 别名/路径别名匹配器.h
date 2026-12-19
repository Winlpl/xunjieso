// 别名/路径别名匹配器.h
// 旧源：XunJieSo_DLL/别名（系统别名管理器：路径分段 + 锚点哈希 + ?/* 通配）。
// 旧源按“文件自身→父目录→盘符根”逐段匹配；通配符不跨目录层。
//
// 这里是该管理器的 C++20 复刻：配置键只借 std::map 里的 string_view，不复制整条
// 路径；锚点表只在首段字面量上建哈希，正常文件名规则每次只需一次哈希探测。
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::存储 {
class 数据库内存;
class 名字池;
}  // namespace 迅捷搜::存储

namespace 迅捷搜::别名 {

class 路径别名匹配器 final {
public:
    void 重建(const std::map<std::string, std::string>& 配置);
    void 清空();

    [[nodiscard]] bool 为空() const noexcept { return m_条目.empty(); }

    // 按文件 ID 取路径别名；命中时别名视图指向配置表里的值，调用期间配置不得替换。
    // 只需「行数据 + 文件名池」两个窄依赖，不认识 xjs_engine。
    bool 取别名(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                std::int32_t 文件ID, std::string_view& 别名) const;

    // desktop.ini 等其它别名来源用：只判断当前行是否被路径别名规则命中。
    bool 是否命中(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                  std::int32_t 文件ID) const;

private:
    struct 路径段 {
        std::size_t 起点 = 0;
        std::size_t 长度 = 0;
        bool 通配 = false;
    };

    struct 条目 {
        std::string_view 模式;
        std::string_view 别名;
        std::vector<路径段> 段表;  // 路径顺序：盘符/顶层 → … → 文件自身
        int 锚深度 = -1;           // 从文件自身往上数，第一个不含通配符的段；-1=全通配
        int 下一同键 = -1;         // 同锚点键的链
        bool 含通配 = false;
        int 字面段数 = 0;
    };

    const 条目* 找条目(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                       std::int32_t 文件ID) const;
    bool 路径是否匹配(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                      std::int32_t 文件ID, const 条目& 项) const;
    void 建索引();

    std::vector<条目> m_条目;
    std::unordered_map<std::uint64_t, std::int32_t> m_锚点表;
    std::vector<std::int32_t> m_兜底条目;
    std::uint64_t m_层0长度位图 = 0;
    std::uint64_t m_深层长度位图 = 0;
    int m_最大锚深度 = 0;
};

}  // namespace 迅捷搜::别名
