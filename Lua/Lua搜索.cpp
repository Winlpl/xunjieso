// Lua/Lua搜索.cpp
// 阶段 7-2：-3 过滤 / -4 执行 两种模式的装配与驱动（旧源行号见 Lua搜索.h 头注释）。
#include "Lua搜索.h"

#include "../平台/线程池.h"
#include "../存储/数据库内存.h"
#include "../存储/名字池.h"
#include "../算法/位图.h"
#include "../查询/文件名搜索.h"
#include "Lua虚拟机.h"

#include <algorithm>
#include <memory>

#include "lua.h"
#include "lauxlib.h"

namespace 迅捷搜::Lua脚本 {

namespace {

// 单 VM 内存上限 5GB（旧源 Lua搜索参数.初始化 :2252 内存上限MB = 5*1024）
constexpr std::size_t 单VM内存上限 = static_cast<std::size_t>(5) * 1024 * 1024 * 1024;
// P2-38：db/res 遍历与候选扫描的取消/过程节流周期 = 16384
constexpr std::size_t 取消检查间隔 = 16384;

struct VM槽 {
    std::unique_ptr<Lua虚拟机> 虚拟机;
    std::unique_ptr<Lua上下文> 上下文;
};

bool 有效行(const 存储::数据库内存 &库, std::int32_t ID) {
    return ID >= 0 && static_cast<std::size_t>(ID) < 库.槽数() && 库.取有效行地址(ID) != nullptr;
}

// 创建 VM + 装配宿主表（不含脚本装载）
bool 创建并装配(const Lua搜索环境 &环境, VM槽 &槽, bool 执行模式, std::string &错误) {
    槽.上下文 = std::make_unique<Lua上下文>();
    槽.上下文->环境 = &环境.宿主;
    槽.上下文->执行模式 = 执行模式;
    Lua上下文 *上下文指针 = 槽.上下文.get();

    槽.虚拟机 = std::make_unique<Lua虚拟机>();
    槽.虚拟机->置内存上限字节(单VM内存上限);
    槽.虚拟机->置时间预算毫秒(环境.时间预算毫秒);  // <=0 = 不限（手册 §2）
    槽.虚拟机->置取消检查([上下文指针]() { return 已取消(*上下文指针); });
    if (!槽.虚拟机->新建()) {
        错误 = "Lua虚拟机创建失败";
        return false;
    }
    if (!槽.虚拟机->打开标准库()) {
        错误 = "Lua标准库初始化失败";
        return false;
    }
    if (!注册宿主表(槽.虚拟机->状态(), 上下文指针)) {
        错误 = "Lua宿主表装配失败";
        return false;
    }
    return true;
}

std::string 表达式包装(std::string_view 脚本) {
    std::string 结果;
    结果.reserve(脚本.size() + 32);
    结果.append("return function(f) return (");
    结果.append(脚本);
    结果.append(") end");
    return 结果;
}

// -3 顶层执行：栈上已有编译产物（chunk），调用后把过滤函数与 f 表常驻 1/2 号槽
bool 顶层取过滤函数(VM槽 &槽, std::string &错误) {
    Lua虚拟机 &虚拟机 = *槽.虚拟机;
    lua_State *L = 虚拟机.状态();
    const int 初始栈 = lua_gettop(L);  // 应为 1（只有 chunk）
    执行结果 顶层结果;
    if (!虚拟机.保护调用(0, 1, 顶层结果, true)) {  // 旧源 :2347 顶层执行 → 过滤函数
        错误 = 顶层结果.错误;
        lua_settop(L, 初始栈 - 1);
        return false;
    }
    if (!lua_isfunction(L, -1)) {
        错误 = "Lua脚本顶层必须返回 function(过滤模式)";
        lua_settop(L, 初始栈 - 1);
        return false;
    }
    lua_getglobal(L, "f");
    if (!lua_istable(L, -1)) {
        错误 = "内部错误: f 表未注册";
        lua_settop(L, 初始栈 - 1);
        return false;
    }
    return true;  // 栈：[过滤函数, f 表]
}

void 汇总错误(const std::vector<VM槽> &槽数组, Lua搜索结果 &结果) {
    for (const VM槽 &槽 : 槽数组) {
        if (槽.上下文 == nullptr) {
            continue;
        }
        结果.错误次数 += 槽.上下文->错误次数;
        结果.超时次数 += 槽.上下文->超时次数;
        if (结果.错误信息.empty() && !槽.上下文->首条错误.empty()) {
            结果.错误信息 = 槽.上下文->首条错误;
            结果.出错行号 = 解析行号(结果.错误信息);
        }
    }
}

}  // namespace

std::int32_t 解析行号(std::string_view 信息) {
    // 旧源 解析行号 :2622-2649：首个 ':' 之后的连续数字
    const std::size_t 冒号 = 信息.find(':');
    if (冒号 == std::string_view::npos) {
        return 0;
    }
    std::int32_t 值 = 0;
    for (std::size_t i = 冒号 + 1; i < 信息.size(); ++i) {
        const char 字符 = 信息[i];
        if (字符 < '0' || 字符 > '9') {
            break;
        }
        值 = 值 * 10 + (字符 - '0');
    }
    return 值;
}

bool Lua过滤搜索(const Lua搜索环境 &环境, std::string_view 脚本,
                 const std::vector<std::int32_t> &扫描源, std::vector<std::int32_t> &输出,
                 Lua搜索结果 &结果) {
    结果 = Lua搜索结果{};
    输出.clear();
    if (脚本.size() > 脚本长度上限) {
        结果.错误信息 = "Lua脚本过长(上限 64KB)";
        return false;
    }
    if (环境.宿主.库 == nullptr || 环境.宿主.名字池 == nullptr) {
        结果.错误信息 = "Lua环境未接通（库/名字池为空）";
        return false;
    }
    const std::size_t 源数 = 扫描源.size();
    if (源数 == 0) {
        结果.成功 = true;
        return true;
    }
    // 旧源 :2477 f.total=置输入总数(扫描源成员数)在类型筛选之前：类型筛选预过滤缩小了
    // 扫描源时，f.total 仍报原扫描源成员数（输入总数覆盖 由调用方传原值）。
    const std::int32_t 报告总数 = static_cast<std::int32_t>(
        环境.输入总数覆盖 != 0 ? 环境.输入总数覆盖 : 源数);

    // 旧源 :2209-2219：VM 按竞技场总槽数放大（TBB 工作线程索引可能大于传入线程数）
    std::size_t 槽数 = 环境.线程数 > 0 ? 环境.线程数 : 1;
    if (环境.池 != nullptr && 环境.池->已启动()) {
        槽数 = std::max(槽数, static_cast<std::size_t>(环境.池->取线程数()));
    }
    槽数 = std::max<std::size_t>(槽数, 1);

    std::vector<VM槽> 槽数组(槽数);
    bool 表达式模式 = false;
    for (std::size_t i = 0; i < 槽数; ++i) {
        std::string 错误;
        if (!创建并装配(环境, 槽数组[i], false, 错误)) {
            结果.错误信息 = 错误;
            汇总错误(槽数组, 结果);
            return false;
        }
        if (i == 0) {
            // 旧源 :2296-2331 首 VM 试编译定形态：先包装版，编译失败再原样（高级模式）
            std::string 表达式错误;
            std::string 高级错误;
            执行结果 探测;
            const std::string 包装 = 表达式包装(脚本);
            if (槽数组[0].虚拟机->载入文本(包装, "Lua过滤", 探测)) {
                表达式模式 = true;
            } else {
                表达式错误 = 探测.错误;
                if (!槽数组[0].虚拟机->载入文本(脚本, "Lua过滤", 探测)) {
                    结果.错误信息 =
                        "Lua脚本编译失败(表达式与高级模式均不成立) | 表达式: " + 表达式错误 +
                        " | 高级: " + 探测.错误;
                    结果.出错行号 = 解析行号(探测.错误);
                    return false;
                }
            }
            if (!顶层取过滤函数(槽数组[0], 高级错误)) {
                结果.错误信息 = 高级错误;
                结果.出错行号 = 解析行号(高级错误);
                汇总错误(槽数组, 结果);
                return false;
            }
        } else {
            std::string 槽错误;
            执行结果 载入结果;
            const std::string 包装 = 表达式包装(脚本);
            const std::string_view 待载入 = 表达式模式 ? std::string_view(包装) : 脚本;
            if (!槽数组[i].虚拟机->载入文本(待载入, "Lua过滤", 载入结果)) {
                结果.错误信息 = 载入结果.错误;
                结果.出错行号 = 解析行号(载入结果.错误);
                汇总错误(槽数组, 结果);
                return false;
            }
            if (!顶层取过滤函数(槽数组[i], 槽错误)) {
                结果.错误信息 = 槽错误;
                结果.出错行号 = 解析行号(槽错误);
                汇总错误(槽数组, 结果);
                return false;
            }
        }
        // 旧源 :2251-2270 上下文槽位初始化
        槽数组[i].上下文->当前ID = -1;
        槽数组[i].上下文->当前索引 = 0;
        槽数组[i].上下文->当前总数 = 报告总数;
    }

    std::vector<std::uint8_t> 命中(源数, 0);
    auto 处理单行 = [&](std::size_t 行) {
        std::size_t 槽号 = 0;
        if (槽数 > 1) {
            const int 竞技场槽 = tbb::this_task_arena::current_thread_index();
            槽号 = (竞技场槽 >= 0 && static_cast<std::size_t>(竞技场槽) < 槽数)
                       ? static_cast<std::size_t>(竞技场槽)
                       : 0;  // 防御：越界按 0 槽（旧源 置槽 同款越界防御）
        }
        Lua上下文 &上下文 = *槽数组[槽号].上下文;
        if ((行 % 取消检查间隔) == 0 && 已取消(上下文)) {
            return;
        }
        // 旧源 Lua搜索:1464：每 16383 个候选触发一次搜索过程事件；
        // 只有 -1 才停止丢弃本轮；1=XJS_SEARCH_PROCESS_STOP_KEEP 是预留值，等同 0 继续
        //（xunjieso.h:1223 公开契约，P1-23 口径——文件名/路径轨同款，Lua 轨不得单独收窄）。
        if (环境.过程通知 && (行 & (取消检查间隔 - 1)) == 0) {
            const int 过程动作 = 环境.过程通知(行, 扫描源[行]);
            if (过程动作 == -1) {
                if (环境.过程丢弃停止 != nullptr) *环境.过程丢弃停止 = true;
                if (环境.组 != nullptr) 环境.组->停止执行();
                return;
            }
        }
        绑定当前文件(上下文, 扫描源[行], static_cast<std::int32_t>(行));
        Lua虚拟机 &虚拟机 = *槽数组[槽号].虚拟机;
        lua_State *L = 虚拟机.状态();
        lua_pushvalue(L, 1);  // 过滤函数
        lua_pushvalue(L, 2);  // f 表
        执行结果 评估结果;
        if (!虚拟机.保护调用(1, 1, 评估结果, true)) {  // 每文件重置预算时钟（旧源 置槽 :2413）
            记录错误(上下文, 评估结果.错误);
            return;
        }
        const int 类型 = lua_type(L, -1);
        const bool 匹配 = (类型 == LUA_TBOOLEAN) ? (lua_toboolean(L, -1) != 0) : (类型 != LUA_TNIL);
        lua_pop(L, 1);
        if (匹配) {
            命中[行] = 1;
        }
    };

    if (环境.池 != nullptr && 环境.组 != nullptr) {
        平台::并行循环(*环境.池, *环境.组, 0, 源数, 处理单行);
    } else {
        for (std::size_t 行 = 0; 行 < 源数; ++行) {
            处理单行(行);
        }
    }

    // 输出保持扫描源顺序（旧源 多线程扫描 同序语义）
    输出.reserve(源数);
    for (std::size_t 行 = 0; 行 < 源数; ++行) {
        if (命中[行] != 0) {
            输出.push_back(扫描源[行]);
        }
    }
    汇总错误(槽数组, 结果);
    if (结果.错误次数 > 0) {
        // 过滤函数运行期抛错（调用不存在的方法、error() 等）不能当作“这条不匹配”吞掉：
        // 否则用户看到的是 0 条/少量结果，与真实无匹配无法区分。
        结果.成功 = false;
        if (结果.错误信息.empty()) 结果.错误信息 = "Lua过滤执行错误";
        return false;
    }
    结果.成功 = true;
    return true;
}

bool Lua执行搜索(const Lua搜索环境 &环境, std::string_view 脚本, std::vector<std::int32_t> &输出,
                Lua搜索结果 &结果) {
    结果 = Lua搜索结果{};
    输出.clear();
    if (脚本.size() > 脚本长度上限) {
        结果.错误信息 = "Lua脚本过长(上限 64KB)";
        return false;
    }
    if (环境.宿主.库 == nullptr) {
        结果.错误信息 = "Lua环境未接通（库为空）";
        return false;
    }
    VM槽 槽;
    std::string 错误;
    if (!创建并装配(环境, 槽, true, 错误)) {
        结果.错误信息 = 错误;
        return false;
    }
    执行结果 载入结果;
    if (!槽.虚拟机->载入文本(脚本, "Lua执行", 载入结果)) {
        结果.错误信息 = 载入结果.错误;
        结果.出错行号 = 解析行号(载入结果.错误);
        return false;
    }
    Lua虚拟机 &虚拟机 = *槽.虚拟机;
    lua_State *L = 虚拟机.状态();
    lua_pushvalue(L, 1);  // 1 号槽的顶层 chunk
    执行结果 运行结果;
    if (!虚拟机.保护调用(0, 1, 运行结果, true)) {
        结果.错误信息 = 运行结果.错误;
        结果.出错行号 = 解析行号(运行结果.错误);
        return false;
    }
    if (!lua_istable(L, -1)) {  // 无返回/返回非表 = 空结果（非错误）
        lua_pop(L, 1);
        结果.成功 = true;
        return true;
    }
    const int 表索引 = lua_gettop(L);
    const std::size_t 数量 = lua_rawlen(L, 表索引);
    const 存储::数据库内存 &库 = *环境.宿主.库;
    const std::size_t 槽位总数 = 库.槽数();
    算法::位图 位图(槽位总数, false);
    输出.reserve(数量);
    for (std::size_t i = 1; i <= 数量; ++i) {
        // 收集循环是纯 C 代码（VM 钩子不触发），显式取消检查（旧源 执行驱动 :2505；
        // P2-38：-4 收集每 65536 条节流一次）。
        if ((i & 65535u) == 0 && 已取消(*槽.上下文)) {
            break;
        }
        lua_pushinteger(L, static_cast<lua_Integer>(i));
        lua_rawget(L, 表索引);
        if (lua_isinteger(L, -1)) {
            const lua_Integer 值 = lua_tointeger(L, -1);
            if (值 >= 0 && static_cast<std::size_t>(值) < 槽位总数 &&
                有效行(库, static_cast<std::int32_t>(值)) &&
                !位图.取位(static_cast<std::size_t>(值))) {
                位图.置位(static_cast<std::size_t>(值), true);
                输出.push_back(static_cast<std::int32_t>(值));
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);  // 弹表，栈回到 [chunk]
    结果.错误次数 = 槽.上下文->错误次数;
    结果.超时次数 = 槽.上下文->超时次数;
    if (!槽.上下文->首条错误.empty()) {
        结果.错误信息 = 槽.上下文->首条错误;
        结果.出错行号 = 解析行号(结果.错误信息);
    }
    if (结果.错误次数 > 0) {
        // -4 执行模式同样不能把脚本运行期错误吞成“空/部分结果”。
        结果.成功 = false;
        if (结果.错误信息.empty()) 结果.错误信息 = "Lua执行错误";
        return false;
    }
    结果.成功 = true;
    return true;
}

bool Lua单文件过滤(const Lua搜索环境 &环境, std::string_view 脚本, std::int32_t ID,
                   bool &匹配, Lua搜索结果 *结果输出) {
    匹配 = false;
    Lua搜索结果 局部结果;
    Lua搜索结果 &结果 = 结果输出 != nullptr ? *结果输出 : 局部结果;
    结果 = Lua搜索结果{};
    if (脚本.size() > 脚本长度上限) {
        结果.错误信息 = "Lua脚本过长(上限 64KB)";
        return false;
    }
    if (环境.宿主.库 == nullptr || 环境.宿主.名字池 == nullptr) {
        结果.错误信息 = "Lua环境未接通（库/名字池为空）";
        return false;
    }
    if (!有效行(*环境.宿主.库, ID)) {  // 旧源 :3454-3457：无效行直接假
        结果.错误信息 = "Lua单文件评估: ID无效";
        return false;
    }

    VM槽 槽;
    std::string 错误;
    if (!创建并装配(环境, 槽, false, 错误)) {
        结果.错误信息 = 错误;
        return false;
    }

    // 旧源 :2296-2331：首 VM 试编译定形态——先包装版，失败再原样（高级模式）
    bool 表达式模式 = false;
    执行结果 探测;
    std::string 表达式错误;
    if (槽.虚拟机->载入文本(表达式包装(脚本), "Lua过滤", 探测)) {
        表达式模式 = true;
    } else {
        表达式错误 = 探测.错误;
        if (!槽.虚拟机->载入文本(脚本, "Lua过滤", 探测)) {
            结果.错误信息 = "Lua脚本编译失败(表达式与高级模式均不成立) | 表达式: " + 表达式错误 +
                            " | 高级: " + 探测.错误;
            结果.出错行号 = 解析行号(探测.错误);
            return false;
        }
    }
    (void)表达式模式;
    if (!顶层取过滤函数(槽, 错误)) {
        结果.错误信息 = 错误;
        结果.出错行号 = 解析行号(错误);
        return false;
    }

    // 旧源 :3461 单文件口径：输入总数 0，置槽索引 0
    槽.上下文->当前ID = -1;
    槽.上下文->当前索引 = 0;
    槽.上下文->当前总数 = 0;
    绑定当前文件(*槽.上下文, ID, 0);

    Lua虚拟机 &虚拟机 = *槽.虚拟机;
    lua_State *L = 虚拟机.状态();
    lua_pushvalue(L, 1);  // 过滤函数
    lua_pushvalue(L, 2);  // f 表
    执行结果 评估结果;
    if (!虚拟机.保护调用(1, 1, 评估结果, true)) {
        记录错误(*槽.上下文, 评估结果.错误);
        结果.错误信息 = 评估结果.错误;
        结果.出错行号 = 解析行号(评估结果.错误);
        结果.错误次数 = 槽.上下文->错误次数;
        结果.超时次数 = 槽.上下文->超时次数;
        return false;
    }
    const int 类型 = lua_type(L, -1);
    匹配 = (类型 == LUA_TBOOLEAN) ? (lua_toboolean(L, -1) != 0) : (类型 != LUA_TNIL);
    lua_pop(L, 1);
    结果.错误次数 = 槽.上下文->错误次数;
    结果.超时次数 = 槽.上下文->超时次数;
    if (!槽.上下文->首条错误.empty()) {
        // 旧源 评估 :2422 运行期错误按未命中（单文件路径也同样收敛为假）
        结果.错误信息 = 槽.上下文->首条错误;
        结果.出错行号 = 解析行号(结果.错误信息);
        return false;
    }
    结果.成功 = true;
    return true;
}

}  // namespace 迅捷搜::Lua脚本
