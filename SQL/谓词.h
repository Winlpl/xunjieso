// SQL/谓词.h
// 旧源：SQL/SQL字段:1105-1135（列类型枚举）+ :9-126（列名到类型）+ SQL编译（AST → 表达式）
// 职责：把 libpg_query 的 JSON AST 编译成可求值的谓词树；求值只需一个「行取值」视图，
//       不依赖存储层，便于在搜索循环里按行调用。
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// 查询层 JSON 值（前向声明；完整定义在 公共/JSON读取.h）
namespace 迅捷搜::公共 {
struct JSON值;
}  // namespace 迅捷搜::公共

namespace 迅捷搜::匹配 {
class 正则引擎;
}

namespace 迅捷搜::存储 {
class 自定义字段集;
}

namespace 迅捷搜::SQL {

// 旧源 SQL/SQL字段:1105-1135（值顺序与旧源逐项一致，勿改）
enum class 列类型 : std::int32_t {
    未知 = 0,
    是否为目录 = 1,
    文件类型 = 2,
    文件名 = 3,
    父名称 = 4,
    任何父名称 = 5,
    父路径 = 6,
    文件大小 = 7,
    修改时间 = 8,
    创建时间 = 9,
    访问时间 = 10,
    文件评分 = 11,
    扩展名 = 12,
    文件路径 = 13,
    ID = 14,
    父目录ID = 15,
    文件属性 = 16,
    别名 = 17,
    文件内容 = 18,
    文件编号 = 19,
    根目录 = 20,
    主文件名 = 21,
    层数 = 22,
    子树文件数 = 23,
    子树目录数 = 24,
    子树条目数 = 25,
    直接子文件数 = 26,
    直接子目录数 = 27,
    统计列 = 28,
};
constexpr std::int32_t 列类型总数 = 29;

// 自定义字段动态列：编译期把字段目录查出的字段编码成合成列号（基址 + 代号*16 + 类型）。
// 合成列不落计划文件、不写盘；字段代号由 自定义字段集 分配且重命名后保持稳定。
inline constexpr std::int32_t 自定义列基址 = 1000;
inline constexpr std::int32_t 自定义列步长 = 16;
inline bool 是自定义列(列类型 列) noexcept {
    return static_cast<std::int32_t>(列) >= 自定义列基址;
}
inline 列类型 合成自定义列(int 代号, std::int32_t 类型) noexcept {
    return static_cast<列类型>(自定义列基址 + 代号 * 自定义列步长 + 类型);
}
inline int 自定义列代号(列类型 列) noexcept {
    return (static_cast<std::int32_t>(列) - 自定义列基址) / 自定义列步长;
}
inline std::int32_t 自定义列类型值(列类型 列) noexcept {
    return (static_cast<std::int32_t>(列) - 自定义列基址) % 自定义列步长;
}

// 编译期自定义字段目录解析作用域：只在单线程解析 AST 期间有效；
// 查未知列名时回落到当前目录里的字段（名称不区分大小写）。未设置时行为与旧版一致。
void 设置自定义字段解析目录(const 存储::自定义字段集 *目录);
const 存储::自定义字段集 *当前自定义字段解析目录() noexcept;

// 旧源 SQL字段:9-126：英文名与中文名双别名、大小写不敏感；未识别返回 未知
列类型 列名到类型(std::string_view 列名);
// 旧源 SQL字段:128-：反向映射，未知返回空
std::string_view 列类型到列名(列类型 列);

bool 是否文本列(列类型 列);  // FName / ParentName / AnyParent / ParentPath / Path / Ext / Alias / FileContent / RootDir / FNameNoExt + 自定义文本字段
bool 是否时间列(列类型 列);  // ModTime / CreateTime / AccessTime + 自定义 DATE/TIME/DATETIME 字段
// 自定义时间字段的 SQL 比较按存储原单位进行（DATE=1970 起天数，TIME=当天毫秒，DATETIME=UTC Unix 毫秒），
// 文本字面量按同一单位解析，避免与内置时间列的 1970 秒域互相串味。
bool 是自定义时间列(列类型 列) noexcept;
bool 解析自定义时间文本(列类型 列, std::string_view 文本, std::int64_t &值) noexcept;
bool 是否整数列(列类型 列);  // 其余（IsDir / FileType / Size / Score / ID / ParentID / Fattr / FileNumber / Depth / 统计列）
bool 是否浮点列(列类型 列);  // 自定义 FLOAT / DOUBLE 字段

// 聚合函数与聚合项放在谓词层：HAVING 的谓词树叶子需要引用聚合值，GROUP BY/执行层也共用
// 这一份定义（旧源 SQL数据类型:448-456：COUNT/SUM/AVG/MIN/MAX/COUNT_DISTINCT）。
enum class 聚合函数 : std::uint8_t {
    无, 计数, 求和, 平均, 最小, 最大,
    最大长度, 最小长度, 最大长度文件, 最小长度文件
};

struct 谓词;

struct 聚合项 {
    聚合函数 函数 = 聚合函数::无;
    列类型 目标列 = 列类型::未知;
    bool 目标为星号 = false;  // count(*)
    bool 是否DISTINCT = false;
    std::shared_ptr<谓词> 过滤条件;  // FILTER (WHERE ...)：逐行先判条件，命中才累加
    std::string 别名;  // AS 别名；缺省用函数名
    int 位置 = -1;     // AST location（字节偏移）
};

enum class 比较运算 : std::uint8_t {
    等于,
    不等于,
    小于,
    小于等于,
    大于,
    大于等于,
    模糊匹配,              // LIKE（区分大小写，PG 语义）
    模糊匹配不区分大小写,  // ILIKE
    正则匹配,              // ~
    正则匹配不区分大小写,  // ~*
    正则不匹配,            // !~
    正则不匹配不区分大小写, // !~*
};

// WHERE 左侧标量函数（旧源 SQL查询:1101-1502 的一段；无=裸列）
enum class 谓词标量函数 : std::uint8_t {
    无,
    小写,
    大写,
    MD5,
    长度,
    字节长度,
    子串,
    合并空,
    空值如果相等,
    类型转换,
    条件,
};

enum class 谓词类型 : std::uint8_t {
    恒真,
    恒假,
    与,
    或,
    非,
    比较,
    空测试,
    范围,  // BETWEEN
    集合,  // IN
    存在子查询,  // EXISTS (SELECT ...)（旧源 SQL表达式节点类型.EXISTS子查询）
    集合子查询,  // x IN / NOT IN (SELECT ...)（旧源 .IN子查询）
    任意子查询,  // x op ANY / ALL (SELECT ...)（旧源 .ANY_ALL子查询）
};

struct 常量值 {
    bool 是文本 = false;
    bool 是空值 = false;
    std::int64_t 整数 = 0;
    bool 是浮点 = false;
    double 浮点 = 0.0;
    std::string 文本;
};

// 文本特征64：逐字符 OR 累积的字符存在位图，只作 LIKE/ILIKE 的必要条件。
// 32..95 的 ASCII 精确占一位（0..63），其余字节（中文/控制字符/DEL）合并到 bit63；
// 命中位图只说明「这些字符都可能出现」，仍必须走完整通配匹配。
inline std::uint64_t 文本特征位(unsigned char 字符, bool 不区分大小写 = false) noexcept {
    if (不区分大小写 && 字符 >= 'A' && 字符 <= 'Z') {
        字符 = static_cast<unsigned char>(字符 + ('a' - 'A'));
    }
    if (字符 >= 32 && 字符 < 96) {
        return std::uint64_t{1} << (字符 - 32);
    }
    return std::uint64_t{1} << 63;
}

inline void 累积文本特征(std::uint64_t &特征, std::string_view 文本,
                         bool 不区分大小写 = false) noexcept {
    for (const unsigned char 字符 : 文本) {
        特征 |= 文本特征位(字符, 不区分大小写);
    }
}

// 谓词节点。子节点用 vector 承载（C++17 起 vector 支持不完整类型，与 公共/JSON读取.h 同模式）
struct 谓词 {
    谓词类型 类型 = 谓词类型::恒真;
    列类型 列 = 列类型::未知;
    // 编译期缓存列类别：全表扫描每行都要判定文本/时间，避免重复走 是否文本列/是否时间列 函数。
    bool 列是文本 = false;
    bool 列是时间 = false;
    // HAVING 的聚合叶子：比较左/右操作数可以是聚合值而不是行内列。
    // 编译期只记聚合项，索引由聚合计划在绑定阶段回填（见 聚合.cpp 的 绑定HAVING聚合）。
    bool 是聚合 = false;
    聚合项 聚合;
    int 聚合索引 = -1;
    bool 右是聚合 = false;
    聚合项 右聚合;
    int 右聚合索引 = -1;
    // 旧源 SQL查询:1041-1085 列对列比较：节点.右列类型。
    // 目前只承载 AEXPR_OP 的普通比较（AnyParent 与文本列按路径段逐段比）。
    列类型 右列 = 列类型::未知;
    bool 右列有效 = false;
    比较运算 运算 = 比较运算::等于;
    谓词标量函数 函数 = 谓词标量函数::无;  // 比较左侧的 LOWER/UPPER/MD5/LENGTH/OCTET_LENGTH/SUBSTRING/COALESCE/NULLIF
    std::int64_t 参数1 = 0;                  // SUBSTRING 字节起点（0 基）/DATE_TRUNC 单位
    std::int64_t 参数2 = 0;                  // SUBSTRING 长度（<0=到文尾；>=0=显式长度）
    std::string 参数文本;                     // COALESCE/NULLIF 的常量参数
    列类型 参数列 = 列类型::未知;              // P2-36：COALESCE 第二参数为列引用时的回退列
    bool 参数列有效 = false;
    std::shared_ptr<谓词> 子条件;             // CASE WHEN 的条件（NULLIF/COALESCE 不用）
    std::string 另一文本;                     // CASE 的 ELSE 常量
    常量值 常量;
    std::shared_ptr<迅捷搜::匹配::正则引擎> 正则;  // ~ / ~* 编译产物，树拷贝只共享指针
    std::vector<常量值> 常量列表;  // IN / BETWEEN 的常量
    // 文本 IN 常量的编译期排序副本：全表扫描每行用二分（log N 次比较）替代线性 N 次比较。
    // 只在编译期建一次，并行求值期只读；不存指针（二分直接读当前向量），无 SSO 搬迁悬垂。
    std::vector<std::string> 文本IN有序;
    bool 空测试类型为空 = true;    // IS NULL = 真；IS NOT NULL = 假
    // 范围谓词（编译期把同一列的 >= 下界 AND < 上界 融合成一个节点）：
    // 每行只取一次列值，避免两个比较节点各自读列/走一遍比较分支。
    bool 范围有下界 = false;
    bool 范围有上界 = false;
    bool 范围含下界 = true;  // false = 严格大于下界
    bool 范围含上界 = true;  // false = 严格小于上界
    std::uint64_t 常量特征 = 0;    // LIKE/ILIKE 常量字面量的字符存在位图（0=不过滤）
    std::string 通配模式;           // LIKE/ILIKE 编译期转好的通配模式（热路径不再逐行分配）
    std::uint32_t 通配掩码 = 0;
    bool 路径组件模式有效 = false;  // Path/ParentPath LIKE '%字面量%'：可先按路径段匹配
    std::vector<谓词> 子;          // 与/或 的 args；非 恒为 1 个

    // ── 子查询（旧源 SQL查询:2354-2620 求值EXISTS/IN/ANY_ALL）──
    // 只支持非相关子查询：子查询 FROM 必须是单个无别名 alltable（编译期拒绝），
    // 子查询的 WHERE 编译进 子条件，执行前单线程物化一次结果值集，TBB 并行期只读。
    列类型 子查询目标列 = 列类型::未知;   // IN/ANY/ALL 的 SELECT 目标列；EXISTS 不用
    bool 子查询否定 = false;              // NOT IN
    bool 子查询ALL = false;               // ALL 语义（空集为真）；false=ANY（空集为假）
    bool 子查询已物化 = false;
    bool 子查询目标为文本 = false;
    bool 子查询目标为浮点 = false;
    bool 子查询含空值 = false;          // 子查询目标列至少有一行 NULL（三值逻辑用）
    bool 子查询存在为真 = false;       // EXISTS 物化：内层是否至少一行
    std::vector<std::int64_t> 子查询整数集;  // 已排序去重；IN/ANY/ALL 用
    std::vector<double> 子查询浮点集;        // 已排序去重；目标列为单/双精度时用
    std::vector<std::string> 子查询文本集;   // 已排序去重
};

// 行取值视图：搜索循环按行实现
struct 行取值 {
    virtual ~行取值() = default;
    virtual bool 取布尔(列类型 列) const = 0;
    virtual std::int64_t 取整数(列类型 列) const = 0;
    virtual std::string_view 取文本(列类型 列) const = 0;
    virtual double 取浮点(列类型 列) const { return static_cast<double>(取整数(列)); }
    // 自定义字段无值=SQL NULL；库内固有列没有 NULL 概念（默认 false）。
    virtual bool 是空值(列类型) const { return false; }
    // 时间列的行值统一为「1970 起的秒」（朴素 UTC）；默认退化到取整数
    virtual std::int64_t 取时间秒(列类型 列) const { return 取整数(列); }
    // 库内原始时间（1601 起秒）：GROUP BY DATE_TRUNC / 时间常量比较沿用旧源口径
    virtual std::int64_t 取时间原始秒(列类型 列) const { return 取整数(列); }
    // LIKE 前置字符位图；默认全 0 位放行，实现可对路径列零拷贝沿父链累积特征。
    virtual std::uint64_t 取文本特征(列类型, bool) const { return ~std::uint64_t{0}; }
    // Path/ParentPath LIKE '%字面量%' 的路径段预筛：默认放行，实现可逐段匹配名字而不拼整路径。
    virtual bool 路径组件是否匹配(列类型, std::string_view, std::uint32_t) const { return true; }
    // 多值文本列（AnyParent）逐值回调；普通列默认只回调 取文本 的单值。
    virtual void 遍历文本(列类型 列, const std::function<void(std::string_view)> &回调) const {
        回调(取文本(列));
    }
    // 即将读取文件内容回调决议（0=默认; 1=禁止读取不命中; 2=跳过黑白名单; 3=无条件命中）。
    // 只在求值引用 FileContent 的内容条件前调用；普通行取值默认无回调返回 0。
    virtual int 文件内容读取动作() const { return 0; }
};

// 编译：libpg_query 的 JSON AST → 谓词树。
// 成功返回非空（WHERE 缺失时为「恒真」）；失败返回 nullptr 并回填错误与字节位置（-1=无位置）。
// 旧源语义：不支持的构造必须报错，不能静默放行（否则 SQL 结果会多出不该出现的行）。
std::unique_ptr<谓词> 编译WHERE(std::string_view ASTJSON, std::string &错误, int &错误字节位置);

// 已持有解析后的 AST JSON 根节点时的直通版（装配层一次 解析SQL 喂三处，免重复解析）。
std::unique_ptr<谓词> 编译WHERE_自AST(const 公共::JSON值 &AST根, std::string &错误,
                                      int &错误字节位置);

// 直接用 AST 的 whereClause 节点编译（供集合操作的左右子树使用；节点为整棵 SelectStmt 的 whereClause）
std::unique_ptr<谓词> 编译WHERE节点(const 公共::JSON值 &节点, std::string &错误,
                                   int &错误字节位置);

// 编译 HAVING：与 WHERE 共用同一套谓词树，额外允许比较操作数是聚合函数
// （COUNT/SUM/AVG/MIN/MAX，可带 DISTINCT）。聚合的索引由聚合计划绑定阶段回填。
std::unique_ptr<谓词> 编译HAVING节点(const 公共::JSON值 &节点, std::string &错误,
                                    int &错误字节位置);

class 聚合累加器;

// 求值：组累加器非空时，HAVING 的聚合叶子从该数组取值（下标由聚合计划绑定）；
// 普通 WHERE 传 nullptr 即可。
bool 求值(const 谓词 &条件, const 行取值 &行,
          const std::vector<聚合累加器> *组累加器 = nullptr);

// 时间常量文本 → 1970 起秒（`YYYY-MM-DD` / `YYYY-MM-DD HH:MM:SS` / `YYYY/MM/DD`，朴素 UTC）。
// 解析失败返回 false。
bool 解析时间秒(std::string_view 文本, std::int64_t &秒);

}  // namespace 迅捷搜::SQL
