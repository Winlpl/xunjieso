// 测试/SQL层测试.cpp
// 覆盖 SQL/PG解析（旧源 搜索查询:183-345 / :578-675）
// 底层 libpg_query 18.4（依赖/libpg_query），只走公开 API，不改其源码。
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../SQL/PG解析.h"
#include "../SQL/SQL链路.h"
#include "../SQL/谓词.h"
#include "../SQL/数据库行取值.h"
#include "../SQL/查询计划.h"
#include "../SQL/聚合.h"
#include "../平台/平台.h"
#include "../存储/文件属性压缩.h"
#include "../存储/自定义字段.h"
#include "../SQL/高亮.h"
#include "../存储/字段表.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../索引/父目录子链.h"
#include "../筛选器/文件筛选器.h"
#include "../查询/SQL执行公共.h"

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char *说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

bool 含(std::string_view 文本, std::string_view 片段) {
    return 文本.find(片段) != std::string_view::npos;
}

}  // namespace

int main() {
    using namespace 迅捷搜::SQL;

    // ---- 基本解析 ----
    {
        const PG解析结果 结果 = 解析SQL("SELECT 1");
        断言(结果.成功, "SELECT 1 解析成功");
        断言(!结果.错误.存在, "无错误");
        断言(含(结果.解析树JSON, "\"SelectStmt\""), "AST 根节点是 SelectStmt");
        断言(含(结果.解析树JSON, "\"version\""), "AST 带 version 字段");
    }

    // ---- WHERE / 列引用 ----
    {
        const PG解析结果 结果 = 解析SQL("SELECT * FROM files WHERE size > 1024 AND name LIKE '%.txt'");
        断言(结果.成功, "带 WHERE 的 SELECT 解析成功");
        断言(含(结果.解析树JSON, "\"ColumnRef\""), "有列引用节点");
        断言(含(结果.解析树JSON, "\"A_Const\""), "有常量节点");
        断言(含(结果.解析树JSON, "\"Like\"") || 含(结果.解析树JSON, "\"A_Expr\""),
             "有 LIKE 或表达式节点");
    }

    // ---- 非法 SQL ----
    {
        const PG解析结果 结果 = 解析SQL("SELECT FROM");
        断言(!结果.成功, "SELECT FROM 解析失败");
        断言(结果.错误.存在, "错误结构已填");
        断言(!结果.错误.消息.empty(), "错误消息非空");
        断言(结果.错误.光标位置 > 0, "PG 给出 1 基光标位置");
        断言(!结果.错误.文件名.empty(), "错误带源文件名（parse.l 等）");
    }

    // ---- 中文标识符（UTF-8 直通）----
    {
        const PG解析结果 结果 = 解析SQL("SELECT * FROM 文件表 WHERE 文件名 = '报告'");
        断言(结果.成功, "中文标识符解析成功（UTF-8 全程不转码）");
        断言(含(结果.解析树JSON, "文件表"), "AST 里原样保留中文表名");
        断言(含(结果.解析树JSON, "报告"), "AST 里原样保留中文字面量");
    }

    // ---- 空/纯空白：PG 认为「解析成功、无语句」----
    {
        const PG解析结果 空 = 解析SQL("");
        断言(空.成功, "空 SQL：PG 解析成功但无语句（『PG解析树没有语句』由编译层 SQL查询:428 报）");
        断言(!含(空.解析树JSON, "\"SelectStmt\""), "空 SQL 的 AST 不含 SelectStmt");
        const PG解析结果 空白 = 解析SQL("   ");
        断言(空白.成功, "纯空白 SQL：解析成功但无语句");
        断言(!含(空白.解析树JSON, "\"SelectStmt\""), "纯空白 AST 不含 SelectStmt");
    }

    // ---- 光标位置换算（旧源 :183）----
    {
        断言(光标位置转字节偏移("SELECT", 1) == 0, "ASCII 第 1 字符 → 字节 0");
        断言(光标位置转字节偏移("SELECT", 3) == 2, "ASCII 第 3 字符 → 字节 2");
        断言(光标位置转字节偏移("报告", 1) == 0, "中文第 1 字符 → 字节 0");
        断言(光标位置转字节偏移("报告", 2) == 3, "中文第 2 字符 → 字节 3（每字 3 字节）");
        断言(光标位置转字节偏移("a报b", 2) == 1, "混排：第 2 字符是中文，字节 1");
        断言(光标位置转字节偏移("a报b", 3) == 4, "混排：第 3 字符前是 1+3 字节");
        断言(光标位置转字节偏移("abc", 0) == 0, "非法位置 0 → 0");
        断言(光标位置转字节偏移("abc", -5) == 0, "非法负数 → 0");
        断言(光标位置转字节偏移("abc", 99) == 3, "超出长度 → 夹到末尾");
    }

    // ---- 嵌套深度粗检（旧源 :325）----
    {
        断言(!嵌套是否超限("SELECT ((1))"), "正常括号不超限");
        断言(!嵌套是否超限("SELECT * FROM alltable WHERE NOT NOT NOT x"), "少量 NOT 不超限");

        std::string 深括号 = "SELECT ";
        for (int i = 0; i < 130; ++i) {
            深括号 += "(";
        }
        for (int i = 0; i < 130; ++i) {
            深括号 += ")";
        }
        断言(嵌套是否超限(深括号), "130 层括号 → 超限（>128）");

        std::string 多NOT = "SELECT 1 WHERE ";
        for (int i = 0; i < 520; ++i) {
            多NOT += "NOT ";
        }
        多NOT += "x";
        断言(嵌套是否超限(多NOT), "520 个 NOT → 超限（>512）");

        // 字符串字面量里的括号不应计入
        std::string 串内括号 = "SELECT '";
        for (int i = 0; i < 200; ++i) {
            串内括号 += "(";
        }
        串内括号 += "'";
        断言(!嵌套是否超限(串内括号), "字符串字面量里的括号不计入深度");

        // 恰好 128 层不超限（边界）
        std::string 恰好 = "SELECT ";
        for (int i = 0; i < 128; ++i) {
            恰好 += "(";
        }
        for (int i = 0; i < 128; ++i) {
            恰好 += ")";
        }
        断言(!嵌套是否超限(恰好), "恰好 128 层 → 不超限（阈值 >128）");
    }

    // ==================== 6-2：列名映射 / 谓词编译求值 ====================
    {
        using 迅捷搜::SQL::列类型;
        断言(迅捷搜::SQL::列名到类型("Size") == 列类型::文件大小, "Size → 文件大小");
        断言(迅捷搜::SQL::列名到类型("size") == 列类型::文件大小, "size 小写（PG 折叠后）也认");
        断言(迅捷搜::SQL::列名到类型("文件大小") == 列类型::文件大小, "中文别名");
        断言(迅捷搜::SQL::列名到类型("IsDir") == 列类型::是否为目录, "IsDir");
        断言(迅捷搜::SQL::列名到类型("FName") == 列类型::文件名, "FName");
        断言(迅捷搜::SQL::列名到类型("FNameNoExt") == 列类型::主文件名, "FNameNoExt 不复用到 FName");
        断言(迅捷搜::SQL::列名到类型("fnamenoext") == 列类型::主文件名,
             "PG 折叠小写后仍能识别（大小写不敏感）");
        断言(迅捷搜::SQL::列名到类型("id") == 列类型::ID, "id → 编号");
        断言(迅捷搜::SQL::列名到类型("FileContent") == 列类型::文件内容, "FileContent");
        断言(迅捷搜::SQL::列名到类型("FileNumber") == 列类型::文件编号, "FileNumber");
        断言(迅捷搜::SQL::列名到类型("Frn") == 列类型::文件编号, "Frn → 文件编号");
        断言(迅捷搜::SQL::列名到类型("frn") == 列类型::文件编号, "frn 小写也认");
        断言(迅捷搜::SQL::列名到类型("Foo") == 列类型::未知, "未知列名 → 未知");

        断言(迅捷搜::SQL::列类型到列名(列类型::文件大小) == "Size", "反查 Size");
        断言(迅捷搜::SQL::列类型到列名(列类型::直接子目录数) == "ChildDirCount", "反查末项");
        断言(迅捷搜::SQL::列类型到列名(列类型::未知).empty(), "未知 → 空");

        断言(迅捷搜::SQL::是否文本列(列类型::文件名), "文件名 是文本列");
        断言(迅捷搜::SQL::是否文本列(列类型::文件路径), "文件路径 是文本列");
        断言(!迅捷搜::SQL::是否文本列(列类型::文件大小), "文件大小 不是文本列");
        断言(迅捷搜::SQL::是否时间列(列类型::修改时间), "修改时间 是时间列");
        断言(迅捷搜::SQL::是否时间列(列类型::创建时间), "创建时间 是时间列");
        断言(!迅捷搜::SQL::是否时间列(列类型::文件大小), "文件大小 不是时间列");

        // 列类型枚举顺序与旧源 SQL字段:1105-1135 一致
        断言(static_cast<std::int32_t>(列类型::是否为目录) == 1, "是否为目录 = 1");
        断言(static_cast<std::int32_t>(列类型::文件大小) == 7, "文件大小 = 7");
        断言(static_cast<std::int32_t>(列类型::文件属性) == 16, "文件属性 = 16");
        断言(static_cast<std::int32_t>(列类型::直接子目录数) == 27, "直接子目录数 = 27");
        // 未知=0 … 直接子目录数=27、统计列=28，共 29 个枚举项（统计列加入后补此基线）。
    断言(迅捷搜::SQL::列类型总数 == 29, "共 29 项");
    }

    {
        using 迅捷搜::SQL::列类型;

        struct 假行 : 迅捷搜::SQL::行取值 {
            std::string 名 = "a.txt";
            std::string 扩展 = "txt";
            std::string 路径 = "C:\\a.txt";
            std::string 父路径 = "C:\\";
            std::string 父名 = "";
            std::string 内容 = "Microsoft Windows 11";
            bool 目录 = false;
            std::int64_t 大小 = 2000;
            std::int64_t 修改秒 = 1767225600;  // 2026-01-01
            double 浮点值 = 2.9;

            bool 取布尔(列类型 列) const override {
                return 列 == 列类型::是否为目录 ? 目录 : false;
            }
            std::int64_t 取整数(列类型 列) const override {
                if (迅捷搜::SQL::是自定义列(列)) return static_cast<std::int64_t>(浮点值);
                switch (列) {
                    case 列类型::是否为目录: return 目录 ? 1 : 0;
                    case 列类型::文件大小: return 大小;
                    case 列类型::修改时间: return 修改秒;
                    default: return 0;
                }
            }
            double 取浮点(列类型 列) const override {
                if (迅捷搜::SQL::是自定义列(列)) return 浮点值;
                return static_cast<double>(取整数(列));
            }
            std::string_view 取文本(列类型 列) const override {
                switch (列) {
                    case 列类型::文件名: return 名;
                    case 列类型::扩展名: return 扩展;
                    case 列类型::文件路径: return 路径;
                    case 列类型::父路径: return 父路径;
                    case 列类型::父名称: return 父名;
                    case 列类型::文件内容: return 内容;
                    default: return {};
                }
            }
            std::int64_t 取时间秒(列类型 列) const override { return 取整数(列); }
        };

        auto 编译 = [](const char *sql, std::string &错误, int &位置) {
            const auto 解析 = 迅捷搜::SQL::解析SQL(sql);
            if (!解析.成功) {
                错误 = 解析.错误.消息;
                位置 = -1;
                return std::unique_ptr<迅捷搜::SQL::谓词>{};
            }
            return 迅捷搜::SQL::编译WHERE(解析.解析树JSON, 错误, 位置);
        };

        {
            std::string Frn错误;
            int Frn位置 = -1;
            const auto 谓 = 编译("SELECT Frn FROM alltable WHERE Frn = 123", Frn错误, Frn位置);
            断言(谓 != nullptr, "Frn 列在 SELECT/WHERE 中均可编译");
        }

        std::string 错误;
        int 位置 = -1;
        假行 文件;
        假行 目录行;
        目录行.目录 = true;
        目录行.名 = "C:\\dir";
        目录行.扩展 = "";
        目录行.大小 = 0;

        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size > 1024", 错误, 位置);
            断言(谓 != nullptr, "Size > 1024 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "2000 > 1024 命中");
                假行 小 = 文件;
                小.大小 = 500;
                断言(!迅捷搜::SQL::求值(*谓, 小), "500 > 1024 不命中");
            }
        }
        {
            // 文本列遇到数值/布尔字面量：旧源 设置常量值 走 取常量文本 转为十进制/true/false，
            // 不能保留 是文本=false 让求值端拿默认空串比较（Ext = 0 曾误命中空扩展名行）。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Ext = 0", 错误, 位置);
            断言(谓 != nullptr && 谓->常量.是文本 && 谓->常量.文本 == "0",
                 "文本列数值常量按旧源取常量文本折叠为文本");
            if (谓) {
                假行 无扩展 = 文件;
                无扩展.扩展 = "";
                断言(!迅捷搜::SQL::求值(*谓, 无扩展), "Ext = 0 不命中空扩展名行");
                假行 数字扩展 = 文件;
                数字扩展.扩展 = "0";
                断言(迅捷搜::SQL::求值(*谓, 数字扩展), "Ext = 0 命中扩展名 '0'");
            }
            const auto 浮点谓 = 编译("SELECT * FROM alltable WHERE FName = 1.5", 错误, 位置);
            断言(浮点谓 != nullptr && 浮点谓->常量.是文本 && 浮点谓->常量.文本 == "1.5",
                 "文本列浮点常量保留 fval 十进制文本");
            假行 浮点名 = 文件;
            浮点名.名 = "1.5";
            断言(浮点谓 != nullptr && 迅捷搜::SQL::求值(*浮点谓, 浮点名), "FName = 1.5 命中文件名 '1.5'");
            const auto 布尔谓 = 编译("SELECT * FROM alltable WHERE FName = true", 错误, 位置);
            断言(布尔谓 != nullptr && 布尔谓->常量.是文本 && 布尔谓->常量.文本 == "true",
                 "文本列布尔常量折叠为 true/false 文本");
        }
        {
            // D-344：时间列数字常量曾被当成 0——PG 把超出 int32 的整数字面量落成 fval，
            // 编译常量只填 浮点、整数留 0，时间列比较只读 整数 → 任何大数字都等价 0。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime = 13439836818", 错误, 位置);
            断言(谓 != nullptr && 谓->常量.是文本 == false && 谓->常量.是浮点 == false,
                 "D-344 时间列大整数常量编译成 int64（不落 fval/浮点）");
            if (谓) {
                断言(谓->常量.整数 == 13439836818LL, "D-344 时间常量保留原值");
                断言(迅捷搜::SQL::是否时间列(谓->列), "D-344 谓词列仍是时间列");
            }
        }
        {
            // 时间列数字常量按 UTC 1970 秒解释（与 取时间秒 同域）：命中/不命中都要对。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime = 1767225600", 错误, 位置);
            断言(谓 != nullptr && 谓->常量.整数 == 1767225600LL, "D-344 时间常量 1970 秒原值");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "D-344 修改秒=1767225600 命中");
                假行 其它 = 文件;
                其它.修改秒 = 1767225601;
                断言(!迅捷搜::SQL::求值(*谓, 其它), "D-344 修改秒≠常量 不命中");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime = 0", 错误, 位置);
            断言(谓 != nullptr && 谓->常量.整数 == 0, "D-344 时间常量 0 保持 0");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime > 1000000000000",
                                 错误, 位置);
            断言(谓 != nullptr && 谓->常量.整数 == 1000000000LL &&
                 谓->常量.是浮点 == false, "D-344 万亿级毫秒时间常量归一成 1970 秒");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "D-344 毫秒常量按 2001 年之后命中普通行");
                假行 旧 = 文件;
                旧.修改秒 = 999999999LL;
                断言(!迅捷搜::SQL::求值(*谓, 旧), "D-344 毫秒常量不命中 2001 年之前的行");
            }
        }
        {
            // 13 位毫秒（SELECT ModTime 的输出域）与等价 10 位秒必须编译成同一个常量，
            // 这样把查出来的时间值直接回写 WHERE 才不是空集。
            const auto 毫秒 = 编译("SELECT * FROM alltable WHERE ModTime >= 1767196800000", 错误, 位置);
            const auto 秒值 = 编译("SELECT * FROM alltable WHERE ModTime >= 1767196800", 错误, 位置);
            断言(毫秒 != nullptr && 秒值 != nullptr &&
                 毫秒->常量.整数 == 秒值->常量.整数, "D-344 13 位毫秒常量与 10 位秒常量同域");
            if (毫秒) {
                断言(迅捷搜::SQL::求值(*毫秒, 文件), "D-344 毫秒下界命中其后的行");
                假行 前一秒 = 文件;
                前一秒.修改秒 = 1767196799LL;
                断言(!迅捷搜::SQL::求值(*毫秒, 前一秒), "D-344 毫秒下界不命中早一秒的行");
            }
        }
        {
            // 数字列同样受 fval 影响：纯整数文本必须折回 int64（此前靠浮点路径兜住）。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size = 1099511627775",
                                 错误, 位置);
            断言(谓 != nullptr && 谓->常量.整数 == 1099511627775LL &&
                 谓->常量.是浮点 == false, "D-344 数字列超 int32 常量折回 int64");
        }
        {
            // BETWEEN 走同一条 按列折叠常量：上下界都必须是秒值，不能都是 0。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime BETWEEN 1767225600 AND 1767225600", 错误, 位置);
            断言(谓 != nullptr, "D-344 BETWEEN 时间常量编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "D-344 BETWEEN 同值命中");
                假行 其它 = 文件;
                其它.修改秒 = 1767225601;
                断言(!迅捷搜::SQL::求值(*谓, 其它), "D-344 BETWEEN 界外不命中");
            }
        }
        {
            // D-345：浮点常量越界必须按数值语义饱和，不得经 static_cast 溢出成 INT64_MIN。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime > 1e30", 错误, 位置);
            断言(谓 != nullptr && 谓->常量.整数 == INT64_MAX && 谓->常量.是浮点 == false,
                 "D-345 1e30 饱和成 INT64_MAX");
            if (谓) {
                断言(!迅捷搜::SQL::求值(*谓, 文件), "D-345 `> 1e30` 不命中普通行");
                假行 极大 = 文件;
                极大.修改秒 = INT64_MAX;
                断言(!迅捷搜::SQL::求值(*谓, 极大), "D-345 `> 1e30` 也不命中 INT64_MAX（严格大于）");
            }
            const auto 负 = 编译("SELECT * FROM alltable WHERE ModTime > -1e30", 错误, 位置);
            断言(负 != nullptr && 负->常量.整数 == INT64_MIN, "D-345 -1e30 饱和成 INT64_MIN");
            if (负) 断言(迅捷搜::SQL::求值(*负, 文件), "D-345 `> -1e30` 命中普通行");
        }
        {
            // D-345：WHERE 编译期错误必须带具体文本（此前 搜索参数 把 m_SQL编译.错误信息 丢掉，
            // 所有 WHERE 期错误都兜底成“PG SQL不支持或编译失败”，GetSQLErrorMessage 读回空串）。
            错误.clear();
            位置 = -1;
            const auto 坏日期 =
                编译("SELECT * FROM alltable WHERE ModTime = '2016-01-01 00:00:00.123'", 错误, 位置);
            断言(坏日期 == nullptr && 含(错误, "时间常量不是合法日期"), "D-345 非法日期错误文本");
            断言(位置 >= 0, "D-345 非法日期有错误字节位置");
            错误.clear();
            位置 = -1;
            const auto 空比较 = 编译("SELECT * FROM alltable WHERE IsDir = NULL", 错误, 位置);
            断言(空比较 == nullptr && 含(错误, "NULL"), "D-345 NULL 比较错误文本");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE LOWER(FName) = 'a.txt'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::小写,
                 "LOWER(FName) 编译");
            if (谓) {
                假行 大写名 = 文件;
                大写名.名 = "A.TXT";
                断言(迅捷搜::SQL::求值(*谓, 大写名), "LOWER(FName) 折叠后命中");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE UPPER(FName) LIKE 'A%'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::大写,
                 "UPPER(FName) LIKE 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "UPPER(FName) LIKE 命中");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE FileContent ~* 'windows'", 错误, 位置);
            断言(谓 != nullptr && 谓->运算 == 迅捷搜::SQL::比较运算::正则匹配不区分大小写,
                 "FileContent ~* 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "FileContent ~* windows 命中");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE FileContent ~ 'windows'", 错误, 位置);
            断言(谓 != nullptr && 谓->运算 == 迅捷搜::SQL::比较运算::正则匹配,
                 "FileContent ~ 编译");
            if (谓) 断言(!迅捷搜::SQL::求值(*谓, 文件), "~ 区分大小写不命中小写 windows");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE FileContent !~* 'linux'", 错误, 位置);
            断言(谓 != nullptr && 谓->运算 == 迅捷搜::SQL::比较运算::正则不匹配不区分大小写,
                 "FileContent !~* 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "!~* linux 命中");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE FileContent ~ '['", 错误, 位置);
            断言(谓 == nullptr && !错误.empty(), "非法正则编译失败");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE LENGTH(FName) = 5", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::长度,
                 "LENGTH(FName) 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "LENGTH(FName)=5 命中");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE OCTET_LENGTH(FName) >= 5", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::字节长度,
                 "OCTET_LENGTH(FName) 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "OCTET_LENGTH(FName)>=5 命中");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE MD5(FName) = 'A5E54D1FD7BB69A228EF0DCD2431367E'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::MD5,
                 "MD5(FName) 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "MD5(FName) 命中 a.txt");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE SUBSTRING(FName,1,3) = 'a.t'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::子串 &&
                     谓->参数1 == 0 && 谓->参数2 == 3,
                 "WHERE SUBSTRING 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "SUBSTRING(FName,1,3) 命中 a.t");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE COALESCE(Alias,'x') = 'x'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::合并空 &&
                     谓->参数文本 == "x",
                 "WHERE COALESCE 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "COALESCE(空别名,x) 命中 x");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE COALESCE(Alias) = 'x'", 错误, 位置);
            断言(谓 == nullptr, "WHERE COALESCE 单参数拒绝编译");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE COALESCE(Alias, 0) = '0'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::合并空 &&
                     谓->参数文本 == "0",
                 "WHERE COALESCE 数值回退按文本常量折叠");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "COALESCE(空别名,0) 命中 0");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE NULLIF(Alias, 0) = 'x'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::空值如果相等 &&
                     谓->参数文本 == "0",
                 "WHERE NULLIF 数值第二参按文本常量折叠");
        }
        {
            const auto 单参 = 编译("SELECT * FROM alltable WHERE NULLIF(Alias) = 'x'", 错误, 位置);
            断言(单参 == nullptr, "WHERE NULLIF 单参数拒绝编译");
            const auto 三参 = 编译("SELECT * FROM alltable WHERE NULLIF(Alias, 'a', 'b') = 'x'",
                                   错误, 位置);
            断言(三参 == nullptr, "WHERE NULLIF 三个参数拒绝编译");
        }
        {
            const auto 谓 = 编译(
                "SELECT * FROM alltable WHERE CASE WHEN Size > 0 THEN 1 ELSE 0 END = '1'",
                错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::条件 &&
                     谓->参数文本 == "1" && 谓->另一文本 == "0",
                 "WHERE CASE 数值分支按文本常量折叠");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "CASE 数值分支命中 1");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE NULLIF(FName,'a.txt') = ''", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::空值如果相等 &&
                     谓->参数文本 == "a.txt",
                 "WHERE NULLIF 编译");
            // P2-36：NULLIF 相等 → NULL，比较恒假（不再用空串顶替 NULL）。
            if (谓) 断言(!迅捷搜::SQL::求值(*谓, 文件), "NULLIF(FName,a.txt) 相等时谓词为假");
        }
        {
            // NULLIF 第二参为列引用：旧源支持第二列比较；移植版若只认常量会静默当空串，
            // 把 NULLIF(Ext, Ext) 误当成 NULLIF(Ext, '')，导致本应相等的行误命中。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE NULLIF(Ext, Ext) = 'txt'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::空值如果相等 &&
                     谓->参数列有效 && 谓->参数列 == 迅捷搜::SQL::列类型::扩展名,
                 "WHERE NULLIF 第二参列引用被识别");
            if (谓) 断言(!迅捷搜::SQL::求值(*谓, 文件), "NULLIF(Ext,Ext) 相等时谓词为假");
        }
        {
            const auto 坏 = 编译("SELECT * FROM alltable WHERE NULLIF(Ext, LOWER(FName)) = 'txt'",
                                  错误, 位置);
            断言(坏 == nullptr, "WHERE NULLIF 不支持的第二参表达式必须拒绝编译");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE CAST(FName AS TEXT) = 'a.txt'", 错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::类型转换 &&
                     谓->参数2 == 2,
                 "WHERE CAST AS TEXT 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "CAST(FName AS TEXT) 命中 a.txt");
        }
        {
            // 文本列 CAST 成整数：SELECT 投影路径已明确拒绝（不能逐行静默取整为 0），
            // WHERE 路径必须同口径拒绝，否则 CAST(FName AS BIGINT) = 0 会把所有文本行误命中。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE CAST(FName AS BIGINT) = 0", 错误, 位置);
            断言(谓 == nullptr, "WHERE CAST 文本列为整数拒绝编译");
            断言(错误.find("CAST 文本列为整数不支持") != std::string::npos,
                 "WHERE CAST 文本列为整数错误说明与 SELECT 路径一致");
        }
        {
            const auto 谓 = 编译(
                "SELECT * FROM alltable WHERE CASE WHEN FName LIKE '%a%' THEN 'yes' ELSE 'no' END = 'yes'",
                错误, 位置);
            断言(谓 != nullptr && 谓->函数 == 迅捷搜::SQL::谓词标量函数::条件 &&
                     谓->子条件 != nullptr && 谓->参数文本 == "yes" && 谓->另一文本 == "no",
                 "WHERE CASE WHEN 编译");
            if (谓) 断言(迅捷搜::SQL::求值(*谓, 文件), "CASE WHEN a.txt 命中 yes");
        }
        {
            // D-232：多分支 WHEN 必须报错（静默只取第一支会让 WHEN b 落进 ELSE 变错值）
            const auto 谓 = 编译(
                "SELECT * FROM alltable WHERE CASE WHEN FName LIKE '%a%' THEN 'a' WHEN FName LIKE '%b%' THEN 'b' ELSE 'x' END = 'a'",
                错误, 位置);
            断言(谓 == nullptr, "多分支 CASE WHEN 拒绝编译");
            断言(错误.find("单分支") != std::string::npos, "多 WHEN 错误说明指向仅支持单分支");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size BETWEEN 10 AND 20", 错误, 位置);
            断言(谓 != nullptr, "BETWEEN 编译成功");
            if (谓) {
                假行 中 = 文件;
                中.大小 = 15;
                断言(迅捷搜::SQL::求值(*谓, 中), "15 在 [10,20]");
                假行 外 = 文件;
                外.大小 = 25;
                断言(!迅捷搜::SQL::求值(*谓, 外), "25 不在 [10,20]");
            }
        }
        {
            // BETWEEN 左侧带标量函数：比较节点必须保留函数与参数（不能退化成裸列比较）。
            const auto 谓 = 编译("SELECT * FROM alltable WHERE LOWER(FName) BETWEEN 'a' AND 'c'",
                                 错误, 位置);
            断言(谓 != nullptr, "LOWER(FName) BETWEEN 编译成功");
            if (谓) {
                假行 大写 = 文件;
                大写.名 = "B.TXT";
                断言(迅捷搜::SQL::求值(*谓, 大写), "LOWER(FName) BETWEEN 按小写值命中");
                假行 界外 = 文件;
                界外.名 = "D.TXT";
                断言(!迅捷搜::SQL::求值(*谓, 界外), "LOWER(FName) BETWEEN 界外不命中");
            }
        }
        {
            // P1-20：BETWEEN SYMMETRIC 双路 OR（下界/上界可反着写）
            const auto 谓 =
                编译("SELECT * FROM alltable WHERE Size BETWEEN SYMMETRIC 20 AND 10", 错误, 位置);
            断言(谓 != nullptr && 谓->类型 == 迅捷搜::SQL::谓词类型::或 &&
                     谓->子.size() == 2,
                 "BETWEEN SYMMETRIC 编译为两路 OR");
            if (谓) {
                假行 中 = 文件;
                中.大小 = 15;
                断言(迅捷搜::SQL::求值(*谓, 中), "SYMMETRIC 15 在 [10,20]");
                假行 外 = 文件;
                外.大小 = 5;
                断言(!迅捷搜::SQL::求值(*谓, 外), "SYMMETRIC 5 不在 [10,20]");
            }
            const auto 取反 = 编译(
                "SELECT * FROM alltable WHERE Size NOT BETWEEN SYMMETRIC 20 AND 10", 错误, 位置);
            断言(取反 != nullptr && 取反->类型 == 迅捷搜::SQL::谓词类型::非,
                 "NOT BETWEEN SYMMETRIC 编译为 非");
        }
        {
            // 浮点列 BETWEEN 整数边界不能融合成按整数取值的范围谓词：2.9 BETWEEN 1 AND 2 应为假。
            迅捷搜::存储::自定义字段集 字段目录;
            断言(字段目录.创建("Flt", 迅捷搜::存储::字段类型_双精度), "自定义双精度字段创建");
            迅捷搜::SQL::设置自定义字段解析目录(&字段目录);
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Flt BETWEEN 1 AND 2", 错误, 位置);
            迅捷搜::SQL::设置自定义字段解析目录(nullptr);
            断言(谓 != nullptr && 谓->类型 != 迅捷搜::SQL::谓词类型::范围,
                 "浮点列 BETWEEN 整数边界不融合为整数范围谓词");
            if (谓) {
                假行 浮点行 = 文件;
                浮点行.浮点值 = 2.9;
                断言(!迅捷搜::SQL::求值(*谓, 浮点行), "浮点 2.9 不在 [1,2]");
                假行 区间内 = 文件;
                区间内.浮点值 = 1.5;
                断言(迅捷搜::SQL::求值(*谓, 区间内), "浮点 1.5 在 [1,2]");
            }
            const auto 文本谓 = 编译("SELECT * FROM alltable WHERE FName BETWEEN 1 AND 2", 错误, 位置);
            断言(文本谓 != nullptr && 文本谓->类型 != 迅捷搜::SQL::谓词类型::范围,
                 "文本列 BETWEEN 数值边界不融合为整数范围谓词");
        }
        {
            // 浮点子查询：目标列为浮点必须按双精度物化/求值；外部浮点列对整数子查询不能截断小数。
            迅捷搜::存储::自定义字段集 字段目录;
            断言(字段目录.创建("Flt", 迅捷搜::存储::字段类型_双精度), "子查询浮点字段创建");
            迅捷搜::SQL::设置自定义字段解析目录(&字段目录);
            const auto 浮IN = 编译(
                "SELECT * FROM alltable WHERE Flt IN (SELECT Flt FROM alltable WHERE Flt > 1)", 错误, 位置);
            const auto 浮ANY = 编译(
                "SELECT * FROM alltable WHERE Flt > ANY (SELECT Flt FROM alltable WHERE Flt > 1)", 错误, 位置);
            const auto 混IN = 编译(
                "SELECT * FROM alltable WHERE Flt IN (SELECT Size FROM alltable WHERE Size > 0)", 错误, 位置);
            const auto 混ANY = 编译(
                "SELECT * FROM alltable WHERE Flt > ANY (SELECT Size FROM alltable WHERE Size > 0)", 错误, 位置);
            迅捷搜::SQL::设置自定义字段解析目录(nullptr);
            断言(浮IN != nullptr && 浮IN->子查询目标为浮点, "浮点列 IN 子查询标记目标为浮点");
            断言(浮ANY != nullptr && 浮ANY->子查询目标为浮点, "浮点列 ANY 子查询标记目标为浮点");
            断言(混IN != nullptr && 混IN->子查询目标为浮点 == false, "浮点列对整数目标子查询不标浮点");
            if (浮IN) {
                浮IN->子查询已物化 = true;
                浮IN->子查询浮点集 = {1.5, 2.5};
                假行 子行 = 文件;
                子行.浮点值 = 1.5;
                断言(迅捷搜::SQL::求值(*浮IN, 子行), "浮点 IN 子查询 1.5 命中");
                子行.浮点值 = 1.6;
                断言(!迅捷搜::SQL::求值(*浮IN, 子行), "浮点 IN 子查询 1.6 不命中（未截断成整数）");
            }
            if (浮ANY) {
                浮ANY->子查询已物化 = true;
                浮ANY->子查询浮点集 = {1.5, 2.5};
                假行 子行 = 文件;
                子行.浮点值 = 2.0;
                断言(迅捷搜::SQL::求值(*浮ANY, 子行), "浮点 > ANY 子查询 2.0 > 1.5 命中");
                子行.浮点值 = 1.4;
                断言(!迅捷搜::SQL::求值(*浮ANY, 子行), "浮点 > ANY 子查询 1.4 不命中");
            }
            if (混IN) {
                混IN->子查询已物化 = true;
                混IN->子查询整数集 = {2};
                假行 子行 = 文件;
                子行.浮点值 = 2.9;
                断言(!迅捷搜::SQL::求值(*混IN, 子行), "浮点 IN 整数子查询 2.9 不命中 2");
                子行.浮点值 = 2.0;
                断言(迅捷搜::SQL::求值(*混IN, 子行), "浮点 IN 整数子查询 2.0 命中 2");
            }
            if (混ANY) {
                混ANY->子查询已物化 = true;
                混ANY->子查询整数集 = {2};
                假行 子行 = 文件;
                子行.浮点值 = 2.1;
                断言(迅捷搜::SQL::求值(*混ANY, 子行), "浮点 > ANY 整数子查询 2.1 > 2 命中");
                子行.浮点值 = 2.0;
                断言(!迅捷搜::SQL::求值(*混ANY, 子行), "浮点 > ANY 整数子查询 2.0 > 2 不命中");
            }
        }
        {
            // 对应原版 列类型是否可列列比较：IsDir 只能和 IsDir 做 =/<>
            const auto 混类 = 编译("SELECT * FROM alltable WHERE IsDir = ID", 错误, 位置);
            断言(混类 == nullptr, "IsDir 与数值列列对列比较拒绝编译");
            const auto 非等 = 编译("SELECT * FROM alltable WHERE IsDir < IsDir", 错误, 位置);
            断言(非等 == nullptr, "IsDir 列对列比较只允许 = / <>");
            const auto 同布尔 = 编译("SELECT * FROM alltable WHERE IsDir = IsDir", 错误, 位置);
            断言(同布尔 != nullptr, "IsDir = IsDir 列对列比较允许编译");
        }
        {
            // 跨时间域列对列比较：内置时间列（1970 秒）与自定义 DATE（天）/DATETIME（毫秒）
            // 直接比原始整数会得到错误结果，必须拒绝编译。
            迅捷搜::存储::自定义字段集 时间目录;
            断言(时间目录.创建("D", 迅捷搜::存储::字段类型_日期), "自定义日期字段创建");
            断言(时间目录.创建("Dt", 迅捷搜::存储::字段类型_日期时间), "自定义日期时间字段创建");
            迅捷搜::SQL::设置自定义字段解析目录(&时间目录);
            const auto 混时间 = 编译("SELECT * FROM alltable WHERE ModTime = Dt", 错误, 位置);
            const auto 自混时间 = 编译("SELECT * FROM alltable WHERE Dt = D", 错误, 位置);
            const auto 同自时间 = 编译("SELECT * FROM alltable WHERE Dt = Dt", 错误, 位置);
            迅捷搜::SQL::设置自定义字段解析目录(nullptr);
            断言(混时间 == nullptr, "内置时间列与自定义日期时间列对列比较拒绝编译");
            断言(自混时间 == nullptr, "自定义 DATE 与 DATETIME 列对列比较拒绝编译");
            断言(同自时间 != nullptr, "同类型自定义时间列对列比较允许编译");
        }
        {
            // 子查询结果含 NULL：NOT IN 对未命中的外部值应为 UNKNOWN（不命中），不能当 true。
            const auto 非子 = 编译(
                "SELECT * FROM alltable WHERE FName NOT IN (SELECT FName FROM alltable WHERE FName > '')", 错误, 位置);
            断言(非子 != nullptr, "NOT IN 子查询编译成功");
            if (非子) {
                迅捷搜::SQL::谓词 *节点 = 非子.get();
                while (节点->类型 == 迅捷搜::SQL::谓词类型::非 && !节点->子.empty()) {
                    节点 = &节点->子.front();
                }
                节点->子查询已物化 = true;
                节点->子查询文本集 = {"a.txt"};
                节点->子查询含空值 = true;
                假行 子行 = 文件;
                子行.名 = "b.txt";
                断言(!迅捷搜::SQL::求值(*非子, 子行), "NOT IN 子查询含 NULL 时 UNKNOWN 不命中");
                节点->子查询含空值 = false;
                断言(迅捷搜::SQL::求值(*非子, 子行), "NOT IN 子查询无 NULL 时 b.txt 命中");
            }
        }
        {
            // P1-20：IS [NOT] DISTINCT FROM NULL → IS NOT NULL / IS NULL
            const auto 不同 = 编译("SELECT * FROM alltable WHERE FName IS DISTINCT FROM NULL",
                                     错误, 位置);
            断言(不同 != nullptr && 不同->类型 == 迅捷搜::SQL::谓词类型::空测试 &&
                     不同->空测试类型为空 == false,
                 "IS DISTINCT FROM NULL 编译为 IS NOT NULL");
            if (不同) 断言(迅捷搜::SQL::求值(*不同, 文件), "非空文件名 IS DISTINCT FROM NULL");
            const auto 相同 = 编译("SELECT * FROM alltable WHERE FName IS NOT DISTINCT FROM NULL",
                                     错误, 位置);
            断言(相同 != nullptr && 相同->类型 == 迅捷搜::SQL::谓词类型::空测试 &&
                     相同->空测试类型为空 == true,
                 "IS NOT DISTINCT FROM NULL 编译为 IS NULL");
            if (相同) 断言(!迅捷搜::SQL::求值(*相同, 文件), "非空文件名 IS NOT DISTINCT FROM NULL 不命中");
            const auto 非空 = 编译("SELECT * FROM alltable WHERE FName IS DISTINCT FROM 1",
                                     错误, 位置);
            断言(非空 == nullptr, "IS DISTINCT FROM 右侧非 NULL 拒绝");
        }
        {
            // P1-20：LIKE ESCAPE 自定义转义符 + 归一化
            const auto 谓 =
                编译("SELECT * FROM alltable WHERE FName LIKE 'a#.%txt' ESCAPE '#'", 错误, 位置);
            断言(谓 != nullptr, "LIKE ESCAPE '#' 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "a#.% ESCAPE '#' 等价 a.%，命中 a.txt");
                假行 pdf = 文件;
                pdf.名 = "a.pdf";
                断言(!迅捷搜::SQL::求值(*谓, pdf), "a.pdf 不命中 a.%.txt 模式");
            }
            const auto 字面百分号 = 编译(
                "SELECT * FROM alltable WHERE FName LIKE 'a#%' ESCAPE '#'", 错误, 位置);
            断言(字面百分号 != nullptr, "转义百分号编译成功");
            if (字面百分号) 断言(!迅捷搜::SQL::求值(*字面百分号, 文件), "a#% ESCAPE '#' 是字面 %");
            const auto 悬空 = 编译("SELECT * FROM alltable WHERE FName LIKE 'a#' ESCAPE '#'",
                                     错误, 位置);
            断言(悬空 == nullptr, "转义符悬在模式末尾拒绝");
            断言(错误.find("LIKE ESCAPE函数无效") != std::string::npos, "LIKE ESCAPE 错误文案");
        }
        {
            // 显式 ESCAPE 是单个多字节 UTF-8 字符（PG 的“单字符”语义）
            const auto 多字节 = 编译("SELECT * FROM alltable WHERE FName LIKE 'a！%b' ESCAPE '！'",
                                     错误, 位置);
            断言(多字节 != nullptr, "多字节 ESCAPE '！' 编译成功");
            if (多字节) {
                假行 命中 = 文件;
                命中.名 = "a%b";
                断言(迅捷搜::SQL::求值(*多字节, 命中), "a！% ESCAPE '！' 等价 a 字面%命中");
                假行 不中 = 文件;
                不中.名 = "aXXb";
                断言(!迅捷搜::SQL::求值(*多字节, 不中), "多字节 ESCAPE 转义后的 % 不是通配符");
            }
            const auto 多字节星 = 编译("SELECT * FROM alltable WHERE FName LIKE 'a！*b' ESCAPE '！'",
                                       错误, 位置);
            断言(多字节星 != nullptr, "多字节 ESCAPE 字面 * 编译成功");
            if (多字节星) {
                假行 命中 = 文件;
                命中.名 = "a*b";
                断言(迅捷搜::SQL::求值(*多字节星, 命中), "多字节 ESCAPE 字面 * 命中");
                假行 不中 = 文件;
                不中.名 = "aXXb";
                断言(!迅捷搜::SQL::求值(*多字节星, 不中), "多字节 ESCAPE 转义后的 * 不是通配符");
            }
            const auto 多字节下划线 = 编译(
                "SELECT * FROM alltable WHERE FName LIKE 'a！_b' ESCAPE '！'", 错误, 位置);
            断言(多字节下划线 != nullptr, "多字节 ESCAPE 字面 _ 编译成功");
            if (多字节下划线) {
                假行 命中 = 文件;
                命中.名 = "a_b";
                断言(迅捷搜::SQL::求值(*多字节下划线, 命中), "多字节 ESCAPE 字面 _ 命中");
                假行 不中 = 文件;
                不中.名 = "aXb";
                断言(!迅捷搜::SQL::求值(*多字节下划线, 不中),
                     "多字节 ESCAPE 转义后的 _ 不是通配符");
            }
            const auto 多字节自身 = 编译(
                "SELECT * FROM alltable WHERE FName LIKE 'a！！b' ESCAPE '！'", 错误, 位置);
            断言(多字节自身 != nullptr, "多字节 ESCAPE 转义自身编译成功");
            if (多字节自身) {
                假行 命中 = 文件;
                命中.名 = "a！b";
                断言(迅捷搜::SQL::求值(*多字节自身, 命中), "多字节 ESCAPE 转义自身命中");
            }
            const auto 多字节悬空 = 编译(
                "SELECT * FROM alltable WHERE FName LIKE 'a！' ESCAPE '！'", 错误, 位置);
            断言(多字节悬空 == nullptr, "多字节 ESCAPE 悬在模式末尾拒绝");
            断言(错误.find("LIKE ESCAPE函数无效") != std::string::npos,
                 "多字节 ESCAPE 悬空错误文案");
            const auto 多字符 = 编译(
                "SELECT * FROM alltable WHERE FName LIKE 'a！%b' ESCAPE '！！'", 错误, 位置);
            断言(多字符 == nullptr, "多字符 ESCAPE 仍拒绝（必须是单个 UTF-8 字符）");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Ext IN ('txt','md')", 错误, 位置);
            断言(谓 != nullptr, "IN 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "txt 在集合里");
                假行 其它 = 文件;
                其它.扩展 = "pdf";
                断言(!迅捷搜::SQL::求值(*谓, 其它), "pdf 不在集合里");
            }
        }
        {
            // IN 列表允许 NULL（三值逻辑）：NULL 不能按空串/0 当普通集合项匹配。
            const auto 含空 = 编译("SELECT * FROM alltable WHERE Ext IN ('txt', NULL)", 错误, 位置);
            断言(含空 != nullptr, "IN 列表含 NULL 编译成功");
            if (含空) {
                断言(迅捷搜::SQL::求值(*含空, 文件), "txt 命中含 NULL 的 IN");
                假行 其它 = 文件;
                其它.扩展 = "pdf";
                断言(!迅捷搜::SQL::求值(*含空, 其它), "pdf 不命中含 NULL 的 IN");
                假行 无扩展 = 文件;
                无扩展.扩展 = "";
                断言(!迅捷搜::SQL::求值(*含空, 无扩展), "NULL 不能当空扩展名匹配");
            }
            const auto 非含空 = 编译("SELECT * FROM alltable WHERE Ext NOT IN ('txt', NULL)", 错误, 位置);
            断言(非含空 != nullptr, "NOT IN 列表含 NULL 编译成功");
            if (非含空) {
                假行 其它 = 文件;
                其它.扩展 = "pdf";
                断言(!迅捷搜::SQL::求值(*非含空, 其它), "NOT IN 含 NULL 未命中项应为 UNKNOWN 不命中");
            }
            const auto 整数含空 = 编译("SELECT * FROM alltable WHERE ID IN (1, NULL)", 错误, 位置);
            断言(整数含空 != nullptr, "整数列 IN 列表含 NULL 编译成功");
            if (整数含空) {
                假行 零号 = 文件;
                断言(!迅捷搜::SQL::求值(*整数含空, 零号), "ID=0 不命中 IN (1, NULL)");
            }
        }
        {
            const auto 续接 = 编译("SELECT * FROM alltable WHERE FName LIKE 'a'\n'.%'", 错误, 位置);
            断言(续接 != nullptr, "换行字符串续接编译成功");
            if (续接) 断言(迅捷搜::SQL::求值(*续接, 文件), "换行续接模式 a.% 命中 a.txt");
            const auto 括号LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE ('a.%')", 错误, 位置);
            断言(括号LIKE != nullptr, "括号包裹 LIKE 模式编译成功");
            if (括号LIKE) 断言(迅捷搜::SQL::求值(*括号LIKE, 文件), "括号包裹 LIKE 模式命中 a.txt");
            const auto 括号LIKE转义 = 编译("SELECT * FROM alltable WHERE FName LIKE ('a.%') ESCAPE '!'", 错误, 位置);
            断言(括号LIKE转义 != nullptr, "括号包裹 LIKE + ESCAPE 编译成功");
            if (括号LIKE转义) 断言(迅捷搜::SQL::求值(*括号LIKE转义, 文件), "括号包裹 LIKE + ESCAPE 命中 a.txt");
            const auto 括号ILIKE = 编译("SELECT * FROM alltable WHERE FName ILIKE ('A.%')", 错误, 位置);
            断言(括号ILIKE != nullptr, "括号包裹 ILIKE 模式编译成功");
            if (括号ILIKE) 断言(迅捷搜::SQL::求值(*括号ILIKE, 文件), "括号包裹 ILIKE 模式忽略大小写命中 a.txt");
            const auto 括号正则 = 编译("SELECT * FROM alltable WHERE FName ~ ('a\\..*')", 错误, 位置);
            断言(括号正则 != nullptr, "括号包裹正则编译成功");
            if (括号正则) 断言(迅捷搜::SQL::求值(*括号正则, 文件), "括号包裹正则命中 a.txt");
            const auto 括号转义符 = 编译("SELECT * FROM alltable WHERE FName LIKE '!a.%' ESCAPE ('!')", 错误, 位置);
            断言(括号转义符 != nullptr, "括号包裹 ESCAPE 字面量编译成功");
            if (括号转义符) 断言(迅捷搜::SQL::求值(*括号转义符, 文件), "括号包裹 ESCAPE 字面量命中 a.txt");
            const auto 嵌套括号转义符 = 编译("SELECT * FROM alltable WHERE FName LIKE '!a.%' ESCAPE (('!'))", 错误, 位置);
            断言(嵌套括号转义符 != nullptr, "嵌套括号 ESCAPE 字面量编译成功");
            if (嵌套括号转义符) 断言(迅捷搜::SQL::求值(*嵌套括号转义符, 文件), "嵌套括号 ESCAPE 字面量命中 a.txt");
            const auto U转义符 = 编译("SELECT * FROM alltable WHERE FName LIKE '!a.%' ESCAPE U&'\\0021'", 错误, 位置);
            断言(U转义符 != nullptr, "U& ESCAPE 字面量编译成功");
            if (U转义符) 断言(迅捷搜::SQL::求值(*U转义符, 文件), "U& ESCAPE 字面量解码后命中 a.txt");
            const auto 括号U转义符 = 编译("SELECT * FROM alltable WHERE FName LIKE '!a.%' ESCAPE (U&'\\0021')", 错误, 位置);
            断言(括号U转义符 != nullptr, "括号包裹 U& ESCAPE 字面量编译成功");
            if (括号U转义符) 断言(迅捷搜::SQL::求值(*括号U转义符, 文件), "括号包裹 U& ESCAPE 字面量命中 a.txt");
            const auto 嵌套注释LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE /* outer /* inner */ still */ 'a.%'", 错误, 位置);
            断言(嵌套注释LIKE != nullptr, "嵌套块注释后的 LIKE 模式编译成功");
            if (嵌套注释LIKE) 断言(迅捷搜::SQL::求值(*嵌套注释LIKE, 文件), "嵌套块注释后的 LIKE 模式命中 a.txt");
            const auto 换页LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE \x0c'a.%'", 错误, 位置);
            断言(换页LIKE != nullptr, "换页空白后的 LIKE 模式编译成功");
            if (换页LIKE) 断言(迅捷搜::SQL::求值(*换页LIKE, 文件), "换页空白后的 LIKE 模式命中 a.txt");
            const auto 垂直制表LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE \x0b'a.%'", 错误, 位置);
            断言(垂直制表LIKE != nullptr, "垂直制表空白后的 LIKE 模式编译成功");
            if (垂直制表LIKE) 断言(迅捷搜::SQL::求值(*垂直制表LIKE, 文件), "垂直制表空白后的 LIKE 模式命中 a.txt");
            const auto 换页续接LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE 'a.'\x0c\n'%'", 错误, 位置);
            断言(换页续接LIKE != nullptr, "换页空白加换行续接字符串编译成功");
            if (换页续接LIKE) 断言(迅捷搜::SQL::求值(*换页续接LIKE, 文件), "换页空白加换行续接 LIKE 模式命中 a.txt");
            const auto 换页ESCAPE = 编译("SELECT * FROM alltable WHERE FName LIKE '!a.%' ESCAPE \x0c('!')", 错误, 位置);
            断言(换页ESCAPE != nullptr, "换页空白后的 ESCAPE 编译成功");
            if (换页ESCAPE) 断言(迅捷搜::SQL::求值(*换页ESCAPE, 文件), "换页空白后的 ESCAPE 命中 a.txt");
            {
                假行 表情行 = 文件;
                表情行.名 = "😀.txt";
                const auto E代理对 = 编译("SELECT * FROM alltable WHERE FName = E'\\uD83D\\uDE00.txt'", 错误, 位置);
                断言(E代理对 != nullptr, "E 字符串 \\u 代理对编译成功");
                if (E代理对) 断言(迅捷搜::SQL::求值(*E代理对, 表情行), "E 字符串 \\u 代理对命中 😀.txt");
                const auto E代理对U = 编译("SELECT * FROM alltable WHERE FName = E'\\uD83D\\U0000DE00.txt'", 错误, 位置);
                断言(E代理对U != nullptr, "E 字符串 \\u+\\U 代理对编译成功");
                if (E代理对U) 断言(迅捷搜::SQL::求值(*E代理对U, 表情行), "E 字符串 \\u+\\U 代理对命中 😀.txt");
                假行 双表情行 = 文件;
                双表情行.名 = "😀😁";
                const auto E双代理对 = 编译("SELECT * FROM alltable WHERE FName = E'\\uD83D\\uDE00\\uD83D\\uDE01'", 错误, 位置);
                断言(E双代理对 != nullptr, "E 字符串双代理对编译成功");
                if (E双代理对) 断言(迅捷搜::SQL::求值(*E双代理对, 双表情行), "E 字符串双代理对命中 😀😁");
                const auto U六位代理对 = 编译("SELECT * FROM alltable WHERE FName = U&'\\+00D83D\\+00DE00.txt'", 错误, 位置);
                断言(U六位代理对 != nullptr, "U& 六位转义双代理对编译成功");
                if (U六位代理对) 断言(迅捷搜::SQL::求值(*U六位代理对, 表情行), "U& 六位转义双代理对命中 😀.txt");
                const auto U六加四代理对 = 编译("SELECT * FROM alltable WHERE FName = U&'\\+00D83D\\DE00.txt'", 错误, 位置);
                断言(U六加四代理对 != nullptr, "U& 六位高代理+四位低代理编译成功");
                if (U六加四代理对) 断言(迅捷搜::SQL::求值(*U六加四代理对, 表情行), "U& 六位高代理+四位低代理命中 😀.txt");
                const auto U四加六代理对 = 编译("SELECT * FROM alltable WHERE FName = U&'\\D83D\\+00DE00.txt'", 错误, 位置);
                断言(U四加六代理对 != nullptr, "U& 四位高代理+六位低代理编译成功");
                if (U四加六代理对) 断言(迅捷搜::SQL::求值(*U四加六代理对, 表情行), "U& 四位高代理+六位低代理命中 😀.txt");
                const auto U自定义转义代理对 = 编译("SELECT * FROM alltable WHERE FName = U&'!+00D83D!DE00.txt' UESCAPE '!'", 错误, 位置);
                断言(U自定义转义代理对 != nullptr, "U& 自定义转义符代理对编译成功");
                if (U自定义转义代理对) 断言(迅捷搜::SQL::求值(*U自定义转义代理对, 表情行), "U& 自定义转义符代理对命中 😀.txt");
                const auto U自定义四加六代理对 = 编译("SELECT * FROM alltable WHERE FName = U&'!D83D!+00DE00.txt' UESCAPE '!'", 错误, 位置);
                断言(U自定义四加六代理对 != nullptr, "U& 自定义转义符四加六代理对编译成功");
                if (U自定义四加六代理对) 断言(迅捷搜::SQL::求值(*U自定义四加六代理对, 表情行), "U& 自定义转义符四加六代理对命中 😀.txt");
                假行 续接行 = 文件;
                续接行.名 = "Wei.xin.exe";
                const auto U续接尾部UESCAPE = 编译("SELECT * FROM alltable WHERE FName = U&'Wei!002exin'\n'.exe' UESCAPE '!'", 错误, 位置);
                断言(U续接尾部UESCAPE != nullptr, "U& 续接尾部 UESCAPE 编译成功");
                if (U续接尾部UESCAPE) 断言(迅捷搜::SQL::求值(*U续接尾部UESCAPE, 续接行), "U& 续接尾部 UESCAPE 命中 Wei.xin.exe");
                const auto U续接段内转义 = 编译("SELECT * FROM alltable WHERE FName = U&'Wei'\n'!002exin.exe' UESCAPE '!'", 错误, 位置);
                断言(U续接段内转义 != nullptr, "U& 续接段内转义编译成功");
                if (U续接段内转义) 断言(迅捷搜::SQL::求值(*U续接段内转义, 续接行), "U& 续接段内转义命中 Wei.xin.exe");
            }
            {
                假行 斜杠行 = 文件;
                斜杠行.名 = "\\abc.txt";
                const auto 默认转义正 = 编译("SELECT * FROM alltable WHERE FName LIKE '\\a%'", 错误, 位置);
                断言(默认转义正 != nullptr, "LIKE 转义 a 编译成功");
                if (默认转义正) {
                    断言(迅捷搜::SQL::求值(*默认转义正, 文件), "LIKE 转义 a 命中 abc.txt");
                    断言(!迅捷搜::SQL::求值(*默认转义正, 斜杠行), "LIKE 转义 a 不命中反斜杠开头文件");
                }
                假行 汉字行 = 文件;
                汉字行.名 = "a报b.txt";
                假行 别字行 = 文件;
                别字行.名 = "a宝b.txt";
                const auto 转义汉字 = 编译("SELECT * FROM alltable WHERE FName LIKE '%\\报%'", 错误, 位置);
                断言(转义汉字 != nullptr, "LIKE 默认转义后接多字节汉字编译成功");
                if (转义汉字) {
                    断言(迅捷搜::SQL::求值(*转义汉字, 汉字行), "LIKE 转义汉字命中 a报b.txt");
                    断言(!迅捷搜::SQL::求值(*转义汉字, 别字行), "LIKE 转义汉字不命中 a宝b.txt");
                }
                {
                const auto 悬空LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE 'a\\'", 错误, 位置);
                断言(悬空LIKE == nullptr && !错误.empty(), "LIKE 默认转义不能以悬空反斜杠结尾");
                假行 反斜杠尾行 = 文件;
                反斜杠尾行.名 = "a\\";
                const auto 双反斜杠LIKE = 编译("SELECT * FROM alltable WHERE FName LIKE 'a\\\\'", 错误, 位置);
                断言(双反斜杠LIKE != nullptr, "LIKE 成对反斜杠编译成功");
                if (双反斜杠LIKE) {
                    断言(迅捷搜::SQL::求值(*双反斜杠LIKE, 反斜杠尾行), "LIKE 成对反斜杠匹配字面反斜杠结尾");
                }
                }
                假行 星行 = 文件;
                星行.名 = "*star.txt";
                假行 斜星行 = 文件;
                斜星行.名 = "\\anything.txt";
                const auto 显式转义星 = 编译("SELECT * FROM alltable WHERE FName LIKE '!*%' ESCAPE '!'", 错误, 位置);
                断言(显式转义星 != nullptr, "LIKE 显式转义星号编译成功");
                if (显式转义星) {
                    断言(迅捷搜::SQL::求值(*显式转义星, 星行), "显式转义字面星号命中 *star.txt");
                    断言(!迅捷搜::SQL::求值(*显式转义星, 斜星行), "显式转义字面星号不命中反斜杠开头文件");
                }
            }
            const auto U标识符 = 编译("SELECT U&\"FName\" UESCAPE '!' FROM alltable WHERE FName = 'a.txt'", 错误, 位置);
            断言(U标识符 != nullptr, "U& 标识符 + UESCAPE 编译成功");
            if (U标识符) 断言(迅捷搜::SQL::求值(*U标识符, 文件), "U& 标识符 SQL 命中 a.txt");
            const auto U等值 = 编译("SELECT * FROM alltable WHERE FName = U&'a\\002etxt'", 错误, 位置);
            断言(U等值 != nullptr, "U& Unicode 转义等值编译成功");
            if (U等值) 断言(迅捷搜::SQL::求值(*U等值, 文件), "U& 解码 a.txt 命中");
            const auto ULIKE = 编译("SELECT * FROM alltable WHERE FName LIKE U&'%.\\0074xt'", 错误, 位置);
            断言(ULIKE != nullptr, "U& LIKE 编译成功");
            if (ULIKE) 断言(迅捷搜::SQL::求值(*ULIKE, 文件), "U& LIKE %.txt 命中 a.txt");
            const auto U自定义 = 编译("SELECT * FROM alltable WHERE FName = U&'a!002etxt' UESCAPE '!'", 错误, 位置);
            断言(U自定义 != nullptr, "U& UESCAPE 编译成功");
            if (U自定义) 断言(迅捷搜::SQL::求值(*U自定义, 文件), "U& UESCAPE 解码 a.txt 命中");
            假行 表情 = 文件;
            表情.名 = "a\xF0\x9F\x98\x80" "b";
            const auto U代理对 = 编译("SELECT * FROM alltable WHERE FName = U&'a\\D83D\\DE00b'", 错误, 位置);
            断言(U代理对 != nullptr, "U& 代理对编译成功");
            if (U代理对) {
                断言(迅捷搜::SQL::求值(*U代理对, 表情), "U& 代理对解码命中 emoji");
                断言(!迅捷搜::SQL::求值(*U代理对, 文件), "U& 代理对不命中 a.txt");
            }
            const auto U六位 = 编译("SELECT * FROM alltable WHERE FName = U&'a\\+01F600b'", 错误, 位置);
            断言(U六位 != nullptr, "U& 六位转义编译成功");
            if (U六位) 断言(迅捷搜::SQL::求值(*U六位, 表情), "U& 六位转义解码命中 emoji");
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE FName LIKE '%.txt'", 错误, 位置);
            断言(谓 != nullptr, "LIKE 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "a.txt LIKE %.txt");
                假行 大写 = 文件;
                大写.名 = "a.TXT";
                断言(!迅捷搜::SQL::求值(*谓, 大写), "LIKE 区分大小写：a.TXT 不命中");
                假行 pdf = 文件;
                pdf.名 = "a.pdf";
                断言(!迅捷搜::SQL::求值(*谓, pdf), "a.pdf 不命中");
            }
        }
        {
            // PG LIKE 反斜杠转义：SQL 字符串里的 \\ 在模式中是字面 \; 路径 LIKE 才能匹配
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Path LIKE 'C:\\\\dir\\\\%'", 错误, 位置);
            断言(谓 != nullptr, "路径 LIKE 编译成功");
            if (谓) {
                断言(!迅捷搜::SQL::求值(*谓, 文件), "C:\\a.txt 不是 C:\\dir\\ 子树，不命中");
            }
            const auto 子树谓 = 编译("SELECT * FROM alltable WHERE Path LIKE 'C:\\\\%'", 错误, 位置);
            断言(子树谓 != nullptr, "盘符路径 LIKE 编译成功");
            if (子树谓) {
                断言(迅捷搜::SQL::求值(*子树谓, 文件), "C:\\a.txt 命中 C:\\%");
            }
        }
        {
            // Path/ParentPath 的前后通配模式：编译为路径段预筛，语义必须与整路径 %字面量% 一致
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Path LIKE '%123%'", 错误, 位置);
            断言(谓 != nullptr, "Path %123% 编译成功");
            if (谓) {
                假行 命中 = 文件;
                命中.路径 = "C:\\docs\\123\\a.txt";
                断言(迅捷搜::SQL::求值(*谓, 命中), "路径段含 123 命中");
                假行 不命中 = 文件;
                不命中.路径 = "C:\\docs\\a.txt";
                断言(!迅捷搜::SQL::求值(*谓, 不命中), "路径段不含 123 不命中");
            }
            const auto 父谓 = 编译("SELECT * FROM alltable WHERE ParentPath LIKE '%123%'", 错误, 位置);
            断言(父谓 != nullptr, "ParentPath %123% 编译成功");
            if (父谓) {
                假行 父命中 = 文件;
                父命中.父路径 = "C:\\123\\docs";
                父命中.路径 = "C:\\123\\docs\\a.txt";
                断言(迅捷搜::SQL::求值(*父谓, 父命中), "父路径段含 123 命中");
                假行 父不命中 = 文件;
                父不命中.父路径 = "C:\\docs";
                父不命中.路径 = "C:\\docs\\a.txt";
                断言(!迅捷搜::SQL::求值(*父谓, 父不命中), "父路径段不含 123 不命中");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE FName ILIKE '%.TXT'", 错误, 位置);
            断言(谓 != nullptr, "ILIKE 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "ILIKE 不区分大小写：a.txt 命中 %.TXT");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE NOT IsDir", 错误, 位置);
            断言(谓 != nullptr, "NOT 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "非目录命中");
                断言(!迅捷搜::SQL::求值(*谓, 目录行), "目录不命中");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE IsDir = true", 错误, 位置);
            断言(谓 != nullptr, "IsDir = true 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 目录行), "目录命中");
                断言(!迅捷搜::SQL::求值(*谓, 文件), "文件不命中");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE IsDir = false", 错误, 位置);
            断言(谓 != nullptr, "IsDir = false 编译成功（false 序列化成空对象）");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "文件命中");
                断言(!迅捷搜::SQL::求值(*谓, 目录行), "目录不命中");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size >= 1.5", 错误, 位置);
            断言(谓 != nullptr, "浮点比较编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "2000 >= 1.5");
                假行 小 = 文件;
                小.大小 = 1;
                断言(!迅捷搜::SQL::求值(*谓, 小), "1 >= 1.5 不成立");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ParentPath IS NULL", 错误, 位置);
            断言(谓 != nullptr, "IS NULL 编译成功");
            if (谓) {
                假行 无父 = 文件;
                无父.父路径 = "";
                断言(迅捷搜::SQL::求值(*谓, 无父), "空父路径视为 NULL");
                断言(!迅捷搜::SQL::求值(*谓, 文件), "C:\\ 不是 NULL");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE ModTime > '2026-01-01'", 错误, 位置);
            断言(谓 != nullptr, "时间比较编译成功");
            if (谓) {
                // 旧源口径：常量=本地零点（naive+Bias*60），行值同域构造，边界语义机器无关
                std::int64_t 界秒 = 0;
                断言(迅捷搜::SQL::解析时间秒("2026-01-01", 界秒), "界值解析");
                假行 新 = 文件;
                新.修改秒 = 界秒 + 3600;
                断言(迅捷搜::SQL::求值(*谓, 新), "2026-01-01 01:00 > 2026-01-01");
                假行 恰好 = 文件;
                恰好.修改秒 = 界秒;
                断言(!迅捷搜::SQL::求值(*谓, 恰好), "恰好本地 2026-01-01 00:00 不 > 自身");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size > 100 AND Ext = 'txt'", 错误, 位置);
            断言(谓 != nullptr, "AND 编译成功");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "2000>100 且 txt");
                假行 其它 = 文件;
                其它.扩展 = "md";
                断言(!迅捷搜::SQL::求值(*谓, 其它), "扩展不符");
            }
        }
        {
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size < 5 OR Ext = 'pdf'", 错误, 位置);
            断言(谓 != nullptr, "OR 编译成功");
            if (谓) {
                假行 pdf = 文件;
                pdf.扩展 = "pdf";
                断言(迅捷搜::SQL::求值(*谓, pdf), "pdf 命中 OR");
                假行 都不 = 文件;
                都不.扩展 = "md";
                都不.大小 = 5000;
                断言(!迅捷搜::SQL::求值(*谓, 都不), "都不满足");
            }
        }
        // 失败路径：必须报错，不能静默放行
        {
            错误.clear();
            位置 = -1;
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Foo = 1", 错误, 位置);
            断言(谓 == nullptr, "未知列 Foo 编译失败");
            断言(错误.find("未知列名") != std::string::npos, "错误信息含『未知列名』");
        }
        {
            错误.clear();
            位置 = -1;
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size + 1 > 3", 错误, 位置);
            断言(谓 == nullptr, "算术表达式左侧不是列 → 失败");
        }
        {
            错误.clear();
            位置 = -1;
            const auto 谓 = 编译("SELECT * FROM alltable WHERE Size > Ext", 错误, 位置);
            断言(谓 == nullptr, "比较右侧不是常量 → 失败");
        }
        {
            错误.clear();
            位置 = -1;
            const auto 谓 = 编译("SELECT * FROM alltable", 错误, 位置);
            断言(谓 != nullptr, "无 WHERE → 恒真谓词");
            if (谓) {
                断言(迅捷搜::SQL::求值(*谓, 文件), "恒真对任意行成立");
            }
        }
    }

    // ==================== 6-3：强制 SQL 链路 ====================
    {
        const auto 好 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size > 1024 AND IsDir = false");
        断言(好.成功, "链路：合法 SQL 编译成功");
        断言(好.条件 != nullptr, "链路：产出谓词");

        const auto 无 = 迅捷搜::SQL::编译SQL查询("SELECT * FROM alltable");
        断言(无.成功 && 无.条件 != nullptr, "链路：无 WHERE 也成功（恒真）");
        断言(无.错误字节位置 == -1, "链路：成功时错误位置为 -1");

        const auto 坏 = 迅捷搜::SQL::编译SQL查询("SELECT FROM");
        断言(!坏.成功, "链路：语法错失败");
        断言(!坏.错误信息.empty(), "链路：有错误信息");
        断言(坏.错误字节位置 >= 0, "链路：有字节位置（字符序已换算）");

        std::string 深 = "SELECT * FROM alltable WHERE ";
        for (int i = 0; i < 130; ++i) {
            深 += "(";
        }
        深 += "1";
        for (int i = 0; i < 130; ++i) {
            深 += ")";
        }
        const auto 深结果 = 迅捷搜::SQL::编译SQL查询(深);
        断言(!深结果.成功, "链路：130 层括号被入口拦截");
        断言(深结果.错误信息.find("嵌套过深") != std::string::npos, "链路：错误信息含『嵌套过深』");

        const auto 插入 = 迅捷搜::SQL::编译SQL查询("INSERT INTO t VALUES (1)");
        断言(!插入.成功, "链路：INSERT 不支持");
        断言(插入.错误信息.find("SELECT") != std::string::npos, "链路：提示只支持 SELECT");

        const auto 未知列 = 迅捷搜::SQL::编译SQL查询("SELECT * FROM alltable WHERE Foo = 1");
        断言(!未知列.成功, "链路：未知列失败");
        断言(未知列.错误信息.find("未知列名") != std::string::npos, "链路：错误含『未知列名』");

        const auto 中文 = 迅捷搜::SQL::编译SQL查询("SELECT * FROM alltable WHERE 文件大小 > 1024");
        断言(中文.成功, "链路：中文列名成功（UTF-8 不转码）");

        const auto 空串 = 迅捷搜::SQL::编译SQL查询("");
        断言(!空串.成功, "链路：空 SQL 失败");
        断言(!空串.错误信息.empty(), "链路：空 SQL 有错误信息");
    }

    // ==================== 6-4：SQL 谓词接到真实库行 ====================
    {
        using namespace 迅捷搜::存储;
        using 迅捷搜::SQL::列类型;
        字段表 表;
        表.添加(std::string{字段_文件名索引}, 字段数据类型::整数, 4);
        表.添加(std::string{字段_文件类型}, 字段数据类型::字节, 1);
        表.添加(std::string{字段_父索引}, 字段数据类型::整数, 4);
        表.添加(std::string{字段_文件编号}, 字段数据类型::长整数, 8);
        表.添加(std::string{字段_文件评分}, 字段数据类型::短整数, 2);
        表.添加(std::string{字段_文件大小}, 字段数据类型::长整数, 6);
        表.添加(std::string{字段_文件属性}, 字段数据类型::短整数, 2);
        表.添加(std::string{字段_创建时间}, 字段数据类型::时间, 5);
        表.添加(std::string{字段_修改时间}, 字段数据类型::时间, 5);
        表.添加(std::string{字段_访问时间}, 字段数据类型::时间, 5);
        断言(表.行宽() == 42, "测试库行宽 42");

        数据库内存 库(表);
        断言(库.预建区块(8), "预建 8 槽");
        名字池 名字池;
        const std::int32_t 根 = 库.分配ID();
        const std::int32_t 目录 = 库.分配ID();
        const std::int32_t 文件 = 库.分配ID();
        断言(根 >= 0 && 目录 == 根 + 1 && 文件 == 目录 + 1, "ID 依次递增");

        库.置文件名索引(根, 名字池.新建("C:"));
        库.写字段(根, 字段_文件类型, 255);
        库.写字段(根, 字段_父索引, 根);  // 自引用 = 到顶（真实库盘符根同此）

        库.置文件名索引(目录, 名字池.新建("docs"));
        库.写字段(目录, 字段_文件类型, 255);
        库.写字段(目录, 字段_父索引, 根);

        库.置文件名索引(文件, 名字池.新建("a.txt"));
        库.写字段(文件, 字段_文件类型, 97);  // 默认筛选器 97=视频
        库.写字段(文件, 字段_父索引, 目录);
        库.写字段(文件, 字段_文件大小, 2000);
        库.写字段(文件, 字段_文件评分, 50);
        库.写字段(文件, 字段_文件属性, 迅捷搜::存储::压缩文件属性(0x20));
        库.写字段(文件, 字段_文件编号, 12345);
        std::int64_t 库时间 = 0;
        断言(迅捷搜::SQL::解析时间秒("2026-01-01", 库时间), "夹具 2026-01-01 解析");
        库时间 += 11644473600LL;  // Unix 秒 → 1601 起秒
        库.写字段(文件, 字段_修改时间, 库时间);

        迅捷搜::索引::父目录子链索引 子链;
        子链.置位目录(根);
        子链.置位目录(目录);
        子链.添加子ID(根, 目录);
        子链.添加子ID(目录, 文件);
        迅捷搜::筛选器::文件筛选器 筛选器;

        迅捷搜::SQL::数据库行取值 行(库, 名字池, nullptr, nullptr, &子链, &筛选器);
        const std::string 分隔符(1, 迅捷搜::平台::路径分隔符());
        const std::string 期望父路径 = std::string("C:") + 分隔符 + "docs";
        const std::string 期望文件路径 = 期望父路径 + 分隔符 + "a.txt";
        行.置ID(文件);
        断言(行.取文本(列类型::文件名) == "a.txt", "文件名");
        断言(行.取文本(列类型::扩展名) == "txt", "扩展名");
        断言(行.取文本(列类型::主文件名) == "a", "主文件名");
        断言(行.取文本(列类型::父名称) == "docs", "父名称");
        断言(行.取文本(列类型::父路径) == 期望父路径, "父路径");
        断言(行.取文本(列类型::文件路径) == 期望文件路径, "文件路径");
        断言(行.取文本(列类型::根目录) == "C:", "根目录");
        断言(行.取整数(列类型::层数) == 2, "层数 2（根→docs→a.txt）");
        // 路径特征/分段预筛必须是完整路径的「必要条件」：能匹配的段必须放行，不能匹配的段必须拒绝。
        const std::uint32_t 本地LIKE掩码 = 1u | 2u | 4u;
        断言(行.路径组件是否匹配(列类型::文件路径, "*a*", 本地LIKE掩码), "路径段 a 命中");
        断言(行.路径组件是否匹配(列类型::文件路径, "*docs*", 本地LIKE掩码), "路径段 docs 命中");
        断言(!行.路径组件是否匹配(列类型::文件路径, "*zzz*", 本地LIKE掩码),
             "路径段 zzz 不命中");
        断言(行.路径组件是否匹配(列类型::父路径, "*docs*", 本地LIKE掩码), "父路径段 docs 命中");
        断言(!行.路径组件是否匹配(列类型::父路径, "*a*", 本地LIKE掩码), "父路径段不含 a");
        断言(行.取整数(列类型::文件大小) == 2000, "文件大小");
        断言(行.取整数(列类型::文件评分) == 50, "文件评分");
        断言(行.取整数(列类型::文件属性) == 1, "文件属性（库内 2 字节压缩编码）");
        断言(行.取整数(列类型::文件编号) == 12345, "文件编号");
        {
            const auto Frn链路 = 迅捷搜::SQL::编译SQL查询(
                "SELECT * FROM alltable WHERE Frn = 12345");
            断言(Frn链路.成功 && Frn链路.条件 != nullptr, "Frn 真实行链路编译成功");
            if (Frn链路.条件) {
                行.置ID(文件);
                断言(迅捷搜::SQL::求值(*Frn链路.条件, 行), "Frn = 12345 命中文件行");
                行.置ID(目录);
                断言(!迅捷搜::SQL::求值(*Frn链路.条件, 行), "Frn = 12345 不命中目录行");
            }
            行.置ID(文件);  // 恢复后续断言依赖的文件行
        }
        断言(行.取布尔(列类型::是否为目录) == false, "文件不是目录");
        断言(行.取时间秒(列类型::修改时间) == 库时间 - 11644473600LL,
             "修改时间换算成 1970 起秒");
        断言(行.取整数(列类型::ID) == 文件, "ID = 文件ID");
        断言(行.取整数(列类型::父目录ID) == 目录, "父目录ID = 目录ID");
        断言(行.取文本(列类型::文件类型) == "视频", "FileType 走筛选器文本名（97=视频）");
        断言(行.取整数(列类型::子树文件数) == 0, "文件子树文件数为 0");
        {
            std::vector<std::string_view> 路径段;
            行.遍历文本(列类型::任何父名称,
                        [&](std::string_view 段) { 路径段.push_back(段); });
            断言(路径段.size() == 3 && 路径段[0] == "a.txt" && 路径段[1] == "docs" &&
                     路径段[2] == "C:",
                 "AnyParent = 自身名 + 父链（旧源 取路径数组 顺序）");
        }

        {
            const std::int32_t 点目录 = 库.分配ID();
            库.置文件名索引(点目录, 名字池.新建("t.A.T.u. - The Best_18808207"));
            库.写字段(点目录, 字段_文件类型, 255);
            行.置ID(点目录);
            断言(行.取文本(列类型::扩展名).empty(), "目录名带点也没有扩展名");
            断言(行.取文本(列类型::主文件名) == "t.A.T.u. - The Best_18808207",
                 "目录主文件名不按点切");
        }
        行.置ID(目录);
        断言(行.取布尔(列类型::是否为目录), "docs 是目录");        断言(行.取文本(列类型::文件路径) == 期望父路径, "目录路径 C:/docs 或 C:\\docs");
        断言(行.取整数(列类型::层数) == 1, "docs 层数 1");
        断言(行.取整数(列类型::子树文件数) == 1, "docs 子树文件数 1");
        断言(行.取整数(列类型::子树目录数) == 0, "docs 子树目录数 0");
        断言(行.取整数(列类型::子树条目数) == 1, "docs 子树条目数 1");
        断言(行.取整数(列类型::直接子文件数) == 1, "docs 直接子文件数 1");
        断言(行.取整数(列类型::直接子目录数) == 0, "docs 直接子目录数 0");

        行.置ID(根);
        断言(行.取文本(列类型::文件路径) == "C:", "根路径就是 C:");
        断言(行.取整数(列类型::层数) == 0, "根层数 0");
        断言(行.取整数(列类型::子树文件数) == 1, "根子树文件数 1");
        断言(行.取整数(列类型::子树目录数) == 1, "根子树目录数 1");
        断言(行.取整数(列类型::子树条目数) == 2, "根子树条目数 2");
        断言(行.取整数(列类型::直接子文件数) == 0, "根直接子文件数 0");
        断言(行.取整数(列类型::直接子目录数) == 1, "根直接子目录数 1");

        // 谓词真跑在库行上（列名以 列名表 为准：FName / Size / ParentPath / ModTime）
        {
            const auto 链路 = 迅捷搜::SQL::编译SQL查询(
                "SELECT * FROM alltable WHERE FName LIKE '%.txt' AND Size > 1000");
            断言(链路.成功, "库行链路编译成功");
            if (链路.条件) {
                行.置ID(文件);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "a.txt + 2000 命中");
                行.置ID(目录);
                断言(!迅捷搜::SQL::求值(*链路.条件, 行), "docs 不命中（非 .txt）");
            }
        }
        {
            const std::string 等值SQL = "SELECT * FROM alltable WHERE ParentPath = 'C:" +
                                        分隔符 + "docs' AND isdir = false";
            const auto 链路 = 迅捷搜::SQL::编译SQL查询(等值SQL);
            断言(链路.成功, "父路径等值编译成功");
            if (链路.条件) {
                行.置ID(文件);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "文件父路径等值命中");
                行.置ID(目录);
                断言(!迅捷搜::SQL::求值(*链路.条件, 行), "目录被 isdir=false 排除");
            }
        }
        {
            const auto 链路 = 迅捷搜::SQL::编译SQL查询(
                "SELECT * FROM alltable WHERE AnyParent = 'docs'");
            断言(链路.成功, "AnyParent 等值编译成功");
            if (链路.条件) {
                行.置ID(文件);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "AnyParent 命中父目录 docs");
                const auto 自身 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE AnyParent = 'a.txt'");
                if (自身.条件) {
                    断言(迅捷搜::SQL::求值(*自身.条件, 行), "AnyParent 命中自身名");
                }
                const auto 不命中 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE AnyParent = 'zzz'");
                if (不命中.条件) {
                    断言(!迅捷搜::SQL::求值(*不命中.条件, 行), "AnyParent 不命中无关段");
                }
                const auto 列比较 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE AnyParent = ParentName");
                断言(列比较.成功, "AnyParent 与列比较编译成功");
                if (列比较.条件) {
                    断言(迅捷搜::SQL::求值(*列比较.条件, 行), "AnyParent 与 ParentName 列命中");
                }
                const auto 自列比较 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE FName = FName");
                断言(自列比较.成功, "普通文本列对列比较编译成功");
                if (自列比较.条件) {
                    断言(迅捷搜::SQL::求值(*自列比较.条件, 行), "FName = FName 恒真");
                }
                // AnyParent 是多值列：LOWER/UPPER 必须逐段求值，不能退化成
                // 对 取文本(AnyParent) 的空串求值；IN 也必须按折叠后的段比较。
                auto 判 = [&](const char *sql) {
                    const auto 查询 = 迅捷搜::SQL::编译SQL查询(sql);
                    return 查询.成功 && 查询.条件 != nullptr &&
                           迅捷搜::SQL::求值(*查询.条件, 行);
                };
                断言(判("SELECT * FROM alltable WHERE LOWER(AnyParent) = 'a.txt'"),
                     "AnyParent LOWER 等值命中自身名");
                断言(判("SELECT * FROM alltable WHERE LOWER(AnyParent) = 'DOCS'"),
                     "AnyParent LOWER 折叠后命中父目录");
                断言(判("SELECT * FROM alltable WHERE UPPER(AnyParent) = 'A.TXT'"),
                     "AnyParent UPPER 折叠后命中自身名");
                断言(判("SELECT * FROM alltable WHERE LOWER(AnyParent) LIKE '%.TXT'"),
                     "AnyParent LOWER LIKE 命中自身名");
                断言(判("SELECT * FROM alltable WHERE UPPER(AnyParent) IN ('DOCS')"),
                     "AnyParent UPPER IN 命中父目录");
                断言(!判("SELECT * FROM alltable WHERE LOWER(AnyParent) = 'zzz'"),
                     "AnyParent LOWER 等值不命中无关段");
                const auto 列列函数 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE UPPER(FName) = FName");
                断言(!列列函数.成功 || 列列函数.条件 == nullptr ||
                         !迅捷搜::SQL::求值(*列列函数.条件, 行),
                     "文本列对列比较不能忽略左侧 LOWER/UPPER（a.txt 上 UPPER 不等于自身）");
                断言(判("SELECT * FROM alltable WHERE LOWER(AnyParent) = FName"),
                     "AnyParent LOWER 列对列命中自身名");
                断言(!判("SELECT * FROM alltable WHERE UPPER(AnyParent) = FName"),
                     "AnyParent UPPER 列对列折叠后不命中 a.txt");
                const auto 列列承诺 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE LENGTH(FName) = FName");
                断言(!列列承诺.成功, "列对列比较拒绝未支持的标量函数");
                // AnyParent 的任何文本标量函数都必须逐段求值；不能对 取文本(AnyParent)
                // 返回的空串求值（会得到 LENGTH=0、SUBSTRING 全空等静默错值）。
                断言(判("SELECT * FROM alltable WHERE LENGTH(AnyParent) = 5"),
                     "AnyParent LENGTH 命中自身名 a.txt（长度 5）");
                断言(判("SELECT * FROM alltable WHERE LENGTH(AnyParent) = 4"),
                     "AnyParent LENGTH 命中父目录 docs（长度 4）");
                断言(!判("SELECT * FROM alltable WHERE LENGTH(AnyParent) = 0"),
                     "AnyParent LENGTH 不得对空串返回 0 长度");
                断言(判("SELECT * FROM alltable WHERE SUBSTRING(AnyParent, 1, 1) = 'd'"),
                     "AnyParent SUBSTRING 命中父目录首字符 d");
                断言(判("SELECT * FROM alltable WHERE COALESCE(AnyParent, 'zzz') = 'docs'"),
                     "AnyParent COALESCE 逐段命中 docs");
                断言(判("SELECT * FROM alltable WHERE NULLIF(AnyParent, 'a.txt') = 'docs'"),
                     "AnyParent NULLIF 逐段比较命中 docs");
                断言(判("SELECT * FROM alltable WHERE CAST(AnyParent AS TEXT) = 'a.txt'"),
                     "AnyParent CAST AS TEXT 命中自身名");
                // 内置整数列的文本常量不能静默按 0 比较：PG 风格里未知文本常量按列类型解析。
                const std::string 文本ID = std::to_string(文件);
                const std::string ID等值SQL =
                    "SELECT * FROM alltable WHERE ID = '" + 文本ID + "'";
                const std::string ID集合SQL =
                    "SELECT * FROM alltable WHERE ID IN ('" + 文本ID + "')";
                断言(判(ID等值SQL.c_str()), "内置整数列 ID 文本常量等值命中");
                断言(判(ID集合SQL.c_str()), "内置整数列 ID 文本常量 IN 命中");
                断言(!判("SELECT * FROM alltable WHERE ID = 'abc'"),
                     "内置整数列非法文本常量不得误命中");
                const auto 整数文本编译 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE ID = 'abc'");
                断言(!整数文本编译.成功, "内置整数列非法文本常量应编译报错");
            }
        }
        {
            const auto 链路 = 迅捷搜::SQL::编译SQL查询(
                "SELECT * FROM alltable WHERE FileType = '视频'");
            断言(链路.成功, "FileType 文本等值编译成功");
            if (链路.条件) {
                行.置ID(文件);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "FileType=视频 命中");
                const auto 不命中 = 迅捷搜::SQL::编译SQL查询(
                    "SELECT * FROM alltable WHERE FileType = '文档'");
                if (不命中.条件) {
                    断言(!迅捷搜::SQL::求值(*不命中.条件, 行), "FileType=文档 不命中");
                }
            }
        }
        {
            const auto 链路 = 迅捷搜::SQL::编译SQL查询(
                "SELECT * FROM alltable WHERE TreeFileCount = 1 AND isdir = true");
            断言(链路.成功, "统计列编译成功");
            if (链路.条件) {
                行.置ID(根);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "根子树文件数=1");
                行.置ID(目录);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "docs 子树文件数=1");
            }
        }
        {
            const auto 链路 = 迅捷搜::SQL::编译SQL查询(
                "SELECT * FROM alltable WHERE ModTime >= '2026-01-01'");
            断言(链路.成功, "时间过滤编译成功");
            if (链路.条件) {
                行.置ID(文件);
                断言(迅捷搜::SQL::求值(*链路.条件, 行), "2026-01-01 命中 >=");
            }
        }
    }

    // ==================== 6-5：查询计划（ORDER BY / LIMIT / OFFSET）====================
    {
        using 迅捷搜::SQL::列类型;
        迅捷搜::SQL::SQL查询计划 计划;
        std::string 错误;
        int 位置 = -1;

        const bool 好 = 迅捷搜::SQL::解析查询计划(
            "SELECT * FROM alltable WHERE Size > 10 ORDER BY Size DESC, FName LIMIT 5 OFFSET 2", 计划, 错误,
            位置);
        断言(好, "排序+分页解析成功");
        断言(计划.目标为星号, "SELECT * → 目标为星号");
        断言(计划.排序.size() == 2, "两项排序");
        断言(计划.排序[0].列 == 列类型::文件大小 && !计划.排序[0].升序, "Size DESC");
        断言(计划.排序[1].列 == 列类型::文件名 && 计划.排序[1].升序, "FName 默认升序");
        断言(计划.限制数量 == 5, "LIMIT 5");
        断言(计划.偏移数量 == 2, "OFFSET 2");

        const bool 无 = 迅捷搜::SQL::解析查询计划("SELECT * FROM alltable", 计划, 错误, 位置);
        断言(无, "无 WHERE/ORDER/LIMIT 成功");
        断言(计划.条件 != nullptr, "无 WHERE 仍给恒真谓词");
        断言(计划.限制数量 == -1 && 计划.偏移数量 == 0, "默认不限");

        const bool 列 = 迅捷搜::SQL::解析查询计划("SELECT FName FROM alltable", 计划, 错误, 位置);
        断言(列 && !计划.目标为星号, "显式列 → 非星号");

        // D-345：超出 int32 的 LIMIT 字面量在 PG AST 里是 fval 文本。旧实现 strtod→int64
        // 越界成 INT64_MIN，被误判“LIMIT 不能为负数”；纯整数文本必须走 int64 解析。
        {
            const bool 大 = 迅捷搜::SQL::解析查询计划(
                "SELECT * FROM alltable LIMIT 9223372036854775807", 计划, 错误, 位置);
            断言(大 && 计划.限制数量 == INT64_MAX, "D-345 LIMIT 9223372036854775807 不再被当负数拒绝");
            const bool 浮大 = 迅捷搜::SQL::解析查询计划(
                "SELECT * FROM alltable LIMIT 1e19", 计划, 错误, 位置);
            断言(浮大 && 计划.限制数量 == INT64_MAX, "D-345 LIMIT 1e19 按数值饱和为 INT64_MAX");
            const bool 小数限 = 迅捷搜::SQL::解析查询计划(
                "SELECT * FROM alltable LIMIT 1.9", 计划, 错误, 位置);
            断言(!小数限, "D-414 LIMIT 1.9 拒绝（不静默截断为 1）");
            断言(错误.find("整数") != std::string::npos, "D-414 LIMIT 小数错误含『整数』");
            const bool 小数偏 = 迅捷搜::SQL::解析查询计划(
                "SELECT * FROM alltable OFFSET 2.5", 计划, 错误, 位置);
            断言(!小数偏, "D-414 OFFSET 2.5 拒绝（不静默截断为 2）");
        }

        const bool 坏 = 迅捷搜::SQL::解析查询计划("SELECT * FROM alltable ORDER BY Foo", 计划, 错误, 位置);
        断言(!坏, "ORDER BY 未知列失败");
        断言(错误.find("未知列名") != std::string::npos, "错误含『未知列名』");
        断言(位置 >= 0, "有错误字节位置");

        const bool 表达式 =
            迅捷搜::SQL::解析查询计划("SELECT * FROM alltable ORDER BY Size + 1", 计划, 错误, 位置);
        断言(!表达式, "ORDER BY 表达式拒绝");

        const bool 中文 = 迅捷搜::SQL::解析查询计划("SELECT * FROM alltable ORDER BY 文件大小 DESC LIMIT 3",
                                               计划, 错误, 位置);
        断言(中文 && 计划.排序.size() == 1 && !计划.排序[0].升序 && 计划.限制数量 == 3,
             "中文列名 + LIMIT 3");

        // 回归：整数常量 0 被 protobuf JSON 省略内层字段（{"ival":{}}），取常量整数 须按 0 受理。
        // 旧实现内层缺失返回 false → LIMIT 0 / OFFSET 0 编译失败。
        const bool 零限制 = 迅捷搜::SQL::解析查询计划("SELECT * FROM alltable LIMIT 0", 计划, 错误, 位置);
        断言(零限制 && 计划.限制数量 == 0, "LIMIT 0 解析成功且限制数量=0");
        const bool 零偏移 = 迅捷搜::SQL::解析查询计划("SELECT * FROM alltable OFFSET 0", 计划, 错误, 位置);
        断言(零偏移 && 计划.偏移数量 == 0, "OFFSET 0 解析成功且偏移数量=0");
        const bool 零分页 = 迅捷搜::SQL::解析查询计划("SELECT * FROM alltable LIMIT 0 OFFSET 0", 计划, 错误, 位置);
        断言(零分页 && 计划.限制数量 == 0 && 计划.偏移数量 == 0, "LIMIT 0 OFFSET 0 同时受理");
        const bool 零having = 迅捷搜::SQL::解析查询计划(
            "SELECT IsDir FROM alltable GROUP BY IsDir HAVING COUNT(*) > 0", 计划, 错误, 位置);
        断言(零having, "HAVING COUNT(*) > 0 编译成功（常量 0 受理）");
    }

    // ==================== 6-6a：聚合解析 + 累加器 ====================
    {
        using 迅捷搜::SQL::列类型;
        using 迅捷搜::SQL::聚合函数;
        迅捷搜::SQL::聚合计划 计划;
        std::string 错误;
        int 位置 = -1;

        const auto 解析 = 迅捷搜::SQL::解析SQL(
            "SELECT FName, count(*) AS c, sum(Size) FROM alltable WHERE Size > 10 GROUP BY FName");
        断言(解析.成功, "聚合 SQL 解析成功");
        const bool 好 = 迅捷搜::SQL::解析聚合(解析.解析树JSON, 计划, 错误, 位置);
        断言(好, "聚合计划解析成功");
        断言(计划.是否聚合查询, "是聚合查询");
        断言(计划.分组.size() == 1 && 计划.分组[0].列 == 列类型::文件名, "GROUP BY FName");
        断言(计划.聚合.size() == 2, "两个聚合");
        断言(计划.聚合[0].函数 == 聚合函数::计数 && 计划.聚合[0].目标为星号, "count(*)");
        断言(计划.聚合[0].别名 == "c", "count 别名 c");
        断言(计划.聚合[1].函数 == 聚合函数::求和 && 计划.聚合[1].目标列 == 列类型::文件大小,
             "sum(Size)");
        断言(计划.聚合[1].别名 == "sum", "无 AS 时别名取函数名");
        断言(计划.分组[0].列名 == "FName", "分组列名还原为规范大小写");
        断言(计划.输出列.size() == 3, "SELECT 输出列=分组键+2聚合");
        断言(计划.输出列[0].种类 == 迅捷搜::SQL::聚合输出列种类::分组键 &&
                 计划.输出列[0].名称 == "FName",
             "输出列首项是 FName 分组键");
        断言(计划.输出列[1].种类 == 迅捷搜::SQL::聚合输出列种类::聚合 &&
                 计划.输出列[1].名称 == "c",
             "输出列次项是 count(*) AS c");
        断言(计划.输出列[2].种类 == 迅捷搜::SQL::聚合输出列种类::聚合 &&
                 计划.输出列[2].名称 == "sum",
             "输出列末项是 sum(Size)");
        const auto 内容分组 = 迅捷搜::SQL::解析SQL(
            "SELECT MD5(FileContent) AS digest, count(*) AS c FROM alltable GROUP BY MD5(FileContent)");
        断言(迅捷搜::SQL::解析聚合(内容分组.解析树JSON, 计划, 错误, 位置) &&
                 计划.分组.size() == 1 && 计划.分组[0].函数 == 迅捷搜::SQL::分组函数::MD5 &&
                 计划.分组[0].列 == 列类型::文件内容 &&
                 计划.输出列.size() == 2 &&
                 计划.输出列[0].种类 == 迅捷搜::SQL::聚合输出列种类::分组键 &&
                 计划.输出列[0].名称 == "digest",
             "MD5(FileContent) 分组与输出列映射");
         const auto 反序 = 迅捷搜::SQL::解析SQL(
             "SELECT count(*) AS c, FName FROM alltable GROUP BY FName");
        断言(迅捷搜::SQL::解析聚合(反序.解析树JSON, 计划, 错误, 位置) &&
                 计划.输出列.size() == 2 &&
                 计划.输出列[0].种类 == 迅捷搜::SQL::聚合输出列种类::聚合 &&
                 计划.输出列[1].种类 == 迅捷搜::SQL::聚合输出列种类::分组键,
             "SELECT 输出顺序与目标列一致（聚合在前、分组键在后）");

        const auto d = 迅捷搜::SQL::解析SQL("SELECT DISTINCT Ext FROM alltable");
        断言(迅捷搜::SQL::解析聚合(d.解析树JSON, 计划, 错误, 位置) && 计划.是否DISTINCT,
             "SELECT DISTINCT 识别");
        断言(!计划.是否聚合查询, "DISTINCT 不是聚合");

        const auto c = 迅捷搜::SQL::解析SQL("SELECT count(DISTINCT Ext) FROM alltable");
        断言(迅捷搜::SQL::解析聚合(c.解析树JSON, 计划, 错误, 位置) && 计划.聚合.size() == 1 &&
                 计划.聚合[0].是否DISTINCT,
             "count(DISTINCT Ext)");

        const auto e = 迅捷搜::SQL::解析SQL("SELECT * FROM alltable GROUP BY Foo");
        断言(!迅捷搜::SQL::解析聚合(e.解析树JSON, 计划, 错误, 位置), "GROUP BY 未知列拒绝");

        const auto n = 迅捷搜::SQL::解析SQL("SELECT FName FROM alltable WHERE Size > 1");
        断言(迅捷搜::SQL::解析聚合(n.解析树JSON, 计划, 错误, 位置) && !计划.是否聚合查询,
             "非聚合查询");

        // 累加器
        struct 假行 : 迅捷搜::SQL::行取值 {
            std::int64_t 大小 = 0;
            std::string 扩展;
            bool 取布尔(迅捷搜::SQL::列类型) const override { return false; }
            std::int64_t 取整数(迅捷搜::SQL::列类型 列) const override {
                return (列 == 迅捷搜::SQL::列类型::文件大小) ? 大小 : 0;
            }
            std::string_view 取文本(迅捷搜::SQL::列类型 列) const override {
                return (列 == 迅捷搜::SQL::列类型::扩展名) ? std::string_view{扩展}
                                                          : std::string_view{};
            }
        };

        迅捷搜::SQL::聚合项 项计数;
        项计数.函数 = 聚合函数::计数;
        项计数.目标为星号 = true;
        迅捷搜::SQL::聚合项 项求和;
        项求和.函数 = 聚合函数::求和;
        项求和.目标列 = 列类型::文件大小;
        迅捷搜::SQL::聚合项 项平均;
        项平均.函数 = 聚合函数::平均;
        项平均.目标列 = 列类型::文件大小;
        迅捷搜::SQL::聚合项 项最大;
        项最大.函数 = 聚合函数::最大;
        项最大.目标列 = 列类型::文件大小;
        迅捷搜::SQL::聚合项 项计数去重;
        项计数去重.函数 = 聚合函数::计数;
        项计数去重.目标列 = 列类型::扩展名;
        项计数去重.是否DISTINCT = true;

        迅捷搜::SQL::聚合累加器 累计数(项计数), 累求和(项求和), 累平均(项平均), 累最大(项最大),
            累去重(项计数去重);
        假行 行;
        行.大小 = 10;
        行.扩展 = "txt";
        累计数.添加(行);
        累求和.添加(行);
        累平均.添加(行);
        累最大.添加(行);
        累去重.添加(行);
        行.大小 = 30;
        行.扩展 = "txt";
        累计数.添加(行);
        累求和.添加(行);
        累平均.添加(行);
        累最大.添加(行);
        累去重.添加(行);
        行.大小 = 20;
        行.扩展 = "pdf";
        累计数.添加(行);
        累求和.添加(行);
        累平均.添加(行);
        累最大.添加(行);
        累去重.添加(行);

        断言(累计数.取整数() == 3, "count = 3");
        断言(累求和.取整数() == 60, "sum = 60");
        断言(累平均.取浮点() == 20.0, "avg = 20");
        断言(累最大.取整数() == 30, "max = 30");
        断言(累去重.取整数() == 2, "count(DISTINCT Ext) = 2（txt/pdf）");
        断言(累去重.取去重文本集().size() == 2, "count(DISTINCT Ext) 文本去重集 2");

        // ---- HAVING ----
        const auto h = 迅捷搜::SQL::解析SQL(
            "SELECT FName, count(*) FROM alltable GROUP BY FName HAVING count(*) > 2");
        断言(迅捷搜::SQL::解析聚合(h.解析树JSON, 计划, 错误, 位置) && 计划.HAVING != nullptr,
             "HAVING 识别");
        断言(计划.HAVING->类型 == 迅捷搜::SQL::谓词类型::比较 && 计划.HAVING->是聚合 &&
                 计划.HAVING->运算 == 迅捷搜::SQL::比较运算::大于 &&
                 计划.HAVING->常量.整数 == 2,
             "HAVING 谓词树：COUNT(*) > 2");
        断言(计划.HAVING->聚合索引 == 0, "HAVING 复用 SELECT 里的同款聚合（索引 0）");

        const auto h2 =
            迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING 2 < count(*)");
        断言(迅捷搜::SQL::解析聚合(h2.解析树JSON, 计划, 错误, 位置) &&
                 计划.HAVING->运算 == 迅捷搜::SQL::比较运算::大于,
             "常量在左时翻转运算方向");
        断言(计划.聚合.size() == 1, "HAVING 独有的聚合被追加进聚合数组");

        const auto h3 = 迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING count(*) > 1 AND count(*) < 5");
        断言(迅捷搜::SQL::解析聚合(h3.解析树JSON, 计划, 错误, 位置) &&
                 计划.HAVING->类型 == 迅捷搜::SQL::谓词类型::与 &&
                 计划.HAVING->子.size() == 2,
             "HAVING 布尔组合走同一棵谓词树");

        迅捷搜::SQL::聚合计划 计数计划;
        断言(迅捷搜::SQL::解析聚合(h.解析树JSON, 计数计划, 错误, 位置), "重新解析 COUNT(*) > 2");
        迅捷搜::SQL::聚合项 项再计数;
        项再计数.函数 = 聚合函数::计数;
        项再计数.目标为星号 = true;
        迅捷搜::SQL::聚合累加器 累三(项再计数);
        假行 行三;
        行三.大小 = 1;
        累三.添加(行三);
        累三.添加(行三);
        std::vector<迅捷搜::SQL::聚合累加器> 组;
        组.push_back(累三);
        断言(!迅捷搜::SQL::求值(*计数计划.HAVING, 行三, &组), "2 行不满足 > 2");
        累三.添加(行三);
        组[0] = 累三;
        断言(迅捷搜::SQL::求值(*计数计划.HAVING, 行三, &组), "3 行满足 > 2");

        // HAVING 右侧文本常量也应按左侧数值聚合类型折叠，不能按文本比较空串。
        迅捷搜::SQL::聚合计划 文本常量计划;
        const auto h文本 =
            迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING count(*) > '2'");
        断言(迅捷搜::SQL::解析聚合(h文本.解析树JSON, 文本常量计划, 错误, 位置) &&
                 文本常量计划.HAVING != nullptr,
             "HAVING 数值聚合的文本数字常量解析成功");
        if (文本常量计划.HAVING != nullptr) {
            迅捷搜::SQL::聚合累加器 累两文本(项再计数);
            累两文本.添加(行三);
            累两文本.添加(行三);
            std::vector<迅捷搜::SQL::聚合累加器> 组两文本;
            组两文本.push_back(累两文本);
            断言(!迅捷搜::SQL::求值(*文本常量计划.HAVING, 行三, &组两文本),
                 "HAVING count(*) > '2'：2 行不满足");
            组两文本[0] = 累三;
            断言(迅捷搜::SQL::求值(*文本常量计划.HAVING, 行三, &组两文本),
                 "HAVING count(*) > '2'：3 行满足");
        }

        // 多位数文本常量必须按整数折叠，不能做字典序文本比较（"3" > "10"）。
        迅捷搜::SQL::聚合计划 多位计划;
        const auto h多位 =
            迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING count(*) > '10'");
        断言(迅捷搜::SQL::解析聚合(h多位.解析树JSON, 多位计划, 错误, 位置) &&
                 多位计划.HAVING != nullptr && 多位计划.HAVING->常量.是文本 == false &&
                 多位计划.HAVING->常量.整数 == 10,
             "HAVING COUNT(*) 多位数文本常量折叠为整数 10");
        if (多位计划.HAVING != nullptr) {
            std::vector<迅捷搜::SQL::聚合累加器> 组三多位;
            组三多位.push_back(累三);
            断言(!迅捷搜::SQL::求值(*多位计划.HAVING, 行三, &组三多位),
                 "HAVING count(*) > '10'：3 行不满足（非字典序比较）");
        }

        迅捷搜::SQL::聚合计划 聚合浮点计划;
        const auto h聚合浮点 =
            迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING count(*) > 1.5");
        断言(迅捷搜::SQL::解析聚合(h聚合浮点.解析树JSON, 聚合浮点计划, 错误, 位置) &&
                 聚合浮点计划.HAVING != nullptr && 聚合浮点计划.HAVING->常量.是浮点,
             "HAVING COUNT(*) 浮点常量解析成功");
        if (聚合浮点计划.HAVING != nullptr) {
            迅捷搜::SQL::聚合累加器 累一浮(项再计数);
            累一浮.添加(行三);
            std::vector<迅捷搜::SQL::聚合累加器> 组一浮;
            组一浮.push_back(累一浮);
            断言(!迅捷搜::SQL::求值(*聚合浮点计划.HAVING, 行三, &组一浮),
                 "HAVING count(*) > 1.5：1 行不满足");
            组一浮[0] = 累三;
            断言(迅捷搜::SQL::求值(*聚合浮点计划.HAVING, 行三, &组一浮),
                 "HAVING count(*) > 1.5：3 行满足");
        }

        迅捷搜::SQL::聚合计划 求和计划;
        const auto h求和 = 迅捷搜::SQL::解析SQL(
            "SELECT FName FROM alltable GROUP BY FName HAVING SUM(Size) > '500'");
        断言(迅捷搜::SQL::解析聚合(h求和.解析树JSON, 求和计划, 错误, 位置) &&
                 求和计划.HAVING != nullptr && 求和计划.HAVING->常量.是文本 == false &&
                 求和计划.HAVING->常量.整数 == 500,
             "HAVING SUM(Size) 文本数字常量折叠为整数 500");
        if (求和计划.HAVING != nullptr) {
            迅捷搜::SQL::聚合项 项求和;
            项求和.函数 = 聚合函数::求和;
            项求和.目标列 = 迅捷搜::SQL::列类型::文件大小;
            迅捷搜::SQL::聚合累加器 累和(项求和);
            假行 大行 = 行三;
            大行.大小 = 1000;
            累和.添加(大行);
            std::vector<迅捷搜::SQL::聚合累加器> 组和;
            组和.push_back(累和);
            断言(迅捷搜::SQL::求值(*求和计划.HAVING, 大行, &组和),
                 "HAVING SUM(Size) > '500'：1000 命中（非字典序比较）");
        }

        迅捷搜::SQL::聚合计划 非法计划;
        const auto h非法 =
            迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING count(*) > 'abc'");
        断言(!迅捷搜::SQL::解析聚合(h非法.解析树JSON, 非法计划, 错误, 位置),
             "HAVING 数值聚合的非法文本常量拒绝编译");
        迅捷搜::SQL::聚合计划 空计划;
        const auto h空 =
            迅捷搜::SQL::解析SQL("SELECT FName FROM alltable GROUP BY FName HAVING count(*) > NULL");
        断言(!迅捷搜::SQL::解析聚合(h空.解析树JSON, 空计划, 错误, 位置),
             "HAVING 比较右侧 NULL 常量拒绝编译");

        // HAVING 聚合对列：非聚合一侧列值为 NULL 时必须按 SQL 三值逻辑为 UNKNOWN，
        // 不能拿行取值默认值比较（NULL 行取文本可能恰好等于计数文本）。
        struct 空名行 : 假行 {
            std::string 名值 = "1";
            bool 是空值(迅捷搜::SQL::列类型 列) const override {
                return 列 == 迅捷搜::SQL::列类型::文件名;
            }
            std::string_view 取文本(迅捷搜::SQL::列类型 列) const override {
                return 列 == 迅捷搜::SQL::列类型::文件名 ? std::string_view{名值}
                                                       : 假行::取文本(列);
            }
        };
        迅捷搜::SQL::聚合计划 空右列计划;
        const auto h空右列 = 迅捷搜::SQL::解析SQL(
            "SELECT FName FROM alltable GROUP BY FName HAVING count(*) = FName");
        断言(迅捷搜::SQL::解析聚合(h空右列.解析树JSON, 空右列计划, 错误, 位置) &&
                 空右列计划.HAVING != nullptr,
             "HAVING 聚合与列比较编译成功");
        空名行 空行;
        空行.名值 = "1";  // 计数 1 的十进制文本恰好等于该列底层默认文本
        std::vector<迅捷搜::SQL::聚合累加器> 组一;
        {
            迅捷搜::SQL::聚合项 项一计数;
            项一计数.函数 = 聚合函数::计数;
            项一计数.目标为星号 = true;
            迅捷搜::SQL::聚合累加器 累一(项一计数);
            累一.添加(行三);
            组一.push_back(累一);
        }
        if (空右列计划.HAVING != nullptr) {
            断言(!迅捷搜::SQL::求值(*空右列计划.HAVING, 空行, &组一),
                 "HAVING count(*) = 空列：NULL 传播为 UNKNOWN，不得命中");
        }
        迅捷搜::SQL::聚合计划 空右列非计划;
        const auto h空右列非 = 迅捷搜::SQL::解析SQL(
            "SELECT FName FROM alltable GROUP BY FName HAVING NOT (count(*) <> FName)");
        断言(迅捷搜::SQL::解析聚合(h空右列非.解析树JSON, 空右列非计划, 错误, 位置) &&
                 空右列非计划.HAVING != nullptr,
             "HAVING NOT 聚合与列比较编译成功");
        if (空右列非计划.HAVING != nullptr) {
            断言(!迅捷搜::SQL::求值(*空右列非计划.HAVING, 空行, &组一),
                 "HAVING NOT (count(*) <> 空列)：NOT UNKNOWN 仍为 UNKNOWN，不得命中");
        }
        迅捷搜::SQL::聚合计划 左列空聚合计划;
        const auto h左列空聚合 = 迅捷搜::SQL::解析SQL(
            "SELECT FName FROM alltable GROUP BY FName HAVING FName = count(*)");
        断言(迅捷搜::SQL::解析聚合(h左列空聚合.解析树JSON, 左列空聚合计划, 错误, 位置) &&
                 左列空聚合计划.HAVING != nullptr,
             "HAVING 列与聚合反向比较编译成功");
        if (左列空聚合计划.HAVING != nullptr) {
            断言(!迅捷搜::SQL::求值(*左列空聚合计划.HAVING, 空行, &组一),
                 "HAVING 空列 = count(*)：NULL 传播为 UNKNOWN，不得命中");
        }
    }

    // ==================== 6-6c：集合操作 ====================
    {
        using 迅捷搜::SQL::集合操作类型;
        迅捷搜::SQL::SQL查询计划 计划;
        std::string 错误;
        int 位置 = -1;

        const bool u = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable UNION ALL SELECT FName FROM alltable", 计划, 错误, 位置);
        断言(u, "UNION ALL 解析成功");
        断言(计划.集合操作 == 集合操作类型::并集 && 计划.集合是否ALL, "UNION ALL 标识");
        断言(计划.左计划 != nullptr && 计划.右计划 != nullptr, "左右计划都在");
        断言(计划.左计划->条件 != nullptr &&
                 计划.左计划->条件->类型 == 迅捷搜::SQL::谓词类型::恒真,
             "左子树无 WHERE → 恒真");
        断言(!计划.左计划->是否集合操作(), "左子树是普通 SELECT");

        const bool e = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable WHERE Size > 1 EXCEPT SELECT FName FROM alltable", 计划, 错误, 位置);
        断言(e && 计划.集合操作 == 集合操作类型::差集 && !计划.集合是否ALL, "EXCEPT 去重");
        断言(计划.左计划->条件->类型 == 迅捷搜::SQL::谓词类型::比较,
             "左子树 WHERE 独立编进谓词");

        const bool n = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable UNION SELECT FName FROM alltable INTERSECT SELECT FName FROM alltable", 计划,
            错误, 位置);
        断言(n && 计划.集合操作 == 集合操作类型::并集, "嵌套：顶层是 UNION");
        断言(计划.右计划 != nullptr && 计划.右计划->集合操作 == 集合操作类型::交集,
             "INTERSECT 优先级高于 UNION");

        // 集合节点上的 ORDER BY 序号按最左叶子目标列解析（已支持）
        const bool o = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable UNION ALL SELECT FName FROM alltable ORDER BY 1", 计划, 错误, 位置);
        断言(o && 计划.排序.size() == 1 && 计划.排序[0].列 == 迅捷搜::SQL::列类型::文件名,
             "UNION 上 ORDER BY 1 映射最左列 FName");

        // D-476：DISTINCT ON (列...) 不是整行 DISTINCT，执行层无保留首行语义，解析期拒绝。
        const bool dOn = 迅捷搜::SQL::解析查询计划(
            "SELECT DISTINCT ON (FName) FName FROM alltable", 计划, 错误, 位置);
        断言(!dOn && 错误.find("DISTINCT ON") != std::string::npos,
             "DISTINCT ON 拒绝而不是退化成整行 DISTINCT");

        // D-476：集合两侧投影列数必须一致。
        const bool 列数差 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable UNION SELECT FName, Size FROM alltable", 计划, 错误, 位置);
        断言(!列数差 && 错误.find("列数不一致") != std::string::npos,
             "集合操作两侧列数不一致拒绝");
        const bool 星号差 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable UNION SELECT * FROM alltable", 计划, 错误, 位置);
        断言(!星号差, "集合一侧显式列、一侧星号（列数不一致）拒绝");
        const bool 双星号 = 迅捷搜::SQL::解析查询计划(
            "SELECT * FROM alltable UNION SELECT * FROM alltable", 计划, 错误, 位置);
        断言(双星号, "集合两侧均为星号放行");

        // D-476：集合根 ORDER BY 聚合函数没有聚合值可用，解析期拒绝。
        const bool 集聚合序 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable UNION SELECT FName FROM alltable ORDER BY COUNT(*)", 计划, 错误, 位置);
        断言(!集聚合序 && 错误.find("聚合函数") != std::string::npos,
             "集合根 ORDER BY COUNT(*) 拒绝");
    }

    // ==================== 6-6c-2：CTE 展开 ====================
    {
        迅捷搜::SQL::SQL查询计划 计划;
        std::string 错误;
        int 位置 = -1;

        const bool w = 迅捷搜::SQL::解析查询计划(
            "WITH x AS (SELECT FName FROM alltable WHERE Size > 1) SELECT FName FROM x", 计划, 错误,
            位置);
        断言(w, "单 CTE 解析成功");
        断言(计划.是否CTE展开, "是否CTE展开 = 真");
        断言(计划.条件 != nullptr && 计划.条件->类型 == 迅捷搜::SQL::谓词类型::与 &&
                 计划.条件->子.size() == 2,
             "CTE 条件与主查询条件 AND 合并");
        断言(计划.条件->子[0].类型 == 迅捷搜::SQL::谓词类型::比较, "子[0] 是 CTE 的 WHERE");
        断言(计划.条件->子[1].类型 == 迅捷搜::SQL::谓词类型::恒真, "主查询无 WHERE → 恒真");

        // CTE 自带 ORDER BY → 允许（旧源 rg_ZhanKaiCTE 不校验 sortClause，只抽 WHERE，排序丢弃）
        const bool o = 迅捷搜::SQL::解析查询计划(
            "WITH x AS (SELECT FName FROM alltable WHERE Size > 1 ORDER BY FName) SELECT FName FROM x",
            计划, 错误, 位置);
        断言(o, "CTE 带 ORDER BY 允许（排序丢弃）");

        // 多 CTE → 拒绝（旧源统一文案 CTE数量必须为1）
        const bool m = 迅捷搜::SQL::解析查询计划(
            "WITH a AS (SELECT FName FROM alltable), b AS (SELECT FName FROM alltable) SELECT FName FROM a",
            计划, 错误, 位置);
        断言(!m, "多 CTE 拒绝");
        断言(错误.find("CTE数量必须为1") != std::string::npos, "错误说明 CTE 数量限制");

        // P2-36：CTE 各校验子项独立文案（旧源 vpkg_SQL编译.cpp:1295-1447）
        {
            const bool 非alltable = 迅捷搜::SQL::解析查询计划(
                "WITH x AS (SELECT FName FROM other) SELECT FName FROM x", 计划, 错误, 位置);
            断言(!非alltable && 错误.find("CTE的FROM必须是alltable") != std::string::npos,
                 "CTE FROM 非 alltable 独立文案");
            const bool 别名 = 迅捷搜::SQL::解析查询计划(
                "WITH x AS (SELECT FName FROM alltable t) SELECT FName FROM x", 计划, 错误, 位置);
            断言(!别名 && 错误.find("CTE 的 FROM 不支持表别名") != std::string::npos,
                 "CTE FROM 别名独立文案");
            const bool 窗口 = 迅捷搜::SQL::解析查询计划(
                "WITH x AS (SELECT ROW_NUMBER() OVER () FROM alltable) SELECT FName FROM x", 计划,
                错误, 位置);
            断言(!窗口 && 错误.find("CTE不支持窗口函数OVER") != std::string::npos,
                 "CTE 窗口函数独立文案");
            const bool 主名 = 迅捷搜::SQL::解析查询计划(
                "WITH x AS (SELECT FName FROM alltable) SELECT FName FROM alltable", 计划, 错误,
                位置);
            断言(!主名 && 错误.find("主查询FROM必须是CTE名称") != std::string::npos,
                 "主 FROM 必须等于 CTE 名独立文案");
        }
    }

    // ==================== 6-6c-2b：子查询形态门禁 ====================
    {
        迅捷搜::SQL::SQL查询计划 计划;
        std::string 错误;
        int 位置 = -1;

        const bool g = 迅捷搜::SQL::解析查询计划(
            "WITH x AS (SELECT FName FROM alltable WHERE Size > 1 GROUP BY FName) SELECT FName FROM x",
            计划, 错误, 位置);
        断言(!g, "CTE 带 GROUP BY 拒绝");
        断言(错误.find("GROUP BY") != std::string::npos, "CTE GROUP BY 错误说明");

        const bool d = 迅捷搜::SQL::解析查询计划(
            "WITH x AS (SELECT DISTINCT FName FROM alltable WHERE Size > 1) SELECT FName FROM x", 计划,
            错误, 位置);
        断言(!d, "CTE 带 DISTINCT 拒绝");

        const bool 子查询分组 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable WHERE FName IN (SELECT FName FROM alltable WHERE Size > 1 GROUP BY FName)",
            计划, 错误, 位置);
        断言(!子查询分组, "子查询带 GROUP BY 拒绝");
        断言(错误.find("GROUP BY") != std::string::npos, "子查询 GROUP BY 错误说明");

        const bool 子查询别名 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable WHERE FName IN (SELECT FName FROM alltable AS a WHERE Size > 1)",
            计划, 错误, 位置);
        断言(!子查询别名, "子查询 FROM 带别名拒绝");

        const bool 子查询非alltable = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable WHERE FName IN (SELECT FName FROM t WHERE Size > 1)", 计划,
            错误, 位置);
        断言(!子查询非alltable, "子查询 FROM 非 alltable 拒绝");
    }

    // ==================== 6-6c-2c：主入口语法面拒绝链 ====================
    {
        迅捷搜::SQL::SQL查询计划 计划;
        std::string 错误;
        int 位置 = -1;
        auto 拒绝 = [&](const char *SQL, const char *文案) {
            const bool 好 = 迅捷搜::SQL::解析查询计划(SQL, 计划, 错误, 位置);
            断言(!好, 文案);
            断言(错误.find(文案) != std::string::npos,
                 (std::string("错误含『") + 文案 + "』").c_str());
        };

        拒绝("SELECT * FROM alltable; SELECT * FROM alltable", "多语句串联");
        拒绝("INSERT INTO alltable VALUES (1)", "当前只支持SELECT");
        拒绝("VALUES (1)", "VALUES查询");
        拒绝("SELECT * INTO 临时表 FROM alltable", "SELECT INTO");
        拒绝("SELECT * FROM alltable WINDOW w AS (PARTITION BY FName)", "WINDOW");
        拒绝("SELECT * FROM alltable FOR UPDATE", "FOR UPDATE");
        拒绝("SELECT * FROM alltable, alltable", "单表FROM");
        拒绝("SELECT * FROM alltable a JOIN alltable b ON a.Path = b.Path", "JOIN编译失败");
        拒绝("SELECT * FROM t", "当前只支持FROM alltable");
        拒绝("SELECT * FROM alltable AS a", "表别名");
        拒绝("SELECT * FROM generate_series(1, 3)", "FROM格式不支持");
        拒绝("SELECT * FROM public.alltable", "schema限定表名");
    }

    // ==================== 6-6c-3：DATE_TRUNC・MD5 分组 + 排序按聚合值 ====================
    {
        using 迅捷搜::SQL::列类型;
        using 迅捷搜::SQL::分组函数;
        using 迅捷搜::SQL::时间截断单位;
        using 迅捷搜::SQL::聚合函数;
        迅捷搜::SQL::聚合计划 计划;
        迅捷搜::SQL::SQL查询计划 查询;
        std::string 错误;
        int 位置 = -1;

        const auto dt = 迅捷搜::SQL::解析SQL(
            "SELECT DATE_TRUNC('month', ModTime) AS m, count(*) FROM alltable GROUP BY "
            "DATE_TRUNC('month', ModTime)");
        断言(迅捷搜::SQL::解析聚合(dt.解析树JSON, 计划, 错误, 位置), "DATE_TRUNC 分组解析成功");
        断言(计划.分组.size() == 1 && 计划.分组[0].函数 == 分组函数::DATE_TRUNC &&
                 计划.分组[0].单位 == 时间截断单位::月 && 计划.分组[0].列 == 列类型::修改时间,
             "DATE_TRUNC 分组：函数/单位/目标列");
        断言(计划.分组.size() == 1 && 计划.分组[0].列名 == "DATE_TRUNC(月,ModTime)",
             "分组显示名");

        const auto md = 迅捷搜::SQL::解析SQL(
            "SELECT MD5(FileContent) FROM alltable GROUP BY MD5(FileContent)");
        断言(迅捷搜::SQL::解析聚合(md.解析树JSON, 计划, 错误, 位置), "MD5 分组解析成功");
        断言(计划.分组.size() == 1 && 计划.分组[0].函数 == 分组函数::MD5 &&
                 计划.分组[0].列 == 列类型::文件内容,
             "MD5(FileContent)");
        断言(计划.分组.size() == 1 && 计划.分组[0].列名 == "MD5(FileContent)", "MD5 显示名");

        // DATE_TRUNC 目标不是时间列 → 拒绝
        const auto bad = 迅捷搜::SQL::解析SQL(
            "SELECT DATE_TRUNC('month', FName) FROM alltable GROUP BY DATE_TRUNC('month', FName)");
        断言(!迅捷搜::SQL::解析聚合(bad.解析树JSON, 计划, 错误, 位置),
             "DATE_TRUNC 目标非时间列拒绝");

        // DATE_TRUNC 未知单位 → 拒绝
        const auto badu = 迅捷搜::SQL::解析SQL(
            "SELECT DATE_TRUNC('century', ModTime) FROM alltable GROUP BY DATE_TRUNC('century', ModTime)");
        断言(!迅捷搜::SQL::解析聚合(badu.解析树JSON, 计划, 错误, 位置), "未知截断单位拒绝");

        // ORDER BY count(*) DESC
        const bool ob = 迅捷搜::SQL::解析查询计划(
            "SELECT FName, count(*) FROM alltable GROUP BY FName ORDER BY count(*) DESC", 查询, 错误,
            位置);
        断言(ob, "ORDER BY count(*) 解析成功");
        断言(查询.排序.size() == 1 && 查询.排序[0].按聚合值, "排序项标记为按聚合值");
        断言(查询.排序.size() == 1 && 查询.排序[0].聚合 == 聚合函数::计数 &&
                 查询.排序[0].聚合目标为星号,
             "聚合 = COUNT(*)");
        断言(查询.排序.size() == 1 && !查询.排序[0].升序, "DESC 降序");

        // ORDER BY sum(Size)
        const bool ob2 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName, sum(Size) FROM alltable GROUP BY FName ORDER BY sum(Size)", 查询, 错误, 位置);
        断言(ob2 && 查询.排序[0].按聚合值 && 查询.排序[0].聚合 == 聚合函数::求和 &&
                 查询.排序[0].聚合目标列 == 列类型::文件大小,
             "ORDER BY sum(Size) 带目标列");

        // SELECT 标量函数：MD5/LOWER/LENGTH 目标列 + 函数类型
        const bool sf = 迅捷搜::SQL::解析查询计划(
            "SELECT MD5(FileContent) AS h, LOWER(FName) AS l, LENGTH(FName) AS n FROM alltable", 查询,
            错误, 位置);
        断言(sf, "SELECT 标量函数解析成功");
        断言(查询.目标列.size() == 3 && 查询.目标函数.size() == 3, "标量目标三元组");
        断言(查询.目标列[0] == 列类型::文件内容 && 查询.目标函数[0] == 迅捷搜::SQL::标量函数::MD5,
             "MD5(FileContent) 目标映射");
        断言(查询.目标列[1] == 列类型::文件名 && 查询.目标函数[1] == 迅捷搜::SQL::标量函数::小写,
             "LOWER(FName) 目标映射");
        断言(查询.目标列[2] == 列类型::文件名 && 查询.目标函数[2] == 迅捷搜::SQL::标量函数::长度,
             "LENGTH(FName) 目标映射");
        断言(查询.目标列名[0] == "h" && 查询.目标列名[1] == "l" && 查询.目标列名[2] == "n",
             "标量输出别名");

        // ORDER BY 标量函数：length(FName) 目标映射到排序项函数
        const bool lf = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable ORDER BY length(FName)", 查询, 错误, 位置);
        断言(lf, "ORDER BY length(FName) 解析成功");
        断言(查询.排序.size() == 1 && 查询.排序[0].列 == 列类型::文件名 &&
                 查询.排序[0].函数 == 迅捷搜::SQL::标量函数::长度,
             "ORDER BY 标量函数映射");

        // DATE_TRUNC SELECT 输出（旧源 SQL查询:1373-1382）
        const bool 日期截断解析 = 迅捷搜::SQL::解析查询计划(
            "SELECT DATE_TRUNC('day', ModTime) AS d FROM alltable", 查询, 错误, 位置);
        断言(日期截断解析, "SELECT DATE_TRUNC 解析成功");
        断言(查询.目标列.size() == 1 && 查询.目标函数.size() == 1 &&
                 查询.目标参数1.size() == 1,
             "DATE_TRUNC 目标三元组");
        断言(查询.目标列[0] == 列类型::修改时间 &&
                 查询.目标函数[0] == 迅捷搜::SQL::标量函数::日期截断 &&
                 查询.目标参数1[0] ==
                      static_cast<std::int64_t>(迅捷搜::SQL::时间截断单位::日),
             "DATE_TRUNC(day, ModTime) 目标映射");
        断言(查询.目标列名[0] == "d", "DATE_TRUNC 输出别名");

        // 截断时间文本/秒：旧源 GeShiHuaJieDuanShiJian/JieDuanShiJianChuo 吃 1601 秒、
        // 按**本地民用**取界，文本格式 "YYYY"/"YYYY-MM"/"YYYY-MM-DD"/"YYYY-MM-DD HH:00"。
        // 输入经 解析时间秒（本地口径）构造，期望文本即本地民用日期，机器无关。
        std::int64_t 闰日正午1970 = 0;
        断言(迅捷搜::SQL::解析时间秒("2024-02-29 12:00:00", 闰日正午1970), "闰日正午解析");
        const std::int64_t 闰日正午 = 闰日正午1970 + 11644473600LL;  // 1601 域
        断言(迅捷搜::SQL::截断时间文本(闰日正午, 迅捷搜::SQL::时间截断单位::日) ==
                 "2024-02-29",
             "DATE_TRUNC day 文本");
        断言(迅捷搜::SQL::截断时间文本(闰日正午, 迅捷搜::SQL::时间截断单位::月) ==
                 "2024-02",
             "DATE_TRUNC month 文本");
        断言(迅捷搜::SQL::截断时间文本(闰日正午, 迅捷搜::SQL::时间截断单位::年) ==
                 "2024",
             "DATE_TRUNC year 文本");
        {
            // 周：独立重算本地周的周一日期（民用日序 Hinnant 算法，1970 基）
            const std::int64_t 偏移 =
                static_cast<std::int64_t>(迅捷搜::平台::取时区偏移分钟()) * 60;
            const std::int64_t 本地秒1970 = 闰日正午 - 偏移 - 11644473600LL;
            const std::int64_t 对齐日序 =
                (本地秒1970 >= 0) ? 本地秒1970 / 86400 : (本地秒1970 - 86399) / 86400;
            const std::int64_t 周内 = ((对齐日序 + 3) % 7 + 7) % 7;  // 周一为一周始
            const std::int64_t 周一日序 = 对齐日序 - 周内;
            auto 民用从日序 = [](std::int64_t z, std::int64_t &y, std::int64_t &m, std::int64_t &d) {
                z += 719468;
                const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
                const std::int64_t doe = z - era * 146097;
                const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
                y = yoe + era * 400;
                const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
                const std::int64_t mp = (5 * doy + 2) / 153;
                d = doy - (153 * mp + 2) / 5 + 1;
                m = mp < 10 ? mp + 3 : mp - 9;
                y += (m <= 2);
            };
            std::int64_t 周年 = 0, 周月 = 0, 周日 = 0;
            民用从日序(周一日序, 周年, 周月, 周日);
            char 期望周文[96];
            std::snprintf(期望周文, sizeof(期望周文), "%04lld-%02lld-%02lld",
                          static_cast<long long>(周年), static_cast<long long>(周月),
                          static_cast<long long>(周日));
            断言(迅捷搜::SQL::截断时间文本(闰日正午, 迅捷搜::SQL::时间截断单位::周) ==
                     期望周文,
                 "DATE_TRUNC week 文本");
        }
        断言(迅捷搜::SQL::截断时间文本(闰日正午, 迅捷搜::SQL::时间截断单位::时) ==
                 "2024-02-29 12:00",
             "DATE_TRUNC hour 文本");
        {
            std::int64_t 月初 = 0;
            断言(迅捷搜::SQL::解析时间秒("2024-02-01", 月初), "月初解析");
            断言(迅捷搜::SQL::截断时间秒(闰日正午, 迅捷搜::SQL::时间截断单位::月) ==
                     月初 + 11644473600LL,
                 "DATE_TRUNC month 秒");
        }

        // ORDER BY DATE_TRUNC（旧源 vpkg_SQL编译.cpp:4246-4319：只认 args[0].ColumnRef；
        // date_trunc('month',列) 的 args[0] 是 A_Const → 原版拒绝）。
        // D-342：解析期先收下（记单位、标记待绑定），聚合计划解析完由 绑定聚合排序键
        // 与 GROUP BY 同单位同列的分组键绑定；非聚合查询仍在绑定期按旧源口径报错。
        const bool od常量单位 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName, DATE_TRUNC('month', ModTime) FROM alltable ORDER BY DATE_TRUNC('month', ModTime)",
            查询, 错误, 位置);
        断言(od常量单位 && 查询.排序.size() == 1 &&
                 查询.排序[0].函数 == 迅捷搜::SQL::标量函数::日期截断 &&
                 查询.排序[0].列 == 列类型::修改时间 && 查询.排序[0].日期截断常量单位 &&
                 查询.排序[0].参数1 ==
                     static_cast<std::int64_t>(迅捷搜::SQL::时间截断单位::月) &&
                 !查询.排序[0].按分组键,
             "ORDER BY DATE_TRUNC('month',列) 解析期收下（待与分组键绑定）");
        {
            迅捷搜::SQL::聚合计划 非聚合;
            断言(!迅捷搜::SQL::绑定聚合排序键(查询.排序, 非聚合, 错误, 位置) &&
                     错误.find("date_trunc") != std::string::npos,
                 "非聚合查询 ORDER BY DATE_TRUNC('month',列) 仍按旧源口径拒绝");
        }
        {
            const auto 月SQL = 迅捷搜::SQL::解析SQL(
                "SELECT DATE_TRUNC('month', ModTime), COUNT(*) FROM alltable "
                "GROUP BY DATE_TRUNC('month', ModTime)");
            迅捷搜::SQL::聚合计划 月分组;
            断言(迅捷搜::SQL::解析聚合(月SQL.解析树JSON, 月分组, 错误, 位置) &&
                     月分组.分组.size() == 1 &&
                     月分组.分组[0].函数 == 迅捷搜::SQL::分组函数::DATE_TRUNC &&
                     月分组.分组[0].单位 == 迅捷搜::SQL::时间截断单位::月,
                 "DATE_TRUNC('month',ModTime) 分组解析");
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 月分组, 错误, 位置) &&
                     查询.排序[0].按分组键 && 查询.排序[0].分组键序号 == 0,
                 "ORDER BY DATE_TRUNC('month',列) 绑定同款分组键");
            const auto 日SQL = 迅捷搜::SQL::解析SQL(
                "SELECT DATE_TRUNC('day', ModTime), COUNT(*) FROM alltable "
                "GROUP BY DATE_TRUNC('day', ModTime)");
            迅捷搜::SQL::聚合计划 日分组;
            断言(迅捷搜::SQL::解析聚合(日SQL.解析树JSON, 日分组, 错误, 位置), "DATE_TRUNC 日分组解析");
            断言(!迅捷搜::SQL::绑定聚合排序键(查询.排序, 日分组, 错误, 位置),
                 "ORDER BY 月键 + GROUP BY 日键 → 拒绝（单位不一致）");
        }
        const bool od = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable ORDER BY DATE_TRUNC(ModTime)",
            查询, 错误, 位置);
        断言(od && 查询.排序.size() == 1 &&
                 查询.排序[0].函数 == 迅捷搜::SQL::标量函数::日期截断 &&
                 查询.排序[0].列 == 列类型::修改时间 && 查询.排序[0].参数1 == 0 &&
                 !查询.排序[0].日期截断常量单位,
             "ORDER BY DATE_TRUNC(列) 映射（函数值丢弃，按原始秒排序）");

        // D-343：ORDER BY DATE_TRUNC 的 SELECT 别名（AS 天）+ 分组查询里的裸列 ORDER BY
        {
            const bool 别名序 = 迅捷搜::SQL::解析查询计划(
                "SELECT DATE_TRUNC('day', ModTime) AS 天, COUNT(*) FROM alltable "
                "GROUP BY DATE_TRUNC('day', ModTime) ORDER BY 天 DESC",
                查询, 错误, 位置);
            断言(别名序 && 查询.排序.size() == 1 && 查询.排序[0].日期截断常量单位 &&
                     查询.排序[0].参数1 ==
                         static_cast<std::int64_t>(迅捷搜::SQL::时间截断单位::日) &&
                     !查询.排序[0].升序 && !查询.排序[0].按分组键,
                 "ORDER BY 天 别名还原为 DATE_TRUNC 排序项");
            迅捷搜::SQL::聚合计划 日分组别名;
            const auto 日SQL别名 = 迅捷搜::SQL::解析SQL(
                "SELECT DATE_TRUNC('day', ModTime), COUNT(*) FROM alltable "
                "GROUP BY DATE_TRUNC('day', ModTime)");
            断言(迅捷搜::SQL::解析聚合(日SQL别名.解析树JSON, 日分组别名, 错误, 位置),
                 "DATE_TRUNC 日分组解析（别名用例）");
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 日分组别名, 错误, 位置) &&
                     查询.排序[0].按分组键 && 查询.排序[0].分组键序号 == 0,
                 "ORDER BY 天 DESC 绑定日分组键");
        }
        {
            const bool 裸列序 = 迅捷搜::SQL::解析查询计划(
                "SELECT DATE_TRUNC('day', ModTime), COUNT(*) FROM alltable "
                "GROUP BY DATE_TRUNC('day', ModTime) ORDER BY ModTime DESC",
                查询, 错误, 位置);
            断言(裸列序 && 查询.排序.size() == 1 &&
                     查询.排序[0].函数 == 迅捷搜::SQL::标量函数::无 &&
                     查询.排序[0].列 == 列类型::修改时间 && !查询.排序[0].升序,
                 "分组查询 ORDER BY 裸列解析成功");
            迅捷搜::SQL::聚合计划 日分组裸列;
            const auto 日SQL裸列 = 迅捷搜::SQL::解析SQL(
                "SELECT DATE_TRUNC('day', ModTime), COUNT(*) FROM alltable "
                "GROUP BY DATE_TRUNC('day', ModTime)");
            断言(迅捷搜::SQL::解析聚合(日SQL裸列.解析树JSON, 日分组裸列, 错误, 位置),
                 "DATE_TRUNC 日分组解析（裸列用例）");
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 日分组裸列, 错误, 位置) &&
                     查询.排序[0].按分组键 && 查询.排序[0].分组键序号 == 0,
                 "ORDER BY ModTime 绑到唯一的 DATE_TRUNC 日分组键");
        }
        {
            // 列不在任何分组键里 → 明确报错；列是直连分组键 → 不动（现有键排序已正确）
            const bool 非分组列 = 迅捷搜::SQL::解析查询计划(
                "SELECT IsDir, COUNT(*) FROM alltable GROUP BY IsDir ORDER BY FName DESC",
                查询, 错误, 位置);
            断言(非分组列, "GROUP BY IsDir ORDER BY FName 解析成功");
            迅捷搜::SQL::聚合计划 目录分组;
            const auto 目录SQL =
                迅捷搜::SQL::解析SQL("SELECT IsDir, COUNT(*) FROM alltable GROUP BY IsDir");
            断言(迅捷搜::SQL::解析聚合(目录SQL.解析树JSON, 目录分组, 错误, 位置),
                 "IsDir 分组解析");
            断言(!迅捷搜::SQL::绑定聚合排序键(查询.排序, 目录分组, 错误, 位置) &&
                     错误.find("GROUP BY") != std::string::npos,
                 "ORDER BY 非分组列 → 明确报错");
            const bool 直连列 = 迅捷搜::SQL::解析查询计划(
                "SELECT FName, COUNT(*) FROM alltable GROUP BY FName ORDER BY FName DESC",
                查询, 错误, 位置);
            断言(直连列 && 查询.排序.size() == 1 && 查询.排序[0].列 == 列类型::文件名,
                 "GROUP BY FName ORDER BY FName 解析成功");
            迅捷搜::SQL::聚合计划 文件名分组;
            const auto 文件名SQL =
                迅捷搜::SQL::解析SQL("SELECT FName, COUNT(*) FROM alltable GROUP BY FName");
            断言(迅捷搜::SQL::解析聚合(文件名SQL.解析树JSON, 文件名分组, 错误, 位置),
                 "FName 分组解析");
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 文件名分组, 错误, 位置) &&
                     !查询.排序[0].按分组键,
                 "直连分组键 ORDER BY 不绑定（走现有键排序）");
        }

        // SUBSTRING/COALESCE/NULLIF SELECT 输出（旧源 SQL查询:1435-1505）
        const bool 三函数解析 = 迅捷搜::SQL::解析查询计划(
            "SELECT SUBSTRING(FName,2,3) AS s, COALESCE(Alias,'x') AS c, "
            "NULLIF(FName,'a') AS n FROM alltable",
            查询, 错误, 位置);
        断言(三函数解析, "SELECT SUBSTRING/COALESCE/NULLIF 解析成功");
        断言(查询.目标列.size() == 3 && 查询.目标参数2.size() == 3 &&
                 查询.目标参数文本.size() == 3,
             "SUBSTRING/COALESCE/NULLIF 参数三元组");
        断言(查询.目标函数[0] == 迅捷搜::SQL::标量函数::子串 &&
                 查询.目标列[0] == 列类型::文件名 && 查询.目标参数1[0] == 1 &&
                 查询.目标参数2[0] == 3,
             "SUBSTRING(FName,2,3) 目标映射");
        断言(查询.目标函数[1] == 迅捷搜::SQL::标量函数::合并空 &&
                 查询.目标列[1] == 列类型::别名 && 查询.目标参数文本[1] == "x",
             "COALESCE(Alias,x) 目标映射");
        断言(查询.目标函数[2] == 迅捷搜::SQL::标量函数::空值如果相等 &&
                 查询.目标列[2] == 列类型::文件名 && 查询.目标参数文本[2] == "a",
             "NULLIF(FName,a) 目标映射");
        断言(查询.目标列名[0] == "s" && 查询.目标列名[1] == "c" &&
                 查询.目标列名[2] == "n",
             "SUBSTRING/COALESCE/NULLIF 输出别名");
        {
            const bool 列参解析 = 迅捷搜::SQL::解析查询计划(
                "SELECT COALESCE(Alias, FName) AS c, NULLIF(FName, Ext) AS n FROM alltable",
                查询, 错误, 位置);
            断言(列参解析 && 查询.目标参数列.size() == 2 &&
                     查询.目标参数列[0] == 列类型::文件名 &&
                     查询.目标参数列[1] == 列类型::扩展名,
                 "SELECT COALESCE/NULLIF 第二参列引用映射");
            断言(!迅捷搜::SQL::解析查询计划(
                     "SELECT COALESCE(Alias, LOWER(FName)) FROM alltable", 查询, 错误, 位置),
                 "SELECT COALESCE 不支持的第二参表达式必须拒绝");
            断言(!迅捷搜::SQL::解析查询计划(
                     "SELECT NULLIF(FName, LOWER(FName)) FROM alltable", 查询, 错误, 位置),
                 "SELECT NULLIF 不支持的第二参表达式必须拒绝");
        }

        // ORDER BY SUBSTRING / COALESCE（旧源：只认 args[0].ColumnRef，不解析参数——
        // 函数值在排序中被丢弃，键=名字池名次）
        const bool 序子串 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable ORDER BY SUBSTRING(FName,2,3)", 查询, 错误, 位置);
        断言(序子串 && 查询.排序.size() == 1 &&
                 查询.排序[0].函数 == 迅捷搜::SQL::标量函数::子串 &&
                 查询.排序[0].列 == 列类型::文件名,
             "ORDER BY SUBSTRING 映射（参数不解析，旧源口径）");
        const bool 序合并空 = 迅捷搜::SQL::解析查询计划(
            "SELECT FName FROM alltable ORDER BY COALESCE(Alias,'x')", 查询, 错误, 位置);
        断言(!序合并空,
             "ORDER BY COALESCE 被旧源口径拒绝（排序节点只认列名/函数调用）");

        // CASE WHEN / CAST SELECT 输出（旧源 SQL查询:1490-1510）
        const bool 条件解析 = 迅捷搜::SQL::解析查询计划(
            "SELECT CASE WHEN FName LIKE '%.xlsx' THEN '表格' ELSE '其它' END AS k FROM alltable",
            查询, 错误, 位置);
        断言(条件解析 && 查询.目标函数[0] == 迅捷搜::SQL::标量函数::条件 &&
                 查询.目标条件[0] != nullptr &&
                 查询.目标条件[0]->当值 == "表格" &&
                 查询.目标条件[0]->否则值 == "其它",
             "CASE WHEN 目标映射");
        断言(查询.目标列名[0] == "k", "CASE 输出别名");

        const bool 转换解析 = 迅捷搜::SQL::解析查询计划(
            "SELECT CAST(Size AS BIGINT) AS s FROM alltable", 查询, 错误, 位置);
        断言(转换解析 && 查询.目标列[0] == 列类型::文件大小 &&
                 查询.目标函数[0] == 迅捷搜::SQL::标量函数::类型转换 &&
                 查询.目标参数2[0] == 1,
             "CAST(Size AS BIGINT) 目标映射");
        const bool 转换Int解析 = 迅捷搜::SQL::解析查询计划(
            "SELECT CAST(Size AS int) AS s FROM alltable", 查询, 错误, 位置);
        断言(转换Int解析 && 查询.目标函数[0] == 迅捷搜::SQL::标量函数::类型转换 &&
                 查询.目标参数2[0] == 1,
             "CAST(Size AS int) 目标映射为整数（与 WHERE 路径同口径）");
        const bool 转换非法解析 = 迅捷搜::SQL::解析查询计划(
            "SELECT CAST(Size AS BOOLEAN) AS s FROM alltable", 查询, 错误, 位置);
        断言(!转换非法解析, "CAST 不支持的目标类型必须拒绝编译（不能静默当文本转换）");
    }

    // ==================== 6-7：SQL 高亮（LIKE 模式 → 命中片段）====================
    {
        const auto f = 迅捷搜::SQL::模式高亮片段("报告.txt", "*.txt", 迅捷搜::SQL::LIKE掩码);
        断言(!f.empty(), "*.txt 有命中片段");
        断言(f.size() == 1 && f[0].长度 >= 3, "片段覆盖 txt");

        // PG 记法 %.txt 与 *.txt 等价
        const auto p = 迅捷搜::SQL::模式高亮片段("报告.txt", "%.txt", 迅捷搜::SQL::LIKE掩码);
        断言(!p.empty() && p[0].长度 >= 3, "PG 的 % 自动换成 *");

        // ILIKE 大小写不敏感，LIKE 区分
        const auto 不区分 = 迅捷搜::SQL::模式高亮片段("Report.TXT", "%report%", 迅捷搜::SQL::ILIKE掩码);
        断言(!不区分.empty(), "ILIKE 命中大小写不同的文本");
        const auto 区分 = 迅捷搜::SQL::模式高亮片段("Report.TXT", "%report%", 迅捷搜::SQL::LIKE掩码);
        断言(区分.empty(), "LIKE 区分大小写 → 不命中");

        // 条件树递归：与 / 或 / 非 都下钻
        迅捷搜::SQL::谓词 条件;
        条件.类型 = 迅捷搜::SQL::谓词类型::与;
        条件.子.resize(2);
        条件.子[0].类型 = 迅捷搜::SQL::谓词类型::比较;
        条件.子[0].运算 = 迅捷搜::SQL::比较运算::模糊匹配;
        条件.子[0].常量.文本 = "*.txt";
        条件.子[1].类型 = 迅捷搜::SQL::谓词类型::比较;
        条件.子[1].运算 = 迅捷搜::SQL::比较运算::等于;
        const auto 树 = 迅捷搜::SQL::条件高亮片段(条件, "报告.txt");
        断言(!树.empty(), "从条件树里收集到 LIKE 片段");

        断言(迅捷搜::SQL::模式高亮片段("abc", "", 7).empty(), "空模式无片段");
        断言(!迅捷搜::SQL::模式高亮片段("abc", "*.txt", 7).empty() == false, "不匹配的模式无片段");
    }
    {
        // LIKE 反斜杠转义/显式 ESCAPE 的字面通配符：搜索端按字面匹配，高亮片段也必须同口径，
        // 不能被 `%`→`*` 的朴素替换或未识别转义而整段丢失。
        const auto 转义百分号 =
            迅捷搜::SQL::模式高亮片段("a%b", "a\\%b", 迅捷搜::SQL::LIKE转义掩码);
        断言(!转义百分号.empty(), "SQL LIKE 高亮：\\% 字面百分号有片段");
        if (!转义百分号.empty()) {
            std::size_t 覆盖 = 0;
            for (const auto &段 : 转义百分号) 覆盖 += 段.长度;
            断言(覆盖 == 3, "SQL LIKE 高亮：\\% 字面百分号片段覆盖整串 a%b");
        }
        const auto 转义星号 =
            迅捷搜::SQL::模式高亮片段("a*b", "a\\*b", 迅捷搜::SQL::LIKE转义掩码);
        断言(!转义星号.empty(), "SQL LIKE 高亮：\\* 字面星号有片段");
        const auto 星号间转义 =
            迅捷搜::SQL::模式高亮片段("xxa*bxx", "*a\\*b*", 迅捷搜::SQL::LIKE转义掩码);
        断言(星号间转义.size() == 1 && 星号间转义[0].起点 == 2 && 星号间转义[0].长度 == 3,
             "SQL LIKE 高亮：星号间转义字面星号整段定位");
        const auto 转义反斜杠 =
            迅捷搜::SQL::模式高亮片段("a\\xyz", "a\\\\%", 迅捷搜::SQL::LIKE转义掩码);
        断言(!转义反斜杠.empty() && 转义反斜杠[0].起点 == 0 && 转义反斜杠[0].长度 == 2,
             "SQL LIKE 高亮：\\\\ 字面反斜杠后接通配符");
        断言(迅捷搜::匹配::通配是否匹配("中文", "\\中文", 迅捷搜::SQL::LIKE转义掩码),
             "SQL LIKE 匹配：反斜杠转义多字节字符按完整 UTF-8 字面量匹配");
        const auto 转义中文 =
            迅捷搜::SQL::模式高亮片段("中文", "\\中文", 迅捷搜::SQL::LIKE转义掩码);
        std::size_t 中文覆盖 = 0;
        for (const auto &段 : 转义中文) 中文覆盖 += 段.长度;
        断言(中文覆盖 == 6, "SQL LIKE 高亮：反斜杠转义多字节字符片段覆盖整串");

        auto 编译 = [](const char *sql, std::string &错误, int &位置) {
            const auto 解析 = 迅捷搜::SQL::解析SQL(sql);
            if (!解析.成功) {
                错误 = 解析.错误.消息;
                位置 = -1;
                return std::unique_ptr<迅捷搜::SQL::谓词>{};
            }
            return 迅捷搜::SQL::编译WHERE(解析.解析树JSON, 错误, 位置);
        };
        std::string 错误;
        int 位置 = 0;
        auto 谓词 = 编译("SELECT * FROM alltable WHERE Fname LIKE 'a\\%b'", 错误, 位置);
        断言(谓词 != nullptr, "SQL LIKE 转义百分号编译成功");
        if (谓词) {
            const auto 片段 = 迅捷搜::SQL::条件高亮片段(*谓词, "a%b");
            断言(!片段.empty(), "SQL LIKE 条件高亮：转义百分号命中文本有片段");
        }
        auto 显式谓词 = 编译(
            "SELECT * FROM alltable WHERE Fname LIKE 'a!%b' ESCAPE '!'", 错误, 位置);
        断言(显式谓词 != nullptr, "SQL LIKE 显式 ESCAPE 编译成功");
        if (显式谓词) {
            const auto 片段 = 迅捷搜::SQL::条件高亮片段(*显式谓词, "a%b");
            断言(!片段.empty(), "SQL LIKE 条件高亮：显式 ESCAPE 字面百分号有片段");
        }
        auto 小写谓词 = 编译(
            "SELECT * FROM alltable WHERE LOWER(Fname) LIKE '%report%'", 错误, 位置);
        断言(小写谓词 != nullptr, "LOWER(FName) LIKE 编译成功");
        if (小写谓词) {
            const auto 片段 = 迅捷搜::SQL::条件高亮片段(*小写谓词, "Report.TXT");
            断言(!片段.empty() && 片段[0].起点 == 0 && 片段[0].长度 == 6,
                 "SQL LIKE 条件高亮：LOWER 折叠比较在原文大写处也产出片段");
        }
        auto 大写谓词 = 编译(
            "SELECT * FROM alltable WHERE UPPER(Fname) LIKE '%REPORT%'", 错误, 位置);
        断言(大写谓词 != nullptr, "UPPER(FName) LIKE 编译成功");
        if (大写谓词) {
            const auto 片段 = 迅捷搜::SQL::条件高亮片段(*大写谓词, "report.txt");
            断言(!片段.empty() && 片段[0].起点 == 0 && 片段[0].长度 == 6,
                 "SQL LIKE 条件高亮：UPPER 折叠比较在原文小写处也产出片段");
        }
    }

    // ---- 时间常量解析（旧源 rg_QuShiJianChuo_ShuJuKu：civilian 按本地时区折 UTC——
    //      naive 秒 + Bias*60，Bias=取时区偏移分钟，东八区 -480 → -28800）----
    {
        std::int64_t 秒 = -1;
        const std::int64_t 时区偏移 =
            static_cast<std::int64_t>(迅捷搜::平台::取时区偏移分钟()) * 60;
        断言(迅捷搜::SQL::解析时间秒("1970-01-01", 秒) && 秒 == 时区偏移,
             "1970-01-01 = 本地零点(naive+Bias)");
        断言(迅捷搜::SQL::解析时间秒("2026-01-01", 秒) && 秒 == 1767225600 + 时区偏移,
             "2026-01-01 = naive+Bias");
        断言(迅捷搜::SQL::解析时间秒("2026-01-01 00:00:00", 秒) && 秒 == 1767225600 + 时区偏移,
             "带时间且为 0 点，与日期等价");
        断言(迅捷搜::SQL::解析时间秒("2026-01-01 12:34:56", 秒) &&
                 秒 == 1767225600 + 12 * 3600 + 34 * 60 + 56 + 时区偏移,
             "带时分秒");
        断言(迅捷搜::SQL::解析时间秒("2025/12/31", 秒) && 秒 == 1767139200 + 时区偏移,
             "斜杠分隔（2025-12-31 = 2026-01-01 前一天）");
        断言(!迅捷搜::SQL::解析时间秒("2026-13-01", 秒), "月份 13 非法");
        断言(!迅捷搜::SQL::解析时间秒("2026-01-32", 秒), "日 32 非法");
        断言(!迅捷搜::SQL::解析时间秒("abc", 秒), "非日期");
        断言(!迅捷搜::SQL::解析时间秒("2026-01-01.5", 秒), "多余内容不猜");
    }

    // ---- P1-16 NOW/CURRENT_DATE/INTERVAL 编译期折叠 ----
    {
        const auto 七日 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE ModTime > NOW() - INTERVAL '7 days'");
        断言(七日.成功 && 七日.条件 != nullptr, "NOW - INTERVAL 编译成功");
        断言(七日.条件->类型 == 迅捷搜::SQL::谓词类型::比较 &&
                 七日.条件->运算 == 迅捷搜::SQL::比较运算::大于,
             "NOW - INTERVAL 编译成普通比较");
        const std::int64_t 现在 = static_cast<std::int64_t>(std::time(nullptr));
        const std::int64_t 差 = 七日.条件->常量.整数 - (现在 - 7 * 86400);
        断言(差 >= -10 && 差 <= 10, "NOW - 7 天 折叠为当前时间戳减 7 天");

        const auto 日期 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE CreateTime >= CURRENT_DATE");
        断言(日期.成功 && 日期.条件 != nullptr, "CURRENT_DATE 编译成功");
        断言(日期.条件->常量.整数 > 0, "CURRENT_DATE 折叠为非零时间戳");

        const auto 加一天 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE ModTime < CURRENT_DATE + INTERVAL '1 day'");
        断言(加一天.成功 && 加一天.条件 != nullptr, "日期 + INTERVAL 编译成功");
        断言(加一天.条件->常量.整数 - 日期.条件->常量.整数 == 86400,
             "CURRENT_DATE + 1 天 = 次日零点");
    }

    // ---- P1-17 DATE_TRUNC 等式转范围 ----
    {
        const auto 月 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE DATE_TRUNC('month', ModTime) = DATE_TRUNC('month', NOW())");
        断言(月.成功 && 月.条件 != nullptr, "DATE_TRUNC 月份等式编译成功");
        断言(月.条件->类型 == 迅捷搜::SQL::谓词类型::与 &&
                 月.条件->子.size() == 2,
             "月份等式转成两条比较的与");
        断言(月.条件->子[0].运算 == 迅捷搜::SQL::比较运算::大于等于 &&
                 月.条件->子[1].运算 == 迅捷搜::SQL::比较运算::小于,
             "范围是 [月初, 下月初)");
        {
            // 本地零点的 UTC 秒 = naive + Bias*60，日对齐但带时区偏移（东八区尾数 57600）
            const std::int64_t 时区偏移 =
                static_cast<std::int64_t>(迅捷搜::平台::取时区偏移分钟()) * 60;
            const std::int64_t 余数 = ((时区偏移 % 86400) + 86400) % 86400;
            断言(月.条件->子[0].常量.整数 % 86400 == 余数 &&
                     月.条件->子[1].常量.整数 > 月.条件->子[0].常量.整数,
                 "月初为本地整日且下界小于上界");
        }

        const auto 日 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE DATE_TRUNC('day', ModTime) = DATE_TRUNC('day', CURRENT_DATE)");
        断言(日.成功 && 日.条件 != nullptr &&
                 日.条件->子[1].常量.整数 - 日.条件->子[0].常量.整数 == 86400,
             "日等式转成 24 小时范围");
    }

    // ---- P1-18 尺寸/日期文本常量折叠、IsDir='true'、NULL 常量拒绝 ----
    {
        const auto 尺寸 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size > '1.5 MB'");
        断言(尺寸.成功 && 尺寸.条件 != nullptr &&
                 尺寸.条件->常量.整数 == 1572864,
             "尺寸文本 1.5 MB 折叠为 1572864 字节");
        const auto 千 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size >= '10KB'");
        断言(千.成功 && 千.条件 != nullptr && 千.条件->常量.整数 == 10240,
             "尺寸文本 10KB 折叠为 10240");

        const auto 日期 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE ModTime < '2026-01-01'");
        断言(日期.成功 && 日期.条件 != nullptr &&
                 日期.条件->常量.整数 ==
                     1767225600 + static_cast<std::int64_t>(迅捷搜::平台::取时区偏移分钟()) * 60,
             "日期文本常量折叠为本地零点时间戳");

        const auto 目录 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE IsDir = 'true'");
        断言(目录.成功 && 目录.条件 != nullptr && 目录.条件->常量.整数 == 1,
             "IsDir='true' 折叠为 1");

        const auto 空 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size = NULL");
        断言(!空.成功 && 空.错误信息.find("NULL") != std::string::npos,
             "比较右侧 NULL 常量被拒绝");

        // D-414：数字列文本常量非法时必须报错；旧实现解析失败回退 strtoll → 0，
        // `Size='abc'` 会静默命中所有 Size=0 的行。
        const auto 非法尺寸 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size = 'abc'");
        断言(!非法尺寸.成功, "D-414 Size='abc' 编译失败");
        断言(非法尺寸.错误信息.find("合法数值") != std::string::npos,
             "D-414 Size='abc' 错误含『合法数值』");
        const auto 无单位小数 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size = '1.5'");
        断言(!无单位小数.成功, "D-414 无单位小数 Size='1.5' 拒绝");
        const auto 整数文本 = 迅捷搜::SQL::编译SQL查询(
            "SELECT * FROM alltable WHERE Size = '123'");
        断言(整数文本.成功 && 整数文本.条件 != nullptr &&
                 整数文本.条件->常量.整数 == 123,
             "D-414 纯整数文本 Size='123' 正常折叠");
    }

    // ---- SQL 内容片段定位：LIKE 编译模式的转义必须按字面解码 ----
    {
        auto 取条件 = [](const char *SQL) {
            auto 查询 = 迅捷搜::SQL::编译SQL查询(SQL);
            if (!查询.成功) return std::unique_ptr<迅捷搜::SQL::谓词>{};
            return std::move(查询.条件);
        };
        std::size_t 起 = 0, 长 = 0;
        const auto 星 = 取条件(R"(SELECT * FROM alltable WHERE FileContent LIKE '%a\*b%')");
        断言(星 != nullptr, "内容定位：转义星号 LIKE 编译成功");
        if (星 != nullptr) {
            const std::string 正文 = "xxa*bxx";
            起 = 长 = 0;
            const bool 找到 = 迅捷搜::查询::定位SQL内容命中(*星, 正文, 起, 长);
            断言(找到 && 起 == 2 && 长 == 3, "内容定位：转义星号按字面命中 a*b");
        }
        const auto 汉字 = 取条件(R"(SELECT * FROM alltable WHERE FileContent LIKE '%\报%')");
        断言(汉字 != nullptr, "内容定位：转义汉字 LIKE 编译成功");
        if (汉字 != nullptr) {
            const std::string 正文 = "a报b";
            起 = 长 = 0;
            断言(迅捷搜::查询::定位SQL内容命中(*汉字, 正文, 起, 长) && 起 == 1 && 长 == 3,
                 "内容定位：转义汉字按完整字面命中 报");
        }
        const auto 路径 = 取条件(R"(SELECT * FROM alltable WHERE FileContent LIKE '%D:\\Work%')");
        断言(路径 != nullptr, "内容定位：路径双反斜杠 LIKE 编译成功");
        if (路径 != nullptr) {
            const std::string 正文 = R"(C:\x\D:\Work\a.txt)";
            起 = 长 = 0;
            断言(迅捷搜::查询::定位SQL内容命中(*路径, 正文, 起, 长) && 起 == 5 && 长 == 7,
                 "内容定位：路径中转义反斜杠还原为单个字面反斜杠");
        }
        const auto 忽略 = 取条件(R"(SELECT * FROM alltable WHERE FileContent ILIKE '%a\*b%')");
        断言(忽略 != nullptr, "内容定位：ILIKE 转义星号编译成功");
        if (忽略 != nullptr) {
            const std::string 正文 = "xxA*Bxx";
            起 = 长 = 0;
            断言(迅捷搜::查询::定位SQL内容命中(*忽略, 正文, 起, 长) && 起 == 2 && 长 == 3,
                 "内容定位：ILIKE 转义星号按大小写不敏感命中");
        }
    }

    // ---- 标准 SQL：GROUP BY/ORDER BY 序号、聚合 FILTER 与静默项门禁 ----
    {
        using 迅捷搜::SQL::列类型;
        using 迅捷搜::SQL::聚合函数;
        using 迅捷搜::SQL::聚合计划;
        using 迅捷搜::SQL::SQL查询计划;
        using 迅捷搜::SQL::表达式节点类型;
        std::string 错误;
        int 位置 = -1;

        // GROUP BY 序号映射到 SELECT 目标表达式（不再是常量分组）
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY 1");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 1 解析成功");
            断言(计划.分组.size() == 1 && 计划.分组[0].是裸列() &&
                     计划.分组[0].列 == 列类型::扩展名,
                 "GROUP BY 1 → 分组键为 SELECT 第 1 项 Ext（非常量）");
            断言(计划.输出列.size() == 2 &&
                     计划.输出列[0].种类 == 迅捷搜::SQL::聚合输出列种类::分组键 &&
                     计划.输出列[1].种类 == 迅捷搜::SQL::聚合输出列种类::聚合,
                 "GROUP BY 1 输出列仍为分组键+聚合");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY 2");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 2 指向聚合函数拒绝");
            断言(错误.find("聚合函数") != std::string::npos,
                 "GROUP BY 聚合序号错误说明");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY 0");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 0 拒绝");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY 1.5");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 非整数常量 1.5 拒绝");
            const auto r2 = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY 'x'");
            聚合计划 计划2;
            断言(!迅捷搜::SQL::解析聚合(r2.解析树JSON, 计划2, 错误, 位置),
                 "GROUP BY 字符串常量拒绝");
            // 整值浮点（1.0 / 1e0）在 PG AST 落 fval，不能因为“整值”被当成列序号
            for (const char *sql : {"SELECT Ext, COUNT(*) FROM alltable GROUP BY 1.0",
                                    "SELECT Ext, COUNT(*) FROM alltable GROUP BY 2.0",
                                    "SELECT Ext, COUNT(*) FROM alltable GROUP BY 1e0"}) {
                const auto 浮点解析 = 迅捷搜::SQL::解析SQL(sql);
                聚合计划 浮点计划;
                断言(!迅捷搜::SQL::解析聚合(浮点解析.解析树JSON, 浮点计划, 错误, 位置),
                     "GROUP BY 整值浮点不作为列序号");
            }
            for (const char *sql : {"SELECT FName, Size FROM alltable ORDER BY 1.0",
                                    "SELECT FName, Size FROM alltable ORDER BY 2e0 DESC"}) {
                SQL查询计划 浮点排序;
                断言(!迅捷搜::SQL::解析查询计划(sql, 浮点排序, 错误, 位置),
                     "ORDER BY 整值浮点不作为列序号");
            }
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY 3");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 越界序号拒绝");
        }
        // 嵌套分组表达式序号：GROUP BY 1 指向标量表达式 DATE_TRUNC
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT DATE_TRUNC('day', ModTime), COUNT(*) FROM alltable GROUP BY 1");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 1 指向标量表达式解析成功");
            断言(计划.分组.size() == 1 &&
                     计划.分组[0].函数 == 迅捷搜::SQL::分组函数::DATE_TRUNC,
                 "GROUP BY 1 映射 DATE_TRUNC 分组键");
        }

        // ORDER BY 序号：非聚合列 / DESC / 聚合列 / 别名
        {
            SQL查询计划 查询;
            const bool 好 = 迅捷搜::SQL::解析查询计划(
                "SELECT FName, Size FROM alltable ORDER BY 2 DESC", 查询, 错误, 位置);
            断言(好, "ORDER BY 2 非聚合解析成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].列 == 列类型::文件大小 &&
                      !查询.排序[0].升序,
                 "ORDER BY 2 DESC → Size 降序");
        }
        {
            SQL查询计划 查询;
            const bool 好 = 迅捷搜::SQL::解析查询计划(
                "SELECT Ext, COUNT(*) AS c FROM alltable GROUP BY Ext ORDER BY 2 DESC",
                查询, 错误, 位置);
            断言(好, "ORDER BY 2 聚合解析成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].按聚合值 &&
                     查询.排序[0].聚合 == 聚合函数::计数 && 查询.排序[0].聚合目标为星号 &&
                      !查询.排序[0].升序,
                 "ORDER BY 2 DESC → COUNT(*) 降序");
        }
        {
            SQL查询计划 查询;
            const bool 好 = 迅捷搜::SQL::解析查询计划(
                "SELECT FName AS n FROM alltable ORDER BY 1 DESC", 查询, 错误, 位置);
            断言(好 && 查询.排序.size() == 1 && 查询.排序[0].列 == 列类型::文件名 &&
                      !查询.排序[0].升序,
                 "ORDER BY 1 映射 SELECT 别名目标列");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY 0", 查询, 错误, 位置),
                 "ORDER BY 0 拒绝");
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY 2", 查询, 错误, 位置),
                 "ORDER BY 越界序号拒绝");
        }

        // 聚合 FILTER (WHERE ...)：解析为聚合项过滤谓词，输出列不丢
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT COUNT(*) FILTER (WHERE Size > 0) AS c FROM alltable");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "FILTER 全局聚合解析成功");
            断言(计划.聚合.size() == 1 && 计划.聚合[0].过滤条件 != nullptr &&
                     计划.聚合[0].函数 == 聚合函数::计数 && 计划.聚合[0].目标为星号,
                 "FILTER 条件挂到聚合项");
            断言(计划.输出列.size() == 1 && 计划.输出列[0].种类 ==
                     迅捷搜::SQL::聚合输出列种类::聚合 && 计划.输出列[0].索引 == 0 &&
                     计划.输出列[0].名称 == "c",
                 "FILTER 聚合输出列保持索引/别名");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FILTER (WHERE Size > 0) AS c, "
                "SUM(Size) FILTER (WHERE Size < 500) AS s FROM alltable GROUP BY Ext");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "FILTER 分组多聚合解析成功");
            断言(计划.聚合.size() == 2 && 计划.聚合[0].过滤条件 != nullptr &&
                     计划.聚合[1].过滤条件 != nullptr && 计划.聚合[1].函数 == 聚合函数::求和,
                 "多个 FILTER 聚合各自保留过滤谓词");
            断言(计划.输出列.size() == 3 &&
                     计划.输出列[1].种类 == 迅捷搜::SQL::聚合输出列种类::聚合 &&
                     计划.输出列[1].索引 == 0 && 计划.输出列[2].索引 == 1,
                 "分组+FILTER 聚合输出列按目标顺序绑定索引");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT COUNT(DISTINCT Ext) FILTER (WHERE Size > 0) FROM alltable");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置) &&
                     计划.聚合.size() == 1 && 计划.聚合[0].是否DISTINCT &&
                     计划.聚合[0].过滤条件 != nullptr,
                 "DISTINCT + FILTER 解析成功");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT COUNT(*) FILTER (WHERE Foo > 0) FROM alltable");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "FILTER 条件未知列拒绝");
            断言(错误.find("FILTER 条件不支持") != std::string::npos,
                 "FILTER 错误说明");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT COUNT(*), COUNT(*) FROM alltable");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "重复聚合目标解析成功");
            断言(计划.聚合.size() == 2 && 计划.输出列.size() == 2 &&
                     计划.输出列[0].索引 == 0 && 计划.输出列[1].索引 == 1,
                 "重复聚合目标一一对应两个输出列");
        }

        // HAVING / ORDER BY 的 FILTER / OVER 明确拒绝
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY Ext "
                "HAVING COUNT(*) FILTER (WHERE Size > 0) > 1");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "HAVING 聚合 FILTER 拒绝");
            断言(错误.find("HAVING") != std::string::npos, "HAVING FILTER 错误说明");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT Ext, COUNT(*) FROM alltable GROUP BY Ext "
                      "ORDER BY COUNT(*) FILTER (WHERE Size > 0)",
                     查询, 错误, 位置),
                 "ORDER BY 聚合 FILTER 拒绝");
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FROM alltable GROUP BY Ext "
                "ORDER BY COUNT(*) FILTER (WHERE Size > 0)");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "直接解析聚合时 ORDER BY 聚合 FILTER 同样拒绝");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT MAX(Size) OVER () FROM alltable");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "窗口函数 OVER 拒绝");
            断言(错误.find("OVER") != std::string::npos, "OVER 错误说明");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT FName, SUM(Size) OVER (PARTITION BY Ext) FROM alltable");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "带 PARTITION 的窗口函数 OVER 拒绝");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY SUM(Size) OVER ()",
                     查询, 错误, 位置),
                 "ORDER BY 窗口函数 OVER 拒绝");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "WITH x AS (SELECT COUNT(*) FILTER (WHERE Size > 0) AS c FROM alltable) "
                      "SELECT FName FROM x",
                     查询, 错误, 位置),
                 "CTE 目标聚合 FILTER 拒绝");
            断言(错误.find("FILTER") != std::string::npos, "CTE FILTER 错误说明");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "WITH x AS (SELECT COUNT(*) AS c FROM alltable) SELECT FName FROM x",
                     查询, 错误, 位置),
                 "CTE 目标聚合拒绝");
            断言(错误.find("聚合") != std::string::npos, "CTE 聚合错误说明");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "WITH x AS (SELECT *, COUNT(*) AS c FROM alltable) SELECT FName FROM x",
                     查询, 错误, 位置),
                 "CTE 星号混合聚合拒绝");
        }
        {
            const char *sql =
                "SELECT Ext, COUNT(alltable.Size) AS c FROM alltable GROUP BY Ext ORDER BY c";
            SQL查询计划 查询;
            聚合计划 计划;
            const auto r = 迅捷搜::SQL::解析SQL(sql);
            断言(迅捷搜::SQL::解析查询计划(sql, 查询, 错误, 位置),
                 "ORDER BY 聚合别名限定列名 计划解析成功");
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "ORDER BY 聚合别名限定列名 聚合解析成功");
            int 绑定位置 = -1;
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 计划, 错误, 绑定位置),
                 "ORDER BY 聚合别名限定列名 绑定成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].按聚合值 &&
                     查询.排序[0].聚合索引 == 0,
                 "ORDER BY 聚合别名限定列名 绑定索引 0");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "WITH RECURSIVE x AS (SELECT FName FROM alltable) SELECT FName FROM x",
                     查询, 错误, 位置),
                 "WITH RECURSIVE 拒绝");
            断言(错误.find("RECURSIVE") != std::string::npos,
                 "WITH RECURSIVE 错误说明");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY Size FETCH FIRST 5 ROWS WITH TIES",
                     查询, 错误, 位置),
                 "FETCH ... WITH TIES 拒绝");
            断言(错误.find("WITH TIES") != std::string::npos,
                 "WITH TIES 错误说明");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY Size USING >",
                     查询, 错误, 位置),
                 "ORDER BY USING 排序运算符拒绝");
            断言(错误.find("USING") != std::string::npos, "ORDER BY USING 错误说明");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY FName NULLS FIRST",
                     查询, 错误, 位置),
                 "ORDER BY NULLS FIRST 拒绝");
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable ORDER BY FName DESC NULLS LAST",
                     查询, 错误, 位置),
                 "ORDER BY NULLS LAST 拒绝");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT CASE WHEN IsDir = 1 THEN FName ELSE 'x' END FROM alltable",
                     查询, 错误, 位置),
                 "投影 CASE 非常量 THEN 拒绝");
            断言(错误.find("常量结果") != std::string::npos,
                 "投影 CASE 非常量错误说明");
            const auto w = 迅捷搜::SQL::编译SQL查询(
                "SELECT FName FROM alltable WHERE "
                "CASE WHEN IsDir = 1 THEN FName ELSE 'x' END = 'x'");
            断言(!w.成功, "WHERE CASE 非常量 THEN 拒绝");
        }
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT COALESCE(FName, 'a', 'b') FROM alltable",
                     查询, 错误, 位置),
                 "投影 COALESCE 三参数拒绝");
            const auto w = 迅捷搜::SQL::编译SQL查询(
                "SELECT FName FROM alltable WHERE COALESCE(FName, 'a', 'b') = 'a'");
            断言(!w.成功, "WHERE COALESCE 三参数拒绝");
        }
        // 集合查询根上的 ORDER BY 序号（结果列 = 最左叶子目标列）
        {
            SQL查询计划 查询;
            断言(迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable UNION ALL "
                      "SELECT FName FROM alltable ORDER BY 1",
                     查询, 错误, 位置),
                 "UNION 根 ORDER BY 1 解析成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].列 == 列类型::文件名,
                 "UNION 根 ORDER BY 1 → 第 1 列 FName");
            断言(迅捷搜::SQL::解析查询计划(
                      "SELECT FName, Size FROM alltable UNION ALL "
                      "SELECT FName, Size FROM alltable ORDER BY 2 DESC",
                     查询, 错误, 位置),
                 "UNION 根 ORDER BY 2 DESC 解析成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].列 == 列类型::文件大小 &&
                      !查询.排序[0].升序,
                 "UNION 根 ORDER BY 2 DESC → Size 降序");
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable UNION ALL "
                      "SELECT FName FROM alltable ORDER BY 3",
                     查询, 错误, 位置),
                 "UNION 根 ORDER BY 越界拒绝");
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT FName FROM alltable UNION ALL "
                      "SELECT FName FROM alltable ORDER BY 1 "
                      "FETCH FIRST 2 ROWS WITH TIES",
                     查询, 错误, 位置),
                 "UNION 根 FETCH ... WITH TIES 拒绝");
        }
        // 标量函数上的 OVER/FILTER 不能静默忽略
        {
            SQL查询计划 查询;
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT LOWER(FName) OVER () FROM alltable", 查询, 错误, 位置),
                 "SELECT 标量函数 OVER 拒绝");
            断言(!迅捷搜::SQL::解析查询计划(
                      "SELECT LOWER(FName) FILTER (WHERE Size > 0) FROM alltable",
                     查询, 错误, 位置),
                 "SELECT 标量函数 FILTER 拒绝");
            const auto w = 迅捷搜::SQL::编译SQL查询(
                "SELECT FName FROM alltable WHERE LOWER(FName) OVER () = 'a'");
            断言(!w.成功, "WHERE 标量函数 OVER 拒绝");
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT LOWER(FName) OVER () FROM alltable GROUP BY LOWER(FName) OVER ()");
            聚合计划 计划;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 标量函数 OVER 拒绝");
            const auto r2 = 迅捷搜::SQL::解析SQL(
                "SELECT COALESCE(FName, 'a', 'b') FROM alltable GROUP BY 1");
            聚合计划 计划2;
            断言(!迅捷搜::SQL::解析聚合(r2.解析树JSON, 计划2, 错误, 位置),
                 "GROUP BY 表达式 COALESCE 三参数拒绝");
        }
        // CASE 常量分支仍可用；GROUP BY 序号 + 多键
        {
            SQL查询计划 查询;
            断言(迅捷搜::SQL::解析查询计划(
                      "SELECT CASE WHEN IsDir = 1 THEN 'd' ELSE 'f' END FROM alltable",
                     查询, 错误, 位置),
                 "投影 CASE 常量分支（ELSE）可用");
            断言(迅捷搜::SQL::解析查询计划(
                      "SELECT CASE WHEN IsDir = 1 THEN 'd' END FROM alltable",
                     查询, 错误, 位置),
                 "投影 CASE 常量分支（省略 ELSE）可用");
            const auto w = 迅捷搜::SQL::编译SQL查询(
                "SELECT FName FROM alltable WHERE "
                "CASE WHEN IsDir = 1 THEN 'd' ELSE 'f' END = 'd'");
            断言(w.成功, "WHERE CASE 常量分支可用");
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, IsDir, COUNT(*) FROM alltable GROUP BY 1, 2");
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "GROUP BY 1, 2 多序号解析成功");
            断言(计划.分组.size() == 2 && 计划.分组[0].是裸列() &&
                     计划.分组[0].列 == 列类型::扩展名 &&
                     计划.分组[1].是裸列() && 计划.分组[1].列 == 列类型::是否为目录,
                 "GROUP BY 1, 2 映射 Ext/IsDir");
        }
        // 聚合排序键精确绑定：DISTINCT / FILTER 不得误配到第一个同函数同列的聚合
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(Size), COUNT(DISTINCT Size) FROM alltable "
                "GROUP BY Ext ORDER BY COUNT(DISTINCT Size) DESC");
            SQL查询计划 查询;
            聚合计划 计划;
            断言(迅捷搜::SQL::解析查询计划(
                     "SELECT Ext, COUNT(Size), COUNT(DISTINCT Size) FROM alltable "
                     "GROUP BY Ext ORDER BY COUNT(DISTINCT Size) DESC",
                     查询, 错误, 位置),
                 "COUNT(DISTINCT) 排序计划解析成功");
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "COUNT(DISTINCT) 排序聚合解析成功");
            int 绑定位置 = -1;
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 计划, 错误, 绑定位置),
                 "COUNT(DISTINCT) 排序绑定成功");
            断言(计划.聚合.size() == 2 && 查询.排序.size() == 1 &&
                     查询.排序[0].聚合是否DISTINCT && 查询.排序[0].聚合索引 == 1 &&
                     计划.聚合[1].是否DISTINCT,
                 "ORDER BY COUNT(DISTINCT Size) 精确绑定索引 1");
        }
        {
            const auto r = 迅捷搜::SQL::解析SQL(
                "SELECT Ext, COUNT(*) FILTER (WHERE Size < 100) AS c FROM alltable "
                "GROUP BY Ext ORDER BY COUNT(*) DESC");
            SQL查询计划 查询;
            聚合计划 计划;
            断言(迅捷搜::SQL::解析查询计划(
                     "SELECT Ext, COUNT(*) FILTER (WHERE Size < 100) AS c FROM alltable "
                     "GROUP BY Ext ORDER BY COUNT(*) DESC",
                     查询, 错误, 位置),
                 "FILTER+无名 COUNT(*) 排序计划解析成功");
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "FILTER+无名 COUNT(*) 排序聚合解析成功");
            int 绑定位置 = -1;
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 计划, 错误, 绑定位置),
                 "FILTER+无名 COUNT(*) 排序绑定成功");
            断言(计划.聚合.size() == 2 && 计划.聚合[0].过滤条件 != nullptr &&
                     计划.聚合[1].过滤条件 == nullptr && 查询.排序.size() == 1 &&
                     查询.排序[0].聚合索引 == 1,
                 "无名 ORDER BY COUNT(*) 绑定未过滤聚合索引 1（不抢过滤聚合）");
        }
        // 序号 / 别名直接指向带 FILTER 的 SELECT 聚合可排序，并绑定到对应聚合下标
        {
            const char *sql =
                "SELECT Ext, COUNT(*) FILTER (WHERE Size < 100) AS c FROM alltable "
                "GROUP BY Ext ORDER BY 2 DESC";
            const auto r = 迅捷搜::SQL::解析SQL(sql);
            SQL查询计划 查询;
            聚合计划 计划;
            断言(迅捷搜::SQL::解析查询计划(sql, 查询, 错误, 位置),
                 "FILTER 目标 ORDER BY 1 计划解析成功");
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "FILTER 目标 ORDER BY 1 聚合解析成功");
            int 绑定位置 = -1;
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 计划, 错误, 绑定位置),
                 "FILTER 目标 ORDER BY 2 绑定成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].按聚合值 &&
                     查询.排序[0].聚合目标序号 == 0 && 查询.排序[0].聚合索引 == 0,
                 "ORDER BY 2 绑定 FILTER 聚合索引 0");
        }
        {
            const char *sql =
                "SELECT Ext, COUNT(*) FILTER (WHERE Size < 100) AS c FROM alltable "
                "GROUP BY Ext ORDER BY c DESC";
            const auto r = 迅捷搜::SQL::解析SQL(sql);
            SQL查询计划 查询;
            聚合计划 计划;
            断言(迅捷搜::SQL::解析查询计划(sql, 查询, 错误, 位置),
                 "FILTER 目标 ORDER BY 别名 计划解析成功");
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "FILTER 目标 ORDER BY 别名 聚合解析成功");
            int 绑定位置 = -1;
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 计划, 错误, 绑定位置),
                 "FILTER 目标 ORDER BY 别名 绑定成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].按聚合值 &&
                     查询.排序[0].聚合目标序号 == 0 && 查询.排序[0].聚合索引 == 0,
                 "ORDER BY 别名绑定 FILTER 聚合索引 0");
        }
        {
            const char *sql =
                "SELECT Ext, COUNT(*) FILTER (WHERE Size >= 300) AS big, "
                "COUNT(*) FILTER (WHERE Size < 100) AS small FROM alltable "
                "GROUP BY Ext ORDER BY 3 DESC";
            const auto r = 迅捷搜::SQL::解析SQL(sql);
            SQL查询计划 查询;
            聚合计划 计划;
            断言(迅捷搜::SQL::解析查询计划(sql, 查询, 错误, 位置),
                 "双 FILTER 聚合 ORDER BY 3 计划解析成功");
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "双 FILTER 聚合 ORDER BY 3 聚合解析成功");
            int 绑定位置 = -1;
            断言(迅捷搜::SQL::绑定聚合排序键(查询.排序, 计划, 错误, 绑定位置),
                 "双 FILTER 聚合 ORDER BY 3 绑定成功");
            断言(计划.聚合.size() == 2 && 查询.排序.size() == 1 &&
                     查询.排序[0].聚合目标序号 == 1 && 查询.排序[0].聚合索引 == 1,
                 "ORDER BY 3 精确绑定第二个 FILTER 聚合索引 1");
        }
        // 无 GROUP BY 的聚合查询 ORDER BY 序号
        {
            SQL查询计划 查询;
            断言(迅捷搜::SQL::解析查询计划(
                      "SELECT COUNT(*), MIN(Size) FROM alltable ORDER BY 2 DESC",
                     查询, 错误, 位置),
                 "聚合查询 ORDER BY 序号解析成功");
            断言(查询.排序.size() == 1 && 查询.排序[0].按聚合值 &&
                     查询.排序[0].聚合 == 聚合函数::最小 && !查询.排序[0].升序,
                 "聚合查询 ORDER BY 2 DESC → MIN(Size) 降序");
        }
        // 聚合查询里非分组标量目标不能被静默丢弃；同表达式出现在 GROUP BY 时仍可正常输出
        {
            const char *sql =
                "SELECT Ext, LOWER(FName) AS lower_name FROM alltable GROUP BY Ext";
            const auto r = 迅捷搜::SQL::解析SQL(sql);
            SQL查询计划 查询;
            聚合计划 计划;
            断言(迅捷搜::SQL::解析查询计划(sql, 查询, 错误, 位置),
                 "聚合非分组标量目标计划解析成功");
            错误.clear();
            位置 = -1;
            断言(!迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置),
                 "聚合非分组标量目标明确拒绝（不静默丢列）");
            断言(错误.find("GROUP BY") != std::string::npos,
                 "聚合非分组标量目标错误提示指向 GROUP BY");
        }
        {
            const char *sql =
                "SELECT LOWER(FName) AS lower_name, COUNT(*) AS c FROM alltable "
                "GROUP BY LOWER(FName)";
            const auto r = 迅捷搜::SQL::解析SQL(sql);
            聚合计划 计划;
            断言(迅捷搜::SQL::解析聚合(r.解析树JSON, 计划, 错误, 位置) &&
                     计划.输出列.size() == 2 &&
                     计划.输出列[0].种类 == 迅捷搜::SQL::聚合输出列种类::分组键 &&
                     计划.输出列[0].名称 == "lower_name" &&
                     计划.输出列[1].种类 == 迅捷搜::SQL::聚合输出列种类::聚合,
                 "分组键标量表达式仍正常输出为分组键列");
        }
    }

    std::printf("=== SQL 层测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}


