// 测试/文本高亮测试.cpp
// 查询/文本高亮.cpp 直接功能测试：正则 / SQL / 通配三类高亮区间提取。
//   · 正则：字节区间、忽略大小写开关、多命中、主文件名/扩展名切片回填、零长与非法表达式
//   · SQL：无字面量必须空；普通字面量、LIKE/ILIKE 大小写与全串锚定、~/~* 正则、注释跳过、'' 转义、IN 列表
//   · 通配：裸词/通配符、或组取首个命中组、且组全命中、引号不拆、路径分隔符拆段、匹配目标切片
#include "../xunjieso.h"

#include "../匹配/匹配掩码.h"
#include "../平台/平台.h"
#include "../查询/多重搜索解析.h"
#include "../查询/文本高亮.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

using 区间 = 迅捷搜::匹配::匹配区间;
using 区间列表 = std::vector<区间>;

void 断言区间(const 区间列表& 片段, std::size_t 序, std::size_t 起, std::size_t 长,
              const char* 说明) {
    ++g_断言;
    if (序 >= 片段.size() || 片段[序].起点 != 起 || 片段[序].长度 != 长) {
        ++g_失败;
        std::printf("  [失败] %s（实际 size=%zu", 说明, 片段.size());
        for (const auto& 项 : 片段) {
            std::printf(" [%zu+%zu]", 项.起点, 项.长度);
        }
        std::printf("，期望第 %zu 项 [%zu+%zu]）\n", 序, 起, 长);
    }
}

void 断言区间数(const 区间列表& 片段, std::size_t 期望, const char* 说明) {
    ++g_断言;
    if (片段.size() != 期望) {
        ++g_失败;
        std::printf("  [失败] %s（实际 size=%zu，期望 %zu）\n", 说明, 片段.size(), 期望);
    }
}

void 测正则高亮() {
    using namespace 迅捷搜::查询;

    {
        auto 片段 = 正则高亮片段("my report.txt", "report");
        断言区间数(片段, 1, "正则 基本命中 1 段");
        断言区间(片段, 0, 3, 6, "正则 基本命中区间");
    }
    {
        auto 片段 = 正则高亮片段("my report.txt", "REPORT", true);
        断言区间数(片段, 1, "正则 忽略大小写命中");
        断言区间(片段, 0, 3, 6, "正则 忽略大小写区间");
        断言(正则高亮片段("my report.txt", "REPORT", false).empty(), "正则 默认区分大小写不命中");
    }
    {
        auto 片段 = 正则高亮片段("a1 b22 c333", "[a-z][0-9]+");
        断言区间数(片段, 3, "正则 多处命中 3 段");
        断言区间(片段, 0, 0, 2, "正则 多命中第 1 段");
        断言区间(片段, 1, 3, 3, "正则 多命中第 2 段");
        断言区间(片段, 2, 7, 4, "正则 多命中第 3 段");
    }
    {
        断言(正则高亮片段("bbb", "a*").empty(), "正则 零长匹配不入高亮");
        断言(正则高亮片段("my report.txt", "(").empty(), "正则 非法表达式返回空");
        断言(正则高亮片段("", "report").empty(), "正则 空文本返回空");
        断言(正则高亮片段("my report.txt", "").empty(), "正则 空表达式返回空");
    }
    {
        auto 主名 = 正则高亮片段("my report.txt", "report", false, 匹配目标类型::主文件名);
        断言区间数(主名, 1, "正则 主文件名命中");
        断言区间(主名, 0, 3, 6, "正则 主文件名区间");
        断言(正则高亮片段("my report.txt", "txt", false, 匹配目标类型::主文件名).empty(),
             "正则 主文件名不含扩展名");
        auto 扩展 = 正则高亮片段("my report.txt", "txt", false, 匹配目标类型::扩展名);
        断言区间数(扩展, 1, "正则 扩展名命中");
        断言区间(扩展, 0, 10, 3, "正则 扩展名区间回填切片起点");
        断言(正则高亮片段("my report.txt", "report", false, 匹配目标类型::扩展名).empty(),
             "正则 扩展名不含主名");
    }
    {
        auto 片段 = 正则高亮片段("my report.txt", "my|txt", false, 匹配目标类型::完整文件名);
        断言区间数(片段, 2, "正则 完整文件名目标两处命中");
        断言区间(片段, 0, 0, 2, "正则 完整文件名第 1 段");
        断言区间(片段, 1, 10, 3, "正则 完整文件名第 2 段");
    }
}

void 测SQL高亮() {
    using namespace 迅捷搜::查询;

    断言(提取SQL高亮("my report.txt",
                     "SELECT Name FROM Files WHERE Size > 10 ORDER BY ModTime").empty(),
         "SQL 无字面量必须空");
    断言(提取SQL高亮("my report.txt", "SELECT * FROM Files").empty(), "SQL 纯查询无字面量空");
    断言(提取SQL高亮("", "WHERE Name = 'report'").empty(), "SQL 空文本空");
    断言(提取SQL高亮("my report.txt", "").empty(), "SQL 空语句空");

    {
        auto 片段 = 提取SQL高亮("my report.txt", "WHERE Name = 'report'");
        断言区间数(片段, 1, "SQL 普通字面量命中");
        断言区间(片段, 0, 3, 6, "SQL 普通字面量区间");
        断言(提取SQL高亮("my report.txt", "WHERE Name = 'REPORT'").empty(),
             "SQL 普通字面量区分大小写");
        断言(提取SQL高亮("axxb", "WHERE Name = 'a*b'").empty(),
             "SQL 普通字面量里的 * 不是通配符");
        断言(提取SQL高亮("axxb", "WHERE Name = 'a?b'").empty(),
             "SQL 普通字面量里的 ? 不是通配符");
        断言(提取SQL高亮("axb", "WHERE Name = 'a?b'").empty(),
             "SQL 普通字面量里的 ? 不按单字符通配匹配");
        auto 星号字面量 = 提取SQL高亮("a*b", "WHERE Name = 'a*b'");
        断言区间数(星号字面量, 1, "SQL 普通字面量 * 命中 1 段");
        断言区间(星号字面量, 0, 0, 3, "SQL 普通字面量 * 整段高亮");
        auto 问号字面量 = 提取SQL高亮("a?b", "WHERE Name = 'a?b'");
        断言区间数(问号字面量, 1, "SQL 普通字面量 ? 命中 1 段");
        断言区间(问号字面量, 0, 0, 3, "SQL 普通字面量 ? 整段高亮");
    }
    {
        断言(提取SQL高亮("my report.txt", "WHERE Name LIKE '%REPORT%'").empty(),
             "SQL LIKE 区分大小写不命中");
        auto 忽略 = 提取SQL高亮("my report.txt", "WHERE Name ILIKE '%REPORT%'");
        断言区间数(忽略, 1, "SQL ILIKE 忽略大小写命中");
        断言区间(忽略, 0, 3, 6, "SQL ILIKE 区间");

        auto 片段 = 提取SQL高亮("my report.txt", "WHERE Name LIKE '%report%'");
        断言区间数(片段, 1, "SQL LIKE 通配符命中");
        断言区间(片段, 0, 3, 6, "SQL LIKE 区间");
        断言(提取SQL高亮("my report.txt", "WHERE Name LIKE 'report'").empty(),
             "SQL LIKE 无%按整串锚定不命中");
        断言(!提取SQL高亮("report", "WHERE Name LIKE 'rep_rt'").empty(),
             "SQL LIKE _ 单字符通配命中");
        断言(提取SQL高亮("reportx", "WHERE Name LIKE 'rep_rt'").empty(),
             "SQL LIKE _ 模式整串锚定不命中多字符");
        auto 小写折叠 = 提取SQL高亮("Report.TXT", "WHERE LOWER(Name) LIKE '%report%'");
        断言区间数(小写折叠, 1, "SQL LOWER(Name) LIKE 在原文大写处也高亮");
        断言区间(小写折叠, 0, 0, 6, "SQL LOWER(Name) LIKE 区间");
        auto 大写折叠 = 提取SQL高亮("report.txt", "WHERE UPPER(Name) LIKE '%REPORT%'");
        断言区间数(大写折叠, 1, "SQL UPPER(Name) LIKE 在原文小写处也高亮");
        断言区间(大写折叠, 0, 0, 6, "SQL UPPER(Name) LIKE 区间");
        auto 小写相等 = 提取SQL高亮("Report.txt", "WHERE LOWER(Name) = 'report.txt'");
        断言区间数(小写相等, 1, "SQL LOWER(Name) = 在原文大写处也高亮");
        断言区间(小写相等, 0, 0, 10, "SQL LOWER(Name) = 区间");
        auto 大写相等 = 提取SQL高亮("report.txt", "WHERE UPPER(Name) = 'REPORT.TXT'");
        断言区间数(大写相等, 1, "SQL UPPER(Name) = 在原文小写处也高亮");
        断言区间(大写相等, 0, 0, 10, "SQL UPPER(Name) = 区间");
        auto 包裹相等 = 提取SQL高亮("Report.txt", "WHERE LOWER(Name) = ('report.txt')");
        断言区间数(包裹相等, 1, "SQL LOWER(Name) = ('...') 括号包裹字面量也高亮");
        auto 小写IN = 提取SQL高亮("Report.txt", "WHERE LOWER(Name) IN ('report.txt', 'other')");
        断言区间数(小写IN, 1, "SQL LOWER(Name) IN 字面量与原文大小写不同也高亮");
        断言区间(小写IN, 0, 0, 10, "SQL LOWER(Name) IN 区间");
        auto 小写IN后项 = 提取SQL高亮("Report.txt", "WHERE LOWER(Name) IN ('other', 'report.txt')");
        断言区间数(小写IN后项, 1, "SQL LOWER(Name) IN 第二项也按折叠比较高亮");
        断言区间(小写IN后项, 0, 0, 10, "SQL LOWER(Name) IN 第二项区间");
        auto 小写正则 = 提取SQL高亮("REPORT.txt", "WHERE LOWER(Name) ~ '^report'");
        断言区间数(小写正则, 1, "SQL LOWER(Name) ~ 正则在原文大写处也高亮");
        断言区间(小写正则, 0, 0, 6, "SQL LOWER(Name) ~ 正则区间");
        auto 大写正则 = 提取SQL高亮("report.txt", "WHERE UPPER(Name) ~ '^REPORT'");
        断言区间数(大写正则, 1, "SQL UPPER(Name) ~ 正则在原文小写处也高亮");
        断言区间(大写正则, 0, 0, 6, "SQL UPPER(Name) ~ 正则区间");
        auto 小写区间 = 提取SQL高亮("Report.TXT", "WHERE LOWER(Name) BETWEEN 'report' AND 'zzz'");
        断言区间数(小写区间, 1, "SQL LOWER(Name) BETWEEN 在原文大写处也高亮");
        断言区间(小写区间, 0, 0, 6, "SQL LOWER(Name) BETWEEN 区间");
        auto 大写区间 = 提取SQL高亮("report.txt", "WHERE UPPER(Name) BETWEEN 'REPORT' AND 'ZZZ'");
        断言区间数(大写区间, 1, "SQL UPPER(Name) BETWEEN 在原文小写处也高亮");
        断言区间(大写区间, 0, 0, 6, "SQL UPPER(Name) BETWEEN 区间");
        auto 小写区间后界 = 提取SQL高亮("Report.TXT", "WHERE LOWER(Name) BETWEEN 'aaa' AND 'report.txt'");
        断言区间数(小写区间后界, 1, "SQL LOWER(Name) BETWEEN 后界在原文大写处也高亮");
        断言区间(小写区间后界, 0, 0, 10, "SQL LOWER(Name) BETWEEN 后界区间");
        auto 对称区间 = 提取SQL高亮("Report.TXT", "WHERE LOWER(Name) BETWEEN SYMMETRIC 'report' AND 'zzz'");
        断言区间数(对称区间, 1, "SQL LOWER(Name) BETWEEN SYMMETRIC 在原文大写处也高亮");
    }
    {
        auto 默认转义 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a\\%b'");
        断言区间数(默认转义, 1, "SQL LIKE 默认反斜杠转义字面 % 命中");
        断言区间(默认转义, 0, 0, 3, "SQL LIKE 默认反斜杠转义字面 % 区间");

        auto 显式转义 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE '!'");
        断言区间数(显式转义, 1, "SQL LIKE 显式 ESCAPE 字面 % 命中");
        断言区间(显式转义, 0, 0, 3, "SQL LIKE 显式 ESCAPE 字面 % 区间");
        断言(提取SQL高亮("a!XXb", "WHERE Name LIKE 'a!%b' ESCAPE '!'").empty(),
             "SQL LIKE 显式 ESCAPE 转义后的 % 不再当通配符");
        断言(提取SQL高亮("hello!", "WHERE Name LIKE 'a!%b' ESCAPE '!'").empty(),
             "SQL LIKE ESCAPE 子句里的转义符字面量不参与普通高亮");
        断言(提取SQL高亮("hello!", "WHERE Name LIKE '' ESCAPE '!'").empty(),
             "SQL LIKE 空模式 ESCAPE 子句的转义符字面量不参与普通高亮");

        断言(提取SQL高亮("\\abc.txt", "WHERE Name LIKE '\\a%'").empty(),
             "SQL LIKE 默认转义不得回退命中反斜杠+a");
        断言(提取SQL高亮("\\%", "WHERE Name LIKE '\\%'").empty(),
             "SQL LIKE 默认转义百分号不命中反斜杠+百分号");
        断言(提取SQL高亮("\\anything.txt", "WHERE Name LIKE '!*%' ESCAPE '!'").empty(),
             "SQL LIKE 显式转义星号不得回退命中反斜杠开头文本");
        auto 显式星号 = 提取SQL高亮("a*b", "WHERE Name LIKE 'a!*b' ESCAPE '!'");
        断言区间数(显式星号, 1, "SQL LIKE 显式 ESCAPE 字面 * 命中");
        断言区间(显式星号, 0, 0, 3, "SQL LIKE 显式 ESCAPE 字面 * 区间");

        auto 显式反斜杠 = 提取SQL高亮("a\\b", "WHERE Name LIKE 'a\\b' ESCAPE '!'");
        断言区间数(显式反斜杠, 1, "SQL LIKE 显式 ESCAPE 下的字面反斜杠命中");
        断言区间(显式反斜杠, 0, 0, 3, "SQL LIKE 显式 ESCAPE 下字面反斜杠区间");

        auto 空转义 = 提取SQL高亮("a\\b", "WHERE Name LIKE 'a\\b' ESCAPE ''");
        断言区间数(空转义, 1, "SQL LIKE ESCAPE 空串关闭转义后字面反斜杠命中");
        断言区间(空转义, 0, 0, 3, "SQL LIKE ESCAPE 空串字面反斜杠区间");

        auto E显式转义 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE E'!'");
        断言区间数(E显式转义, 1, "SQL LIKE E 字符串 ESCAPE 字面 % 命中");
        断言区间(E显式转义, 0, 0, 3, "SQL LIKE E 字符串 ESCAPE 字面 % 区间");
        断言(提取SQL高亮("a!XXb", "WHERE Name LIKE 'a!%b' ESCAPE E'!'").empty(),
             "SQL LIKE E 字符串 ESCAPE 转义后的 % 不再当通配符");
        断言(提取SQL高亮("hello!", "WHERE Name LIKE 'a!%b' ESCAPE E'!'").empty(),
             "SQL LIKE E 字符串 ESCAPE 子句的转义符不参与普通高亮");

        auto E解码转义 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE E'\\x21'");
        断言区间数(E解码转义, 1, "SQL LIKE E 字符串解码后的 ESCAPE 生效");
        断言区间(E解码转义, 0, 0, 3, "SQL LIKE E 字符串解码 ESCAPE 区间");

        auto 美元显式转义 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE $$!$$");
        断言区间数(美元显式转义, 1, "SQL LIKE 美元引号 ESCAPE 字面 % 命中");
        断言区间(美元显式转义, 0, 0, 3, "SQL LIKE 美元引号 ESCAPE 字面 % 区间");
        auto 标签转义 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE $e$!$e$");
        断言区间数(标签转义, 1, "SQL LIKE 标签美元引号 ESCAPE 生效");
        断言区间(标签转义, 0, 0, 3, "SQL LIKE 标签美元引号 ESCAPE 区间");
        断言(提取SQL高亮("hello!", "WHERE Name LIKE 'a!%b' ESCAPE $$!$$").empty(),
             "SQL LIKE 美元引号 ESCAPE 子句的转义符不参与普通高亮");

        auto 多字节转义百分号 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a！%b' ESCAPE '！'");
        断言区间数(多字节转义百分号, 1, "SQL LIKE 多字节 ESCAPE 字面 % 命中");
        断言区间(多字节转义百分号, 0, 0, 3, "SQL LIKE 多字节 ESCAPE 字面 % 区间");
        断言(提取SQL高亮("aXXb", "WHERE Name LIKE 'a！%b' ESCAPE '！'").empty(),
             "SQL LIKE 多字节 ESCAPE 转义后的 % 不再当通配符");
        auto 多字节转义星号 = 提取SQL高亮("a*b", "WHERE Name LIKE 'a！*b' ESCAPE '！'");
        断言区间数(多字节转义星号, 1, "SQL LIKE 多字节 ESCAPE 字面 * 命中");
        断言区间(多字节转义星号, 0, 0, 3, "SQL LIKE 多字节 ESCAPE 字面 * 区间");
        auto 多字节转义下划线 = 提取SQL高亮("a_b", "WHERE Name LIKE 'a！_b' ESCAPE '！'");
        断言区间数(多字节转义下划线, 1, "SQL LIKE 多字节 ESCAPE 字面 _ 命中");
        断言区间(多字节转义下划线, 0, 0, 3, "SQL LIKE 多字节 ESCAPE 字面 _ 区间");
        auto 多字节转义自身 = 提取SQL高亮("a！b", "WHERE Name LIKE 'a！！b' ESCAPE '！'");
        断言区间数(多字节转义自身, 1, "SQL LIKE 多字节 ESCAPE 转义自身命中");
        断言区间(多字节转义自身, 0, 0, 5, "SQL LIKE 多字节 ESCAPE 转义自身区间");
    }
    {
        auto E模式 = 提取SQL高亮("report.txt", "WHERE Name LIKE E'rep\\x6frt%'");
        断言区间数(E模式, 1, "SQL E 字符串 LIKE 模式命中");
        断言区间(E模式, 0, 0, 6, "SQL E 字符串 LIKE 模式区间");
        auto E普通 = 提取SQL高亮("my report.txt", "WHERE Name = E'\\x6d\\x79 report'");
        断言区间数(E普通, 1, "SQL E 字符串普通字面量命中");
        断言区间(E普通, 0, 0, 9, "SQL E 字符串普通字面量区间");
        auto E代理对 = 提取SQL高亮("😀.txt", "WHERE Name = E'\\uD83D\\uDE00.txt'");
        断言区间数(E代理对, 1, "SQL E 字符串 \\u 代理对命中");
        断言区间(E代理对, 0, 0, 8, "SQL E 字符串 \\u 代理对区间");
        auto E代理对U = 提取SQL高亮("😀.txt", "WHERE Name = E'\\uD83D\\U0000DE00.txt'");
        断言区间数(E代理对U, 1, "SQL E 字符串 \\u+\\U 代理对命中");
        断言区间(E代理对U, 0, 0, 8, "SQL E 字符串 \\u+\\U 代理对区间");
        auto E双代理对 = 提取SQL高亮("😀😁", "WHERE Name = E'\\uD83D\\uDE00\\uD83D\\uDE01'");
        断言区间数(E双代理对, 1, "SQL E 字符串双代理对命中");
        断言区间(E双代理对, 0, 0, 8, "SQL E 字符串双代理对区间");
        auto E代理对LIKE = 提取SQL高亮("😀.txt", "WHERE Name LIKE E'%\\uD83D\\uDE00%'");
        断言区间数(E代理对LIKE, 1, "SQL E 字符串 LIKE 代理对命中");
        断言区间(E代理对LIKE, 0, 0, 4, "SQL E 字符串 LIKE 代理对区间");
        auto U六位代理对 = 提取SQL高亮("😀.txt", "WHERE Name = U&'\\+00D83D\\+00DE00.txt'");
        断言区间数(U六位代理对, 1, "SQL U& 六位转义双代理对命中");
        断言区间(U六位代理对, 0, 0, 8, "SQL U& 六位转义双代理对区间");
        auto U六加四代理对 = 提取SQL高亮("😀.txt", "WHERE Name = U&'\\+00D83D\\DE00.txt'");
        断言区间数(U六加四代理对, 1, "SQL U& 六位高代理+四位低代理命中");
        断言区间(U六加四代理对, 0, 0, 8, "SQL U& 六位高代理+四位低代理区间");
        auto U四加六代理对 = 提取SQL高亮("😀.txt", "WHERE Name = U&'\\D83D\\+00DE00.txt'");
        断言区间数(U四加六代理对, 1, "SQL U& 四位高代理+六位低代理命中");
        断言区间(U四加六代理对, 0, 0, 8, "SQL U& 四位高代理+六位低代理区间");
        auto U自定义转义代理对 = 提取SQL高亮("😀.txt", "WHERE Name = U&'!+00D83D!DE00.txt' UESCAPE '!'");
        断言区间数(U自定义转义代理对, 1, "SQL U& 自定义转义符六加四代理对命中");
        断言区间(U自定义转义代理对, 0, 0, 8, "SQL U& 自定义转义符六加四代理对区间");
        auto U自定义转义四加六 = 提取SQL高亮("😀.txt", "WHERE Name = U&'!D83D!+00DE00.txt' UESCAPE '!'");
        断言区间数(U自定义转义四加六, 1, "SQL U& 自定义转义符四加六代理对命中");
        断言区间(U自定义转义四加六, 0, 0, 8, "SQL U& 自定义转义符四加六代理对区间");
        auto U代理对LIKE = 提取SQL高亮("😀.txt", "WHERE Name LIKE U&'%\\+00D83D\\+00DE00%'");
        断言区间数(U代理对LIKE, 1, "SQL U& LIKE 六位代理对命中");
        断言区间(U代理对LIKE, 0, 0, 4, "SQL U& LIKE 六位代理对区间");
        auto U续接尾部UESCAPE = 提取SQL高亮("Wei.xin.exe", "WHERE Name = U&'Wei!002exin'\n'.exe' UESCAPE '!'");
        断言区间数(U续接尾部UESCAPE, 1, "SQL U& 续接后尾部 UESCAPE 命中");
        断言区间(U续接尾部UESCAPE, 0, 0, 11, "SQL U& 续接后尾部 UESCAPE 区间");
        auto U续接段内转义 = 提取SQL高亮("Wei.xin.exe", "WHERE Name = U&'Wei'\n'!002exin.exe' UESCAPE '!'");
        断言区间数(U续接段内转义, 1, "SQL U& 续接段内转义命中");
        断言区间(U续接段内转义, 0, 0, 11, "SQL U& 续接段内转义区间");
        auto U续接默认转义 = 提取SQL高亮("Wei.xin.exe", "WHERE Name = U&'Wei'\n'\\002exin.exe'");
        断言区间数(U续接默认转义, 1, "SQL U& 续接段默认转义命中");
        断言区间(U续接默认转义, 0, 0, 11, "SQL U& 续接段默认转义区间");
    }
    {
        auto 美元普通 = 提取SQL高亮("my report.txt", "WHERE Name = $$my report$$");
        断言区间数(美元普通, 1, "SQL 美元引号普通字面量命中");
        断言区间(美元普通, 0, 0, 9, "SQL 美元引号普通字面量区间");
        auto 美元LIKE = 提取SQL高亮("report.txt", "WHERE Name LIKE $tag$report%$tag$");
        断言区间数(美元LIKE, 1, "SQL 美元引号 LIKE 模式命中");
        断言区间(美元LIKE, 0, 0, 6, "SQL 美元引号 LIKE 模式区间");
        auto 美元原样 = 提取SQL高亮("a'b\\c", "WHERE Name = $$a'b\\c$$");
        断言区间数(美元原样, 1, "SQL 美元引号内引号与反斜杠原样命中");
        断言区间(美元原样, 0, 0, 5, "SQL 美元引号原样字面量区间");
    }
    {
        {
            断言(提取SQL高亮("!", "SELECT U&\"FName\" UESCAPE '!' FROM alltable WHERE FName = 'a.txt'").empty(),
                 "SQL U& 标识符后的 UESCAPE 子句不参与普通高亮");
            auto 括号LIKE = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE ('%.exe')");
            断言区间数(括号LIKE, 1, "SQL 括号包裹 LIKE 模式命中");
            断言区间(括号LIKE, 0, 6, 4, "SQL 括号包裹 LIKE 模式区间");
            auto 嵌套括号LIKE = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE (('%.exe'))");
            断言区间数(嵌套括号LIKE, 1, "SQL 嵌套括号包裹 LIKE 模式命中");
            断言区间(嵌套括号LIKE, 0, 6, 4, "SQL 嵌套括号包裹 LIKE 模式区间");
            auto 括号ILIKE = 提取SQL高亮("Report.TXT", "WHERE Name ILIKE ('%.txt')");
            断言区间数(括号ILIKE, 1, "SQL 括号包裹 ILIKE 模式命中");
            断言区间(括号ILIKE, 0, 6, 4, "SQL 括号包裹 ILIKE 模式区间");
            auto 括号正则 = 提取SQL高亮("my report", "WHERE Name ~ ('rep.*t')");
            断言区间数(括号正则, 1, "SQL 括号包裹正则命中");
            断言区间(括号正则, 0, 3, 6, "SQL 括号包裹正则区间");
            auto 括号ESCAPE = 提取SQL高亮("a%b", "WHERE Name LIKE ('a!%b') ESCAPE '!'");
            断言区间数(括号ESCAPE, 1, "SQL 括号包裹 LIKE 后 ESCAPE 生效");
            断言区间(括号ESCAPE, 0, 0, 3, "SQL 括号包裹 LIKE 后 ESCAPE 区间");
            断言(提取SQL高亮("hello!", "WHERE Name LIKE ('a!%b') ESCAPE '!'").empty(),
                 "SQL 括号包裹 LIKE 的 ESCAPE 字面量不参与普通高亮");
            auto 括号美元 = 提取SQL高亮("report.txt", "WHERE Name LIKE ($tag$report%$tag$)");
            断言区间数(括号美元, 1, "SQL 括号包裹美元引号 LIKE 模式命中");
            断言区间(括号美元, 0, 0, 6, "SQL 括号包裹美元引号 LIKE 模式区间");
            auto 括号ESCAPE字面量 = 提取SQL高亮("Weixin!.exe", "WHERE Name LIKE '%.exe' ESCAPE ('!')");
            断言区间数(括号ESCAPE字面量, 1, "SQL ESCAPE 括号字面量模式命中");
            断言区间(括号ESCAPE字面量, 0, 7, 4, "SQL ESCAPE 括号字面量不额外高亮转义符");
            auto 嵌套括号ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE (('!'))");
            断言区间数(嵌套括号ESCAPE字面量, 1, "SQL 嵌套括号 ESCAPE 字面量生效");
            断言区间(嵌套括号ESCAPE字面量, 0, 0, 3, "SQL 嵌套括号 ESCAPE 字面量区间");
            auto 注释括号ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE ( /*c*/ '!' )");
            断言区间(注释括号ESCAPE字面量, 0, 0, 3, "SQL 注释与括号 ESCAPE 字面量生效");
            auto E括号ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE (E'!')");
            断言区间(E括号ESCAPE字面量, 0, 0, 3, "SQL E 串括号 ESCAPE 字面量生效");
            auto 美元括号ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE ($$!$$)");
            断言区间(美元括号ESCAPE字面量, 0, 0, 3, "SQL 美元引号括号 ESCAPE 字面量生效");
            auto U转义ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE U&'!'");
            断言区间(U转义ESCAPE字面量, 0, 0, 3, "SQL U& ESCAPE 字面量生效");
            auto U码点ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE U&'\\0021'");
            断言区间(U码点ESCAPE字面量, 0, 0, 3, "SQL U& 十六进制 ESCAPE 字面量生效");
            auto 括号U码点ESCAPE字面量 = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE (U&'\\0021')");
            断言区间(括号U码点ESCAPE字面量, 0, 0, 3, "SQL 括号包裹 U& ESCAPE 字面量生效");
            auto UESCAPE子句 = 提取SQL高亮("hello!", "WHERE Name LIKE 'a!%b' ESCAPE U&'!0021' UESCAPE '!'");
            断言(UESCAPE子句.empty(), "SQL ESCAPE U& 后 UESCAPE 字面量不参与普通高亮");
            auto 括号ESCAPE不误亮 = 提取SQL高亮("hello!", "WHERE Name LIKE 'a!%b' ESCAPE ('!')");
            断言(括号ESCAPE不误亮.empty(), "SQL 括号 ESCAPE 的转义符不参与普通高亮");
            auto 嵌套注释LIKE = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE /* outer /* inner */ still */ '%.exe'");
            断言区间数(嵌套注释LIKE, 1, "SQL 嵌套块注释后的 LIKE 模式命中");
            断言区间(嵌套注释LIKE, 0, 6, 4, "SQL 嵌套块注释后的 LIKE 模式区间");
            auto 嵌套注释等值 = 提取SQL高亮("Weixin.exe", "WHERE Name = /* a /* b */ c */ 'Weixin.exe'");
            断言区间(嵌套注释等值, 0, 0, 10, "SQL 嵌套块注释后的普通字面量高亮");
            auto 嵌套注释ESCAPE = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' /* outer /* inner */ still */ ESCAPE ('!')");
            断言区间数(嵌套注释ESCAPE, 1, "SQL 嵌套块注释后的 ESCAPE 生效");
            断言区间(嵌套注释ESCAPE, 0, 0, 3, "SQL 嵌套块注释后的 ESCAPE 区间");
            auto 换页LIKE = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE \x0c'%.exe'");
            断言区间数(换页LIKE, 1, "SQL 换页空白后的 LIKE 模式命中");
            断言区间(换页LIKE, 0, 6, 4, "SQL 换页空白后的 LIKE 模式区间");
            auto 垂直制表LIKE = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE \x0b'%.exe'");
            断言区间数(垂直制表LIKE, 1, "SQL 垂直制表空白后的 LIKE 模式命中");
            断言区间(垂直制表LIKE, 0, 6, 4, "SQL 垂直制表空白后的 LIKE 模式区间");
            auto 换页ESCAPE = 提取SQL高亮("a%b", "WHERE Name LIKE 'a!%b' ESCAPE \x0c ('!')");
            断言区间数(换页ESCAPE, 1, "SQL 换页空白后的 ESCAPE 生效");
            断言区间(换页ESCAPE, 0, 0, 3, "SQL 换页空白后的 ESCAPE 区间");
            auto 换页续接LIKE = 提取SQL高亮("a.txt", "WHERE Name LIKE 'a.'\x0c\n'%'");
            断言区间数(换页续接LIKE, 1, "SQL 换页空白加换行续接字符串合并");
            断言区间(换页续接LIKE, 0, 0, 2, "SQL 换页空白加换行续接字符串区间");
            auto 续接等值 = 提取SQL高亮("Weixin.exe", "WHERE Name = 'Wei'\n'xin.exe'");
            断言区间数(续接等值, 1, "SQL 换行续接字符串合并为单个字面量");
            断言区间(续接等值, 0, 0, 10, "SQL 换行续接字符串完整区间");
            auto 续接LIKE = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE 'Wei'\n'%'");
            断言区间数(续接LIKE, 1, "SQL 换行续接 LIKE 模式命中");
            断言区间(续接LIKE, 0, 0, 3, "SQL 换行续接 LIKE 模式字面段区间");
            auto 续接CRLF = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE 'Wei'\r\n  '%'");
            断言区间数(续接CRLF, 1, "SQL CRLF 空白续接 LIKE 命中");
            断言区间(续接CRLF, 0, 0, 3, "SQL CRLF 空白续接 LIKE 模式字面段区间");
            auto U续接 = 提取SQL高亮("Weixin.exe", "WHERE Name LIKE U&'Wei'\n'%'");
            断言区间数(U续接, 1, "SQL U& 字符串后换行续接命中");
            断言区间(U续接, 0, 0, 3, "SQL U& 字符串后换行续接模式字面段区间");
            auto U普通 = 提取SQL高亮("Weixin.exe", "WHERE Name = U&'Weixin.exe'");
            断言区间数(U普通, 1, "SQL U& 普通字面量命中");
            断言区间(U普通, 0, 0, 10, "SQL U& 普通字面量区间");
            auto U解码 = 提取SQL高亮("Weixin.exe", "WHERE Name = U&'Weixin\\002eexe'");
            断言区间数(U解码, 1, "SQL U& Unicode 转义解码命中");
            断言区间(U解码, 0, 0, 10, "SQL U& Unicode 转义解码区间");
            auto ULIKE = 提取SQL高亮("report.txt", "WHERE Name LIKE U&'%.\\0074xt'");
            断言区间数(ULIKE, 1, "SQL U& LIKE 模式命中");
            断言区间(ULIKE, 0, 6, 4, "SQL U& LIKE 模式区间");
            auto U自定义 = 提取SQL高亮("report.txt", "WHERE Name LIKE U&'%.!0074xt' UESCAPE '!'");
            断言区间数(U自定义, 1, "SQL U& UESCAPE 自定义转义字符解码命中");
            断言区间(U自定义, 0, 6, 4, "SQL U& UESCAPE 区间");
            断言(提取SQL高亮("hello!", "WHERE Name LIKE U&'a!0025b' UESCAPE '!'").empty(),
                 "SQL U& UESCAPE 子句的字面量不参与普通高亮");
            auto U转义符字面 = 提取SQL高亮("a\\b", "WHERE Name = U&'a\\\\b'");
            断言区间数(U转义符字面, 1, "SQL U& 双转义符表示字面转义符");
            断言区间(U转义符字面, 0, 0, 3, "SQL U& 字面转义符区间");
            auto U代理对 = 提取SQL高亮("a\xF0\x9F\x98\x80" "b", "WHERE Name = U&'a\\D83D\\DE00b'");
            断言区间数(U代理对, 1, "SQL U& 代理对解码命中");
            断言区间(U代理对, 0, 0, 6, "SQL U& 代理对区间");
            auto U加长转义 = 提取SQL高亮("a\xF0\x9F\x98\x80" "b", "WHERE Name = U&'a\\+01F600b'");
            断言区间数(U加长转义, 1, "SQL U& 六位转义解码命中");
            断言区间(U加长转义, 0, 0, 6, "SQL U& 六位转义区间");
        }
        auto 区 = 提取SQL高亮("my report", "WHERE Name ~ 'rep.*t'");
        断言区间数(区, 1, "SQL ~ 正则命中");
        断言区间(区, 0, 3, 6, "SQL ~ 正则区间");
        断言(提取SQL高亮("my report", "WHERE Name ~ 'REPORT'").empty(),
             "SQL ~ 区分大小写不命中");
        auto 忽略 = 提取SQL高亮("my report", "WHERE Name ~* 'REPORT'");
        断言区间数(忽略, 1, "SQL ~* 忽略大小写命中");
        断言区间(忽略, 0, 3, 6, "SQL ~* 区间");
    }
    {
        auto 注释 = 提取SQL高亮("my report",
                              "SELECT * FROM T -- 'report'\n WHERE Name = 'my'");
        断言区间数(注释, 1, "SQL 行注释里的字面量不参与");
        断言区间(注释, 0, 0, 2, "SQL 行注释后普通字面量命中");
        auto 块注释 = 提取SQL高亮("my report",
                                "SELECT /* 'report' */ Name FROM T WHERE Name = 'my'");
        断言区间数(块注释, 1, "SQL 块注释里的字面量不参与");
        断言区间(块注释, 0, 0, 2, "SQL 块注释后普通字面量命中");
        断言(提取SQL高亮("my report", "SELECT \"Name = 'report'\" FROM T").empty(),
             "SQL 双引号标识符内部不参与高亮");
    }
    {
        auto 转义 = 提取SQL高亮("it's ok", "WHERE Name = 'it''s'");
        断言区间数(转义, 1, "SQL '' 转义命中");
        断言区间(转义, 0, 0, 4, "SQL '' 转义区间");
    }
    {
        auto 列表 = 提取SQL高亮("my report", "WHERE Name IN ('report', 'foo')");
        断言区间数(列表, 1, "SQL IN 列表只命中出现的字面量");
        断言区间(列表, 0, 3, 6, "SQL IN 列表区间");
    }
    {
        auto 多字面量 = 提取SQL高亮("my report", "WHERE Name = 'my' OR Name = 'report'");
        断言区间数(多字面量, 2, "SQL 多字面量累计 2 段");
        断言区间(多字面量, 0, 0, 2, "SQL 多字面量第 1 段");
        断言区间(多字面量, 1, 3, 6, "SQL 多字面量第 2 段");
    }
}

void 测通配高亮() {
    using namespace 迅捷搜::查询;
    using namespace 迅捷搜::匹配;
    constexpr std::uint32_t 掩码 = 掩码_问号 | 掩码_星号;

    {
        auto 片段 = 通配高亮片段("my report.txt", "report", '|', ' ', true, 掩码);
        断言区间数(片段, 1, "通配 裸词命中");
        断言区间(片段, 0, 3, 6, "通配 裸词区间");
        auto 大写 = 通配高亮片段("my report.txt", "REPORT", '|', ' ', true, 掩码);
        断言区间数(大写, 1, "通配 默认忽略大小写");
        断言区间(大写, 0, 3, 6, "通配 默认忽略大小写区间");
        auto 通配符 = 通配高亮片段("my report.txt", "re*ort", '|', ' ', true, 掩码);
        断言区间数(通配符, 2, "通配 词内星号按字面段拆两段");
        断言区间(通配符, 0, 3, 2, "通配 词内星号第 1 字面段 re");
        断言区间(通配符, 1, 6, 3, "通配 词内星号第 2 字面段 ort");
        auto 问号 = 通配高亮片段("my report.txt", "rep?rt", '|', ' ', true, 掩码);
        断言区间数(问号, 1, "通配 词内问号命中");
        断言区间(问号, 0, 3, 6, "通配 词内问号区间");
    }
    {
        auto 或组 = 通配高亮片段("my report.txt", "foo|report", '|', ' ', true, 掩码);
        断言区间数(或组, 1, "通配 或组第二组命中");
        断言区间(或组, 0, 3, 6, "通配 或组区间");
        auto 首组 = 通配高亮片段("my report.txt", "zzz|report|abc", '|', ' ', true, 掩码);
        断言区间数(首组, 1, "通配 只取首个命中或组");
        断言区间(首组, 0, 3, 6, "通配 首组区间");
        断言(通配高亮片段("my report.txt", "zzz|abc", '|', ' ', true, 掩码).empty(),
             "通配 或组全不命中返回空");
    }
    {
        auto 且组 = 通配高亮片段("my report.txt", "my report", '|', ' ', true, 掩码);
        断言区间数(且组, 2, "通配 且组两词都命中");
        断言区间(且组, 0, 0, 2, "通配 且组第 1 段");
        断言区间(且组, 1, 3, 6, "通配 且组第 2 段");
        断言(通配高亮片段("my report.txt", "report zzz", '|', ' ', true, 掩码).empty(),
             "通配 且组任一词不命中则整组丢弃");
        auto 引号 = 通配高亮片段("my report.txt", "\"my report\"", '|', ' ', true, 掩码);
        断言区间数(引号, 1, "通配 引号内空格不拆且");
        断言区间(引号, 0, 0, 9, "通配 引号整段区间");
        auto 嵌入引号 = 通配高亮片段("abcdef", "ab\"cd\"ef", '|', ' ', true, 掩码);
        断言区间数(嵌入引号, 1, "通配 嵌入引号与搜索同口径去引号");
        断言区间(嵌入引号, 0, 0, 6, "通配 嵌入引号整段区间");
        auto 引号夹空格 = 通配高亮片段("a bcd", "\"a b\"cd", '|', ' ', true, 掩码);
        断言区间数(引号夹空格, 1, "通配 引号内空格 + 引号后后缀");
        断言区间(引号夹空格, 0, 0, 5, "通配 引号夹空格区间");
    }
    {
        const char 分隔 = 迅捷搜::平台::路径分隔符();
        const std::string 引号路径 = std::string("xx docs") + 分隔 + "report yy";
        const std::string 引号表达式 =
            std::string("\"docs") + 分隔 + "report\"";
        auto 引号段 = 通配高亮片段(引号路径, 引号表达式, '|', ' ', true, 掩码);
        断言区间数(引号段, 1, "通配 引号内路径分隔符不拆段");
        断言区间(引号段, 0, 3, 11, "通配 引号内路径整段区间");

        const std::string 未引号路径 =
            std::string("C:") + 分隔 + "docs" + 分隔 + "my report.txt";
        const std::string 未引号表达式 = std::string("docs") + 分隔 + "report";
        auto 拆段 = 通配高亮片段(未引号路径, 未引号表达式, '|', ' ', true, 掩码);
        断言区间数(拆段, 2, "通配 未引号路径拆目录/文件名两段");
        断言区间(拆段, 0, 3, 4, "通配 目录段区间");
        断言区间(拆段, 1, 11, 6, "通配 文件名段区间");
    }
    {
        auto 主名 = 通配高亮片段("my report.txt", "report", '|', ' ', true, 掩码,
                              匹配目标类型::主文件名);
        断言区间数(主名, 1, "通配 主文件名目标命中");
        断言区间(主名, 0, 3, 6, "通配 主文件名区间");
        断言(通配高亮片段("my report.txt", "txt", '|', ' ', true, 掩码,
                        匹配目标类型::主文件名).empty(),
             "通配 主文件名目标不含扩展名");
        auto 扩展 = 通配高亮片段("my report.txt", "txt", '|', ' ', true, 掩码,
                             匹配目标类型::扩展名);
        断言区间数(扩展, 1, "通配 扩展名目标命中");
        断言区间(扩展, 0, 10, 3, "通配 扩展名区间回填切片起点");
    }
    {
        auto 裁剪 = 通配高亮片段("my report.txt", "  report  ", '|', ' ', true, 掩码);
        断言区间数(裁剪, 1, "通配 删首尾空后命中");
        断言区间(裁剪, 0, 3, 6, "通配 删首尾空区间");
        断言(通配高亮片段("资料-报告.txt", "\xE3\x80\x80报告\xE3\x80\x80", '|', ' ', false,
                         掩码).empty(),
             "通配 关删首尾空时全角空格参与模式匹配不命中");
        断言(通配高亮片段("", "report", '|', ' ', true, 掩码).empty(), "通配 空文本空");
        断言(通配高亮片段("my report.txt", "", '|', ' ', true, 掩码).empty(), "通配 空表达式空");
        断言(通配高亮片段("my report.txt", "zzz", '|', ' ', true, 掩码).empty(),
             "通配 不命中返回空");
    }
    {
        // UTF-8 多字节：区间仍按字节计，切片应能原样切出命中的中文
        const std::string 中文文本 = "资料-报告.txt";
        auto 中文 = 通配高亮片段(中文文本, "报告", '|', ' ', true, 掩码);
        断言区间数(中文, 1, "通配 中文裸词命中 1 段");
        断言区间(中文, 0, 7, 6, "通配 中文区间按 UTF-8 字节偏移");
        断言(中文.size() == 1 && 中文文本.substr(中文[0].起点, 中文[0].长度) == "报告",
             "通配 中文区间切片还原原文");
        auto 中文通配 = 通配高亮片段(中文文本, "报*告", '|', ' ', true, 掩码);
        断言区间数(中文通配, 2, "通配 中文词内星号拆两段");
        断言区间(中文通配, 0, 7, 3, "通配 中文星号第 1 字面段");
        断言区间(中文通配, 1, 10, 3, "通配 中文星号第 2 字面段");
        auto 全角空 = 通配高亮片段(中文文本, "\xE3\x80\x80报告\xE3\x80\x80", '|', ' ', true, 掩码);
        断言区间数(全角空, 1, "通配 全角空格首尾被裁掉后命中");
        断言区间(全角空, 0, 7, 6, "通配 全角空格裁剪后区间");
    }
    {
        // 英文缩写命中必须产出高亮区间（此前缩写命中但片段为空）
        constexpr std::uint32_t 缩写掩码 = 掩码_问号 | 掩码_星号 | 掩码_英文缩写;
        const std::string 文本 = "DeepSeek Harness.exe";
        auto 缩写 = 通配高亮片段(文本, "dsh", '|', ' ', true, 缩写掩码);
        断言区间数(缩写, 3, "通配 英文缩写 dsh 命中 3 段");
        断言区间(缩写, 0, 0, 1, "通配 英文缩写第 1 段 D");
        断言区间(缩写, 1, 4, 1, "通配 英文缩写第 2 段 S");
        断言区间(缩写, 2, 9, 1, "通配 英文缩写第 3 段 H");
        auto 连吃 = 通配高亮片段(文本, "desh", '|', ' ', true, 缩写掩码);
        断言区间数(连吃, 3, "通配 英文缩写 desh 连吃命中 3 段");
        断言区间(连吃, 0, 0, 2, "通配 英文缩写连吃首段 De");
        auto 尾段 = 通配高亮片段(文本, "dsh*.exe", '|', ' ', true, 缩写掩码);
        断言区间数(尾段, 4, "通配 英文缩写加尾段 .exe 命中 4 段");
        断言区间(尾段, 3, 16, 4, "通配 英文缩写尾段 .exe 区间");
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    测正则高亮();
    测SQL高亮();
    测通配高亮();
    std::printf("=== 文本高亮测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}