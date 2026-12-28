// 接口/实现_数据库_扫描_执行.cpp
// ScanPath 的持锁生命周期：同步暂停/重启、建库/增量删旧、遍历、后处理与事件收尾。
#include "../xunjieso.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../索引/文件路径索引.h"
#include "../平台/平台.h"
#include "../同步/重扫根路径.h"
#include "../同步/排除目录匹配.h"
#include "../工具/时间戳.h"
#include "../引擎/引擎对象.h"
#include "../引擎/别名维护.h"
#include "../引擎/根指纹记录.h"
#include "实现_数据库_内部.h"

namespace 迅捷搜::接口::数据库内部 {
namespace {

using 迅捷搜::引擎::应用别名来源;
using 迅捷搜::引擎::应用路径别名;

constexpr int 枚举终止_用户 = XJS_ENUM_TERMINATE_USER;  // 0

// 旧源 快速访问:26-66：Recent\*.lnk 指向的目标文件 +5 分（短整数上限 XJS_RATING_MAX）。
// 扫描入库后统一应用一次；文件评分字段未开启时 置文件评分 内部直接空操作。
void 应用快速访问评分(xjs_engine* 引擎) {
    if (引擎 == nullptr || 引擎->活动评分器 == nullptr || 引擎->索引 == nullptr ||
        引擎->数据库 == nullptr || !引擎->数据库->有文件评分字段()) {
        return;
    }
    引擎->活动评分器->刷新();
    const auto 目标列表 = 引擎->活动评分器->取最近目标路径();
    for (const std::string& 目标路径 : 目标列表) {
        const std::int32_t ID =
            迅捷搜::索引::取文件路径ID(*引擎->数据库, 引擎->文件名池, 引擎->索引->根表(),
                                      引擎->索引->子链(), 目标路径);
        if (ID < 0 || 引擎->数据库->取有效行地址(ID) == nullptr) {
            continue;
        }
        constexpr std::int64_t 加分 = 5;
        constexpr std::int64_t 上限 = 32767;
        const std::int64_t 旧分 = 引擎->数据库->取文件评分(ID);
        const std::int64_t 新分 = (旧分 >= 上限 - 加分) ? 上限 : 旧分 + 加分;
        引擎->数据库->置文件评分(ID, 新分);
    }
}
}  // namespace

bool 扫描路径_执行(xjs_engine* engine, const std::vector<std::filesystem::path>& 根列表, bool 异步,
                    bool 清空原有数据) {
    if (!异步) {
        if (!开关可写(engine)) return false;
    } else if (!engine->锁.加写锁(0)) {
        engine->遍历进度.store(-1.0, std::memory_order_relaxed);
        engine->正在遍历.store(false, std::memory_order_release);
        engine->数据库状态 = XJS_DB_STATE_IDLE;
        return false;
    }
    engine->数据库状态 = XJS_DB_STATE_SCANNING;
    engine->正在遍历.store(true, std::memory_order_relaxed);
    if (!异步) engine->停止遍历请求.store(false, std::memory_order_relaxed);
    engine->遍历进度.store(0.0, std::memory_order_relaxed);
    engine->本次遍历用MFT = false;
    engine->本次遍历有卷根 = false;
    engine->本次遍历有非卷根 = false;
    // 含卷根的所有读取点都在 _WIN32 的扫描期同步分支里；POSIX 没有卷根概念，
    // 标 maybe_unused 让两平台都零警告（Windows 侧仍正常读取）。
    [[maybe_unused]] bool 含卷根 = false;
    for (const auto& 根 : 根列表) {
        if (是卷根路径(根)) { 含卷根 = true; break; }
    }
    // AddField 只登记可选字段；行宽/偏移必须在真正建表（遍历）时按注册重建，
    // 旧源 数据库:1669-1698 的“下次遍历生效”即此处。已有同步线程持旧库引用，
    // 换库前先停；扫描期间重新启动监听（消费暂停），把「遍历过程中新建/改名/删除」
    // 排进队列，扫描结束再恢复消费，避免 MFT 快照与实时更新之间出现空窗。
    bool 同步待重启 = engine->同步运行.load(std::memory_order_acquire);
    if (同步待重启) {
        迅捷搜::引擎::停止同步线程(engine);
        engine->同步运行.store(false, std::memory_order_release);
    }
    const bool 扫描前同步暂停 = engine->同步暂停.load(std::memory_order_acquire);
    bool 扫描期同步 = false;
    // D-412/D-413：文件夹索引的扫描根就是监听根，监听必须在删旧行/遍历之前启动。
    // POSIX 走 inotify 目录树，Windows 走 ReadDirectoryChangesW 目录监听；扫描期间
    // 消费者保持暂停，新建/删除/重命名全部留在队列，遍历结束解锁后才消费——
    // 否则“扫描已经走过的目录”里发生的增删会被永久漏掉（扫描快照补不回来）。
    // 老监控根也一并先启动：扫描别的根时它们同样不能出现监听空窗。
    if (engine->同步自动启动.load(std::memory_order_acquire)) {
        std::vector<std::string> 候选根;
        if (!清空原有数据) {
            for (const auto& 根 : 根列表) {
                const std::string 文本 = 路径转UTF8(根.lexically_normal());
                // 只登记显式文件夹根：Windows 拒绝卷根（下方沿用原有 USN 扫描期路径）；
                // POSIX 只收绝对路径；两边都由平台层规范并校验。
                std::string 规范;
                if (!迅捷搜::平台::规范文件夹监听根(文本, 规范)) continue;
                迅捷搜::平台::基础文件信息 信息{};
                if (!迅捷搜::平台::读取基础文件信息(规范, 信息) || !信息.是目录) {
                    continue;  // 不存在的根交给扫描报错，不登记一个必然失败的监视
                }
                // 设置页可对“已关闭自动同步”的盘单独重扫补洞；补索引不等于重新开启监听。
                if (!盘符自动同步已开(engine, 规范)) continue;
                候选根.push_back(规范);
            }
        }
        std::vector<std::string> 本次新增根;
        bool 需要扫描期同步 = 同步待重启;
        {
            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
            std::vector<std::string> 既有根;
            既有根.reserve(engine->同步监控盘.size() + 候选根.size());
            for (const auto& 根 : engine->同步监控盘) {
                既有根.push_back(根);
            }
            // 同一次扫描同时含卷根与同盘文件夹根时，由卷根独占该盘监听（避免目录监听抢先登记）。
            std::vector<std::string> 本次卷根键;
            for (const auto& 根 : 根列表) {
                if (!是卷根路径(根)) continue;
                const std::string 文本 = 路径转UTF8(根);
                if (文本.empty() ||
                    !std::isalpha(static_cast<unsigned char>(文本.front()))) {
                    continue;
                }
                std::string 卷键(1, static_cast<char>(
                    std::toupper(static_cast<unsigned char>(文本.front()))));
                卷键.push_back(':');
                if (盘符自动同步已开(engine, 卷键)) 本次卷根键.push_back(卷键);
            }
            for (const auto& 根 : 候选根) {
                // 已有监听根已经覆盖这个子树（含完全相等）就不再重复建监视：
                // 同一目录挂两份 watch 会产生双份事件，子根反复扫描还会白吃配额。
                if (迅捷搜::同步::排除目录路径命中(既有根, 根)) {
                    continue;
                }
                std::string 冲突键;
                if (迅捷搜::引擎::同步监听键_冲突已持锁(engine->同步监控盘, 根, 冲突键)) {
                    continue;
                }
                bool 被同盘卷根覆盖 = false;
                for (const auto& 卷键 : 本次卷根键) {
                    if (迅捷搜::平台::监听键模式冲突(卷键, 根)) {
                        被同盘卷根覆盖 = true;
                        break;
                    }
                }
                if (被同盘卷根覆盖) continue;
                if (engine->同步监控盘.insert(根).second) {
                    本次新增根.push_back(根);
                    既有根.push_back(根);
                }
            }
            需要扫描期同步 = 需要扫描期同步 || !engine->同步监控盘.empty();
        }
        // 记录先落盘、监听后启动：暂停期间停监听会等监听线程退出，而监听线程可能正被
        // API 队列背压挡住（消费者暂停不排水），顺序反过来会互等到背压超时。
        std::vector<std::string> 已登记根;
        for (const auto& 根 : 本次新增根) {
            if (迅捷搜::引擎::盘符记录_确保(engine, 根)) {
                已登记根.push_back(根);
            } else {
                std::lock_guard<std::mutex> 锁(engine->同步状态锁);
                engine->同步监控盘.erase(根);
            }
        }
        if (需要扫描期同步) {
            engine->同步暂停.store(true, std::memory_order_release);
            engine->同步运行.store(true, std::memory_order_release);
            扫描期同步 = 迅捷搜::引擎::启动同步线程(engine);
            if (扫描期同步) {
                for (const auto& 根 : 已登记根) {
                    if (!迅捷搜::引擎::添加指定盘监听(engine, 根)) {
                        // 监听建不起来（不存在/无权限/inotify 配额/目录打开失败）：撤登记，别让自动恢复每次重试。
                        {
                            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
                            engine->同步监控盘.erase(根);
                        }
                        (void)迅捷搜::引擎::盘符记录_删除(engine, 根);
                    }
                }
            } else {
                for (const auto& 根 : 已登记根) {
                    std::lock_guard<std::mutex> 锁(engine->同步状态锁);
                    engine->同步监控盘.erase(根);
                }
                for (const auto& 根 : 已登记根) {
                    (void)迅捷搜::引擎::盘符记录_删除(engine, 根);
                }
                engine->同步运行.store(false, std::memory_order_release);
                engine->同步暂停.store(扫描前同步暂停, std::memory_order_release);
            }
        }
    }
    if (清空原有数据) {
        if (!迅捷搜::引擎::字段布局匹配注册(engine)) {
            迅捷搜::引擎::按注册字段重建数据库(engine);
        } else {
            engine->数据库->释放全部区块();
        }
        engine->文件名池.全部清空();
        engine->别名表.clear();
        engine->别名索引.全部清空();  // P0-9：全量重建必须连别名 ID→槽 索引/位图一起清
        // 全量重建会从 ID 0 重新分配行；旧行自定义字段值必须一并清空（保留字段定义），避免串到新文件。
        engine->自定义字段.清空全部值();
        engine->索引已重建 = false;
    } else {
        // P0-1 增量模式（旧源 文件搜索:401-406 清空原有数据=假）：
        // 只为本次列出的盘删掉旧索引（数据库_删除目录(盘符)），其余盘的索引/名字池/别名/字段布局全部保留。
        // 删除前索引必须可用（按路径定位走根表+子链，未重建时会退化成 O(全库) 拼路径）。
        if (engine->数据库字段表.字段数() == 0) {
            迅捷搜::引擎::按注册字段重建数据库(engine);
        }
        if (engine->索引 != nullptr && !engine->索引已重建.load(std::memory_order_acquire)) {
            engine->索引->重建();
            engine->索引已重建 = true;
        }
        for (const auto& 根 : 根列表) {
            const std::string 文本 = 路径转UTF8(根);
            if (文本.empty()) continue;
            删除路径子树_无锁(engine, 文本.c_str());
        }
        // 删行不摘子链/不更新目录编号索引；交给枚举结束后的整表重建收拾（与全量分支同一收口）。
        engine->索引已重建 = false;
    }

    [[maybe_unused]] std::vector<std::pair<std::string, std::string>> 卷根监听冲突;

    if (迅捷搜::平台::平台使用USN同步()) {
        // 扫描期同步：先把根盘登记为监视盘，停消费但启动 USN/API 监听；
        // 扫描结束再解暂停，队列中的遍历期变更不会因为 MFT 快照过期而丢失。
        if (含卷根 && engine->同步自动启动.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
            for (const auto& 根 : 根列表) {
                if (!是卷根路径(根)) continue;   // 文件夹根不登记整盘监听
                const std::string 文本 = 路径转UTF8(根);
                if (文本.empty() ||
                    !std::isalpha(static_cast<unsigned char>(文本.front()))) {
                    continue;
                }
                const char 字母 = static_cast<char>(
                    std::toupper(static_cast<unsigned char>(文本.front())));
                std::string 盘符(1, 字母);
                盘符.push_back(':');
                if (!盘符自动同步已开(engine, 盘符)) continue;
                std::string 冲突键;
                if (迅捷搜::引擎::同步监听键_冲突已持锁(engine->同步监控盘, 盘符, 冲突键)) {
                    bool 已记录 = false;
                    for (const auto& 项 : 卷根监听冲突) {
                        if (项.second == 盘符) { 已记录 = true; break; }
                    }
                    if (!已记录) 卷根监听冲突.emplace_back(冲突键, 盘符);
                    continue;
                }
                engine->同步监控盘.insert(盘符);
            }
        }
        if (含卷根 && engine->同步自动启动.load(std::memory_order_acquire)) {
            for (const auto& 根 : 根列表) {
                if (!是卷根路径(根)) continue;
                const std::string 文本 = 路径转UTF8(根);
                if (文本.empty() || !std::isalpha(static_cast<unsigned char>(文本.front()))) continue;
                const char 字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(文本.front())));
                std::string 盘符(1, 字母);
                盘符.push_back(':');
                if (!盘符自动同步已开(engine, 盘符)) continue;
                // 同盘已有目录监听（文件编号体系不同）时跳过该卷根的扫描期登记。
                bool 冲突 = false;
                {
                    std::lock_guard<std::mutex> 锁(engine->同步状态锁);
                    std::string 冲突键;
                    if (迅捷搜::引擎::同步监听键_冲突已持锁(engine->同步监控盘, 盘符, 冲突键)) {
                        冲突 = true;
                        bool 已记录 = false;
                        for (const auto& 项 : 卷根监听冲突) {
                            if (项.second == 盘符) { 已记录 = true; break; }
                        }
                        if (!已记录) 卷根监听冲突.emplace_back(冲突键, 盘符);
                    }
                }
                if (冲突) continue;
                // 重建库的 USN 起点从当前日志终点开始；旧起点属于旧库，不能复用。
                // 只清断点、不删盘符记录：记录里的“自动同步”开关不能被重扫洗回默认值。
                迅捷搜::引擎::盘符状态_确保(engine, 字母, 0, 0);
                迅捷搜::引擎::盘符断点清零(engine, 盘符);
            }
        }
        engine->同步补录.store(false, std::memory_order_release);
        /* 卷根路径沿用原有 USN 扫描期监听；文件夹根已在遍历前由 D-413 自动块启动。
           两者都为假时才把 同步暂停/同步运行 置假，绝不能把刚起好的文件夹监听打回去。 */
        if (含卷根 && engine->同步自动启动.load(std::memory_order_acquire)) {
            engine->同步暂停.store(true, std::memory_order_release);
            engine->同步运行.store(true, std::memory_order_release);
            // 混合根（卷根 + 文件夹根）此时再调一次，补起本次新登记的卷根；已起线程幂等。
            扫描期同步 = 迅捷搜::引擎::启动同步线程(engine) || 扫描期同步;
        } else if (!扫描期同步) {
            engine->同步暂停.store(false, std::memory_order_release);
            engine->同步运行.store(false, std::memory_order_release);
        }
    }

    const auto 遍历开始时刻 = std::chrono::steady_clock::now();
    std::atomic<bool> 进度结束{false};
    std::thread 进度线程 = 启动枚举进度线程(engine, 进度结束);

    std::unordered_map<std::string, std::int32_t> 目录表;
    // POSIX 子目录根（/mnt/u）扫描时，祖先 /、/mnt 可能已在库里；
    // 不预填会重复建根行，后续按路径查 ID 只命中旧那棵，RemovePath 删不掉新子树。
    for (const auto& 根 : 根列表) {
        std::filesystem::path 祖先 = 根.lexically_normal().parent_path();
        while (!祖先.empty()) {
            const std::string 键 = 路径键(祖先);
            const int 已有 = 按路径查ID_无锁(engine, 键);
            if (已有 >= 0) {
                目录表.emplace(键, 已有);
            }
            if (祖先 == 祖先.parent_path()) {
                break;
            }
            祖先 = 祖先.parent_path();
        }
    }
    bool 全部成功 = true;
    for (const auto& 根 : 根列表) {
        if (engine->停止遍历请求.load(std::memory_order_relaxed)) break;
        if (!扫描根路径(engine, 目录表, 根)) 全部成功 = false;
    }

    // 枚举结束（后处理不再属于 MFT 遍历）：先停 50ms 进度线程，避免它把后处理耗时计入盘符进度。
    进度结束.store(true, std::memory_order_relaxed);
    if (进度线程.joinable()) 进度线程.join();

    engine->遍历进度.store(100.0, std::memory_order_relaxed);
    应用别名来源(engine);
    // 旧源 枚举文件:215-218：desktop.ini 之后跑路径别名，路径别名优先覆盖。
    应用路径别名(engine, true);
    // D-232：索引先重建再重算目录大小——级联重算改走父目录子链（省掉全库
    // unordered_map 子项表），链必须先按本次扫描的行区建好。
    if (!engine->索引已重建 && engine->索引 != nullptr) {
        engine->索引->重建();
        engine->索引已重建 = true;
    }
    重算目录大小(engine, engine->同步上级目录大小);
    // D-153：扫描期盘符枚举只写未知类型 1；建库结束按筛选配置统一分类，
    // 与 xjs_filter_SetFilterJSON(sync_existing_db) 同一实现，避免两套后缀规则。
    迅捷搜::引擎::按筛选配置重算文件类型(engine);
    应用快速访问评分(engine);
    // D-162：扫描期名字池用哈希查重、排序表只追加；这里一次性排序并释放查重哈希，
    // 既让搜索名次立即可用，也把 4M 名约 32MB 的峰值索引还给系统。
    engine->文件名池.结束批量建库();
    // P1-25 旧源 src\文件搜索:508-512：MFT 平铺遍历无法逐条跳过排除目录，
    // 收尾统一把排除目录子树重删（仍持写锁，默认查询顺序尚未构建，联动最干净）。
    {
        for (const auto& 排除 : engine->排除目录) {
            if (engine->停止遍历请求.load(std::memory_order_relaxed)) {
                break;
            }
            删除路径子树_无锁(engine, 排除.c_str());
        }
        重算目录大小(engine, engine->同步上级目录大小);
    }
    engine->正在遍历.store(false, std::memory_order_release);
    engine->默认查询序->重置();
    // 重建后默认序未构建、各结果手里的候选序还是旧库快照：一并作废，
    // 非默认排序的窗口下次 Query 才会按新库重建候选（否则重建后新增/改名的行不出现）。
    迅捷搜::引擎::作废结果候选查询序(engine);
    // 索引来源 = 这库是按 $MFT（文件编号=FRN）还是按完整路径建的:
    // 非提权进程的普通监听拿不到 USN, 遇到 MFT 库时行编号语义对不上, 宿主据此提示用户重建。
    // 混合 = 既有 MFT 行也有目录行, 按"不能无痛同步"处理。
    {
        std::string 旧来源;
        std::string 旧管理员;
        {
            std::lock_guard<std::mutex> 锁(engine->附加数据锁);
            旧来源 = engine->附加数据.取文本("索引来源");
            旧管理员 = engine->附加数据.取文本("索引管理员");
        }
        // 不再推断无标记旧库：新库每次扫描都会写“索引来源”，旧库按规范直接重建。
        const bool 旧有MFT = (旧来源 == "MFT" || 旧来源 == "混合");
        const bool 旧有路径 = (旧来源 == "路径" || 旧来源 == "混合");
        const bool 本次MFT = engine->本次遍历有卷根 && engine->本次遍历用MFT;
        const bool 本次路径 = engine->本次遍历有非卷根 ||
                              (engine->本次遍历有卷根 && !engine->本次遍历用MFT);
        const bool 有MFT = 本次MFT || (!清空原有数据 && 旧有MFT);
        const bool 有路径 = 本次路径 || (!清空原有数据 && 旧有路径);
        const std::string 来源 = (有MFT && 有路径) ? "混合" : (有MFT ? "MFT" : "路径");
        // 索引管理员：只要库内仍保留管理员权限遍历产生的行就置真；标准权限增量扫描
        // 不能把管理员建库标记洗掉。整库重建（清空原有数据）则以本次扫描权限为准，
        // 避免标准权限全量重建后还误报“管理员建库”。
        const bool 旧有管理员行 = !清空原有数据 &&
                                  (旧管理员 == "1" || 旧有MFT);
        const bool 索引管理员 = 迅捷搜::平台::进程是管理员() || 旧有管理员行;
        std::lock_guard<std::mutex> 锁(engine->附加数据锁);
        engine->附加数据.置文本("索引来源", 来源);
        engine->附加数据.置整数("索引管理员", 索引管理员 ? 1 : 0);
    }
    // 根目录遍历指纹：本次 ScanPath 涉及的每个根重新生成 GUID（全量重建先清旧指纹表）。
    // 仍在写锁内收口：各根旧子树已删并按本次快照重建，外部缓存凭此作废旧代数据；
    // 扫描中止/部分失败的根其旧子树同样已删，换指纹同样正确。USN 增量同步与监听溢出对账不改指纹。
    {
        std::vector<std::string> 本次指纹根键;
        本次指纹根键.reserve(根列表.size());
        for (const auto& 根 : 根列表) {
            本次指纹根键.push_back(
                迅捷搜::引擎::根指纹规范键(路径转UTF8(根.lexically_normal())));
        }
        迅捷搜::引擎::根指纹_遍历重写(engine, 本次指纹根键, 清空原有数据);
    }
    engine->数据库状态 = XJS_DB_STATE_IDLE;
    // 同步消费者/路径查询依赖根ID表+子链；扫描结束后若仍为空，API 新建事件
    // 会因“父目录找不到”被丢弃。启动监视/恢复消费前补建一次（已在上方重建）。
    // 旧源 xunjieso.h：遍历完成后自动启动同步监控，除非用户显式 RemovePath/Stop。
    // 宿主不会主动调用 sync_AddPath/Start，所以这里按本次遍历根登记盘符。
    if (迅捷搜::平台::平台使用USN同步()) {
        std::vector<char> 本次盘符;
        if (含卷根 && engine->同步自动启动.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> 锁(engine->同步状态锁);
            for (const auto& 根 : 根列表) {
                if (!是卷根路径(根)) continue;
                const std::string 文本 = 路径转UTF8(根);
                if (文本.empty() ||
                    !std::isalpha(static_cast<unsigned char>(文本.front()))) {
                    continue;
                }
                const char 字母 = static_cast<char>(
                    std::toupper(static_cast<unsigned char>(文本.front())));
                std::string 盘符(1, 字母);
                盘符.push_back(':');
                if (!盘符自动同步已开(engine, 盘符)) continue;
                std::string 冲突键;
                if (迅捷搜::引擎::同步监听键_冲突已持锁(engine->同步监控盘, 盘符, 冲突键)) {
                    bool 已记录 = false;
                    for (const auto& 项 : 卷根监听冲突) {
                        if (项.second == 盘符) { 已记录 = true; break; }
                    }
                    if (!已记录) 卷根监听冲突.emplace_back(冲突键, 盘符);
                    continue;
                }
                engine->同步监控盘.insert(盘符);
                本次盘符.push_back(字母);
            }
        }
        // 落盘“盘符数组”，下次只 Load 不 AddPath 也能恢复监视；无 USN 会话时起点为 0。
        for (char 字母 : 本次盘符) {
            迅捷搜::引擎::盘符状态_确保(engine, 字母, 0, 0);
        }
    }
    // D-413：监听/消费线程在遍历前已启动，队列里保留了遍历期间的新增/删除/重命名；
    // 暂停标记在释放写锁后解除，消费者这时才能安全写库。
    // Windows 仅当含卷根且自动同步开启时才启动整盘监听；POSIX 无卷根概念，始终按重扫/恢复收口。
    if (!扫描期同步 &&
        (!迅捷搜::平台::平台使用USN同步() ||
         (含卷根 && engine->同步自动启动.load(std::memory_order_acquire)))) {
        if (同步待重启) {
            // D-412：扫描开始时把“同步运行”置假了；这里重启线程必须同步把状态恢复，
            // 否则监听线程/状态查询会把“正在同步”误报成已停止。
            engine->同步运行.store(true, std::memory_order_release);
            迅捷搜::引擎::启动同步线程(engine);
        } else {
            迅捷搜::引擎::自动恢复同步(engine);
        }
    }
    engine->锁.解写锁();
    for (const auto& 冲突 : 卷根监听冲突) {
        迅捷搜::引擎::同步监听冲突_报告(engine, 冲突.first, 冲突.second);
    }
    if (扫描期同步) {
        // 用户扫描前本来就暂停的仍然暂停；否则恢复消费遍历期间积压的事件。
        engine->同步暂停.store(扫描前同步暂停, std::memory_order_release);
    }
    // 旧源 ENUM_COMPLETE/TERMINATED 在遍历结束后触发；此时已释放写锁，
    // 宿主回调内可取文件数等只读接口（ENUM_PROGRESS 回调仍在遍历中，禁止写库）。
    const auto 遍历耗时 = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - 遍历开始时刻).count();
    if (engine->停止遍历请求.load(std::memory_order_relaxed)) {
        触发枚举终止(engine, 枚举终止_用户);
    } else {
        触发枚举完成(engine, static_cast<int>(遍历耗时));
    }
    // 扫描成功才清“待补齐”。失败/用户停止保留标记，避免把未补完的盘误报为最新。
    if (全部成功 && !engine->停止遍历请求.load(std::memory_order_relaxed)) {
        for (const auto& 根 : 根列表) {
            std::string 键 = 路径转UTF8(根.lexically_normal());
            while (键.size() > 1 && (键.back() == '\\' || 键.back() == '/')) {
                // Windows 卷根 C:\ → C:；POSIX 根 "/" 保留。
                if (键.size() == 3 && 键[1] == ':') {
                    键.pop_back();
                    break;
                }
                键.pop_back();
            }
            (void)迅捷搜::引擎::盘符待补齐_设置(engine, 键, false);
        }
    }
    return 全部成功;
}

}  // namespace 迅捷搜::接口::数据库内部
