// 引擎缺陷回归测试（2026-11-28）
// 覆盖三条已实测缺陷：
//   1) GROUP BY ParentName / ParentPath 用名字池成员数限制行 ID 键 → 父行 ID ≥ 成员数的行被丢；
//   2) LIKE 的 \* / \? 转义被当成通配符；
//   3) DISTINCT 多文本列用裸 0x01 拼接键 → 列值含 0x01 时不同组合碰撞。
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "../查询/搜索参数.h"
#include "../查询/SQL执行.h"
#include "../SQL/SQL输出.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../存储/字段表.h"
#include "../筛选器/文件筛选器.h"
#include "../SQL/数据库行取值.h"

using namespace 迅捷搜;
using namespace 迅捷搜::查询;

namespace {

int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    if (!条件) {
        std::printf("[失败] %s\n", 说明);
        ++g_失败;
    }
}

struct 结果 {
    bool 成功 = false;
    std::size_t 组数 = 0;
    std::size_t 行数 = 0;
    std::vector<std::string> 首列文本;
    std::vector<std::int64_t> 首列整数;
    std::vector<std::int64_t> 第二列整数;
    std::string 错误;
};

结果 执行(存储::数据库内存& 内存, 存储::名字池& 名字,
            const std::vector<std::int32_t>& 候选, const std::string& SQL文本,
            const 筛选器::文件筛选器* 筛选器 = nullptr) {
    结果 出;
    搜索设置 设置;
    SQL执行环境 环境;
    环境.库 = &内存;
    环境.名字池 = &名字;
    环境.筛选器 = 筛选器;
    并行搜索参数 参数;
    初始化输入 装配输入;
    装配输入.搜索内容 = SQL文本;
    装配输入.设置 = &设置;
    装配输入.指定类型 = 搜索类型::SQL语句;
    if (!参数.初始化(装配输入, 出.错误)) return 出;
    std::vector<std::int32_t> 返回;
    SQL::SQL输出列表 输出;
    出.成功 = 查询SQL语句(参数, 环境, 候选, 返回, 输出, 出.错误);
    出.组数 = 输出.分组数组.size();
    出.行数 = 返回.size();
    if (!输出.字段值数组.empty()) {
        const auto& 值 = 输出.字段值数组[0];
        出.行数 = 值.size();
        for (const auto& 项 : 值) {
            if (const auto* 文本 = std::get_if<std::string>(&项)) {
                出.首列文本.push_back(*文本);
            } else if (const auto* 长 = std::get_if<std::int64_t>(&项)) {
                出.首列整数.push_back(*长);
            } else if (const auto* 短 = std::get_if<std::int32_t>(&项)) {
                出.首列整数.push_back(*短);
            }
        }
    }
    if (输出.字段值数组.size() > 1) {
        for (const auto& 项 : 输出.字段值数组[1]) {
            if (const auto* 长 = std::get_if<std::int64_t>(&项)) {
                出.第二列整数.push_back(*长);
            } else if (const auto* 短 = std::get_if<std::int32_t>(&项)) {
                出.第二列整数.push_back(*短);
            }
        }
    }
    if (!输出.分组数组.empty()) {
        出.首列文本.clear();
        for (const auto& 组 : 输出.分组数组) {
            出.首列文本.push_back(std::string(组.键文本视图()));
        }
    }
    return 出;
}

void 测试分组键不丢行() {
    // 名字池只有 3 个名字，但父行 ID = 5（≥ 3）：修复前 6 行会被整行丢掉。
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件编号", 存储::字段数据类型::长整数, 8);
    表.添加("文件大小", 存储::字段数据类型::整数, 6);
    表.添加("文件评分", 存储::字段数据类型::整数, 2);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("root");
    名字.新建("a.txt");
    名字.新建("b.txt");
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 6; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::size_t>(i % 3));
        内存.写字段(ID, "文件大小", 100 + i);
        内存.写字段(ID, "文件评分", i);
        内存.写字段(ID, "父索引", 5);  // 全部挂在行 5 下（行 5 自引用为根）
        候选.push_back(ID);
    }
    for (const char* SQL : {"SELECT ParentName, COUNT(*) FROM alltable GROUP BY ParentName",
                            "SELECT ParentPath, COUNT(*) FROM alltable GROUP BY ParentPath"}) {
        结果 出 = 执行(内存, 名字, 候选, SQL);
        断言(出.成功, "分组查询执行成功");
        断言(出.组数 == 1, "父行 ID ≥ 名字池成员数时分组必须保留（修复前为 0）");
        断言(出.行数 == 6, "6 个成员都要输出");
        if (出.组数 == 1 && !出.首列文本.empty()) {
            std::printf("[分组] %s → 组数=%zu 文本=%s\n", SQL, 出.组数,
                        出.首列文本[0].c_str());
        }
    }
}

void 测试Like转义() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件编号", 存储::字段数据类型::长整数, 8);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("a*b");
    名字.新建("axxb");
    std::vector<std::int32_t> 候选;
    for (std::size_t i = 0; i < 2; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    结果 出 = 执行(内存, 名字, 候选, "SELECT FName FROM alltable WHERE FName LIKE 'a\\*b'");
    断言(出.成功, "LIKE 查询执行成功");
    断言(出.行数 == 1, "LIKE 'a\\*b' 只应命中字面 a*b（修复前会连 axxb 一起命中）");
    if (出.行数 == 1 && !出.首列文本.empty()) {
        std::printf("[LIKE] 命中=%s\n", 出.首列文本[0].c_str());
    }
}

// SQL-008：LOWER/UPPER + LIKE 快速路径必须与旧“先 ASCII 折叠整串再匹配”完全同口径：
// 大小写模式、_/% 与转义、空结果，以及非 ASCII 字节不做 Unicode 大小写折叠。
void 测试Like大小写快路径() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    const char* 文件名[] = {"Alpha.TXT", "beta.txt", "a_b.txt", "a%b.txt",
                           "\xC3\x84rger.txt",  // Ärger.txt
                           "\xC3\xA4rger.txt"}; // ärger.txt
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 6; ++i) {
        名字.新建(文件名[i]);
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    auto 行数 = [&](const std::string& 条件, const char* SQL文本) -> std::size_t {
        const 结果 出 = 执行(内存, 名字, 候选, SQL文本);
        断言(出.成功, 条件.c_str());
        return 出.行数;
    };
    断言(行数("LOWER LIKE 大写模式", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE 'alpha%'") == 1,
         "SQL-008 LOWER LIKE 大写模式只命中 Alpha.TXT");
    断言(行数("UPPER LIKE 小写文件", "SELECT FName FROM alltable WHERE UPPER(FName) LIKE '%TXT'") == 6,
         "SQL-008 UPPER LIKE 全部 6 个 .txt 文件名经 ASCII 大写后均命中 %TXT");
    断言(行数("LIKE 转义下划线", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE 'a\\_b%'") == 1,
         "SQL-008 LOWER LIKE 转义下划线只命中 a_b.txt");
    断言(行数("LIKE 百分号通配", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE 'a%b.txt'") == 2,
         "SQL-008 LOWER LIKE % 通配命中 a_b.txt 与 a%b.txt");
    断言(行数("非 ASCII 不做 Unicode 小写", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%\xC3\xA4%'") == 1,
         "SQL-008 LOWER LIKE 非 ASCII 仅保留原字节匹配 ärger.txt");
    断言(行数("非 ASCII 大写保留", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%\xC3\x84%'") == 1,
         "SQL-008 LOWER LIKE 非 ASCII 大写 Ärger.txt 不被折叠为小写");
    断言(行数("空结果", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE 'zzz%'") == 0,
         "SQL-008 LOWER LIKE 无匹配返回空");
    // P1 纯 ASCII 后缀快路径：单/多前导 %、大小写混合模式、非 ASCII 前缀都必须与通配器同结果；
    // 带 _ 的模式（编译成 ?）必须回退通配器。
    断言(行数("后缀快路径 大小写混合", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%.tXt'") == 6,
         "SQL-008 LOWER LIKE '%.tXt' 按 ASCII 折大小写命中全部 .txt/.TXT");
    断言(行数("后缀快路径 多前导百分号", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%%txt'") == 6,
         "SQL-008 多个前导 % 等价于任意前缀 + 后缀");
    断言(行数("后缀快路径 非 ASCII 前缀", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%rger.txt'") == 2,
         "SQL-008 非 ASCII 前缀文件名 + 纯 ASCII 后缀快路径命中 Ärger/ärger");
    断言(行数("问号模式回退", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%a?b.txt'") == 2,
         "SQL-008 模式含 ? 后缀时回退通配器，命中 a_b.txt 与 a%b.txt");
    断言(行数("下划线模式回退", "SELECT FName FROM alltable WHERE LOWER(FName) LIKE '%a_b.txt'") == 2,
         "SQL-008 模式含 _ 转成 ? 后回退通配器，命中 a_b.txt 与 a%b.txt");
}

void 测试Distinct键碰撞() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件编号", 存储::字段数据类型::长整数, 8);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    // A: FNameNoExt="x",   Ext="y\x01z"  → 文件名 "x.y\x01z"
    // B: FNameNoExt="x\x01y", Ext="z"    → 文件名 "x\x01y.z"
    // 旧裸拼接键 A="x\x01y\x01z\x01"，B 同键 → 误去重成 1 行。
    名字.新建("x.y" "\x01" "z");
    名字.新建("x" "\x01" "y.z");
    std::vector<std::int32_t> 候选;
    for (std::size_t i = 0; i < 2; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    结果 出 = 执行(内存, 名字, 候选, "SELECT DISTINCT FNameNoExt, Ext FROM alltable");
    断言(出.成功, "DISTINCT 查询执行成功");
    断言(出.行数 == 2, "两个不同文本组合不能被裸 0x01 键误去重");
    std::printf("[DISTINCT] 输出行数=%zu（应为 2）\n", 出.行数);
}

// SQL-001：schema 前缀的聚合函数名（pg_catalog.count）必须与裸 count 同一口径。
void 测试Schema前缀聚合名() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件大小", 存储::字段数据类型::整数, 6);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("aa1");
    名字.新建("aa2");
    名字.新建("bb1");
    名字.新建("bb2");
    名字.新建("cc1");
    名字.新建("cc2");
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 6; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        内存.写字段(ID, "文件大小", 100 + (i / 2) * 100);
        候选.push_back(ID);
    }
    const 结果 裸 = 执行(
        内存, 名字, 候选,
        "SELECT Size FROM alltable GROUP BY Size HAVING count(*) > 1");
    const 结果 模式 = 执行(
        内存, 名字, 候选,
        "SELECT Size FROM alltable GROUP BY Size HAVING pg_catalog.count(*) > 1");
    const 结果 纯聚合 = 执行(
        内存, 名字, 候选, "SELECT pg_catalog.count(*) FROM alltable");
    const 结果 裸纯聚合 = 执行(
        内存, 名字, 候选, "SELECT count(*) FROM alltable");
    const 结果 排序 = 执行(
        内存, 名字, 候选,
        "SELECT Size, count(*) FROM alltable GROUP BY Size "
        "ORDER BY pg_catalog.count(*) DESC");
    断言(裸.成功 && 模式.成功, "SQL-001 两种 HAVING 写法都能执行");
    断言(裸.组数 == 3 && 裸.行数 == 6, "SQL-001 裸 count(*) 返回 3 组 6 行");
    断言(模式.组数 == 裸.组数 && 模式.行数 == 裸.行数,
         "SQL-001 pg_catalog.count(*) 与裸 count(*) 组数/行数一致");
    断言(纯聚合.成功 && 裸纯聚合.成功 && 纯聚合.行数 == 裸纯聚合.行数,
         "SQL-001 SELECT pg_catalog.count(*) 与裸 count(*) 一致");
    断言(排序.成功 && 排序.组数 == 3 && 排序.行数 == 6,
         "SQL-001 ORDER BY pg_catalog.count(*) 可执行");
    std::printf("[SQL-001] 裸=%zu/%zu 模式=%zu/%zu\n", 裸.组数, 裸.行数,
                模式.组数, 模式.行数);
}

// SQL-002：SUBSTRING 的零值起点常量不能被聚合表达式路径误判为“不是整数常量”。
void 测试零值常量分组() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("aa1");
    名字.新建("aa2");
    名字.新建("bb1");
    std::vector<std::int32_t> 候选;
    for (std::size_t i = 0; i < 3; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    const 结果 零 = 执行(
        内存, 名字, 候选,
        "SELECT SUBSTRING(FName, 0, 2), COUNT(*) FROM alltable GROUP BY SUBSTRING(FName, 0, 2)");
    const 结果 一 = 执行(
        内存, 名字, 候选,
        "SELECT SUBSTRING(FName, 1, 2), COUNT(*) FROM alltable GROUP BY SUBSTRING(FName, 1, 2)");
    断言(零.成功 && 一.成功, "SQL-002 零值/一值起点都能执行");
    断言(零.组数 == 2 && 零.行数 == 3, "SQL-002 SUBSTRING(FName,0,2) 返回 2 组 3 行");
    断言(零.组数 == 一.组数 && 零.行数 == 一.行数,
         "SQL-002 零值起点与一值起点结果一致");
    std::printf("[SQL-002] 零=%zu/%zu 一=%zu/%zu\n", 零.组数, 零.行数,
                一.组数, 一.行数);
}

// SQL-003：GROUP BY 的裸单段列名可以引用 SELECT 输出别名。
void 测试分组别名() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("修改时间", 存储::字段数据类型::时间, 5);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    for (int i = 0; i < 6; ++i) 名字.新建("m" + std::to_string(i) + ".txt");
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 6; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        内存.写字段(ID, "修改时间", i < 3 ? 13411699200LL : 13414377600LL);
        候选.push_back(ID);
    }
    const 结果 别名 = 执行(
        内存, 名字, 候选,
        "SELECT DATE_TRUNC('month', ModTime) AS m, COUNT(*) AS c "
        "FROM alltable GROUP BY m");    const 结果 表达式 = 执行(
        内存, 名字, 候选,
        "SELECT DATE_TRUNC('month', ModTime) AS m, COUNT(*) AS c "
        "FROM alltable GROUP BY DATE_TRUNC('month', ModTime)");
    断言(别名.成功 && 表达式.成功, "SQL-003 别名/表达式两种 GROUP BY 都能执行");
    断言(别名.组数 == 2 && 别名.行数 == 6, "SQL-003 GROUP BY m 返回 2 组 6 行");
    断言(别名.组数 == 表达式.组数 && 别名.行数 == 表达式.行数,
         "SQL-003 GROUP BY m 与 GROUP BY DATE_TRUNC 结果一致");
    std::printf("[SQL-003] 别名=%zu/%zu 表达式=%zu/%zu\n", 别名.组数, 别名.行数,
                表达式.组数, 表达式.行数);
}

// SQL-004：DISTINCT 必须按标量函数输出值去重，而不是底层列原值。
void 测试Distinct标量函数() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("aa1");
    名字.新建("aa2");
    名字.新建("bb1");
    std::vector<std::int32_t> 候选;
    for (std::size_t i = 0; i < 3; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    const 结果 出 = 执行(
        内存, 名字, 候选,
        "SELECT DISTINCT SUBSTRING(FName, 1, 2) FROM alltable");
    断言(出.成功, "SQL-004 DISTINCT 标量函数执行成功");
    断言(出.行数 == 2, "SQL-004 aa1/aa2/bb1 的两位子串应去重为 2 行");
    std::printf("[SQL-004] 输出行数=%zu（应为 2）\n", 出.行数);
}

// SQL-005：普通列与 MIN/MAX(时间列) 输出统一 13 位 Unix 毫秒（P0-17 / D-250）。
void 测试时间列输出毫秒() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("修改时间", 存储::字段数据类型::时间, 5);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("a.txt");
    名字.新建("b.txt");
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 2; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(i));
        内存.写字段(ID, "父索引", -1);
        内存.写字段(ID, "修改时间", i == 0 ? 13404479486LL : 0LL);
        候选.push_back(ID);
    }
    const 结果 普通 = 执行(
        内存, 名字, 候选,
        "SELECT FName, ModTime FROM alltable WHERE FName = 'a.txt'");
    断言(普通.成功 && 普通.行数 == 1, "SQL-005 时间列普通查询 1 行");
    断言(普通.第二列整数.size() == 1 && 普通.第二列整数[0] == 1760005886000LL,
         "SQL-005 普通列时间输出 13 位 Unix 毫秒（不是 1601 原始秒 13404479486）");
    const 结果 零值 = 执行(
        内存, 名字, 候选,
        "SELECT ModTime FROM alltable WHERE FName = 'b.txt'");
    断言(零值.成功 && 零值.首列整数.size() == 1 && 零值.首列整数[0] == 0,
         "SQL-005 时间 0 哨兵保持输出 0");
    const 结果 最大 = 执行(
        内存, 名字, 候选,
        "SELECT MAX(ModTime) AS mx FROM alltable");
    断言(最大.成功 && 最大.首列整数.size() == 1 &&
             最大.首列整数[0] == 1760005886000LL,
         "SQL-005 MAX(时间列) 输出 13 位 Unix 毫秒");
    const 结果 最小 = 执行(
        内存, 名字, 候选,
        "SELECT MIN(ModTime) AS mn FROM alltable");
    断言(最小.成功 && 最小.首列整数.size() == 1 && 最小.首列整数[0] == 0,
         "SQL-005 MIN(时间列) 0 哨兵保持输出 0");
    std::printf("[SQL-005] 普通=%lld 最大=%lld\n",
                static_cast<long long>(普通.第二列整数.empty() ? -1 : 普通.第二列整数[0]),
                static_cast<long long>(最大.首列整数.empty() ? -1 : 最大.首列整数[0]));
}

// SQL-006：DISTINCT 单列整数快路径、键缓冲复用与 LIMIT/OFFSET 提前停止必须保持
// 「排序 → 去重 → 分页」语义：结果与不分页去重的前缀完全一致，ORDER BY + LIMIT、
// 变换投影、文本列和时间列都不能漏行或改变顺序。
void 测试Distinct分页提前停止() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件大小", 存储::字段数据类型::整数, 6);
    表.添加("修改时间", 存储::字段数据类型::时间, 5);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("a.txt");
    名字.新建("b.txt");
    名字.新建("c.pdf");
    const std::int32_t 名称槽[6] = {0, 1, 0, 2, 1, 0};
    const std::int32_t 大小[6] = {200, 100, 200, 300, 100, 200};
    const std::int32_t 类型[6] = {1, 2, 1, 3, 2, 1};
    const std::int64_t 时间[6] = {13404479486LL, 13404479487LL, 13404479486LL,
                                 13404479488LL, 13404479487LL, 13404479486LL};
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 6; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, 名称槽[i]);
        内存.写字段(ID, "文件类型", 类型[i]);
        内存.写字段(ID, "父索引", -1);
        内存.写字段(ID, "文件大小", 大小[i]);
        内存.写字段(ID, "修改时间", 时间[i]);
        候选.push_back(ID);
    }

    const 结果 全量 = 执行(内存, 名字, 候选, "SELECT DISTINCT Size FROM alltable");
    断言(全量.成功 && 全量.行数 == 3, "SQL-006 DISTINCT Size 全量 3 行");
    断言(全量.首列整数.size() == 3 && 全量.首列整数[0] == 200 &&
             全量.首列整数[1] == 100 && 全量.首列整数[2] == 300,
         "SQL-006 DISTINCT Size 保持首次出现顺序 200/100/300");

    const 结果 限2 = 执行(内存, 名字, 候选, "SELECT DISTINCT Size FROM alltable LIMIT 2");
    断言(限2.成功 && 限2.首列整数.size() == 2 && 限2.首列整数[0] == 200 &&
             限2.首列整数[1] == 100,
         "SQL-006 DISTINCT LIMIT 2 取前两个不同值");

    const 结果 偏移 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT Size FROM alltable LIMIT 2 OFFSET 1");
    断言(偏移.成功 && 偏移.首列整数.size() == 2 && 偏移.首列整数[0] == 100 &&
             偏移.首列整数[1] == 300,
         "SQL-006 DISTINCT LIMIT 2 OFFSET 1 需推进到 offset+limit 个不同值");

    const 结果 限零 = 执行(内存, 名字, 候选, "SELECT DISTINCT Size FROM alltable LIMIT 0");
    断言(限零.成功 && 限零.行数 == 0, "SQL-006 DISTINCT LIMIT 0 返回空");

    const 结果 限大 = 执行(内存, 名字, 候选, "SELECT DISTINCT Size FROM alltable LIMIT 10");
    断言(限大.成功 && 限大.行数 == 3, "SQL-006 LIMIT 大于去重结果数返回全部");

    const 结果 降序 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT Size FROM alltable ORDER BY Size DESC LIMIT 2");
    断言(降序.成功 && 降序.首列整数.size() == 2 && 降序.首列整数[0] == 300 &&
             降序.首列整数[1] == 200,
         "SQL-006 DISTINCT 排序后分页顺序 300/200");

    const 结果 多列 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT Size, ModTime FROM alltable LIMIT 2");
    断言(多列.成功 && 多列.首列整数.size() == 2 && 多列.首列整数[0] == 200 &&
             多列.首列整数[1] == 100,
         "SQL-006 多列 DISTINCT 提前停止首列顺序 200/100");
    断言(多列.第二列整数.size() == 2 && 多列.第二列整数[0] != 多列.第二列整数[1],
         "SQL-006 多列 DISTINCT 提前停止第二列两组时间值");

    const 结果 文件名 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT FName FROM alltable LIMIT 2");
    断言(文件名.成功 && 文件名.行数 == 2 && 文件名.首列文本.size() == 2 &&
             文件名.首列文本[0] == "a.txt" && 文件名.首列文本[1] == "b.txt",
         "SQL-006 DISTINCT FName 走名字槽键且顺序正确");

    const 结果 后缀 = 执行(内存, 名字, 候选, "SELECT DISTINCT Ext FROM alltable LIMIT 2");
    断言(后缀.成功 && 后缀.行数 == 2 && 后缀.首列文本.size() == 2 &&
             后缀.首列文本[0] == "txt" && 后缀.首列文本[1] == "pdf",
         "SQL-006 DISTINCT 文本列键缓冲复用结果正确");

    const 结果 时间列 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT ModTime FROM alltable LIMIT 2");
    断言(时间列.成功 && 时间列.行数 == 2 && 时间列.首列整数.size() == 2,
         "SQL-006 DISTINCT 时间列走整数快路径且限制生效");

    const 结果 变换 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT SUBSTRING(FName, 1, 1) FROM alltable LIMIT 2");
    断言(变换.成功 && 变换.行数 == 2 && 变换.首列文本.size() == 2 &&
             变换.首列文本[0] == "a" && 变换.首列文本[1] == "b",
         "SQL-006 DISTINCT 变换投影提前停止顺序正确");

    const 结果 全变换 = 执行(
        内存, 名字, 候选, "SELECT DISTINCT SUBSTRING(FName, 1, 1) FROM alltable");
    断言(全变换.成功 && 全变换.行数 == 3, "SQL-006 DISTINCT 变换投影全量 3 行");
    std::printf("[SQL-006] 全量=%zu 限2=%zu 偏移=%zu 多列=%zu\n",
                全量.行数, 限2.行数, 偏移.行数, 多列.行数);
}

// SQL-007：GROUP BY FileType 走类型字节规范键后，仍必须按筛选器展示名分组：
// 已配置类型各成一组、多个未配置类型合并为同一个“全部”组、空筛选器时保持 0 组；
// ORDER BY FileType 按展示文本排序，而不是按类型字节数值排序。
void 测试文件类型分组语义() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("a.txt");
    const std::uint8_t 类型[6] = {80, 97, 80, 60, 97, 80};
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 6; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, 0);
        内存.写字段(ID, "文件类型", 类型[i]);
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    筛选器::文件筛选器 筛选器;

    const 结果 分组 = 执行(
        内存, 名字, 候选, "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType", &筛选器);
    断言(分组.成功 && 分组.组数 == 3, "SQL-007 已配置类型分组为 3 组");
    断言(分组.首列文本.size() == 3 && 分组.首列文本[0] == "文档" &&
             分组.首列文本[1] == "视频" && 分组.首列文本[2] == "压缩包",
         "SQL-007 GROUP BY FileType 首次出现顺序与展示名一致");
    断言(分组.第二列整数.size() == 6 && 分组.第二列整数[0] == 3 &&
             分组.第二列整数[3] == 2 && 分组.第二列整数[5] == 1,
         "SQL-007 GROUP BY FileType 各组计数 3/2/1");

    const 结果 降序 = 执行(
        内存, 名字, 候选,
        "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType ORDER BY COUNT(*) DESC",
        &筛选器);
    断言(降序.成功 && 降序.首列文本.size() == 3 && 降序.首列文本[0] == "文档" &&
             降序.首列文本[1] == "视频" && 降序.首列文本[2] == "压缩包",
         "SQL-007 GROUP BY FileType ORDER BY COUNT DESC 顺序 3/2/1");

    const 结果 文本排序 = 执行(
        内存, 名字, 候选,
        "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType ORDER BY FileType",
        &筛选器);
    断言(文本排序.成功 && 文本排序.首列文本.size() == 3 &&
             文本排序.首列文本[0] == "压缩包" && 文本排序.首列文本[1] == "文档" &&
             文本排序.首列文本[2] == "视频",
         "SQL-007 GROUP BY FileType ORDER BY FileType 按展示文本排序");

    const 结果 无筛选器 = 执行(
        内存, 名字, 候选, "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType");
    断言(无筛选器.成功 && 无筛选器.组数 == 0,
         "SQL-007 空筛选器下 FileType 文本为空，分组保持 0 组");
    // 未配置类型 1/2/3 在默认筛选器里都展示为“全部”，必须合并为同一个文本组。
    for (int i = 0; i < 6; ++i) {
        内存.写字段(候选[static_cast<std::size_t>(i)], "文件类型",
                   static_cast<std::uint8_t>(i % 3 + 1));
    }
    const 结果 合并 = 执行(
        内存, 名字, 候选, "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType", &筛选器);
    断言(合并.成功 && 合并.组数 == 1 && 合并.首列文本.size() == 1 &&
             合并.首列文本[0] == "全部",
         "SQL-007 未配置类型共享展示名“全部”时合并为 1 组");
    断言(合并.第二列整数.size() >= 1 && 合并.第二列整数[0] == 6,
         "SQL-007 合并后的“全部”组计数为 6");
    // 筛选配置热更新后，同一个行取值缓存必须刷新类型名，不能继续返回旧名称。
    SQL::数据库行取值 行(内存, 名字, nullptr, nullptr, nullptr, &筛选器);
    行.置ID(候选[0]);
    内存.写字段(候选[0], "文件类型", static_cast<std::uint8_t>(80));
    断言(行.取文本(SQL::列类型::文件类型) == "文档", "SQL-007 行缓存初始类型名");
    断言(筛选器.从JSON(R"JSON([{"名称":"新文档","类型":80,"图标":"内置:TXT"}])JSON"),
         "SQL-007 筛选器热更新成功");
    断言(行.取文本(SQL::列类型::文件类型) == "新文档",
         "SQL-007 配置修订号变化后行缓存刷新类型名");

    // 两个不同的已配置类型字节使用同一展示名时，仍必须合并为一个文本组；
    // 分组规范键必须来自同一份类型名称快照。
    筛选器::文件筛选器 同名筛选器;
    断言(同名筛选器.从JSON(
             R"JSON([{"名称":"同名","类型":80},{"名称":"同名","类型":97},{"名称":"压缩","类型":60}])JSON"),
         "SQL-007 同名配置解析成功");
    const std::uint8_t 同名类型[6] = {80, 97, 80, 97, 60, 60};
    for (int i = 0; i < 6; ++i) {
        内存.写字段(候选[static_cast<std::size_t>(i)], "文件类型", 同名类型[i]);
    }
    const 结果 同名分组 = 执行(
        内存, 名字, 候选, "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType", &同名筛选器);
    断言(同名分组.成功 && 同名分组.组数 == 2 && 同名分组.首列文本.size() == 2 &&
             同名分组.首列文本[0] == "同名" && 同名分组.首列文本[1] == "压缩",
         "SQL-007 不同已配置类型共享展示名时合并为一个组");
    断言(同名分组.第二列整数.size() == 6 && 同名分组.第二列整数[0] == 4 &&
             同名分组.第二列整数[3] == 4 && 同名分组.第二列整数[4] == 2 &&
             同名分组.第二列整数[5] == 2,
         "SQL-007 同名合并组计数 4/2（逐成员展开：前 4 项=同名，后 2 项=压缩）");
    const 结果 同名排序 = 执行(
        内存, 名字, 候选,
        "SELECT FileType, COUNT(*) FROM alltable GROUP BY FileType ORDER BY FileType",
        &同名筛选器);
    断言(同名排序.成功 && 同名排序.首列文本.size() == 2 &&
             同名排序.首列文本[0] == "压缩" && 同名排序.首列文本[1] == "同名",
         "SQL-007 同名配置按展示文本排序（压缩 < 同名）");
    std::printf("[SQL-007] 分组组数=%zu 文本排序首项=%s\n", 分组.组数,
                分组.首列文本.empty() ? "" : 分组.首列文本[0].c_str());
}

// SQL-009：数据库行取值 FileType 缓存按筛选器修订号刷新，多线程并发取值与配置热更新
// 交错时必须始终返回某一代的完整类型名，不能出现空/残缺/混合名称或数据竞争。
void 测试行缓存并发热更新() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    名字.新建("并发.bin");
    std::vector<std::int32_t> 候选;
    for (int i = 0; i < 8; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, 0);
        内存.写字段(ID, "文件类型", static_cast<std::uint8_t>((i % 2) == 0 ? 80 : 97));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    筛选器::文件筛选器 筛选器;
    const std::string 甲JSON = R"JSON([{"名称":"甲文档","类型":80},{"名称":"甲视频","类型":97}])JSON";
    const std::string 乙JSON = R"JSON([{"名称":"乙文档","类型":80},{"名称":"乙视频","类型":97}])JSON";
    断言(筛选器.从JSON(甲JSON), "SQL-009 初始配置加载成功");

    std::atomic<bool> 写完{false};
    std::atomic<int> 异常次数{0};
    std::atomic<int> 读者就绪{0};
    std::thread 写线程([&] {
        while (读者就绪.load(std::memory_order_acquire) < 4) {
            std::this_thread::yield();
        }
        for (int i = 0; i < 300; ++i) {
            if (!筛选器.从JSON((i % 2) == 0 ? 乙JSON : 甲JSON)) {
                异常次数.fetch_add(1, std::memory_order_relaxed);
            }
        }
        写完.store(true, std::memory_order_release);
    });
    std::vector<std::thread> 读线程;
    for (int t = 0; t < 4; ++t) {
        读线程.emplace_back([&, t] {
            读者就绪.fetch_add(1, std::memory_order_release);
            SQL::数据库行取值 行(内存, 名字, nullptr, nullptr, nullptr, &筛选器);
            while (!写完.load(std::memory_order_acquire)) {
                for (std::size_t i = 0; i < 候选.size(); ++i) {
                    行.置ID(候选[i]);
                    const std::string 名(行.取文本(SQL::列类型::文件类型));
                    const bool 是文档 = (i % 2) == 0;
                    const bool 合法 = (名 == (是文档 ? "甲文档" : "甲视频")) ||
                                      (名 == (是文档 ? "乙文档" : "乙视频"));
                    if (!合法) {
                        异常次数.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (t == 0) std::this_thread::yield();
            }
        });
    }
    写线程.join();
    for (auto& 线程 : 读线程) 线程.join();
    断言(异常次数.load() == 0, "SQL-009 并发读行缓存始终返回合法代次的类型名");
    断言(筛选器.从JSON(甲JSON), "SQL-009 恢复最终配置成功");
    SQL::数据库行取值 行(内存, 名字, nullptr, nullptr, nullptr, &筛选器);
    行.置ID(候选[0]);
    断言(行.取文本(SQL::列类型::文件类型) == "甲文档", "SQL-009 热更新后缓存刷新到最后一代");
}

// 点文件（最前面的点）与末尾点文件名都没有扩展名：SQL Ext / 主文件名 必须与
// xjs_db_GetFileExt、排序候选的扩展名口径一致。
void 测试点文件扩展名口径一致() {
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    存储::数据库内存 内存(表);
    内存.预建区块(16);
    存储::名字池 名字;
    const char* 名字表[] = {".gitignore", "a.txt", "alpha.", "x..y"};
    std::vector<std::int32_t> 候选;
    for (const char* 名 : 名字表) {
        const std::size_t 槽 = 名字.新建(名);
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, static_cast<std::int32_t>(槽));
        内存.写字段(ID, "文件类型", static_cast<std::uint8_t>(0));
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    SQL::数据库行取值 行(内存, 名字, nullptr, nullptr, nullptr, nullptr);
    行.置ID(候选[0]);
    断言(行.取文本(SQL::列类型::扩展名).empty(), "SQL Ext 点文件名无扩展名");
    断言(行.取文本(SQL::列类型::主文件名).empty(), "SQL FNameNoExt 点文件名主名为空");
    行.置ID(候选[1]);
    断言(行.取文本(SQL::列类型::扩展名) == "txt", "SQL Ext 普通文件后缀");
    行.置ID(候选[2]);
    断言(行.取文本(SQL::列类型::扩展名).empty(), "SQL Ext 末尾点无扩展名");
    行.置ID(候选[3]);
    断言(行.取文本(SQL::列类型::扩展名) == "y", "SQL Ext 多个点取最后一段");
    断言(行.取文本(SQL::列类型::主文件名) == "x.", "SQL FNameNoExt 多个点取最后点之前");
}

}  // namespace

int main() {
    std::printf("=== 引擎缺陷回归测试 ===\n");
    测试分组键不丢行();
    测试Like转义();
    测试Like大小写快路径();
    测试Distinct键碰撞();
    测试Schema前缀聚合名();
    测试零值常量分组();
    测试分组别名();
    测试Distinct标量函数();
    测试时间列输出毫秒();
    测试Distinct分页提前停止();
    测试文件类型分组语义();
    测试行缓存并发热更新();
    测试点文件扩展名口径一致();
    std::printf(g_失败 == 0 ? "全部通过\n" : "失败 %d 项\n", g_失败);
    return g_失败 == 0 ? 0 : 1;
}
