// 存储/字段表.h
// 旧源：数据库:11788-11833（字段表段：4B 字段数 + 每项 4B 长度 + 字段数据）
//        数据库:9264-9282（_更新字段表：偏移顺序累加 = 上一字段偏移 + 上一字段长度）
//        数据库:9284-9310（__字段表长度是否合法：核心字段最小长度）
//
// 编码口径（D-032，与 D-030 同原则）：旧"字段数据"是火山对象序列化类 `数据库字段` 的
// 二进制布局，旧源内无定义；改为自洽确定性编码，只保留语义字段（名称/类型/长度），
// 偏移由顺序推导（与旧 _更新字段表 完全一致，不落盘）。
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::存储 {

// B6/D6（2026-12-07）：列数上限的事实源只留这一处。
// 行编码的可选字段掩码是 1 字节且 bit7 被 NULL 行哨兵占用（行编码.cpp:214/217），
// 所以可选字段最多 7 个；加上 4 个必建列，字段表上限 = 11。
// 旧实现这里写 64，放任「12 列起写行静默丢列」，与行编码各说各话。
inline constexpr std::uint32_t 必建字段数 = 4;
inline constexpr std::uint32_t 最大可选字段数 = 7;
inline constexpr std::uint32_t 最大字段数 = 必建字段数 + 最大可选字段数;
// 可选在位掩码的全位值（bit0..bit6）；bit7 是 NULL 行哨兵，不可用于可选字段。
inline constexpr std::uint8_t 可选位掩码全 =
    static_cast<std::uint8_t>((1u << 最大可选字段数) - 1u);

// D-164：字段名哈希支持 string_view 异构查找，避免逐文件写字段时把 string_view 复制成 string。
struct 字段名哈希 {
    using is_transparent = void;
    std::size_t operator()(std::string_view 文本) const noexcept {
        return std::hash<std::string_view>{}(文本);
    }
    std::size_t operator()(const std::string& 文本) const noexcept {
        return std::hash<std::string_view>{}(文本);
    }
};

struct 字段名相等 {
    using is_transparent = void;
    bool operator()(std::string_view 左, std::string_view 右) const noexcept { return 左 == 右; }
};

// 字段名称常量（照搬 数据库:5 起的 `数据库字段名称`）。
inline constexpr std::string_view 字段_文件名索引 = "文件名索引";
inline constexpr std::string_view 字段_文件类型 = "文件类型";
inline constexpr std::string_view 字段_父索引 = "父索引";
inline constexpr std::string_view 字段_文件编号 = "文件编号";
inline constexpr std::string_view 字段_文件大小 = "文件大小";
inline constexpr std::string_view 字段_修改时间 = "修改时间";
inline constexpr std::string_view 字段_文件评分 = "文件评分";
inline constexpr std::string_view 字段_文件属性 = "文件属性";
inline constexpr std::string_view 字段_创建时间 = "创建时间";
inline constexpr std::string_view 字段_访问时间 = "访问时间";

// 父索引固定宽度：建表、校验、引擎对象统一引用这一个常量。
inline constexpr std::uint32_t 父索引宽度 = 4;

enum class 字段数据类型 : std::uint8_t {
    整数 = 0,
    长整数 = 1,
    短整数 = 2,
    字节 = 3,
    时间 = 4,
    小数 = 5,
};

struct 字段 {
    std::string 名称;
    字段数据类型 类型 = 字段数据类型::整数;
    std::uint32_t 长度 = 0;
    std::uint32_t 偏移 = 0;  // 派生值：添加时按顺序累加，反序列化后统一重算
};

class 字段表 {
public:
    bool 添加(std::string 名称, 字段数据类型 类型, std::uint32_t 长度);

    const std::vector<字段>& 字段列表() const { return m_字段; }
    std::size_t 字段数() const { return m_字段.size(); }

    // 行宽 = 所有字段长度之和（旧 `取所有字段长度`）。
    std::uint32_t 行宽() const;

    const 字段* 取(std::string_view 名称) const;
    std::uint32_t 取偏移(std::string_view 名称) const;

    // 必建 4 字段存在性 + 所有已知字段规范宽度精确匹配；旧窄库直接拒载。
    bool 校验核心字段(std::string* 原因 = nullptr) const;

    // 字段数是否在行编码可表达范围内（<= 最大字段数）。加载入口/建库入口用它做硬闸门，
    // 避免写出「掩码表示不了、读回来恒 0」的列。
    bool 校验字段数(std::string* 原因 = nullptr) const;

    // [4B 字段数][每项 [1B 类型][2B 名称长][名称][4B 长度]]
    std::vector<std::uint8_t> 序列化() const;
    bool 反序列化(std::span<const std::uint8_t> 字节, std::size_t& 消费, std::string* 原因 = nullptr);

private:
    void 重算偏移();

    std::vector<字段> m_字段;
    // D-164：字段名 → 下标。旧源落盘只存字段顺序和长度，运行期按名称写字段若线性扫描，
    // 全盘每文件 8 次写字段就是 8×N 次字符串比较；这里只缓存下标，偏移仍由 重算偏移 动态推导，
    // 不写死任何字段偏移，字段增删/重排后重新 反序列化 即自动重建。
    std::unordered_map<std::string, std::size_t, 字段名哈希, 字段名相等> m_名称到下标;
};

}  // namespace 迅捷搜::存储
