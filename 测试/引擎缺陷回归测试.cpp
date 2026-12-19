// 引擎缺陷回归测试（2026-11-28）
// 覆盖三条已实测缺陷：
//   1) GROUP BY ParentName / ParentPath 用名字池成员数限制行 ID 键 → 父行 ID ≥ 成员数的行被丢；
//   2) LIKE 的 \* / \? 转义被当成通配符；
//   3) DISTINCT 多文本列用裸 0x01 拼接键 → 列值含 0x01 时不同组合碰撞。
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

#include "../查询/搜索参数.h"
#include "../查询/SQL执行.h"
#include "../SQL/SQL输出.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../存储/字段表.h"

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

std::string 拼(const std::string& 左, const std::string& 右) {
    std::string 出 = 左;
    出.push_back('\x01');
    出 += 右;
    return 出;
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
            const std::vector<std::int32_t>& 候选, const std::string& SQL文本) {
    结果 出;
    搜索设置 设置;
    SQL执行环境 环境;
    环境.库 = &内存;
    环境.名字池 = &名字;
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

}  // namespace

int main() {
    std::printf("=== 引擎缺陷回归测试 ===\n");
    测试分组键不丢行();
    测试Like转义();
    测试Distinct键碰撞();
    测试Schema前缀聚合名();
    测试零值常量分组();
    测试分组别名();
    测试Distinct标量函数();
    测试时间列输出毫秒();
    std::printf(g_失败 == 0 ? "全部通过\n" : "失败 %d 项\n", g_失败);
    return g_失败 == 0 ? 0 : 1;
}
