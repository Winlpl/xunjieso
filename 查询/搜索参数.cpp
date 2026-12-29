// 查询/搜索参数.cpp
// 旧源：搜索查询:482-744 查询参数_初始化、:100-323 正则字面量转义/任务放弃/同音兜底/
//       计算SQL错误跨度、:436-480 SQL关键字判定、:1223-1318 路径片段/正则路径形态检测、
//       :2616-2692 遍历查询函数.搜索
#include "搜索参数.h"

#include "../SQL/PG解析.h"
#include "../SQL/SQL词法工具.h"
#include "../公共/JSON读取.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../平台/平台.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace 迅捷搜::查询 {

using 公共::JSON值;
using 公共::解析JSON;

namespace {

// 旧源 :1223 是否为路径片段字符
bool 是否为路径片段字符(char c) noexcept {
    if (c == '\0') return false;
    if (c == '\\' || c == '/' || c == ':' || c == '|' || c == '"' || c == '<' || c == '>') return false;
    if (c == '^' || c == '$' || c == '*' || c == '?' || c == '+' || c == '{' || c == '}') return false;
    if (c == '[' || c == ']' || c == '(' || c == ')' || c == '.') return false;
    return true;
}

bool 是否为英文字母(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// 旧源 :1261 正则是否查询路径：`\\` 双反斜杠形态检测（单个反斜杠属正则转义）
bool 正则是否查询路径(std::string_view 正则) noexcept {
    const std::size_t 长度 = 正则.size();
    for (std::size_t i = 0; i < 长度;) {
        if (正则[i] != '\\') {
            i += 1;
            continue;
        }
        if (i + 1 >= 长度 || 正则[i + 1] != '\\') {  // 单个反斜杠属于正则转义,不是路径分隔符
            i += 1;
            continue;
        }

        if (i >= 2 && 正则[i - 1] == ':' && 是否为英文字母(正则[i - 2])) {  // C:\\Users
            return true;
        }
        if (i + 2 < 长度 && 正则[i + 2] == '\\') {  // \\\\server
            return true;
        }
        std::size_t 左长度 = 0;
        std::size_t n = (i >= 1) ? i - 1 : 0;
        bool 左有效 = (i >= 1);
        for (; 左有效 && n < 长度; n--) {  // 自右向左扫到片段字符之外
            if (!是否为路径片段字符(正则[n])) break;
            左长度 += 1;
            if (n == 0) break;
        }
        std::size_t 右长度 = 0;
        for (std::size_t m = i + 2; m < 长度; m++) {
            if (!是否为路径片段字符(正则[m])) break;
            右长度 += 1;
        }
        if (左长度 > 0 && 右长度 > 0) {  // foo\\bar 这类明显带目录层级的写法才按路径搜索
            return true;
        }
        i += 2;
    }
    return false;
}

// 旧源 :442 指针处是否关键字（不区分大小写，且后面不是标识符字符）
bool 指针处是否关键字(std::string_view 文本, std::size_t 起始位置, std::string_view 关键字) noexcept {
    const std::size_t 长度 = 文本.size();
    if (起始位置 >= 长度 || 起始位置 + 关键字.size() > 长度) return false;
    auto 折小写 = [](char c) noexcept -> char { return (c >= 'A' && c <= 'Z') ? c + 32 : c; };
    for (std::size_t i = 0; i < 关键字.size(); ++i) {
        if (折小写(文本[起始位置 + i]) != 关键字[i]) return false;
    }
    const std::size_t 词尾 = 起始位置 + 关键字.size();
    if (词尾 == 长度) return true;  // 关键字恰好到文本末尾同样成立
    const char 后 = 折小写(文本[词尾]);
    if ((后 >= 'a' && 后 <= 'z') || (后 >= '0' && 后 <= '9') || 后 == '_') return false;
    return true;
}

// 旧源 :211 计算SQL错误跨度（从出错位置向后扫描，顶层分隔符/子句关键字止；字面量内不截断）
std::size_t 计算SQL错误跨度(std::string_view 文本, std::int64_t 起始位置) noexcept {
    using namespace 迅捷搜::SQL::词法;
    const std::size_t 长度 = 文本.size();
    if (起始位置 < 0 || static_cast<std::size_t>(起始位置) >= 长度) return 0;
    static const char *const 关键字表[] = {"and", "or", "order", "limit", "offset", "group",
                                           "having", "union", "intersect", "except", "values",
                                           "from", "where", "select", "with"};
    // 从 起点 跳过空白与注释后，是否紧跟子句关键字（AND/OR/ORDER BY/FROM 等）。
    auto 后续是子句关键字 = [&](std::size_t 起点) noexcept -> bool {
        std::size_t p = 起点;
        while (p < 长度) {
            const char c = 文本[p];
            if (是空白(c)) {
                ++p;
                continue;
            }
            if (c == '-' && p + 1 < 长度 && 文本[p + 1] == '-') {
                p = 跳行注释(文本, p);
                continue;
            }
            if (c == '/' && p + 1 < 长度 && 文本[p + 1] == '*') {
                p = 跳块注释(文本, p);
                continue;
            }
            break;
        }
        if (p >= 长度) return false;
        for (const char *k : 关键字表) {
            if (指针处是否关键字(文本, p, k)) return true;
        }
        return false;
    };
    const std::size_t 起点 = static_cast<std::size_t>(起始位置);
    std::size_t 索引 = 起点;
    std::size_t 末尾 = 起点;  // 最后一个有效内容字节之后（排除尾部空白与注释）
    std::int64_t 深度 = 0;
    while (索引 < 长度) {
        const char 当前 = 文本[索引];
        if (当前 == '\'') {
            索引 = 跳单引号串(文本, 索引);
            末尾 = 索引;
            continue;
        }
        if (当前 == '"') {
            索引 = 跳双引号(文本, 索引);
            末尾 = 索引;
            continue;
        }
        if (当前 == '$') {
            const std::size_t 之后 = 跳美元引号(文本, 索引);
            if (之后 != 索引) {
                索引 = 之后;
                末尾 = 索引;
                continue;
            }
        }
        if (当前 == '-' && 索引 + 1 < 长度 && 文本[索引 + 1] == '-') {
            if (深度 == 0 && 后续是子句关键字(索引)) break;
            索引 = 跳行注释(文本, 索引);
            continue;
        }
        if (当前 == '/' && 索引 + 1 < 长度 && 文本[索引 + 1] == '*') {
            if (深度 == 0 && 后续是子句关键字(索引)) break;
            索引 = 跳块注释(文本, 索引);
            continue;
        }
        if (当前 == '(') {
            深度 += 1;
            ++索引;
            末尾 = 索引;
            continue;
        }
        if (当前 == ')') {
            if (深度 > 0) {
                深度 -= 1;
                ++索引;
                末尾 = 索引;
                continue;
            }
            break;  // 越过了表达式右括号
        }
        if (深度 == 0) {
            if (当前 == ',' || 当前 == ';') break;
            if (是空白(当前)) {
                if (后续是子句关键字(索引)) break;
                ++索引;
                continue;
            }
        }
        ++索引;
        末尾 = 索引;
    }
    std::size_t 跨度 = 末尾 > 起点 ? 末尾 - 起点 : 0;
    if (跨度 == 0) 跨度 = 索引 > 起点 ? 索引 - 起点 : 1;
    // 若停在空白/注释前的有效内容为空（极端位置），按已扫描长度兜底并至少高亮 1 字节。
    if (跨度 == 0) 跨度 = 1;
    return 跨度;
}

void 填SQL错误JSON(std::string &目标, const std::string &错误信息, std::int64_t 出错位置,
                   std::int64_t 出错长度) {
    // 旧源 :654-671 错误信息哈希表.到JSON 的字段口径（错误类型/错误信息/出错位置/出错长度）
    std::string 转义;
    转义.reserve(错误信息.size() + 16);
    for (char c : 错误信息) {
        switch (c) {
            case '"': 转义 += "\\\""; break;
            case '\\': 转义 += "\\\\"; break;
            case '\n': 转义 += "\\n"; break;
            case '\r': 转义 += "\\r"; break;
            case '\t': 转义 += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char 缓冲[8];
                    std::snprintf(缓冲, sizeof(缓冲), "\\u%04X", c);
                    转义 += 缓冲;
                } else {
                    转义 += c;
                }
        }
    }
    // 不定长拼接：旧实现 char[128] snprintf，固定中文键字段已占约 90 字节，PG 错误消息
    // 稍长即截断在字符串/转义中间 → 宿主收到非法 JSON。改用 std::string 保证完整合法。
    目标 = "{\"错误类型\":\"SQL错误\",\"错误信息\":\"";
    目标 += 转义;
    目标 += "\",\"出错位置\":";
    目标 += std::to_string(出错位置);
    目标 += ",\"出错长度\":";
    目标 += std::to_string(出错长度);
    目标 += "}";
}

}  // namespace

std::string 正则字面量转义(std::string_view 原文) {
    std::string 输出;
    if (!原文.empty()) 输出.reserve(原文.size() + 8);
    for (char c : 原文) {
        const unsigned char 字节 = static_cast<unsigned char>(c);
        if (字节 < 0x80 && std::strchr("\\.+*?()|[]{}^$#&-~", 字节) != nullptr &&
            字节 != '\0') {
            输出.push_back('\\');
        }
        输出.push_back(c);
    }
    return 输出;
}

// 旧源 :1245 匹配目标_解析 定义在 查询参数.cpp，本文件只调用不重复定义。

void 并行搜索参数::销毁() {
    路径预筛清空();
    m_模式特征 = 0;
    for (auto &槽 : m_正则搜索结果数组) 槽.销毁();
    m_正则搜索结果数组.clear();
    m_正则A.销毁();
    m_内容谓词正则.销毁();
    m_内容谓词启用 = false;
    m_SQL编译.条件.reset();
    m_SQL计划 = SQL::SQL查询计划{};
    m_SQL聚合 = SQL::聚合计划{};
    m_是否SQL语句 = false;
    m_SQL编译失败 = false;
    m_SQL错误信息.clear();
    m_SQL错误位置 = -1;
    m_SQL错误长度 = 0;
    m_自定义字段 = nullptr;
    m_停止查询 = nullptr;
}

bool 并行搜索参数::初始化(const 初始化输入 &输入, std::string &返回错误信息) {
    销毁();  // 幂等（旧源每次搜索新建本对象，本工程允许复用）

    m_搜索内容.assign(输入.搜索内容);
    m_搜索指纹 = 输入.搜索指纹;
    m_设置快照 = 输入.设置 != nullptr ? *输入.设置 : 搜索设置{};
    m_任务 = 输入.任务;
    刷新同音容错口径();
    m_通配掩码 = m_设置快照.通配符设置();

    // 正则槽数：全表并行按调用方声明的并发数（槽下标 = 线程索引），单文件评估收敛为 1
    std::size_t 正则槽数 = 输入.按竞技场槽数放大 ? 输入.线程数 : 1;
    if (正则槽数 < 输入.线程数) 正则槽数 = 输入.线程数;
    m_正则搜索结果数组.resize(正则槽数);
    for (auto &槽 : m_正则搜索结果数组) 槽.创建EX(100);

    // 筛选条件快照
    if (输入.筛选条件 != nullptr) m_搜索筛选条件 = *输入.筛选条件;
    m_是否有范围条件 = m_搜索筛选条件.是否有范围条件();
    m_别名功能开启 = 输入.别名功能开启;
    m_别名位图上限 = 输入.别名位图上限;
    m_自定义字段 = 输入.自定义字段;

    // 类型落地：未指定(-2 多重搜索同值) → 沿用用户输入类型；多重搜索各阶段 → 显式类型
    m_搜索类型 = (输入.指定类型 == 搜索类型::多重搜索) ? 输入.输入类型 : 输入.指定类型;

    // 内容谓词：名称+内容组合搜索（只支持 通配符/正则 档；SQL 自己写 FileContent 谓词）
    m_内容谓词启用 = false;
    if (!m_搜索筛选条件.内容包含.empty() &&
        (m_搜索类型 == 搜索类型::通配符 || m_搜索类型 == 搜索类型::正则)) {
        std::uint32_t 选项 = 匹配::正则选项_启用UTF模式;
        if ((m_设置快照.掩码 & 匹配::掩码_区分大小写) == 0) {
            选项 |= 匹配::正则选项_忽略大小写;
        }
        const std::string 字面量 = 正则字面量转义(m_搜索筛选条件.内容包含);
        if (m_内容谓词正则.创建(字面量, 选项)) {
            m_内容谓词正则.启用JIT();
            m_内容谓词启用 = true;
        }
    }

    m_是否SQL语句 = false;
    m_SQL编译失败 = false;
    m_SQL错误信息.clear();
    m_SQL错误位置 = -1;
    m_SQL错误长度 = 0;
    m_SQL计划 = SQL::SQL查询计划{};
    m_SQL聚合 = SQL::聚合计划{};

    if (m_搜索类型 == 搜索类型::SQL语句) {  // 仅显式[SQL语句]走SQL解析链路
        m_是否SQL语句 = true;  // 强制SQL: 100%按SQL执行(即使搜索词不以SELECT/WITH开头)
        if (SQL::嵌套是否超限(m_搜索内容)) {
            m_SQL编译失败 = true;
            m_SQL错误信息 = "SQL嵌套过深, 已拒绝解析";
            m_SQL错误位置 = -1;
        } else {
            SQL::PG解析结果 解析 = SQL::解析SQL(m_搜索内容);
            if (解析.成功) {
                // 一次 PG 解析 + 一次 JSON 解析喂三处：谓词 / 查询计划 / 聚合
                JSON值 AST根;
                std::string JSON错误;
                if (!解析JSON(解析.解析树JSON, AST根, JSON错误)) {
                    m_SQL编译失败 = true;
                    m_SQL错误信息 = "PG AST JSON 解析失败: " + JSON错误;
                    m_SQL错误位置 = -1;
                } else {
                    int 编译错误位置 = -1;
                    // 动态列解析作用域：编译期间允许把自定义字段名解析成合成列类型。
                    struct 字段解析作用域 {
                        const 存储::自定义字段集 *旧 = SQL::当前自定义字段解析目录();
                        explicit 字段解析作用域(const 存储::自定义字段集 *目录) {
                            SQL::设置自定义字段解析目录(目录);
                        }
                        ~字段解析作用域() { SQL::设置自定义字段解析目录(旧); }
                    } 字段作用域(m_自定义字段);
                    m_SQL编译.条件 = SQL::编译WHERE_自AST(AST根, m_SQL编译.错误信息, 编译错误位置);
                    if (m_SQL编译.条件 == nullptr) {
                        m_SQL编译失败 = true;
                        if (m_SQL编译.错误信息.empty()) m_SQL编译.错误信息 = "PG SQL不支持或编译失败";
                        // D-345：编译 WHERE 的**具体**错误文本此前只落在 m_SQL编译.错误信息，
                        // 从未拷进 m_SQL错误信息 —— 所有 WHERE 编译期错误（非法日期 / NULL 比较 /
                        // 非法正则 / LIKE ESCAPE 非法 / 不支持的算子）都被兜底成
                        // "PG SQL不支持或编译失败"，GetSQLErrorMessage 读回空串，宿主无法定位。
                        m_SQL错误信息 = m_SQL编译.错误信息;
                        m_SQL错误位置 = 编译错误位置;
                    } else {
                        m_SQL编译.成功 = true;
                        m_SQL编译.错误信息.clear();
                        m_SQL编译.错误字节位置 = -1;

                        std::string 错误;
                        int 位置 = -1;
                        if (!SQL::解析查询计划_自AST(m_搜索内容, AST根, m_SQL计划, 错误, 位置)) {
                            m_SQL编译失败 = true;
                            m_SQL错误信息 = 错误.empty() ? "PG SQL查询计划解析失败" : 错误;
                            m_SQL错误位置 = 位置;
                        } else {
                            错误.clear();
                            位置 = -1;
                            if (!SQL::解析聚合_自AST(AST根, m_SQL聚合, 错误, 位置)) {
                                m_SQL编译失败 = true;
                                m_SQL错误信息 = 错误.empty() ? "PG SQL聚合计划解析失败" : 错误;
                                m_SQL错误位置 = 位置;
                            } else if (!SQL::绑定聚合排序键(m_SQL计划.排序, m_SQL聚合, 错误, 位置)) {
                                // D-342：ORDER BY DATE_TRUNC(常量单位,列) 要和 GROUP BY 分组键对齐，
                                // 聚合计划解析完才能判定（ORDER BY 解析阶段还没有分组键）
                                m_SQL编译失败 = true;
                                m_SQL错误信息 = 错误.empty() ? "ORDER BY 分组键绑定失败" : 错误;
                                m_SQL错误位置 = 位置;
                            }
                        }
                    }
                }
            } else {
                m_SQL编译失败 = true;  // 强制SQL: 解析失败即编译失败, 按SQL错误上报
                // cursorpos<=0 = PG 没给出位置 → 按契约写 -1（无位置信息）
                m_SQL错误位置 = 解析.错误.光标位置 > 0
                                  ? static_cast<std::int32_t>(
                                        SQL::光标位置转字节偏移(m_搜索内容, 解析.错误.光标位置))
                                  : -1;
                m_SQL错误信息 = !解析.错误.消息.empty() ? 解析.错误.消息 : "PG SQL解析失败";
            }
        }
        if (m_SQL编译失败) {  // SQL解析/编译失败: 不进入搜索; 错误JSON供[搜索函数]触发[搜索失败]
            std::int64_t 长度 = 0;
            if (m_SQL错误位置 >= 0) {
                长度 = static_cast<std::int64_t>(计算SQL错误跨度(m_搜索内容, m_SQL错误位置));
            }
            m_SQL错误长度 = static_cast<std::int32_t>(长度);
            填SQL错误JSON(返回错误信息,
                          !m_SQL错误信息.empty() ? m_SQL错误信息 : "PG SQL不支持或编译失败",
                          m_SQL错误位置, m_SQL错误长度);
            return false;
        }
    }

    /* 宿主可选：分组视图只读 SQLGroup* 时，聚合字段每组输出一行，不逐成员展开。
       默认 false；SQL/Lua/插件路径保持旧语义。无投影 = 连字段数组也不物化。 */
    m_SQL聚合.紧凑聚合输出 = 输入.SQL紧凑聚合输出;
    m_SQL聚合.紧凑无投影 = 输入.SQL紧凑聚合输出 && 输入.SQL紧凑无投影;

    if (!m_是否SQL语句) {
        if (m_搜索类型 == 搜索类型::正则) {
            /* 正则里的路径形态两部分：Windows 形的 `C:\\` / `\\\\server` 走
               正则是否查询路径；POSIX 原生路径以 `/` 分段，但 Windows 平台上的
               URL 类正则（`https://…`）不能因为一个 `/` 就误判成路径，所以只
               在本机不是 Windows 形路径时才认 `/`。 */
            const bool 正则形态为路径 =
                正则是否查询路径(m_搜索内容) ||
                (!平台::是Windows形路径(m_搜索内容) &&
                 m_搜索内容.find('/') != std::string::npos);
            m_匹配目标 = 匹配目标_解析(输入.匹配目标, 正则形态为路径);
            m_是否查询文件路径 = (m_匹配目标 == 匹配目标类型::完整路径);

            std::uint32_t 选项 = 匹配::正则选项_启用UTF模式;
            if ((m_设置快照.掩码 & 匹配::掩码_区分大小写) == 0) {
                选项 |= 匹配::正则选项_忽略大小写;
            }
            int 错误码 = 0;
            std::size_t 出错位置 = 0;
            if (m_正则A.创建(m_搜索内容, 选项, &错误码, &出错位置)) {  // 正则创建成功!
                m_正则A.启用JIT();
                return true;
            }
            // 失败: 与 SQL 编译失败一致, 不进入搜索
            char 位置缓冲[32];
            std::snprintf(位置缓冲, sizeof(位置缓冲), "%zu", 出错位置);
            std::string 文本 = 匹配::取匹配失败原因(错误码);
            std::string 转义;
            for (char c : 文本) {
                if (c == '"') 转义 += "\\\"";
                else if (c == '\\') 转义 += "\\\\";
                else if (c == '\n') 转义 += "\\n";
                else if (c == '\r') 转义 += "\\r";
                else 转义 += c;
            }
            返回错误信息 = std::string("{\"错误类型\":\"正则错误\",\"错误信息\":\"") + 转义 +
                           std::string("\",\"出错位置\":") + 位置缓冲 + "}";
            return false;
        }
        if (m_搜索类型 == 搜索类型::通配符) {
            // '/'→'\' + 目录形态补 `*`（旧源 搜索查询:1322-1336 收到查找内容事件）
            std::string 规范化 = 规范化搜索词(m_搜索内容);
            const bool 形态为路径 =
                规范化.find_first_of(平台::路径分隔符字符集(规范化)) != std::string::npos;
            m_匹配目标 = 匹配目标_解析(输入.匹配目标, 形态为路径);
            m_是否查询文件路径 = (m_匹配目标 == 匹配目标类型::完整路径);
            m_通配符匹配器.解析(规范化, m_设置快照.或, m_设置快照.且, m_设置快照.删搜索词首尾空,
                                true);
            m_模式特征 = m_通配符匹配器.取公共特征();
            m_搜索内容 = std::move(规范化);  // 后续匹配/预筛吃替换后的词（旧源 U8A.置文本(规范化)）
            // 旧源 搜索查询:746：完整路径 + 通配符时构建路径特征预筛；
            // 非路径/形态不可安全拆段时内部自动停用，热路径直通精判。
            路径预筛构建();
            return true;
        }
        if (m_搜索类型 == 搜索类型::Lua过滤) {
            // P0-15：旧源 搜索查询:718-739 在初始化期调 m_Lua参数.初始化（编译脚本 + 每线程 VM）。
            // 本工程把「编译 + 每竞技场 VM 装配」放在执行侧（搜索函数.cpp:470 的 装配Lua环境 +
            // Lua过滤搜索；多重搜索 多重搜索执行.cpp:147 同款），编译失败仍在执行侧触发
            // [搜索失败]（与旧源 初始化 返回假后的失败分支同一事件/同一 JSON 口径），
            // 因此这里只需放行分派，不再恒拒绝（D-xxx 记录：Lua 子系统已于阶段 7 落地）。
            return true;
        }
    }

    return true;
}

void 并行搜索参数::路径预筛清空() noexcept {
    m_路径预筛_已启用 = false;
    m_路径预筛_组数 = 0;
    m_路径预筛_组项起.clear();
    m_路径预筛_组项数.clear();
    m_路径预筛_项单元起.clear();
    m_路径预筛_项单元数.clear();
    m_路径预筛_单元锚特征.clear();
    m_路径预筛_单元链起.clear();
    m_路径预筛_单元链数.clear();
    m_路径预筛_单元链特征.clear();
}

// 旧源 搜索查询:746-1011 路径预筛_构建。
// 预筛只是匹配的必要条件：任一单元被特征筛掉 ⇒ 该且项不可能命中；
// 所有或组都被筛掉才拒绝整行。所有放行行仍走“拼完整路径 + 整路匹配”精判。
bool 并行搜索参数::路径预筛构建() {
    路径预筛清空();
    if (!m_是否查询文件路径) return false;
    const std::size_t 组数 = m_通配符匹配器.取组数();
    if (组数 == 0) return false;

    auto 落单元 = [this](std::uint64_t 锚特征, std::size_t 链起) {
        m_路径预筛_单元锚特征.push_back(锚特征);
        m_路径预筛_单元链起.push_back(链起);
        m_路径预筛_单元链数.push_back(m_路径预筛_单元链特征.size() - 链起);
    };

    // 段类型：0=纯*（切分点）；1=字面可筛；2=不可筛（特征为空/末段含?）；
    //          3=末段星字面（自成独立 run）。
    auto 加入单项 = [&](std::string_view 项原文) -> bool {
        std::vector<std::string_view> 段文本;
        std::vector<int> 段类型;
        std::vector<std::uint64_t> 段特征;
        std::string_view 当前段;
        std::size_t 段起 = 0;
        for (std::size_t i = 0; i <= 项原文.size(); ++i) {
            if (i == 项原文.size() || 平台::是路径分隔符(项原文, 项原文[i])) {
                段文本.push_back(项原文.substr(段起, i - 段起));
                段起 = i + 1;
            }
        }
        const std::size_t 段数 = 段文本.size();
        for (std::size_t i = 0; i < 段数; ++i) {
            const std::string_view 段 = 段文本[i];
            const bool 是末段 = (i + 1 == 段数);
            const std::size_t 段长 = 段.size();
            if (段长 == 0) {
                if (是末段) {
                    段类型.push_back(0);  // 尾部\ ≡ 末段纯*（自动加星包裹语义）
                    段特征.push_back(0);
                } else {
                    return false;  // 行首/段间空段：旧整段匹配永不命中，拆段无法安全表达
                }
            } else if (段 == "*") {
                段类型.push_back(0);
                段特征.push_back(0);
            } else if (段.find('?') != std::string_view::npos) {
                if (!是末段) return false;  // 非末段 ? 可吞分隔符，字面无法定位到单层
                段类型.push_back(2);
                段特征.push_back(0);
            } else if (段.find('*') != std::string_view::npos) {
                if (!是末段) return false;  // 非末段 * 可跨层
                std::size_t 起始 = 0;
                std::size_t 结束 = 段长;
                while (起始 < 结束 && 段[起始] == '*') ++起始;
                while (结束 > 起始 && 段[结束 - 1] == '*') --结束;
                const std::string_view 中间 = 段.substr(起始, 结束 - 起始);
                if (中间.empty()) {
                    段类型.push_back(0);
                    段特征.push_back(0);
                } else if (中间.find('*') != std::string_view::npos) {
                    段类型.push_back(2);  // 内嵌 *：前后字面可落不同层，单层特征不是必要条件
                    段特征.push_back(0);
                } else {
                    const std::uint64_t 特征 = 算法::从文本创建(中间);
                    if (特征 == 0) {
                        段类型.push_back(2);
                        段特征.push_back(0);
                    } else {
                        段类型.push_back(3);  // 末段星字面：星可吞前方任意层，自成独立单元
                        段特征.push_back(特征);
                    }
                }
            } else {
                const std::uint64_t 特征 = 算法::从文本创建(段);
                段特征.push_back(特征);
                段类型.push_back(特征 == 0 ? 2 : 1);  // 无特征信息：只耗层不比对
            }
        }

        const std::size_t 单元起 = m_路径预筛_单元锚特征.size();
        std::size_t 锚序 = static_cast<std::size_t>(-1);
        std::size_t 链起 = m_路径预筛_单元链特征.size();
        for (std::size_t j = 段数; j-- > 0;) {
            if (段类型[j] == 0) {
                if (锚序 != static_cast<std::size_t>(-1)) {
                    落单元(段特征[锚序], 链起);
                    锚序 = static_cast<std::size_t>(-1);
                    链起 = m_路径预筛_单元链特征.size();
                }
            } else if (段类型[j] == 3) {
                if (锚序 != static_cast<std::size_t>(-1)) {
                    落单元(段特征[锚序], 链起);
                    锚序 = static_cast<std::size_t>(-1);
                    链起 = m_路径预筛_单元链特征.size();
                }
                // 星字面自身成单元；其星可吞前方任意层，故不带链。
                m_路径预筛_单元锚特征.push_back(段特征[j]);
                m_路径预筛_单元链起.push_back(m_路径预筛_单元链特征.size());
                m_路径预筛_单元链数.push_back(0);
            } else if (锚序 == static_cast<std::size_t>(-1)) {
                if (段类型[j] == 1) 锚序 = j;  // run 内最深可筛段为锚
                // 锚未定且类型 2：该段在锚下方，预筛不约束
            } else if (段类型[j] == 1) {
                m_路径预筛_单元链特征.push_back(段特征[j]);  // 锚上方可筛字面段入链
            } else {
                m_路径预筛_单元链特征.push_back(0);  // 锚上方不可筛段：占位耗层，不比对
            }
        }
        if (锚序 != static_cast<std::size_t>(-1)) {
            落单元(段特征[锚序], 链起);
        }
        if (m_路径预筛_单元锚特征.size() == 单元起) {
            return false;  // 一个单元都没建出来（如 "*\*"）：本项无拒绝力
        }
        m_路径预筛_项单元起.push_back(单元起);
        m_路径预筛_项单元数.push_back(m_路径预筛_单元锚特征.size() - 单元起);
        return true;
    };

    for (std::size_t g = 0; g < 组数; ++g) {
        const auto 项文本数组 = m_通配符匹配器.取组原始表达式(g);
        if (项文本数组.empty()) {
            路径预筛清空();
            return false;
        }
        m_路径预筛_组项起.push_back(m_路径预筛_项单元起.size());
        for (const std::string& 项 : 项文本数组) {
            if (!加入单项(项)) {
                路径预筛清空();
                return false;
            }
        }
        m_路径预筛_组项数.push_back(m_路径预筛_项单元起.size() - m_路径预筛_组项起.back());
    }
    m_路径预筛_组数 = 组数;
    m_路径预筛_已启用 = true;
    return true;
}

bool 并行搜索参数::路径预筛是否拒绝(const 存储::数据库内存 &内存,
                                 const 存储::名字池 &名字池, std::int32_t ID) const {
    if (!m_路径预筛_已启用) return false;
    for (std::size_t g = 0; g < m_路径预筛_组数; ++g) {
        const std::size_t 项起 = m_路径预筛_组项起[g];
        const std::size_t 项止 = 项起 + m_路径预筛_组项数[g];
        bool 组通过 = true;
        for (std::size_t t = 项起; t < 项止; ++t) {
            const std::size_t 单元起 = m_路径预筛_项单元起[t];
            const std::size_t 单元止 = 单元起 + m_路径预筛_项单元数[t];
            bool 项通过 = true;
            for (std::size_t u = 单元起; u < 单元止; ++u) {
                if (!路径预筛单元是否可能命中(内存, 名字池, ID, u)) {
                    项通过 = false;  // 任一单元被筛掉 ⇒ 本且项不可能命中
                    break;
                }
            }
            if (!项通过) {
                组通过 = false;  // 且：任一项被筛掉 ⇒ 本组不可能命中
                break;
            }
        }
        if (组通过) return false;  // 任一或组可能命中 ⇒ 不能拒绝
    }
    return true;  // 所有或组都已被筛掉
}

bool 并行搜索参数::路径预筛单元是否可能命中(const 存储::数据库内存 &内存,
                                     const 存储::名字池 &名字池, std::int32_t ID,
                                     std::size_t 单元下标) const {
    if (单元下标 >= m_路径预筛_单元锚特征.size()) return true;  // 越界：保守交精判
    const std::uint64_t 锚特征 = m_路径预筛_单元锚特征[单元下标];
    const std::size_t 链起 = m_路径预筛_单元链起[单元下标];
    const std::size_t 链数 = m_路径预筛_单元链数[单元下标];
    const std::size_t 槽数 = 内存.槽数();
    std::int32_t 当前ID = ID;
    std::size_t 迭代 = 0;
    while (当前ID != -1 && 迭代 < 500) {  // 与 取完整路径 同口径：500 层封顶
        ++迭代;
        if (当前ID < 0 || static_cast<std::size_t>(当前ID) >= 槽数) return true;
        if (内存.取有效行地址(当前ID) == nullptr) return true;  // 断链：保守放行

        std::uint64_t 层特征 = 0;
        const std::int32_t 名字索引 = 内存.取文件名索引(当前ID);
        if (名字索引 >= 0 && static_cast<std::size_t>(名字索引) < 名字池.成员数() &&
            名字池.是否有效(static_cast<std::size_t>(名字索引))) {
            层特征 = 名字池.取特征(static_cast<std::size_t>(名字索引));
        }
        const bool 是候选 = (层特征 == 0) || 算法::是否需要匹配(锚特征, 层特征);
        if (是候选) {
            std::int32_t 验证ID = 当前ID;
            std::size_t c = 0;
            for (; c < 链数; ++c) {
                验证ID = 内存.取父索引(验证ID);
                if (验证ID < 0 || static_cast<std::size_t>(验证ID) >= 槽数) break;
                if (内存.取有效行地址(验证ID) == nullptr) break;
                const std::uint64_t 链特征 = m_路径预筛_单元链特征[链起 + c];
                if (链特征 == 0) continue;  // 占位段：只耗层不比对
                std::uint64_t 上层特征 = 0;
                const std::int32_t 上层名索引 = 内存.取文件名索引(验证ID);
                if (上层名索引 >= 0 && static_cast<std::size_t>(上层名索引) < 名字池.成员数() &&
                    名字池.是否有效(static_cast<std::size_t>(上层名索引))) {
                    上层特征 = 名字池.取特征(static_cast<std::size_t>(上层名索引));
                }
                if (上层特征 != 0 && !算法::是否需要匹配(链特征, 上层特征)) break;
            }
            if (c == 链数) return true;  // 全链通过：可能命中
        }
        当前ID = 内存.取父索引(当前ID);
    }
    return false;  // 走完全链无一候选成立
}

bool 并行搜索参数::任务是否被放弃() const {
    if (m_任务 != nullptr && m_任务->已放弃.load(std::memory_order_relaxed)) return true;
    if (m_停止查询 && m_停止查询()) return true;
    return false;
}

bool 并行搜索参数::是否需要同音兜底重扫() const {
    if (m_同音容错启用) return false;  // 本趟已开容错(始终启用 或 已是兜底趟), 不再来第二趟
    if (m_搜索类型 != 搜索类型::通配符) return false;
    if (m_设置快照.同音别字容错 != 2) return false;  // 非兜底启用
    const std::uint64_t 输入特征 = 算法::从文本创建(m_搜索内容);
    if ((输入特征 & 算法::特征位_中文) == 0) return false;  // 不含汉字 → 同音替换不可能带来新命中
    return !任务是否被放弃();
}

bool 并行搜索参数::搜索(std::string_view 文本, std::uint64_t 文本特征,
                        std::size_t 线程索引) const {
    if (m_搜索类型 == 搜索类型::通配符) {
        // 掩码按本趟容错快照现算（旧源 :2663-2670：设置.通配符设置 后强制覆盖同音位）
        std::uint32_t 掩码 = m_设置快照.通配符设置();
        掩码 = m_同音容错启用 ? (掩码 | 匹配::掩码_同音别字) : (掩码 & ~匹配::掩码_同音别字);
        // 组级特征预筛：返回起始组；-1 = 全部不可能命中
        const int 起始组 = m_通配符匹配器.是否需要匹配(文本特征, 掩码);
        if (起始组 == -1) return false;
        return m_通配符匹配器.匹配单个(文本, 文本特征, 掩码, nullptr,
                                       static_cast<std::size_t>(起始组)) != -1;
    }
    if (m_搜索类型 == 搜索类型::正则) {
        if (!m_正则A.是否已创建()) return false;
        // 每线程私有槽（槽数 = 初始化期并发数上界，热路径零同步）
        const std::size_t 槽 = 线程索引 < m_正则搜索结果数组.size() ? 线程索引 : 0;
        return m_正则A.匹配(文本, 0, 匹配::正则匹配选项_禁用UTF检查,
                            &m_正则搜索结果数组[槽]) >= 0;
    }
    return false;
}

}  // namespace 迅捷搜::查询
