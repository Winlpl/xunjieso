// 存储/自定义字段.h
// 每字段独立稀疏/稠密自适应存储的自定义字段子系统。
// 字段值不进入主数据表行宽；字符串使用字段独立文本字典并维护引用计数。
#pragma once

#include "../算法/位图.h"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::存储 {

// 与 xunjieso.h 的 xjs_field_type 数值一一对应（ABI 值禁止重编号）。
inline constexpr std::int32_t 字段类型_未知 = 0;
inline constexpr std::int32_t 字段类型_字符串 = 1;
inline constexpr std::int32_t 字段类型_整数 = 2;
inline constexpr std::int32_t 字段类型_长整数 = 3;
inline constexpr std::int32_t 字段类型_布尔 = 4;
inline constexpr std::int32_t 字段类型_单精度 = 5;
inline constexpr std::int32_t 字段类型_双精度 = 6;
inline constexpr std::int32_t 字段类型_日期 = 7;
inline constexpr std::int32_t 字段类型_时间 = 8;
inline constexpr std::int32_t 字段类型_日期时间 = 9;

inline constexpr std::size_t 自定义字段最大字节名 = 64;
inline constexpr std::int32_t 自定义字段最大数量 = 4096;
// SQL 合成列号 = 1000 + 代号*16 + 类型，代号上限须保证 int32 不溢出。
inline constexpr std::int32_t 自定义字段最大代号 = 134217664;
inline constexpr std::int32_t 字符串值最大字节 = 65535;

bool 字段类型有效(std::int32_t 类型);
std::string 字段名折叠(std::string_view 名称);
bool UTF8合法(std::string_view 文本);
bool 字段名合法(std::string_view 名称);
bool 是保留字段名(std::string_view 名称);

// 日期/时间互转与校验：DATE=1970-01-01 起天数；TIME=当天毫秒；DATETIME=Unix UTC 毫秒。
bool 日期天数合法(std::int32_t 天数);
bool 时间毫秒合法(std::int32_t 毫秒);
bool 日期时间毫秒合法(std::int64_t 毫秒);
bool 解析日期文本(std::string_view 文本, std::int32_t& 输出天数);
std::string 格式化日期(std::int32_t 天数);
bool 解析时间文本(std::string_view 文本, std::int32_t& 输出毫秒);
std::string 格式化时间(std::int32_t 毫秒);
bool 解析日期时间文本(std::string_view 文本, std::int64_t& 输出毫秒);
std::string 格式化日期时间(std::int64_t 毫秒);

// 字段存储。拷贝语义用于查询快照：整份深拷贝，快照生命周期独立于引擎写操作。
class 自定义字段集 {
public:
    struct 字段;

    ~自定义字段集() = default;
    自定义字段集() = default;
    自定义字段集(const 自定义字段集&);
    自定义字段集& operator=(const 自定义字段集&);
    自定义字段集(自定义字段集&&) noexcept;
    自定义字段集& operator=(自定义字段集&&) noexcept;

    bool 创建(const char* 名称, std::int32_t 类型);
    bool 删除(const char* 名称);
    bool 重命名(const char* 旧名, const char* 新名);
    bool 存在(const char* 名称) const;
    std::int32_t 取类型(const char* 名称) const;
    int 取条目数(const char* 名称) const;  // 字段不存在返回 -1
    bool 清空值(const char* 名称);

    bool 有值(const char* 名称, int fileId) const;
    bool 删除值(const char* 名称, int fileId);
    std::vector<int> 取值ID列表(const char* 名称) const;

    bool 设布尔(const char* 名称, int fileId, bool 值);
    bool 设整数(const char* 名称, int fileId, std::int32_t 值);
    bool 设长整数(const char* 名称, int fileId, std::int64_t 值);
    bool 设单精度(const char* 名称, int fileId, float 值);
    bool 设双精度(const char* 名称, int fileId, double 值);
    bool 设字符串(const char* 名称, int fileId, const char* 值, int 字节长度);
    bool 设日期(const char* 名称, int fileId, std::int32_t 天数);
    bool 设时间(const char* 名称, int fileId, std::int32_t 毫秒);
    bool 设日期时间(const char* 名称, int fileId, std::int64_t 毫秒);

    bool 取布尔(const char* 名称, int fileId, bool& 输出) const;
    bool 取整数(const char* 名称, int fileId, std::int32_t& 输出) const;
    bool 取长整数(const char* 名称, int fileId, std::int64_t& 输出) const;
    bool 取单精度(const char* 名称, int fileId, float& 输出) const;
    bool 取双精度(const char* 名称, int fileId, double& 输出) const;
    bool 取字符串(const char* 名称, int fileId, const char*& 数据, int& 字节长度) const;
    bool 取日期(const char* 名称, int fileId, std::int32_t& 输出) const;
    bool 取时间(const char* 名称, int fileId, std::int32_t& 输出) const;
    bool 取日期时间(const char* 名称, int fileId, std::int64_t& 输出) const;

    // 按字段内部代号取值（SQL 快照用；代号在重命名后保持稳定）
    const 字段* 按代号找(int 代号) const;
    const 字段* 按名称找(const char* 名称) const;
    const std::vector<std::unique_ptr<字段>>& 全部字段() const { return 字段表; }
    std::size_t 估算内存字节() const;

    // 删除一批文件 ID 对应值（同步删除/路径删除联动）；不存在的条目忽略。
    void 删除文件ID(const std::vector<int>& fileIds);
    void 删除文件ID(int fileId);
    // 清空所有字段的值但保留字段定义。
    void 清空全部值();
    // 丢弃全部字段定义与值。
    void 清空全部();
    // 加载/批量后的整理：校验、重建字符串字典引用、按阈值切换存储形态。
    void 整理();

    // 二进制段落读写（数据库镜像使用；不依赖 JSON）。
    bool 序列化(std::vector<std::uint8_t>& 输出) const;
    bool 反序列化(const std::uint8_t* 数据, std::size_t 长度);

private:
    字段* 按名称找可变(const char* 名称);
    const 字段* 按名称找只读(const char* 名称) const;
    bool 注册字段(字段&& 新字段, bool 覆盖同名);

    std::vector<std::unique_ptr<字段>> 字段表;
    std::unordered_map<std::string, int> 名称到下标;
    std::unordered_map<int, int> 代号到下标;
    int 下一个代号 = 1;
};

struct 自定义字段集::字段 {
    struct 字典项 {
        std::string 文本;
        std::uint32_t 引用数 = 0;
        bool 死亡 = false;
    };

    int 代号 = 0;
    std::string 名称;
    std::int32_t 类型 = 字段类型_未知;
    bool 稠密 = false;
    int 稠密槽数 = 0;
    std::int32_t 有效条数 = 0;

    // 稀疏：ID 升序唯一，值数组平行；稠密：数组按槽下标。
    std::vector<std::int32_t> 稀疏ID;
    std::vector<std::int32_t> 值32;    // 稀疏 int/date/time；稠密 int/date/time（配合位图）；稠密 string 值编号
    std::vector<std::int64_t> 值64;    // 稀疏 int64/datetime；稠密 int64/datetime（配合位图）
    std::vector<float> 浮32;           // 稀疏 float；稠密 float（配合位图）
    std::vector<double> 浮64;          // 稀疏 double；稠密 double（配合位图）
    std::vector<std::uint32_t> 串编号; // 稀疏 string 的字典编号（与 稀疏ID 平行）
    // 稠密有值位图：非 bool/string 表示槽存在；bool 表示槽存在（配合 布尔值位图）。
    算法::位图 位图;
    // bool 位图：稀疏按条目下标存 true/false；稠密按槽下标存真值（仅 位图 置位的槽有效）。
    算法::位图 布尔值位图;

    std::vector<字典项> 字典;
    std::size_t 字典死亡数 = 0;

    std::size_t 条目数() const;
    bool 有值(int fileId) const;
    bool 取布尔值(int fileId, bool& 输出) const;
    bool 取整数值(int fileId, std::int32_t& 输出) const;
    bool 取长整数值(int fileId, std::int64_t& 输出) const;
    bool 取单精度值(int fileId, float& 输出) const;
    bool 取双精度值(int fileId, double& 输出) const;
    bool 取字符串值(int fileId, const char*& 数据, int& 字节长度) const;
    bool 设置布尔(int fileId, bool 值);
    bool 设置整数(int fileId, std::int32_t 值);
    bool 设置长整数(int fileId, std::int64_t 值);
    bool 设置单精度(int fileId, float 值);
    bool 设置双精度(int fileId, double 值);
    bool 设置字符串(int fileId, std::string_view 值);
    bool 设置日期(int fileId, std::int32_t 天数);
    bool 设置时间(int fileId, std::int32_t 毫秒);
    bool 设置日期时间(int fileId, std::int64_t 毫秒);
    bool 删除文件(int fileId);
    void 清空值();
    void 整理字符串字典(bool 强制压实 = false);
    bool 尝试切换形态();
    std::size_t 估算内存字节() const;
};

// 生成/读取字符串 JSON 文本值（含引号）。SQL 输出与导出共用。
std::string JSON字符串字面量(std::string_view 文本);
std::string 转义JSON字段名(std::string_view 文本);

}  // namespace 迅捷搜::存储