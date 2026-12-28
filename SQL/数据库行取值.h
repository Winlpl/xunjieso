// SQL/数据库行取值.h
// 把 SQL 谓词的行取值视图接到真实数据库行（存储层 数据库内存 + 名字池）。
// 旧源：数据库（读字段/取父索引）+ 文件搜索（取文件路径/父路径/层数）
#pragma once

#include "谓词.h"

#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../存储/自定义字段.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::存储 {
class 文件读取限制;
class 别名表;
class 自定义字段集;
}
namespace 迅捷搜::索引 {
class 父目录子链索引;
}
namespace 迅捷搜::筛选器 {
class 文件筛选器;
}

namespace 迅捷搜::SQL {

class 数据库行取值 : public 行取值 {
public:
    数据库行取值(const 存储::数据库内存 &库, const 存储::名字池 &名字池,
                 const 存储::文件读取限制 *读取限制 = nullptr,
                 const 存储::别名表 *别名表 = nullptr,
                 const 索引::父目录子链索引 *子链 = nullptr,
                 const 筛选器::文件筛选器 *筛选器 = nullptr,
                 const 存储::自定义字段集 *自定义字段 = nullptr)
        : m_库(库), m_名字池(名字池), m_读取限制(读取限制), m_别名表(别名表),
          m_子链(子链), m_自定义字段(自定义字段), m_筛选器(筛选器) {}

    // 热路径复用一个实例：只改 ID，缓存按 ID 失效
    void 置ID(std::int32_t 文件ID) noexcept {
        m_ID = 文件ID;
        if (m_缓存ID != 文件ID) {
            m_有缓存 = false;
        }
        if (m_内容缓存ID != 文件ID) {
            m_内容缓存有效 = false;
        }
        if (m_内容动作ID != 文件ID) {
            m_内容动作 = 0;
        }
        if (m_内容谓词判定ID != 文件ID) {
            m_内容谓词判定ID = -2;
        }
        if (m_路径段ID != 文件ID) {
            m_路径段.clear();
            m_路径段ID = -2;
        }
    }
    std::int32_t 当前ID() const noexcept { return m_ID; }
    const 存储::数据库内存 &库() const noexcept { return m_库; }
    // 文件内容虚拟字段可能读大文件；SQL 扫描/排序前注入取消回调，读盘途中可放弃。
    void 置取消(std::function<bool()> 取消) { m_取消 = std::move(取消); }
    // 即将读取文件内容回调：只有求值到 FileContent 内容条件时才调用；返回 0..3，其它值按 0。
    // 输入：文件ID、文件完整路径（回调期间有效）、库内记录的文件大小。
    void 置文件内容读取回调(
        std::function<int(std::int32_t, std::string_view, std::int64_t)> 回调) {
        m_内容读取回调 = std::move(回调);
        m_内容动作ID = -2;
        m_内容动作 = 0;
        m_内容谓词判定ID = -2;
    }
    void 清除文件内容读取回调() {
        m_内容读取回调 = nullptr;
        m_内容动作ID = -2;
        m_内容动作 = 0;
        m_内容谓词判定ID = -2;
    }
    // 读取文件内容完成回调（与 BEFORE 同覆盖面）：仅当本行 FileContent 作为内容条件
    // 求值并真正发起读取后回调一次；参数：文件ID、完整路径、内容读取状态、正文字节数、耗时毫秒。
    using 内容读取结果回调类型 =
        std::function<void(std::int32_t, std::string_view, int, std::int64_t, std::int64_t)>;
    void 置文件内容读取结果回调(内容读取结果回调类型 回调) {
        m_内容读取结果回调 = std::move(回调);
    }
    void 清除文件内容读取结果回调() { m_内容读取结果回调 = nullptr; }
    // 线程级行对象跨 SQL 查询复用：同步线程可能原地改名/改父/改属性，查询入口必须
    // 清掉跨查询缓存，否则同一行 ID 会读到上一查询缓存的旧路径/旧正文/旧预筛结论。
    // 只清状态，不释放缓冲容量，不增加常驻内存。
    void 重置查询缓存() noexcept {
        m_有缓存 = false;
        m_缓存ID = -2;
        m_父路径.clear();
        m_文件路径.clear();
        m_父名称.clear();
        m_根名称.clear();
        m_层数 = 0;
        m_缓存父ID = -2;
        m_缓存上一行ID = -2;
        m_缓存上一行是目录 = false;
        m_缓存上一行层数 = 0;
        m_缓存上一行名 = {};
        m_缓存上一行路径.clear();
        m_缓存上一行根名称.clear();
        m_轻根名父ID = -2;
        m_轻根名.clear();
        m_轻层数父ID = -2;
        m_轻层数 = 0;
        m_缓存特征父ID = -2;
        m_有父路径特征 = false;
        m_缓存父路径特征 = 0;
        m_缓存组件父ID = -2;
        m_有组件缓存 = false;
        m_缓存组件父命中 = false;
        m_缓存组件掩码 = 0;
        m_缓存组件模式.clear();
        m_路径段ID = -2;
        m_路径段.clear();
        m_内容缓存ID = -2;
        m_内容缓存有效 = false;
        m_文件内容.clear();
        m_内容动作ID = -2;
        m_内容动作 = 0;
        m_内容谓词判定ID = -2;
        m_属性文本ID = -2;
        m_属性文本值 = -1;
        m_属性文本.clear();
    }

    bool 取布尔(列类型 列) const override;
    std::int64_t 取整数(列类型 列) const override;
    std::string_view 取文本(列类型 列) const override;
    double 取浮点(列类型 列) const override;
    bool 是空值(列类型 列) const override;
    std::int64_t 取时间秒(列类型 列) const override;
    int 文件内容读取动作() const override;
    // 库内原始 1601 起 UTC 秒（旧源 rg_QiuZhi_QuShuZiLieZhi(8/9/10) 口径）：
    // SUM/AVG/GROUP BY 键/DISTINCT 键/子查询值 全按原始值；比较端仍用 取时间秒(1970)。
    std::int64_t 取时间原始秒(列类型 列) const;
    // P0-17：时间列输出口径 = 13 位 Unix 毫秒（旧源 数据库时间戳到毫秒）
    std::int64_t 取时间毫秒(列类型 列) const;
    std::uint64_t 取文本特征(列类型 列, bool 不区分大小写) const override;
    bool 路径组件是否匹配(列类型 列, std::string_view 模式,
                          std::uint32_t 掩码) const override;
    // AnyParent 是多值列（旧源 数据库_取路径数组：自身名 + 全部祖先），
    // 普通文本列默认把 取文本 的值交给回调。
    void 遍历文本(列类型 列, const std::function<void(std::string_view)> &回调) const override;

    // 单列 GROUP BY 的底层整数键（旧源 SQL字段:245/270）：
    // FName=文件名索引，ParentName/ParentPath=父目录ID，RootDir=根行ID；
    // 数字列直接取数值；不支持返回 -1。
    std::int64_t 取整数分组键(列类型 列) const;
    // 路径树：ParentPath 的组键是父目录行号，再取它的父行号就是该组的父组键。
    // 并行分组时每个新组只查一次，替代宿主对 58 万组再做一遍串行 ParentIds。
    std::int32_t 取父目录行号(std::int32_t 文件ID) const noexcept {
        return 文件ID >= 0 ? m_库.取父索引(文件ID) : -1;
    }
    // 把底层整数键还原为分组输出文本（旧源 :301）。
    // 叶名模式只用于路径树：ParentPath 组键直接取目录名池，避免为 58 万组各拼一条完整路径；
    // 根目录（父索引 -1）仍回完整路径，UNC/盘根显示不变。默认 false = 旧完整路径口径。
    std::string 取整数分组键文本(std::int64_t 键, 列类型 列, bool 叶名 = false) const;
    // 父路径叶名专用：直接回名字池记录里的 NUL 结尾 UTF-8 指针（地址稳定，零拷贝）。
    // 其他列/根目录/无效槽回 nullptr，调用方自行回落字符串接口。
    const char* 取整数分组键文本指针(std::int64_t 键, 列类型 列, bool 叶名) const;

private:
    std::int32_t 取父(std::int32_t ID) const noexcept;
    std::int32_t 根ID() const noexcept;
    std::string_view 自身名() const;
    std::string_view 扩展名() const;
    std::string_view 主文件名() const;
    const std::string &父路径() const;
    const std::string &文件路径() const;
    const std::string &父名称() const;
    const std::string &根名称() const;
    std::int64_t 层数() const;
    void 建立路径段缓存() const;
    std::int64_t 统计子项(列类型 列) const;
    std::int64_t 统计子项_遍历(std::int32_t 目录ID, int 统计模式, int 递归深度) const;

    void 建立缓存() const;

    const 存储::数据库内存 &m_库;
    const 存储::名字池 &m_名字池;
    const 存储::文件读取限制 *m_读取限制 = nullptr;
    const 存储::别名表 *m_别名表 = nullptr;
    const 索引::父目录子链索引 *m_子链 = nullptr;
    const 存储::自定义字段集 *m_自定义字段 = nullptr;
    const 存储::自定义字段集::字段 *取自定义字段(列类型 列) const noexcept;
    const 筛选器::文件筛选器 *m_筛选器 = nullptr;
    std::function<bool()> m_取消;
    std::int32_t m_ID = -1;

    // 文件内容虚拟字段：按 ID 缓存一份正文，置ID 时失效；无读取限制时返回空。
    mutable std::string m_文件内容;
    mutable std::int32_t m_内容缓存ID = -2;
    mutable bool m_内容缓存有效 = false;
    std::function<int(std::int32_t, std::string_view, std::int64_t)> m_内容读取回调;
    mutable std::int32_t m_内容动作ID = -2;
    mutable int m_内容动作 = 0;
    // 仅当 FileContent 按“内容条件”求值过（文件内容读取动作 被调用）才允许触发读取后回调；
    // 纯 SELECT FileContent 投影不触发，与 BEFORE_READ_CONTENT 的覆盖面保持一致。
    mutable std::int32_t m_内容谓词判定ID = -2;
    内容读取结果回调类型 m_内容读取结果回调;

    // AnyParent：自身名 + 父链名（顺序同旧源 数据库_取路径数组，由近到远）。
    mutable std::vector<std::string_view> m_路径段;
    mutable std::int32_t m_路径段ID = -2;
    // FileType 是文本列（用户可自定义类型名）；首次使用时按类型缓存 256 个名称，
// 配置修订号变化时刷新。惰性堆分配避免无筛选器的临时行对象背 8KB 成员。
    struct 类型名称缓存 {
        std::array<std::string, 256> 表;
        std::uint64_t 修订号 = ~std::uint64_t{0};
    };
    mutable std::unique_ptr<类型名称缓存> m_文件类型名缓存;

    // P0-11 Fattr 文本列：旧源 数据库类型:74-160 复制属性文本（A/S/H/R/D/I/O/T/P/C/E/V/N/U/L/G
    // 依序拼接、无分隔符、UTF-8）；按 ID/属性值缓存，避免逐行分配。
    mutable std::string m_属性文本;
    mutable std::int32_t m_属性文本ID = -2;
    mutable std::int64_t m_属性文本值 = -1;

    // 取文本 返回 string_view，必须指向成员缓冲（拼接类列）
    mutable bool m_有缓存 = false;
    mutable std::int32_t m_缓存ID = -2;
    mutable std::string m_父路径;
    mutable std::string m_文件路径;
    mutable std::string m_父名称;
    mutable std::string m_根名称;
    mutable std::int64_t m_层数 = 0;

    // 相邻行路径复用：同一父目录的兄弟行直接沿用上一行的父路径；
    // 上一行是目录时，其整路径可直接作为当前子项的父路径。
    // 只缓存目录整路径，避免给 4.7M 个文件行都拷一份路径。
    mutable std::int32_t m_缓存父ID = -2;
    mutable std::int32_t m_缓存上一行ID = -2;
    mutable bool m_缓存上一行是目录 = false;
    mutable std::int64_t m_缓存上一行层数 = 0;
    mutable std::string_view m_缓存上一行名;
    mutable std::string m_缓存上一行路径;
    mutable std::string m_缓存上一行根名称;

    // RootDir 专用轻量缓存：只回溯根名，不构造父路径/整路径（根目录过滤常是全表扫描，
    // 原实现走 建立缓存 会为每行拼两条完整路径）。同一父目录的根名按父 ID 复用。
    mutable std::int32_t m_轻根名父ID = -2;
    mutable std::string m_轻根名;
    // Depth 专用轻量缓存：只数父链条数，不拼路径；同一父行深度按父 ID 复用。
    mutable std::int32_t m_轻层数父ID = -2;
    mutable std::int64_t m_轻层数 = 0;

    // 路径特征/分段预筛的父侧缓存：同一父目录下连续扫描时，父链特征与父段命中可复用。
    mutable std::int32_t m_缓存特征父ID = -2;
    mutable bool m_有父路径特征 = false;
    mutable std::uint64_t m_缓存父路径特征 = 0;
    mutable std::int32_t m_缓存组件父ID = -2;
    mutable bool m_有组件缓存 = false;
    mutable bool m_缓存组件父命中 = false;
    mutable std::uint32_t m_缓存组件掩码 = 0;
    mutable std::string m_缓存组件模式;
};

}  // namespace 迅捷搜::SQL
