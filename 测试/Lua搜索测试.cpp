// 阶段 7-2/7-3 自检：f/db/res 五表口径 + -3 过滤 / -4 执行两种模式
// 数据夹具：内存库 4 行（0=C: 根目录，1=Users 目录，2=a.txt，3=b.MP4）
#include "../Lua/Lua宿主.h"
#include "../存储/文件属性压缩.h"
#include "../Lua/Lua搜索.h"
#include "../Lua/Lua虚拟机.h"
#include "../结果/搜索结果集.h"
#include "../SQL/SQL输出.h"
#include "../索引/父目录子链.h"
#include "../索引/根ID表.h"
#include "../平台/线程池.h"
#include "../平台/平台.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

static int g_断言 = 0;
static int g_失败 = 0;

static void 断言(bool 条件, const char *说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

static 迅捷搜::存储::字段表 建字段表() {
    using namespace 迅捷搜::存储;
    字段表 表;
    表.添加("文件名索引", 字段数据类型::整数, 4);
    表.添加("文件类型", 字段数据类型::字节, 1);
    表.添加("父索引", 字段数据类型::整数, 4);
    表.添加("文件编号", 字段数据类型::长整数, 8);
    表.添加("文件大小", 字段数据类型::整数, 6);
    表.添加("文件评分", 字段数据类型::短整数, 2);
    表.添加("文件属性", 字段数据类型::短整数, 2);
    表.添加("创建时间", 字段数据类型::时间, 5);
    表.添加("修改时间", 字段数据类型::时间, 5);
    表.添加("访问时间", 字段数据类型::时间, 5);
    return 表;
}

struct 测试库 {
    迅捷搜::存储::数据库内存 内存;
    迅捷搜::存储::名字池 名字;
    迅捷搜::索引::父目录子链索引 子链;
    迅捷搜::索引::根ID表 根表;
    std::int32_t 根 = -1;
    std::int32_t 用户目录 = -1;
    std::int32_t 文本文件 = -1;
    std::int32_t 视频文件 = -1;

    测试库() : 内存(建字段表()) {}

    std::int32_t 加行(std::string_view 名, std::int32_t 父, bool 目录, std::int64_t 大小,
                     std::int64_t 修改时间秒) {
        const std::int32_t ID = 内存.分配ID();
        if (ID < 0) {
            return -1;
        }
        内存.置文件名索引(ID, 名字.新建(名));
        内存.写字段(ID, "文件类型", 目录 ? 255 : 1);
        内存.写字段(ID, "父索引", 父);
        内存.写字段(ID, "文件编号", static_cast<std::int64_t>(ID) + 1000);
        内存.写字段(ID, "文件大小", 大小);
        内存.写字段(ID, "文件评分", 32767);
        内存.写字段(ID, "文件属性", 迅捷搜::存储::压缩文件属性(0x20));
        内存.写字段(ID, "修改时间", 修改时间秒);
        内存.写字段(ID, "创建时间", 修改时间秒);
        内存.写字段(ID, "访问时间", 修改时间秒);
        return ID;
    }

    void 建立() {
        根 = 加行("C:", -1, true, 0, 0);
        用户目录 = 加行("Users", 根, true, 0, 0);
        文本文件 = 加行("a.txt", 用户目录, false, 10, 100);
        视频文件 = 加行("b.MP4", 用户目录, false, 100, 200);
        子链.确保_容量(static_cast<std::int32_t>(内存.槽数()) + 1);
        子链.置位目录(根);
        子链.置位目录(用户目录);
        子链.添加子ID(根, 用户目录);
        子链.添加子ID(用户目录, 文本文件);
        子链.添加子ID(用户目录, 视频文件);
        根表.加入(根);
    }
};

int main() {
    using namespace 迅捷搜;

    测试库 库;
    库.建立();
    断言(库.内存.槽数() >= 4, "夹具行数");

    Lua脚本::宿主环境 宿主;
    宿主.库 = &库.内存;
    宿主.名字池 = &库.名字;
    宿主.子链 = &库.子链;
    宿主.根表 = &库.根表;
    宿主.文件评分字段开启 = true;

    // ---- f 表 / db 表：-3 过滤模式的直接驱动（当前绑定 a.txt） ----
    {
        Lua脚本::Lua上下文 上下文;
        上下文.环境 = &宿主;
        上下文.执行模式 = false;
        上下文.当前ID = 库.文本文件;
        上下文.当前索引 = 1;
        上下文.当前总数 = 4;

        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "VM 就绪");
        断言(Lua脚本::注册宿主表(虚拟机.状态(), &上下文), "注册 f/db/res 表");
        Lua脚本::执行结果 结果;

        // 夹具根名固定 "C:"（与 Windows 库同构），POSIX 只换查表用的分隔符。脚本里的路径
        // 还要再套一层 Lua 字符串转义：反斜杠在 Lua 源里写成 \\（运行期还原成一个）。
        // 两处口径分开：
        //   · f.fpath() 对「盘符根 C:」固定回写反斜杠（路径拼接.cpp 选择分隔符），两平台一致；
        //   · f.pathid()/db.idbypath() 按 平台::路径分隔符() 拆段，故用平台分隔符。
        const char 分隔符 = 迅捷搜::平台::路径分隔符();
        const std::string 分隔源 = (分隔符 == '\\') ? std::string("\\\\") : std::string("/");
        const std::string 用户目录源 = std::string("C:") + 分隔源 + "Users";
        const std::string 文本显示路径源 = std::string("C:") + "\\\\Users\\\\a.txt";
        const std::string 视频路径源 = 用户目录源 + 分隔源 + "b.MP4";
        const std::string 脚本 =
            "assert(f.fname() == 'a.txt', 'fname')\n"
            "assert(f.ext() == 'txt', 'ext')\n"
            "assert(f.ext(1) == 'txt', 'ext(1)')\n"
            "assert(f.ext(2) == 'TXT', 'ext(2)')\n"
            "assert(f.fname(2) == 'A.TXT', 'fname(2)')\n"
            "assert(f.fpath() == '" + 文本显示路径源 + "', 'fpath')\n"
            "assert(f.parentname() == 'Users', 'parentname')\n"
            "assert(f.rootname() == 'C:', 'rootname')\n"
            "assert(f.isdir() == false, 'isdir')\n"
            "assert(f.size() == 10, 'size')\n"
            "assert(f.attr() == 0x20, 'attr')\n"
            "assert(f.ishidden() == false, 'ishidden')\n"
            "assert(f.isreadonly() == false, 'isreadonly')\n"
            "assert(f.issystem() == false, 'issystem')\n"
            "assert(f.rating() == 32767, 'rating')\n"
            "assert(f.frn() == 1002, 'frn')\n"
            "assert(f.id() == 2, 'id')\n"
            "assert(f.parentid() == 1, 'parentid')\n"
            "assert(f.depth() == 2, 'depth')\n"
            "assert(f.childcount() == 0, 'childcount')\n"
            "assert(f.index() == 1 and f.total() == 4, 'index/total')\n"
            "assert(#f.children() == 0, 'children(file)')\n"
            "assert(f.fmttime(f.time('2026-01-01 00:00:00')) == '2026-01-01 00:00:00', 'time/fmttime')\n"
            "assert(f.now() > f.time('2020-01-01'), 'now')\n"
            "assert(f.icontains('AbC', 'bc') == true and f.icontains('abc', '') == true, 'icontains')\n"
            "assert(f.fmtsize(1073741824) == '1 GB', 'fmtsize')\n"
            "assert(f.fmtsize(123) == '123 B', 'fmtsize-b')\n"
            "assert(f.wildcard('*.TXT') == true, 'wildcard')\n"
            "assert(f.driveid() == 0, 'driveid')\n"
            "assert(f.driveletter() == 'C', 'driveletter')\n"
            "assert(f.under(f.pathid('" + 用户目录源 + "')) == true, 'under/pathid')\n"
            "assert(f.md5() == nil, 'md5(file)')\n"
            "assert(db.name(3) == 'b.MP4', 'db.name')\n"
            "assert(db.ext(3) == 'MP4', 'db.ext')\n"
            "assert(db.isdir(1) == true and db.isdir(3) == false, 'db.isdir')\n"
            "assert(db.size(3) == 100, 'db.size')\n"
            "assert(db.parentid(3) == 1, 'db.parentid')\n"
            "assert(db.depth(3) == 2, 'db.depth')\n"
            "assert(db.childcount(1) == 2, 'db.childcount')\n"
            "assert(#db.children(1) == 2, 'db.children')\n"
            "assert(db.match(3, 'MP4$', 'ext') == true, 'db.match ext')\n"
            "assert(db.match(3, '^a', 'name') == false, 'db.match name')\n"
            "assert(db.match(3, 'Users', 'path') == true, 'db.match path')\n"
            "assert(db.match(999, 'x') == false, 'db.match 无效ID')\n"
            "assert(db.driveid(3) == 0, 'db.driveid')\n"
            "assert(db.driveletter(3) == 'C', 'db.driveletter')\n"
            "assert(db.pathids(3)[1] == 0 and db.pathids(3)[3] == 3, 'db.pathids')\n"
            "assert(db.idbypath('" + 视频路径源 + "') == 3, 'db.idbypath')\n"
            "assert(db.isbroken(3) == false, 'db.isbroken')\n"
            "assert(db.pathdepth(1, 3) == 0 and db.pathdepth(0, 3) == 1, 'db.pathdepth ' .. db.pathdepth(1, 3) .. '/' .. db.pathdepth(0, 3))\n"
            "assert(db.under(3, 1) == true and db.under(1, 1) == false, 'db.under ' .. tostring(db.under(3, 1)) .. '/' .. tostring(db.under(1, 1)))\n"
            "assert(#db.roots() == 1 and db.roots()[1] == 0, 'db.roots')\n"
            "assert(#db.drives() == 1, 'db.drives')\n"
            "assert(db.count == nil and res == nil and sql == nil, '-3 不装配遍历/res/sql')\n";
        断言(虚拟机.执行(脚本, "=f表", 结果), "f/db 表全部口径");
        if (!结果.成功) {
            std::printf("    错误: %s\n", 结果.错误.c_str());
        }

        // db.match 非法模式必须抛错（旧源：宁可报错也不给假条件）
        断言(!虚拟机.执行("db.match(3, '')", "=空模式", 结果), "db.match 空模式抛错");
        断言(!虚拟机.执行("db.match(3, '[', 'ext')", "=坏正则", 结果), "db.match 语法错误抛错");
        断言(!虚拟机.执行("db.match(3, 'x', 'bogus')", "=坏目标", 结果), "db.match 未知目标抛错");
    }

    // ---- -3 过滤模式：表达式 / 高级 / 失败 / 空源 ----
    {
        Lua脚本::Lua搜索环境 环境;
        环境.宿主 = 宿主;
        环境.线程数 = 2;
        std::vector<std::int32_t> 输出;
        Lua脚本::Lua搜索结果 结果;

        断言(Lua脚本::Lua过滤搜索(环境, "f.ext() == 'txt'", {库.文本文件, 库.视频文件}, 输出, 结果) &&
                输出.size() == 1 && 输出[0] == 库.文本文件, "-3 表达式模式命中");
        断言(输出.size() == 1, "-3 输出保持扫描源顺序");

        输出.clear();
        const char *高级 = "local allowed = 'MP4'\nreturn function(f)\n  return f.ext() == allowed\nend";
        断言(Lua脚本::Lua过滤搜索(环境, 高级, {库.文本文件, 库.视频文件}, 输出, 结果) &&
                输出.size() == 1 && 输出[0] == 库.视频文件, "-3 高级模式命中");
        if (输出.size() != 1) {
            std::printf("    -3 高级模式 错误: %s\n", 结果.错误信息.c_str());
        }

        输出.clear();
        断言(Lua脚本::Lua过滤搜索(环境, "f.size() > 50", {库.文本文件, 库.视频文件}, 输出, 结果) &&
                输出.size() == 1 && 输出[0] == 库.视频文件, "-3 按大小过滤");

        // 中文标识符（LUA_UCID，D-098）：与手册示例 local k数量 同款
        输出.clear();
        const char *中文标识 = "local 允许 = 'txt'\nreturn function(f)\n  return f.ext() == 允许\nend";
        断言(Lua脚本::Lua过滤搜索(环境, 中文标识, {库.文本文件, 库.视频文件}, 输出, 结果) &&
                输出.size() == 1 && 输出[0] == 库.文本文件, "-3 中文标识符脚本");

        输出.clear();
        断言(!Lua脚本::Lua过滤搜索(环境, "f.ext() == ", {库.文本文件}, 输出, 结果) &&
                结果.错误信息.find("编译失败") != std::string::npos, "-3 编译失败报固定错误串");

        输出.clear();
        断言(!Lua脚本::Lua过滤搜索(环境, "return 1", {库.文本文件}, 输出, 结果) &&
                结果.错误信息.find("必须返回 function") != std::string::npos,
             "-3 顶层非函数报错");

        // 运行期单文件错误：逐条计数，并让整趟失败（不能吞成“少几条结果”）
        输出.clear();
        断言(!Lua脚本::Lua过滤搜索(环境, "error('boom')", {库.文本文件, 库.视频文件}, 输出, 结果),
             "-3 运行期错误返回失败");
        断言(结果.错误次数 == 2 && 结果.错误信息.find("boom") != std::string::npos,
             "-3 运行期错误计数+首条");

        // 64KB 上限
        std::string 长脚本(迅捷搜::Lua脚本::脚本长度上限 + 1, 'x');
        断言(!Lua脚本::Lua过滤搜索(环境, 长脚本, {库.文本文件}, 输出, 结果) &&
                结果.错误信息 == "Lua脚本过长(上限 64KB)", "-3 脚本长度上限");

        输出.clear();
        断言(Lua脚本::Lua过滤搜索(环境, "f.id() == 2", {}, 输出, 结果) && 输出.empty(),
             "-3 空扫描源直接成功");
    }

    // ---- 7-6 单文件增量求值：每事件独立装配/编译，只对当前 ID 求值 ----
    {
        Lua脚本::Lua搜索环境 环境;
        环境.宿主 = 宿主;
        环境.线程数 = 1;  // 单文件路径不按竞技场槽数放大
        Lua脚本::Lua搜索结果 结果;
        bool 匹配 = false;

        断言(Lua脚本::Lua单文件过滤(环境, "f.ext() == 'txt'", 库.文本文件, 匹配, &结果) && 匹配,
             "7-6 单文件表达式命中");
        断言(Lua脚本::Lua单文件过滤(环境, "f.ext() == 'txt'", 库.视频文件, 匹配, &结果) && !匹配,
             "7-6 单文件谓词不命中");

        const char *高级 = "local allowed = 'MP4'\nreturn function(f)\n  return f.ext() == allowed\nend";
        断言(Lua脚本::Lua单文件过滤(环境, 高级, 库.视频文件, 匹配, &结果) && 匹配,
             "7-6 单文件高级模式命中");

        断言(Lua脚本::Lua单文件过滤(环境, "f.index() == 0 and f.total() == 0", 库.文本文件, 匹配, &结果) &&
                匹配,
             "7-6 单文件 index=0/total=0");

        // 无效 ID / 编译失败 / 运行期错误都收敛为假（旧源 Lua单文件评估 返回假）
        断言(!Lua脚本::Lua单文件过滤(环境, "return true", 99, 匹配, &结果),
             "7-6 无效 ID 返回假");
        断言(!Lua脚本::Lua单文件过滤(环境, "f.ext() == ", 库.文本文件, 匹配, &结果) &&
                结果.错误信息.find("编译失败") != std::string::npos,
             "7-6 编译失败返回假");
        断言(!Lua脚本::Lua单文件过滤(环境, "error('boom')", 库.文本文件, 匹配, &结果) &&
                结果.错误信息.find("boom") != std::string::npos,
             "7-6 运行期错误返回假并带首条错误");

        // 每次调用独立编译：同一脚本对象反复调用不共享 VM 状态
        const char *有状态 = "local n = 0\nreturn function(f)\n  n = n + 1\n  return n == 1\nend";
        bool 第一次 = false;
        bool 第二次 = false;
        断言(Lua脚本::Lua单文件过滤(环境, 有状态, 库.文本文件, 第一次, &结果) && 第一次,
             "7-6 首次求值命中");
        断言(Lua脚本::Lua单文件过滤(环境, 有状态, 库.文本文件, 第二次, &结果) && 第二次,
             "7-6 逐事件独立编译（不跨事件共享闭包状态）");
    }

    // ---- -4 执行模式：返回数组校验/去重/非表/遍历 ----
    {
        Lua脚本::Lua搜索环境 环境;
        环境.宿主 = 宿主;
        环境.线程数 = 1;
        std::vector<std::int32_t> 输出;
        Lua脚本::Lua搜索结果 结果;

        断言(Lua脚本::Lua执行搜索(环境, "return {2, 1, 2, 99, 3}", 输出, 结果) &&
                输出.size() == 3 && 输出[0] == 2 && 输出[1] == 1 && 输出[2] == 3,
             "-4 ID 校验+去重+脚本序");

        输出.clear();
        断言(Lua脚本::Lua执行搜索(环境, "return 'x'", 输出, 结果) && 输出.empty(),
             "-4 非表返回=空结果");

        输出.clear();
        断言(Lua脚本::Lua执行搜索(环境,
                                    "local n = 0 for f in db.files() do n = n + 1 end\n"
                                    "assert(n == 4, 'files 条数=' .. n)\n"
                                    "return {2}",
                                    输出, 结果) &&
                输出.size() == 1 && 输出[0] == 2, "-4 db.files 遍历全库");

        输出.clear();
        断言(Lua脚本::Lua执行搜索(环境,
                                    "assert(db.get(3):size() == 100, 'get size')\n"
                                    "assert(db.get(3):fname() == 'b.MP4', 'get fname')\n"
                                    "return {3}",
                                    输出, 结果) &&
                输出.size() == 1 && 输出[0] == 3, "-4 db.get/f 重绑");

        输出.clear();
        断言(Lua脚本::Lua执行搜索(环境,
                                    "assert(db.count() == 4, 'count ' .. db.count())\n"
                                    "local it = db.find('*.txt')\n"
                                    "local hit = it()\n"
                                    "assert(hit ~= nil, 'find 无命中')\n"
                                    "assert(hit:id() == 2, 'find ' .. tostring(hit:id()))\n"
                                    "local sub = db.subtree(1)\n"
                                    "local n = 0\n"
                                    "local seen = {}\n"
                                    "for obj in sub do\n"
                                    "  n = n + 1\n"
                                    "  assert(obj.total() == 2, 'subtree total=' .. obj.total())\n"
                                    "  seen[obj:id()] = true\n"
                                    "end\n"
                                    "assert(n == 2 and seen[2] and seen[3], 'subtree n=' .. n)\n"
                                    "return {2}",
                                    输出, 结果) &&
                输出.size() == 1 && 输出[0] == 2, "-4 count/find/subtree 迭代器");
        输出.clear();
        断言(Lua脚本::Lua执行搜索(环境,
                                    "local 数量 = 0\n"
                                    "for 文件 in db.files() do 数量 = 数量 + 1 end\n"
                                    "assert(数量 == 4, '中文标识符计数=' .. 数量)\n"
                                    "return {2}",
                                    输出, 结果) &&
                输出.size() == 1 && 输出[0] == 2, "-4 中文标识符(LUA_UCID)");
        if (输出.size() != 1) {
            std::printf("    -4 迭代器 输出数=%zu 错误=%s\n", 输出.size(), 结果.错误信息.c_str());
        }

        // 取消/失败路径：语法错误
        断言(!Lua脚本::Lua执行搜索(环境, "x = ", 输出, 结果), "-4 编译失败");
        std::printf("    -4 编译错误文本: %s\n", 结果.错误信息.c_str());
    }

    // ---- sql 表：上一次 SQL 搜索输出只读回读（手册 §7） ----
    {
        using SQL::SQL输出列表;
        using SQL::SQL聚合分组项;
        结果::搜索结果集 结果对象;

        SQL输出列表 输出表;
        输出表.添加字段("path");
        输出表.添加字段("size");
        输出表.字段值数组[0].emplace_back(std::string("C:\\a.txt"));
        输出表.字段值数组[0].emplace_back(std::string("C:\\b.MP4"));
        输出表.字段值数组[1].emplace_back(std::int64_t{10});
        输出表.字段值数组[1].emplace_back(std::int64_t{100});

        SQL聚合分组项 组1;
        组1.分组键整数 = -1;
        组1.分组键文本 = "txt";
        组1.计数 = 2;
        组1.求和值 = 110;
        组1.最小值 = 10;
        组1.最大值 = 100;
        组1.聚合值数组.push_back(5);
        组1.成员ID数组 = {2, 3};
        组1.去重文本集合 = {"txt", "pdf"};
        组1.去重整数集合 = {7, 8};
        组1.组统计.assign(22, 0);
        组1.组统计[0] = 2;    // itemCount
        组1.组统计[1] = 2;    // fileCount
        组1.组统计[3] = 110;  // totalSize
        组1.组统计[4] = 100;  // maxSize
        组1.组统计[5] = 10;   // minSize
        组1.组统计[7] = 3;    // maxSizeFileId
        SQL聚合分组项 组2;
        组2.分组键整数 = 1;
        组2.计数 = 1;
        组2.组统计.assign(22, 0);
        组2.组统计[0] = 1;
        组2.组统计[2] = 1;  // dirCount
        输出表.分组数组.push_back(组1);
        输出表.分组数组.push_back(组2);

        std::vector<std::int32_t> 空ID;
        结果对象.事件_搜索完成(空ID, 0, 输出表);
        结果对象.SQL_设置是否聚合查询(true);
        结果对象.SQL排序_设置排序信息({"size"}, {true});

        Lua脚本::宿主环境 SQL宿主 = 宿主;
        SQL宿主.结果 = &结果对象;
        SQL宿主.文件评分字段开启 = false;  // 验证 groupstatenabled 对评分项的口径

        Lua脚本::Lua上下文 上下文;
        上下文.环境 = &SQL宿主;
        上下文.执行模式 = true;

        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "sql VM 就绪");
        断言(Lua脚本::注册宿主表(虚拟机.状态(), &上下文), "注册 sql/res 表");
        Lua脚本::执行结果 结果;

        const char *脚本 =
            "assert(#sql.fields() == 2 and sql.fields()[1] == 'path' and sql.fields()[2] == 'size', 'fields')\n"
            "assert(sql.count() == 2, 'count')\n"
            "assert(sql.type('PATH') == 'text' and sql.type(2) == 'int64', 'type')\n"
            "assert(sql.type(3) == nil, 'type 越界')\n"
            "assert(sql.get(1, 'path') == [=[C:\\a.txt]=], 'get path')\n"
            "assert(sql.get(1, 2) == 10 and sql.get(2, 'size') == 100, 'get size')\n"
            "assert(sql.get(3, 1) == nil, 'get 越界')\n"
            "local r = sql.row(2)\n"
            "assert(r ~= nil and r.path == [=[C:\\b.MP4]=] and r.size == 100, 'row')\n"
            "assert(sql.row(3) == nil, 'row 越界')\n"
            "local s = sql.sort()\n"
            "assert(#s == 1 and s[1].name == 'size' and s[1].desc == true, 'sort')\n"
            "assert(sql.error() == nil, 'error nil')\n"
            "assert(sql.groupcount() == 2, 'groupcount')\n"
            "local g = sql.group(1)\n"
            "assert(g.keytext == 'txt' and g.count == 2 and g.sum == 110, 'group1')\n"
            "assert(g.min == 10 and g.max == 100 and g.agg[1] == 5, 'group1 minmax/agg')\n"
  "assert(g.distincttext == 2 and g.distinctint == 2, 'group1 distinct')\n"
            "assert(g.stats.fileCount == 2 and g.stats.totalSize == 110 and g.stats.maxSizeFileId == 3, 'stats')\n"
            "assert(sql.group(2).keytext == nil and sql.group(2).keyint == 1, 'group2 整数键')\n"
            "assert(sql.group(3) == nil, 'group 越界')\n"
            "assert(sql.groupstatcount() == 22 and sql.groupstatname(4) == 'totalSize', 'statname')\n"
            "assert(sql.groupstat(1, 4) == 110 and sql.groupstat(1, 23) == nil, 'groupstat')\n"
            "assert(sql.groupstatenabled(4) == true and sql.groupstatenabled(16) == false, 'statenabled')\n"
            "local m = sql.members(1)\n"
            "assert(#m == 2 and m[1] == 2 and m[2] == 3, 'members')\n"
            "assert(#sql.members(1, 1) == 1 and sql.members(9) == nil, 'members 上限/越界')\n";
        断言(虚拟机.执行(脚本, "=sql表", 结果), "sql 表全部口径");
        if (!结果.成功) {
            std::printf("    sql 表错误: %s\n", 结果.错误.c_str());
        }
        结果对象.SQL_设置错误信息("boom");
        结果对象.SQL_设置错误位置(5, 3);
        断言(虚拟机.执行("local e = sql.error()\n"
                           "assert(e ~= nil and e.message == 'boom' and e.pos == 5 and e.len == 3, 'error table')",
                           "=sql错误", 结果),
             "sql.error 表");
        if (!结果.成功) {
            std::printf("    sql.error 错误: %s\n", 结果.错误.c_str());
        }
    }

    // ---- meta 表：Shell 属性系统（仅 -4；真实开硬盘，用临时文件探 System.Size） ----
    {
        Lua脚本::Lua上下文 上下文;
        上下文.环境 = &宿主;
        上下文.执行模式 = true;  // meta 仅在 -4 装配
        上下文.当前ID = -1;

        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "meta VM 就绪");
        断言(Lua脚本::注册宿主表(虚拟机.状态(), &上下文), "注册 meta 表");
        Lua脚本::执行结果 结果;

        std::filesystem::path 临时文件 =
            std::filesystem::temp_directory_path() / "xjs_meta_probe.txt";
        {
            std::ofstream 写(临时文件, std::ios::binary | std::ios::trunc);
            写 << std::string(123, 'x');
        }
        const std::string 路径UTF8 = 临时文件.string();  // 临时目录为 ASCII；Lua 侧按 UTF-8 传
        std::string 脚本 = "assert(meta ~= nil, 'meta 仅执行模式装配')\n";
        脚本 += "local p = [==[" + 路径UTF8 + "]==]\n";
        脚本 += "local sz = meta.get(p, 'System.Size')\n";
        脚本 += "assert(sz == 123, 'System.Size = 123, got ' .. tostring(sz))\n";
        脚本 += "assert(meta.get(p, 'System.NoSuchPropertyXjs') == nil, '无此属性 nil')\n";
        脚本 += "assert(meta.get([==[Z:\\no\\such\\xjs.txt]==], 'System.Size') == nil, '目标无效 nil')\n";
        脚本 += "local names = meta.names(p)\n";
        脚本 += "assert(type(names) == 'table' and #names > 0, 'meta.names 非空')\n";
        脚本 += "assert(meta.names([==[Z:\\no\\such\\xjs.txt]==])[1] == nil, '无效目标空表')\n";
        断言(虚拟机.执行(脚本, "=meta表", 结果), "meta 表口径");
        if (!结果.成功) {
            std::printf("    meta 表错误: %s\n", 结果.错误.c_str());
        }
        std::filesystem::remove(临时文件);
    }

    // ---- output 表：按文件 ID 的统计列（手册附录 :679-722；旧源 搜索结果:852-980） ----
    {
        结果::搜索结果集 结果对象;
        Lua脚本::宿主环境 输出宿主 = 宿主;
        输出宿主.结果 = &结果对象;

        Lua脚本::Lua上下文 上下文;
        上下文.环境 = &输出宿主;
        上下文.执行模式 = false;
        上下文.当前ID = -1;  // -3 顶层：未绑定当前文件，允许建列

        Lua脚本::Lua虚拟机 虚拟机;
        断言(虚拟机.新建() && 虚拟机.打开标准库(), "output VM 就绪");
        断言(Lua脚本::注册宿主表(虚拟机.状态(), &上下文), "注册 output 表");
        Lua脚本::执行结果 结果;

        const char *建列脚本 =
            "k数量 = output.GetKeyIndex('视频数量')\n"
            "k标签 = output.GetTextKeyIndex('来源')\n"
            "assert(k数量 == 0 and k标签 == 1, '列索引从0起')\n"
            "assert(output.GetKeyIndex('视频数量') == k数量, '同名返回同索引')\n"
            "assert(output.GetTextKeyIndex('视频数量') == k数量, '同名不改类型')\n"
            "for i = 1, 6 do assert(output.GetKeyIndex('列' .. i) > 0) end\n"
            "assert(not pcall(output.GetKeyIndex, '列7'), '列数上限 8')\n";
        断言(虚拟机.执行(建列脚本, "=output建列", 结果), "output 建列/同名/上限");
        if (!结果.成功) {
            std::printf("    output 建列错误: %s\n", 结果.错误.c_str());
        }
        断言(结果对象.Lua_取列数() == 8, "结果对象列数 8");

        上下文.当前ID = 3;  // 逐文件评估期：当前绑定 b.MP4
        const char *读写脚本 =
            "assert(output.SetValue(k数量, 100) == true, '写当前文件')\n"
            "assert(output.GetValue(k数量) == 100, '读当前文件')\n"
            "assert(output.GetValue(k数量, 2) == nil, '没写过=nil')\n"
            "assert(output.SetValue(k数量, 2, 0) == true, '显式ID写0')\n"
            "assert(output.GetValue(k数量, 2) == 0, '写过0不是nil')\n"
            "assert(output.SetValue(k标签, 'windows') == true, '写文本列')\n"
            "assert(output.GetValue(k标签) == 'windows', '读文本列')\n"
            "local v, ok = output.AddValue(k数量, 1, 5)\n"
            "assert(v == 5 and ok == true, '累加目录')\n"
            "local v2, ok2 = output.AddValue(k数量, 1, 3)\n"
            "assert(v2 == 8 and ok2 == true, '累加第二次')\n"
            "assert(output.SetValue(k数量, 4, 7) == false, '超容量返回假')\n"
            "assert(output.GetValue(k数量, 4) == nil, '超容量读 nil')\n"
            "assert(not pcall(output.AddValue, k标签, 1), '文本列拒绝累加')\n"
            "assert(not pcall(output.GetKeyIndex, '新列'), '评估期建列报错')\n";
        断言(虚拟机.执行(读写脚本, "=output读写", 结果), "output 读写/累加/闸门");
        if (!结果.成功) {
            std::printf("    output 读写错误: %s\n", 结果.错误.c_str());
        }

        断言(结果对象.Lua_取列索引("视频数量") == 0 && 结果对象.Lua_取列类型(1) == 1,
             "宿主侧列名/类型");
        断言(结果对象.Lua_是否列写过("视频数量", 2) && !结果对象.Lua_是否列写过("视频数量", 4),
             "宿主侧写过标记");
        std::int64_t 统计值 = 0;
        断言(结果对象.Lua_取统计值(0, 2, 统计值) && 统计值 == 0, "宿主侧读值 0");
        std::string 标签;
        const bool 有文本 = 结果对象.Lua_取统计值(1, 3, 统计值) && 结果对象.Lua_取文本(统计值, 标签);
        断言(有文本 && 标签 == "windows", "宿主侧读文本列");
        结果对象.Lua_清空统计列();
        断言(结果对象.Lua_取列数() == 0, "清空统计列");
    }

    std::printf("=== Lua 搜索测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}
