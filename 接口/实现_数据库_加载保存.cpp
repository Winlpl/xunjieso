// 接口/实现_数据库_加载保存.cpp
// 旧源：数据库:8859-8934（加载）、:8430/8859-8934（保存）。
// 从 3,900 行的 实现_数据库.cpp 按域拆出：本文件只负责 Load/Save 及其阶段计时/状态守卫/保存镜像。
// 跨 TU 内核（合并运行目录 / 开关可写 等）见 实现_数据库_内部.h；别名收尾见 引擎/别名维护.h。
#include "../xunjieso.h"
#include "../结果/结果对象.h"  // xjs_result 完整定义（内存明细逐结果对象需访问 对象.取内存明细）

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <exception>
#include <cstring>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cctype>
#include <chrono>
#include <limits>

#include "../存储/数据库镜像.h"
#include "../存储/行编码.h"
#include "../存储/别名表.h"
#include "../存储/文件属性压缩.h"
#include "../工具/时间戳.h"
#include "../工具/内存池.h"
#include "../公共/JSON读取.h"
#include "../平台/平台.h"


#include "../引擎/引擎对象.h"
#include "../索引/路径拼接.h"
#include "../索引/文件路径索引.h"
#include "../同步/重扫根路径.h"  // D-412：扫描根与监听根共用同一份“去尾斜杠”规范化
#include "../同步/排除目录匹配.h"  // 复用同一份“子树边界”判定，避免嵌套扫描根重复建监视
#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "../引擎/别名维护.h"

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;
using namespace 迅捷搜::接口::数据库内部;
using 迅捷搜::引擎::修复未解析别名;

// 旧源 xunjieso.h:168-170 的加载事件签名；回调由宿主在 Load 前注册。
using 加载完成回调 = void(XJS_CALL*)(void*, xjs_engine*, int);
using 加载失败回调 = void(XJS_CALL*)(void*, xjs_engine*, int, int, const char*);
using 加载开始回调 = void(XJS_CALL*)(void*, xjs_engine*);

// LOAD_START：同步加载在调用线程、执行加载前触发；异步加载在加载线程、执行加载前触发。
void 触发加载开始(xjs_engine* 引擎) {
    const auto 回调 = reinterpret_cast<加载开始回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_LOAD_START]));
    if (回调 == nullptr) return;
    回调(引擎->回调用户数据[XJS_EVENT_LOAD_START], 引擎);
}

// 旧源 xunjieso.h:126-127：LOAD_COMPLETE 是宿主把 g_dbReady 置位的唯一入口；
// 同步加载在调用线程触发，必须先解写锁再回调，宿主回调里会取文件数/建结果对象。
void 触发加载完成(xjs_engine* 引擎, int 文件数 = -1) {
    const auto 回调 = reinterpret_cast<加载完成回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_LOAD_COMPLETE]));
    if (回调 == nullptr) return;
    if (文件数 < 0) {
        文件数 = (引擎->数据库 != nullptr)
                     ? static_cast<int>(引擎->数据库->记录数量())
                     : 0;
    }
    回调(引擎->回调用户数据[XJS_EVENT_LOAD_COMPLETE], 引擎, 文件数);
}

// 异步加载失败：先于 LOAD_COMPLETE(fileCount=0) 触发，让宿主区分"空库成功"与"加载失败"。
// 在加载线程、解写锁后触发；errorText 指向线程错误码静态文本，只在回调期间有效。
void 触发加载失败(xjs_engine* 引擎, int 加载状态, int 错误码, const char* 错误文本) {
    const auto 回调 = reinterpret_cast<加载失败回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_LOAD_FAILED]));
    if (回调 != nullptr) {
        回调(引擎->回调用户数据[XJS_EVENT_LOAD_FAILED], 引擎, 加载状态, 错误码, 错误文本);
    }
}

// 加载/保存阶段作用域计时：索引 -1、统计表为空或关开关时零开销；析构时累加耗时与次数。
// 与旧源 数据库 的 性能统计类.开始计时 同一口径（作用域=一段阶段代码）。
class 阶段计时 {
 public:
    阶段计时(迅捷搜::工具::性能统计* 表, int 索引, bool 开关) {
        if (表 != nullptr && 索引 >= 0 && 开关) {
            m_计时.emplace(*表, 索引, true);
        }
    }
    void 停() { m_计时.reset(); }

 private:
    std::optional<迅捷搜::工具::性能统计::计时> m_计时;
};

迅捷搜::存储::数据库镜像 构造保存镜像(xjs_engine* 引擎) {
    using namespace 迅捷搜::存储;
    数据库镜像 镜像;
    const auto& 阶段 = 引擎->加载保存;
    迅捷搜::工具::性能统计* 统计表 = &引擎->加载保存统计表;
    const bool 统计开关 = 引擎->加载保存统计开关;
    // 旧源 数据库 保存_属性表镜像：排除目录回写属性表 + 附加数据/字段表镜像。
    阶段计时 属性表计时(统计表, 阶段.保存_属性表镜像, 统计开关);
    // 旧源 数据库:1798：保存前把内存排除目录整体镜像回属性表，防中途清空丢失。
    镜像排除目录(引擎);
    镜像.附加 = 引擎->附加数据;
    镜像.附加.置整数("别名字段开启", 引擎->别名字段开启 ? 1 : 0);
    // D-460：托管号游标随库落盘；无此键的旧库在加载端扫现存高 16 位为 0 的编号兜底恢复。
    镜像.附加.置整数(路径托管号下一个键,
                      static_cast<std::int64_t>(
                          引擎->数据库 != nullptr ? 引擎->数据库->路径托管号下一个() : 1));
    镜像.字段 = 引擎->数据库字段表;
    镜像.自定义字段 = 引擎->自定义字段;
    属性表计时.停();
    // 旧源 数据库 保存_整理文件名：名字池收缩/重排 + 行区名槽重映射 + 别名槽重映射。
    阶段计时 整理计时(统计表, 阶段.保存_整理文件名, 统计开关);
    镜像.名字 = 引擎->文件名池;
    // P0-19：旧源保存必调 数据库_整理文件名（收缩空洞 + 按文本降序重排 + 产出旧→新映射），
    // 再把行内 文件名索引 与别名溢出表按映射重写。这里整理的是镜像里的池副本，
    // 引擎自身的活池与名次（搜索热路径）完全不受影响。
    std::vector<std::int32_t> 名字映射;
    镜像.名字.整理(名字映射);
    const 字段* 名槽字段 = 镜像.字段.取(字段_文件名索引);
    const std::uint32_t 名槽偏移 = 名槽字段 != nullptr ? 名槽字段->偏移 : 0;
    const std::uint32_t 名槽长度 = 名槽字段 != nullptr ? 名槽字段->长度 : 4;
    const std::size_t 槽数 = 引擎->数据库->槽数();
    const std::uint32_t 行宽 = 引擎->数据库->行宽();
    // D-232：平铺行区一次分配（槽数 × 行宽），逐行 memcpy——旧 vector<vector> 是
    // 4.7M 个行对象 + 逐行堆块（≈113MB 头 + 碎片），save 峰值直接矮一截。
    镜像.行.assign(槽数 * static_cast<std::size_t>(行宽), std::uint8_t{0});
    镜像.行掩码.resize(槽数);
    镜像.行空.resize(槽数, std::uint8_t{0});
    const std::uint32_t 字段数 = static_cast<std::uint32_t>(引擎->数据库字段表.字段数());
    // B6（2026-12-07）：字段表已硬拒 > 最大字段数 的列，这里的钳位只是防御；
    // 口径统一走 字段表.h 的常量，不再各写 4 / 7。
    const std::uint32_t 可选位数 =
        字段数 > 迅捷搜::存储::必建字段数 ? 字段数 - 迅捷搜::存储::必建字段数 : 0;
    const std::uint32_t 掩码位 =
        可选位数 > 迅捷搜::存储::最大可选字段数 ? 迅捷搜::存储::最大可选字段数 : 可选位数;
    const std::uint8_t 全在位 = static_cast<std::uint8_t>((1u << 掩码位) - 1u);
    for (std::size_t ID = 0; ID < 槽数; ++ID) {
        const std::uint8_t* 行 = 引擎->数据库->取有效行地址(static_cast<std::int32_t>(ID));
        if (行 == nullptr) {
            镜像.行空[ID] = 1;
            镜像.行掩码[ID] = 0;
            continue;
        }
        std::uint8_t* 目标行 = 镜像.行.data() + ID * 行宽;
        std::memcpy(目标行, 行, 行宽);
        // 名字槽重映射：整理后旧槽 → 新槽。D12：原版 数据库:1723-1731 对有效行
        // 映射=-1（名槽指向已回收槽的脏库）**不写、行保留旧索引**（池重排后指向错名，
        // 原版明知如此仍保留——行不丢）；重构旧做法丢行，与原版不符。
        if (名槽字段 != nullptr) {
            const std::int32_t 旧名槽 = static_cast<std::int32_t>(
                迅捷搜::存储::读行字段(目标行, 名槽偏移, 名槽长度));
            std::int32_t 新名槽 = -1;
            if (旧名槽 >= 0 && static_cast<std::size_t>(旧名槽) < 名字映射.size()) {
                新名槽 = 名字映射[static_cast<std::size_t>(旧名槽)];
            }
            if (新名槽 >= 0) {
                迅捷搜::存储::写行字段(目标行, 名槽偏移, 名槽长度, 新名槽);
            }
            // 新名槽 < 0：不写（保留旧索引），行照常落盘（原版口径）
        }
        镜像.行掩码[ID] = 全在位;
    }
    // P0-5④/P0-19：别名表写「整理后的共享名字槽」，不再对每个 ID 新建一份文本
    // （旧实现会让每轮保存/加载引用净增，且同名别名散成多槽）。
    for (const auto& [ID, 旧别名槽] : 引擎->别名索引.全部条目()) {
        if (旧别名槽 < 0 || static_cast<std::size_t>(旧别名槽) >= 名字映射.size()) continue;
        const std::int32_t 新别名槽 = 名字映射[static_cast<std::size_t>(旧别名槽)];
        if (新别名槽 < 0) continue;
        镜像.别名.设置(ID, 新别名槽);
    }
    // 兜底：别名文本缓存里有、别名索引缺失的行（异常路径），按查重写入镜像池。
    for (const auto& [ID, 文本] : 引擎->别名表) {
        if (引擎->别名索引.含(ID)) continue;
        const std::int32_t 槽 = 镜像.名字.新建(文本);
        if (槽 >= 0) 镜像.别名.设置(ID, 槽);
    }
    整理计时.停();
    // [7] 默认查询顺序：未构建且允许落盘时，序列化内部会先补建再写紧凑 ID 数组；
    // 关闭落盘时仍写未落盘标记 0，加载端遇到标记 0 在当前字段/名字序上重建
    //（旧源 数据库:4622-4660）。
    阶段计时 默认查询计时(统计表, 阶段.保存_默认查询顺序, 统计开关);
    if (引擎->默认查询序 != nullptr) {
        // 引擎级开关（xjs_db_SetDefaultQuerySave / xjs_SetValue 13 号）是唯一事实源：
        // 保存前同步进默认查询序，序列化按它决定写 [7] 数组还是未落盘标记 0。
        引擎->默认查询序->置落盘(引擎->默认查询是否落盘.load(std::memory_order_relaxed));
        引擎->默认查询序->序列化(镜像.默认查询段);
    }
    默认查询计时.停();
    // [8] 文件编号索引三段（旧源 数据库:8433-8437）：保存必须从当前索引导出，
    // 否则下次 Load 只能拿到空 XJPX/XJSL/XJGR 段头，路径反查/SQL 路径窄化没有入口。
    阶段计时 文件索引计时(统计表, 阶段.保存_文件编号索引, 统计开关);
    if (引擎->索引 != nullptr) {
        if (!引擎->索引已重建) {
            引擎->索引->重建();
            引擎->索引已重建 = true;
        }
        if (!引擎->索引->导出(镜像.索引段)) {
            镜像.索引段.clear();  // 导出失败按空段头落盘，加载端会校验后重建
        }
    }
    文件索引计时.停();
    return 镜像;
}

// Load/Save 期间的数据库状态守卫：任何返回路径都恢复到进入前状态，
// 避免失败分支把引擎永久卡在 LOADING/SAVING（旧源 数据库:8859-8934 状态机）。
class 数据库状态守卫 {
 public:
    数据库状态守卫(xjs_engine* 引擎, int 新状态)
        : 引擎_(引擎), 旧状态_(引擎 != nullptr ? 引擎->数据库状态 : XJS_DB_STATE_IDLE) {
        if (引擎_ != nullptr) 引擎_->数据库状态 = 新状态;
    }
    ~数据库状态守卫() {
        if (引擎_ != nullptr) 引擎_->数据库状态 = 旧状态_;
    }
    数据库状态守卫(const 数据库状态守卫&) = delete;
    数据库状态守卫& operator=(const 数据库状态守卫&) = delete;

 private:
    xjs_engine* 引擎_;
    int 旧状态_;
};

// 旧源 数据库:8859-8934：版本/硬件码/字段表/行数据/名字池/别名段顺序校验。

int 执行加载(xjs_engine* engine, const char* path, bool 后台线程) {
    // 旧源 数据库:12689 加载_总耗时：根节点包住整个加载实现（含所有提前返回）。
    // 命名须与 加载保存统计表 登记顺序一致，索引由引擎构造时填好。
    迅捷搜::工具::性能统计* 统计表 = engine != nullptr ? &engine->加载保存统计表 : nullptr;
    const bool 统计开关 = engine != nullptr && engine->加载保存统计开关;
    std::optional<迅捷搜::工具::性能统计::计时> 总计时;
    if (统计表 != nullptr && engine->加载保存.加载_总耗时 >= 0 && 统计开关) {
        总计时.emplace(*统计表, engine->加载保存.加载_总耗时, true);
    }
    if (engine == nullptr) return XJS_LOAD_INVALID_ENGINE;
    if (path == nullptr || *path == '\0') {
        置错误码(XJS_ERROR_INVALID_ARG);
        return XJS_LOAD_EMPTY_PATH;
    }
    if (!后台线程 && engine->正在遍历) {
        置错误码(XJS_ERROR_SCANNING);
        return XJS_LOAD_SCANNING_OR_LOADING;
    }
    // 异步入口已把“加载中”置位；失败必须同样收口并回调 LOAD_COMPLETE(文件数=0)，
    // 否则宿主永远停在“正在加载中...”（旧源 xunjieso.h:126-127 的完成契约要求）。
    const auto 收口失败 = [&](int 状态, bool 持写锁) -> int {
        if (后台线程) {
            engine->正在遍历.store(false, std::memory_order_release);
            engine->加载中.store(false, std::memory_order_release);
        }
        if (持写锁) engine->锁.解写锁();
        // 同步加载失败由 xjs_db_Load 返回码表达；只有异步加载才需要 LOAD_FAILED 补偿事件。
        if (后台线程) {
            const int 错误码 = 迅捷搜::工具::取错误码();
            const char* 错误文本 = 错误码 != 0 ? 迅捷搜::工具::取错误文本(错误码) : "数据库加载失败";
            触发加载失败(engine, 状态, 错误码, 错误文本);
        }
        触发加载完成(engine, 0);
        return 状态;
    };
    std::error_code 错误;
    const std::filesystem::path 文件路径 = 路径从UTF8(path);
    if (!std::filesystem::exists(文件路径, 错误)) {
        置错误码(XJS_ERROR_DB_FILE_NOT_FOUND);
        return 收口失败(XJS_LOAD_FILE_NOT_FOUND, false);
    }
    // D-309：按用户硬约束去掉文件映射，改为顺序读入堆缓冲。缓冲只在加载期存活，
    // 解析完成即释放并做一次 归还空闲内存；不再把 DB 页挂在进程工作集里。
    std::ifstream 输入(文件路径, std::ios::binary | std::ios::ate);
    std::optional<迅捷搜::工具::性能统计::计时> 小库载入计时;
    if (!输入) {
        置错误码(XJS_ERROR_DB_LOAD_FAILED);
        return 收口失败(XJS_LOAD_OPEN_FAILED, false);
    }
    const std::streamoff 文件长 = 输入.tellg();
    if (文件长 <= 0) {
        置错误码(XJS_ERROR_DB_LOAD_FAILED);
        return 收口失败(XJS_LOAD_FIELDTABLE_CORRUPT, false);
    }
    // D-309：按用户硬约束不使用文件映射。大库不再整库读入一份堆缓冲，
    // 改由 数据库镜像 的流式加载按 8MB 窗口解码行区，尾段才进内存。
    const bool 流式加载 = 文件长 >= (64LL << 20);
    std::vector<std::uint8_t> 文件数据;
    std::span<const std::uint8_t> 字节;
    if (!流式加载) {
        // 小库整段读入属于 加载_文件载入（流式路径由存储层同名阶段计，不重复进入）。
        if (统计表 != nullptr && engine->加载保存.加载_文件载入 >= 0 && 统计开关) {
            小库载入计时.emplace(*统计表, engine->加载保存.加载_文件载入, true);
        }
        try {
            文件数据.resize(static_cast<std::size_t>(文件长));
        } catch (const std::exception&) {
            置错误码(XJS_ERROR_DB_LOAD_FAILED);
            return 收口失败(XJS_LOAD_OPEN_FAILED, false);
        }
        输入.seekg(0, std::ios::beg);
        输入.read(reinterpret_cast<char*>(文件数据.data()), 文件长);
        if (输入.gcount() != 文件长) {
            置错误码(XJS_ERROR_DB_LOAD_FAILED);
            return 收口失败(XJS_LOAD_OPEN_FAILED, false);
        }
        字节 = std::span<const std::uint8_t>(文件数据.data(), 文件数据.size());
        if (字节.empty()) {
            置错误码(XJS_ERROR_DB_LOAD_FAILED);
            return 收口失败(XJS_LOAD_FIELDTABLE_CORRUPT, false);
        }
    } else {
        输入.close();
    }
    if (!开关可写(engine, 后台线程)) {
        return 收口失败(engine->锁.当前线程持读锁() ? XJS_LOAD_BUSY : XJS_LOAD_WRITELOCK_FAILED,
                        false);
    }
    // 后台 Load 对宿主可见为“正在遍历/加载”：期间 GetFileCount、ScanPath、Save 都按原版契约失败。
    // 标志已由 xjs_db_Load 在启动线程前置位；同步 Load 不置位（保持旧行为）。
    数据库状态守卫 状态守卫(engine, XJS_DB_STATE_LOADING);
    using namespace 迅捷搜::存储;
    数据库镜像 镜像;
    std::string 原因;
    std::unique_ptr<数据库内存> 新库;
    小库载入计时.reset();
    // 旧源 数据库:8896：加载时用 取本机硬件码() 比对；取不到时 PAL 返回 "?" 哨兵。
    const std::string 本机硬件码 = 迅捷搜::平台::取机器标识();
    const int 文件载入索引 = 流式加载 ? engine->加载保存.加载_文件载入 : -1;
    const 加载状态 状态 = 流式加载
                                ? 加载镜像到数据库从文件(文件路径, 本机硬件码, 镜像, 新库, &原因,
                                                       迅捷搜::存储::加载计时点{
                                                           统计表, 文件载入索引,
                                                           engine->加载保存.加载_导入文件名,
                                                           统计开关})
                                : 加载镜像到数据库(字节, 本机硬件码, 镜像, 新库, &原因);
    // 镜像各段已拷进 镜像/新库；整库读缓冲到这里就可以还给分配器，
    // 避免它陪跑到 自动恢复同步/回调 阶段，抬高加载峰值。
    std::vector<std::uint8_t>().swap(文件数据);
    if (状态 != 加载状态::成功 || 新库 == nullptr) {
        置错误码(XJS_ERROR_DB_LOAD_FAILED);
        // D6：原版任何加载失败路径都先 数据库_清空(真,真,真)（数据库:8881/8899/8905/
        // 8912/8924 各失败分支同款）——现库被清空（GetFileCount=0）、字段表复位、默认查询
        // 顺序重置，宿主按契约重建索引；重构旧做法保留旧库可继续查询，与原版不符。
        // 同步线程持旧库引用：清库前先停（与成功路径的换库停线程同款；失败后由宿主
        // 重建/再扫描流程重新拉起）。
        迅捷搜::引擎::停止同步线程(engine);
        engine->文件名池.全部清空();
        engine->别名表.clear();
        engine->别名索引.全部清空();
        engine->别名字段开启 = false;
        engine->自定义字段.清空全部();
        迅捷搜::引擎::重建默认数据库(engine);  // 原版 m_数据库字段.清空 + 默认查询顺序重置
        镜像排除目录(engine);                  // 原版：清库清附加数据，排除目录镜像立即写回
        return 收口失败(static_cast<int>(状态), true);
    }
    // 字段表已由加载端按规范宽度精确校验，直接采用当前布局，不再做历史宽度迁移。
    阶段计时 字段计时(统计表, engine->加载保存.加载_刷新字段索引, 统计开关);
    engine->数据库字段表 = 镜像.字段;
    // 旧源 数据库:382/1669-1698：加载回来的字段表就是当前注册集合，
    // 下次 ScanPath/Clear 重建行宽时按它继续（不需要用户重新 AddField）。
    engine->可选字段注册.clear();
    for (const auto& 项 : engine->数据库字段表.字段列表()) {
        for (const auto 候选 : 可选字段列表()) {
            if (项.名称 == 候选 && 项.名称 != "别名") {
                engine->可选字段注册.push_back(项.名称);
                break;
            }
        }
    }
    字段计时.停();
    engine->文件名池 = std::move(镜像.名字);
    engine->别名表.clear();
    engine->别名索引.全部清空();
    for (const auto& 项 : 镜像.别名.全部条目()) {
        const std::string_view 文本 = engine->文件名池.取文本(static_cast<std::size_t>(项.second));
        if (!文本.empty()) {
            engine->别名表[项.first] = std::string(文本);
            engine->别名索引.设置(项.first, 项.second);
        }
    }
    engine->附加数据 = std::move(镜像.附加);
    engine->自定义字段 = std::move(镜像.自定义字段);
    阶段计时 排除目录计时(统计表, engine->加载保存.加载_排除目录恢复, 统计开关);
    从属性表恢复排除目录(engine);
    排除目录计时.停();
    engine->别名字段开启 = engine->附加数据.取整数("别名字段开启", 0) != 0;
    // 同步更新器/消费者持有旧数据库引用；整体换库前必须先停线程并销毁，换库后按原运行态重启。
    迅捷搜::引擎::停止同步线程(engine);
    engine->数据库 = std::move(新库);
    if (engine->数据库 != nullptr) {
        const std::int64_t 记录游标 = engine->附加数据.取整数(路径托管号下一个键, 0);
        if (记录游标 >= 1 &&
            static_cast<std::uint64_t>(记录游标) <= 路径托管号上限 + 1) {
            engine->数据库->设置路径托管号下一个(static_cast<std::uint64_t>(记录游标));
        } else {
            // 旧库没有持久化游标：扫描已有托管号（高 16 位为 0 的旧 CRC64 编号也算现存编号），
            // 新分配严格大于现存最大值，避免与旧行撞号。
            const std::size_t 槽数 = engine->数据库->槽数();
            for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
                const std::int32_t ID = static_cast<std::int32_t>(序号);
                if (engine->数据库->取有效行地址(ID) == nullptr) continue;
                engine->数据库->观察已有路径托管号(engine->数据库->取文件编号(ID));
            }
        }
    }
    // 加载回来的旧库可能带着历史版本写下的 type_code=0/1（默认 Filter.json 当年没有
    // ts/md 等后缀）。分类胶囊按 type_code 过滤、顶部筛选按扩展名表，两者会因此对不上。
    // 这里按当前筛选配置统一重算一次（只改变化行；5M 行约几十毫秒），保证加载后口径一致。
    迅捷搜::引擎::按筛选配置重算文件类型(engine);
    迅捷搜::引擎::重建搜索资源(engine);
    // 旧源 数据库:2013 / v2.1 [目录编号索引 XJPX][父目录子链 XJSL][根表 XJGR]：
    // 加载成功即直恢复，免去首查时 文件编号_排序 全量重建（4.7M 行约 200ms）。
    // 导入失败/段缺失时目录索引转惰性重建（见下），根表/子链立即补建。
    if (engine->索引 != nullptr && !镜像.索引段.empty()) {
        阶段计时 索引计时(统计表, engine->加载保存.加载_文件编号索引, 统计开关);
        const std::ptrdiff_t 索引消费 =
            engine->索引->导入(镜像.索引段.data(), 镜像.索引段.size());
        if (索引消费 > 0 &&
            static_cast<std::size_t>(索引消费) == 镜像.索引段.size()) {
            engine->索引已重建 = true;
            // 旧库/空索引段可能三段头合法但 XJGR/XJSL 表项为空：路径反查、SQL 路径窄化、
            // 评分子树都要根表/子链，此时按行一趟补建（目录索引仍用导入结果，不重扫目录）。
            if (engine->数据库 != nullptr && engine->数据库->槽数() > 0 &&
                (engine->索引->根表().成员数() == 0 || engine->索引->子链().槽总数() == 0)) {
                engine->索引->重建根表与子链();
            }
        }
        索引计时.停();
    }
    // 索引段缺失/导入失败：目录编号索引改惰性重建（首次同步映射访问或保存导出时补建）。
    // 根表/子链是路径反查与同步父链的必需入口，仍在这里用 13ms 级一趟扫描补建；
    // 目录索引单独重建要扫 6M 行约 400ms，不再占用 Load 回调。
    if (engine->索引 != nullptr && !engine->索引已重建) {
        阶段计时 排序计时(统计表, engine->加载保存.加载_文件编号排序, 统计开关);
        engine->索引->目录索引().标记惰性重建();
        if (engine->数据库 != nullptr && engine->数据库->槽数() > 0) {
            engine->索引->重建根表与子链();
        }
        排序计时.停();
        engine->索引已重建 = true;
    }
    // 旧库/旧克隆库可能把 desktop.ini 的原始资源引用串（@...dll,-id）直接落进别名段。
    // 原版 w_文件_取别名 解析失败返回空，绝不保留 @ 原串；这里只清理“确定未解析”的 @ 别名，
    // 再按 desktop.ini 重算（能解析的写入本地化文本，资源缺失的保持无别名）。
    // 只动 @ 开头项，避免误删用户 API/路径别名管理器写入的正常别名。
    修复未解析别名(engine);
    // [7] 默认查询顺序随库加载：落盘段存在时直接反序列化，段缺失/损坏才在当前
    // 字段/名字序上重建。启动后第一次 Query 就依赖它，不再保留惰性构建窗口。
    if (engine->默认查询序 != nullptr) {
        阶段计时 默认序计时(统计表, engine->加载保存.加载_默认查询顺序, 统计开关);
        if (!镜像.默认查询段.empty()) {
            const std::int64_t 消费 =
                engine->默认查询序->反序列化(镜像.默认查询段.data(), 镜像.默认查询段.size());
            if (消费 >= 0 &&
                static_cast<std::size_t>(消费) == 镜像.默认查询段.size()) {
            } else {
                默认序计时.停();
                阶段计时 重置计时(统计表, engine->加载保存.加载_重置默认查询, 统计开关);
                engine->默认查询序->刷新();
            }
        } else {
            默认序计时.停();
            阶段计时 重置计时(统计表, engine->加载保存.加载_重置默认查询, 统计开关);
            engine->默认查询序->刷新();
        }
        std::vector<std::uint8_t>().swap(镜像.默认查询段);
    }
    // D-330：加载/重建默认序后，归并用的 19MB 旧数组会以"暂存容量"驻留（内存明细里
    // 默认查询序 42MB = m_ID 21MB + m_暂存 21MB）。启动时还没有同步风暴，必须立即归还；
    // 空闲归还 带 5 秒判闲，宿主加载完马上打开内存面板会仍看到 20MB 暂存。
    if (engine->默认查询序 != nullptr) {
        engine->默认查询序->加载后归还暂存();
    }
    // 加载落盘库后一律走“自动恢复”：从属性表盘符数组恢复监视、补建索引、回放 USN。
    // 不能因为数据库里“同步原运行”为真就直接启动同步线程——此时引擎内存里的
    // 同步监控盘还是空的，启动线程会一个盘都不监听（GUI 实测：加载 4.7M 行后
    // 新建文件搜索结果不增）。旧源 文件同步更新:582-608 也是加载后按盘符数组恢复。
    // D-325：恢复监视在【加载路径内同步】做断点校验——任一盘 journal 重建/覆盖
    // （原版 置开始USN 失败）→ 引擎侧已 清库+同步恢复失败+错误码(数据库加载失败)，
    // 这里按原版口径以失败收口（完成回调 行数=0），宿主按契约重建索引。
    // 原版窗口出现后约 8 秒才起后台同步；同步启动会让 USN 回放队列在宿主首屏阶段
    // 多驻留约 20MB。延迟到首屏稳定后再恢复，搜索用已加载的库照常工作。
    迅捷搜::引擎::安排延迟自动恢复同步(engine);
    engine->数据库状态 = XJS_DB_STATE_IDLE;
    迅捷搜::引擎::加载完成后补拉监听(engine);
    // 加载期的大量临时镜像/解压缓冲释放后，主动把分配器空闲页还给系统（Linux/macOS 生效，
    // Windows 的 UCRT 堆无公开 trim 接口，为空操作），避免下一次大查询叠加已释放的保留页。
    迅捷搜::平台::内存::归还空闲内存();
    if (后台线程) {
        engine->正在遍历.store(false, std::memory_order_release);
        // 先清“加载中”再回调：回调内 GetEngineState 已经看到 IDLE/新库就绪，而不是仍在 LOADING。
        engine->加载中.store(false, std::memory_order_release);
    }
    // 旧源 数据库:1963：加载成功才更新默认库路径（供 Save(空) 落回）。
    {
        std::lock_guard<std::mutex> 路径锁(engine->数据库路径锁);
        engine->数据库路径 = 合并运行目录(path);
    }
    // D-329：加载后按空行哨兵重建空ID复用队列，挡住"删除洞不复用 → 槽数永久膨胀"。
    if (engine->数据库 != nullptr) {
        engine->数据库->重建空ID队列();
        // B：加载收口把"整页都是空行"的页整页归还系统（无损：页内行仍在 ID 空间，
        // 读按空行、写时按需重新提交；保存镜像按空行编码，落盘字节不变）。
        // 只在加载末尾做一次最小版，运行期不挂空闲节流（后续要不要扩由实测决定）。
        // 归还页数/字节由内存报告的"已归还"一项体现，这里不额外记账。
        (void)engine->数据库->归还全空页();
    }
    // D-330：加载收口前再强制归还一次默认序暂存——自动恢复/回放可能已重新触发归并，
    // 这里释放后宿主首屏峰值不再多背 21MB（后续真有插入按需重新分配）。
    if (engine->默认查询序 != nullptr) {
        engine->默认查询序->加载后归还暂存();
    }
    // D-331：旧库名字段带空洞/导入失败回退重建时，槽表与特征表会残留 2 倍容量。
    // 收口按实际槽数归还，实测 3,488,006 → 1,739,005 槽省 28MB；磁盘格式不动。
    // 必须在写锁内、触发加载完成之前做完，不能让宿主搜索线程看到正在搬家的槽表。
    engine->文件名池.加载后收缩容量();
    engine->锁.解写锁();
    触发加载完成(engine);
    {
        std::size_t 槽数 = 0, 槽容量 = 0, 文本容量 = 0, 特征容量 = 0, 排序容量 = 0,
                    空闲容量 = 0, 哈希容量 = 0;
        engine->文件名池.诊断容量(槽数, 槽容量, 文本容量, 特征容量, 排序容量, 空闲容量,
                                  哈希容量);
    }
    // D-331：旧库名字段带空洞/导入失败回退重建时，槽表与特征表会残留 2 倍容量。
    // 收口按实际槽数归还，实测 3,488,006 → 1,739,005 槽省 28MB；磁盘格式不动。
    if (engine->索引) {
    }
    return XJS_LOAD_OK;
}

}  // namespace

XJS_API int XJS_CALL xjs_db_Load(xjs_engine* engine, const char* path, BOOL async) {
    if (engine == nullptr) return XJS_LOAD_INVALID_ENGINE;
    // D-474：引擎内部线程（搜索/加载/扫描/同步/图标等回调线程）内禁止发起/重入加载。
    if (迅捷搜::接口::线程门禁::拒内部线程()) return XJS_LOAD_THREAD_FORBIDDEN;
    // D-475：宿主回调持引擎读/写锁期间禁止加载（同步加载进 开关可写 自锁；异步加载也会
    // 在持锁回调内改引擎状态并让加载线程与外层锁互等）。与内部线程门禁同码返回 -7 并置 73。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) return XJS_LOAD_THREAD_FORBIDDEN;
    // P2-31 / API:1489-1516：先查遍历/加载中(-4)，再查路径空(-2)。
    if (engine->正在遍历.load(std::memory_order_acquire) ||
        engine->加载中.load(std::memory_order_acquire)) {
        置错误码(XJS_ERROR_SCANNING);
        return XJS_LOAD_SCANNING_OR_LOADING;
    }
    if (path == nullptr || *path == '\0') {
        置错误码(XJS_ERROR_INVALID_ARG);
        return XJS_LOAD_EMPTY_PATH;
    }
    // P2-31：相对路径先按运行目录合并，后续加载/保存共用同一绝对路径。
    std::string 加载路径 = 合并运行目录(path);
    if (!async) {
        try {
            触发加载开始(engine);
            const int 结果 = 执行加载(engine, 加载路径.c_str(), false);
            return 结果;
        } catch (const std::exception&) {
            置错误码(XJS_ERROR_DB_LOAD_FAILED);
            return XJS_LOAD_OPEN_FAILED;
        } catch (...) {
            置错误码(XJS_ERROR_DB_LOAD_FAILED);
            return XJS_LOAD_OPEN_FAILED;
        }
    }
    // 旧源 xunjieso.h:555-569：异步加载立即返回 XJS_LOAD_OK，真实成败见 LOAD_COMPLETE 回调。
    if (engine->正在遍历.load(std::memory_order_acquire) ||
        engine->加载中.load(std::memory_order_acquire)) {
        置错误码(XJS_ERROR_SCANNING);
        return XJS_LOAD_SCANNING_OR_LOADING;
    }
    std::error_code 错误;
    bool 文件存在 = false;
    try {
        文件存在 = std::filesystem::exists(路径从UTF8(加载路径), 错误);
    } catch (const std::exception&) {
        // 非法 UTF-8/编码不匹配的路径不能把 C++ 异常抛过 C ABI（宿主会直接 terminate）。
        置错误码(XJS_ERROR_INVALID_ARG);
        return XJS_LOAD_OPEN_FAILED;
    }
    if (!文件存在) {
        置错误码(XJS_ERROR_DB_FILE_NOT_FOUND);
        return XJS_LOAD_FILE_NOT_FOUND;
    }
    std::string 路径文本 = 加载路径;
    {
        std::lock_guard<std::mutex> 锁(engine->加载线程锁);
        if (engine->加载中.load(std::memory_order_acquire)) {
            置错误码(XJS_ERROR_SCANNING);
            return XJS_LOAD_SCANNING_OR_LOADING;
        }
        // 上一轮后台加载已结束：join 掉句柄，避免重复 std::thread::operator=
        if (engine->加载线程.joinable()) engine->加载线程.join();
        engine->加载中.store(true, std::memory_order_release);
        // 契约 xunjieso.h:555-557：Load 期间 IsScanning 必须为 TRUE；后台线程持写锁时不置位也可，
        // 但启动后到拿锁前有窗口，所以入口先置位、由 执行加载 在回调前清位。
        engine->正在遍历.store(true, std::memory_order_release);
        try {
            engine->加载线程 = std::thread([engine, 路径文本 = std::move(路径文本)]() mutable {
                迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_LOAD);
                try {
                    触发加载开始(engine);
                    执行加载(engine, 路径文本.c_str(), true);
                } catch (...) {
                    // 后台线程不能让异常逃逸；状态由 执行加载 的守卫/末尾收口。
                }
                engine->加载中.store(false, std::memory_order_release);
            });
        } catch (...) {
            engine->正在遍历.store(false, std::memory_order_release);
            engine->加载中.store(false, std::memory_order_release);
            置错误码(XJS_ERROR_DB_LOAD_FAILED);
            return XJS_LOAD_OPEN_FAILED;
        }
    }
    return XJS_LOAD_OK;
}

// 旧源 数据库:8430/8859-8934：保存九段镜像；保存期间持写锁。
XJS_API BOOL XJS_CALL xjs_db_Save(xjs_engine* engine, const char* path) {
    if (engine == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    // D-474：引擎内部线程内禁止保存（会 join 搜索线程 / 自锁写锁）。
    if (迅捷搜::接口::线程门禁::拒内部线程()) {
        return FALSE;
    }
    // D-475：宿主回调持引擎读/写锁期间禁止保存（先于取消/join 搜索检查，读锁回调内
    // 加写锁会自锁，写锁回调内 join 搜索线程会与等待读锁的搜索线程互等）。
    if (迅捷搜::接口::线程门禁::拒持引擎锁(engine)) {
        return FALSE;
    }
    // P2-31 / 数据库:1774：空路径走库自身记录的默认路径；相对路径按运行目录合并。
    std::string 目标路径;
    if (path != nullptr && *path != '\0') {
        目标路径 = 合并运行目录(path);
    } else {
        std::lock_guard<std::mutex> 路径锁(engine->数据库路径锁);
        目标路径 = engine->数据库路径;
    }
    if (目标路径.empty()) {
        置错误码(XJS_ERROR_DB_SAVE_FAILED);  // 与旧源“未指定保存路径”口径一致
        return FALSE;
    }
    // 旧源 数据库:12726 保存_总耗时：根节点包住整个保存实现（含所有提前返回）。
    const auto& 阶段 = engine->加载保存;
    迅捷搜::工具::性能统计* 统计表 = &engine->加载保存统计表;
    const bool 统计开关 = engine->加载保存统计开关;
    阶段计时 总计时(统计表, 阶段.保存_总耗时, 统计开关);
    // 旧源 保存_等待写锁：从入口等到拿到写锁（含放弃当前搜索/等遍历线程放锁）。
    阶段计时 等待计时(统计表, 阶段.保存_等待写锁, 统计开关);
    // 退出保存不能等一轮正在读文件正文的搜索自然跑完：旧实现 加写锁(0) 会无限等，
    // 宿主退出就卡死（用户现场“退出进程一直不结束/数据库保存失败”）。
    // 先放弃当前搜索并 join，让搜索线程释放读锁，再落盘。
    if (engine->正在搜索.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> 搜索锁(engine->搜索线程锁);
        if (engine->当前搜索对象 != nullptr) {
            if (engine->当前搜索任务) {
                engine->当前搜索任务->已放弃.store(true, std::memory_order_relaxed);
            }
            if (engine->搜索任务组) {
                engine->搜索任务组->停止执行();
            }
            if (engine->搜索线程.joinable() &&
                engine->搜索线程.get_id() != std::this_thread::get_id()) {
                engine->搜索线程.join();
            }
            engine->当前搜索对象 = nullptr;
            engine->正在搜索.store(false, std::memory_order_relaxed);
        }
    }
    // 保存期间持有写锁（头文件契约）：遍历/加载仍在进行时不能直接失败，否则宿主
    // 退出时保存会弹“数据库保存失败”。这里忽略“正在遍历”标志，交给 加写锁(0)
    // 等待遍历线程释放写锁，再在库状态稳定后落盘。
    if (!公开写闸(engine, true)) {
        return FALSE;
    }
    等待计时.停();
    数据库状态守卫 状态守卫(engine, XJS_DB_STATE_SAVING);
    bool 成功 = false;
    std::string 原因;
    try {
        const auto 镜像 = 构造保存镜像(engine);
        std::vector<std::uint8_t> 字节;
        const double 保存时间 = 迅捷搜::工具::时间戳到OLE日期(
            static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970, 0);
        // 旧源 数据库:9003-9005：保存时绑定本机硬件码，库被拷到别的电脑后加载会被拒。
        const std::string 本机硬件码 = 迅捷搜::平台::取机器标识();
        const bool 序列化成功 = 迅捷搜::存储::保存镜像(
            镜像, 本机硬件码, 保存时间, 字节, &原因,
            迅捷搜::存储::保存计时点{统计表, 阶段.保存_行区写出, 阶段.保存_文件名blob,
                                     统计开关});
        if (序列化成功) {
            // 旧源 数据库:8859-8934 的保存契约是“同卷临时文件 + 成功后替换”，
            // 不能直接 std::ofstream(path, trunc) 覆盖正式库：中途失败会把旧库截断，
            // 且 Windows 下目标仍被映射/占用时直接写会留下半截文件。
            阶段计时 落盘计时(统计表, 阶段.保存_落盘, 统计开关);
            auto 落盘器 = 迅捷搜::平台::创建原子落盘器();
            std::string 落盘错误;
            auto 写出 = (落盘器 != nullptr)
                            ? 落盘器->开始(目标路径, &落盘错误)
                            : nullptr;
            if (写出 != nullptr && 写出->写(字节.data(), 字节.size()) &&
                写出->提交(&落盘错误)) {
                成功 = true;
            }
            if (!成功) 原因 = std::move(落盘错误);
        }
    } catch (const std::exception& 异常) {
        原因 = 异常.what();
    } catch (...) {
        原因 = "未知异常";
    }
    if (!成功) 置错误码(XJS_ERROR_DB_SAVE_FAILED);
    engine->锁.解写锁();
    return 成功 ? TRUE : FALSE;
}

