// 存储/属性表.h
// 旧源：数据库:342-553（附加数据 = 哈希表，键为 盘符/盘符数组/保存时间/USN会话/USN编号/排除目录/硬件码）
//
// 格式口径（决策 D-030）：
//   - 旧"哈希表.到二进制"是旧核心库内部格式，旧源中不可见、仓库内无 .db 样本可逆向；
//   - 用户已拍板"不做旧格式兼容"（旧库一律重建、库文件名带结构版本号隔离），
//     因此本段采用**自洽的确定性序列化**，不追求与旧库字节相同；
//   - 确定性 = 键按 UTF-8 字节序排序、固定宽度小端、显式序列化；
//   - 阶段 8 对拍改为"新旧各自建库 + 行为比对"，不做同一文件互读。
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::存储 {

// 顶层段魔数 'XJSX'（小端 0x58534A58）。
inline constexpr std::uint32_t 属性表魔数 = 0x58534A58u;

enum class 值类型 : std::uint8_t {
    文本 = 0,
    整数 = 1,
    小数 = 2,
    子表 = 3,
    子表数组 = 4,
};

using 键值表 = std::map<std::string, struct 值, std::less<>>;

struct 值 {
    值类型 种类 = 值类型::文本;
    std::string 文本值;
    std::int64_t 整数值 = 0;
    double 小数值 = 0.0;
    键值表 子项;                                  // 子表（类型 = 子表）
    std::vector<键值表> 数组项;                   // 子表数组（类型 = 子表数组）
};

class 属性表 {
public:
    void 置文本(std::string_view 键, std::string_view 文本);
    void 置整数(std::string_view 键, std::int64_t 数值);
    void 置小数(std::string_view 键, double 数值);
    bool 置子表(std::string_view 键, 值 内容);
    bool 置子表数组(std::string_view 键, std::vector<键值表> 数组);

    const 值* 取(std::string_view 键) const;
    std::string 取文本(std::string_view 键, std::string_view 默认值 = {}) const;
    std::int64_t 取整数(std::string_view 键, std::int64_t 默认值 = 0) const;
    double 取小数(std::string_view 键, double 默认值 = 0.0) const;
    std::size_t 条目数() const { return m_项.size(); }
    void 删除(std::string_view 键);

    // 顶层序列化：[4B 魔数][4B 条目数][条目...]
    std::vector<std::uint8_t> 序列化() const;
    // 顶层反序列化；成功时 消费 = 本段占用的字节数。
    bool 反序列化(std::span<const std::uint8_t> 数据, std::size_t& 消费);

    // 子表（无魔数）编码：[4B 条目数][条目...]；测试与嵌套复用。
    static std::vector<std::uint8_t> 序列化键值表(const 键值表& 表);
    static bool 反序列化键值表(std::span<const std::uint8_t> 数据, std::size_t& 消费, 键值表& 目标);

private:
    键值表 m_项;
};

}  // namespace 迅捷搜::存储
