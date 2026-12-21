// 引擎/引擎对象.h
// 旧文件: src/文件搜索（引擎主类）——阶段0 只落生命周期/锁/回调表/用户值，
// 重建线程、搜索调度、ExecuteLua 等由后续阶段按 文件搜索 逐个补齐。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../工具/读写锁.h"
#include "../别名/路径别名匹配器.h"
#include "../索引/索引集合.h"
#include "../平台/平台.h"
#include "../平台/线程池.h"
#include "../查询/文件名搜索.h"
#include "../存储/默认查询顺序.h"
#include "../评分/文件评分器.h"
#include "../工具/性能统计.h"
#include "../同步/同步队列.h"
#include "../同步/同步消费者.h"
#include "../同步/同步消费线程.h"
#include "../同步/同步更新器.h"
#include "../同步/重扫对账.h"
#include "../筛选器/文件筛选器.h"
#include "../存储/属性表.h"
#include "../存储/名字池.h"
#include "../存储/数据库内存.h"
#include "../存储/别名表.h"
#include "../存储/自定义字段.h"
#include "../存储/文件读取限制.h"
#include "同步监听槽位.h"

struct xjs_result;  // 结果句柄；登记表按旧源 搜索结果_创建/删除 口径维护

// xjs_engine 是 ABI 里的不透明句柄（xunjieso.h: typedef struct xjs_engine xjs_engine;）。
// 结构成员只在本工程内部可见；导出层只经句柄操作。
// 维护纪律：成员顺序按旧源阶段/生命周期排列，**不要按主题重排**（会改结构布局）；
// 新增字段先判断归属，优先下沉到已有子对象（数据库/同步/结果登记），禁止继续把
// 无关能力堆进 xjs_engine。下面用分组横幅标出可读边界，不改变成员顺序。
struct xjs_engine {
    xjs_engine();  // 建默认字段表 + 空数据库内存（旧源 数据库_创建 的标准字段序）
    ~xjs_engine();
    // ── ABI 基础与生命周期 ─────────────────────────────────────────────
    迅捷搜::工具::读写锁 锁;          // 引擎读写锁（支持读->写升级）
    std::thread::id 创建线程ID = std::this_thread::get_id();  // 旧源 是否为主线程：主线程禁止等待搜索
    void* 用户值 = nullptr;            // xjs_GetUserValue/SetUserValue
    int 数据库状态 = 0;                 // enum xjs_db_state
    std::atomic<bool> 正在遍历{false};
    std::atomic<bool> 停止遍历请求{false};  // 旧源 遍历线程停止标志（StopScan 置位，扫描线程轮询退出）
    std::atomic<double> 遍历进度{-1.0};     // 旧源 m_扫描进度：-1=未遍历，100=完成              // 遍历/加载期间须立即失败而非阻塞
    // 旧源 MFT遍历回调 / XJS_EVENT_ENUM_PROGRESS：当前盘、总数、已枚举数由枚举线程写，进度线程读。
    std::atomic<char> 当前枚举盘符{0};
    std::atomic<int> 当前枚举总数{0};
    std::atomic<int> 当前枚举已处理{0};
    // ── 遍历/加载线程 ────────────────────────────────────────────────
    std::thread 扫描线程;                 // 旧源 遍历线程：async ScanPath 的后台线程
    std::mutex 扫描线程锁;               // 扫描线程创建/回收串行化
    // 旧源 xunjieso.h:555-569：async=TRUE 时 Load 立即返回，真实完成走 LOAD_COMPLETE。
    std::thread 加载线程;
    std::mutex 加载线程锁;
    std::atomic<bool> 加载中{false};      // 异步加载进行中（后台线程已启动/尚未回调）
    std::atomic<bool> 正在搜索{false};
    const void* 回调函数[32] = {};       // 按 enum xjs_event_type 索引
    void* 回调用户数据[32] = {};
    std::uint64_t 搜索指纹计数 = 0;
    迅捷搜::筛选器::文件筛选器 筛选配置;  // 旧源 文件搜索 m_筛选器：默认配置由 文件筛选器 构造时载入
    // 运行期可调（xjs_SetValue / xjs_GetValue 10~13 号）：原子标志，后台线程现读，无需引擎锁。
    std::atomic<bool> 加载保存统计开关{true};   // 旧源 数据库 m_加载保存统计开关
    std::atomic<bool> 遍历统计开关{true};       // 旧源 数据库 m_遍历统计开关
    std::atomic<bool> 默认查询是否落盘{true};   // 旧源 数据库 m_默认查询是否落盘
    迅捷搜::工具::性能统计 加载保存统计表{"加载保存"};  // 旧源 数据库 加载/保存各阶段耗时树
    // 旧源 数据库:12645-12752 加载保存性能统计索引：构造时按名称登记，-1=未登记。
    // 唯一根是构造函数建的「加载保存」；加载/保存两棵子树都挂在它下面，不再各做一个根。
    struct 加载保存统计索引树 {
        int 加载_总耗时 = -1;
        int 加载_文件载入 = -1;
        int 加载_导入文件名 = -1;
        int 加载_默认查询顺序 = -1;
        int 加载_重置默认查询 = -1;
        int 加载_文件编号排序 = -1;
        int 加载_文件编号索引 = -1;
        int 加载_排除目录恢复 = -1;
        int 加载_刷新字段索引 = -1;
        int 保存_总耗时 = -1;
        int 保存_等待写锁 = -1;
        int 保存_属性表镜像 = -1;
        int 保存_整理文件名 = -1;
        int 保存_行区写出 = -1;
        int 保存_文件名blob = -1;
        int 保存_默认查询顺序 = -1;
        int 保存_文件编号索引 = -1;
        int 保存_落盘 = -1;
    } 加载保存;
    迅捷搜::工具::性能统计 遍历统计表{"遍历"};      // 旧源 数据库 遍历/重建各阶段耗时树
    int 遍历统计_枚举NTFS = -1;     // 枚举_NTFS 的稳定索引（唯一根是索引 0，不能写死 0）
    // ── 数据库/字段/名字池 ─────────────────────────────────────────────
    std::mutex 附加数据锁;          // 旧源 数据库 附加数据.加锁/解锁
    迅捷搜::存储::属性表 附加数据;  // 旧源 数据库 附加数据（库头键值段）
    std::vector<std::string> 排除目录;  // 旧源 数据库 m_排除目录（规范化后的盘符绝对路径，无尾部反斜杠）
    迅捷搜::存储::字段表 数据库字段表;              // 旧源 数据库 m_数据库字段/字段表
    // 旧源 数据库:382 m_数据库字段 的注册顺序：4 必建之外的可选字段（不含别名）。
    // AddField 只登记到这里；数据库字段表/数据库内存按它重建，未登记的可选字段不占行宽。
    std::vector<std::string> 可选字段注册;
    std::unique_ptr<迅捷搜::存储::数据库内存> 数据库;  // 旧源 数据库 m_区块数组/m_槽数/m_空ID
    // 旧源 数据库:364/1963：最近一次成功加载的库路径；Save 传空路径时落回这里。
    std::string 数据库路径;
    std::mutex 数据库路径锁;
    迅捷搜::存储::名字池 文件名池;                  // 旧源 数据库 m_文件名合集
    // ── 搜索资源与结果登记 ──────────────────────────────────────────────
    // 8-A 搜索资源：旧源 文件搜索 的 索引集合/默认查询顺序/线程池/任务组。
    // 索引第一次搜索时惰性重建；默认查询顺序随 Load 反序列化，段缺失/损坏时 Load 内重建。
    std::unique_ptr<迅捷搜::索引::索引集合> 索引;
    std::unique_ptr<迅捷搜::存储::默认排序行源> 默认排序源;
    std::unique_ptr<迅捷搜::存储::默认查询顺序> 默认查询序;
    迅捷搜::平台::线程池 搜索线程池;
    // B2 补：任务组与放弃标志改成「每轮 Query 一份」，由搜索线程的 lambda 持有 shared_ptr。
    // 旧实现是引擎唯一一份：宿主在搜索线程回调里重入 Query 时，新一轮的 重置()/已放弃=false
    // 会把被覆盖的旧线程从「已放弃」里放出来（旧线程继续扫全库），且 reset 不能对仍在跑的
    // TBB 任务组调用。改成每轮独立后，旧线程只看到自己那份（保持已放弃/已取消），
    // 在下一检查点退出；新一轮用全新任务组，两者互不影响。
    std::shared_ptr<迅捷搜::平台::任务组> 搜索任务组;
    std::shared_ptr<迅捷搜::查询::搜索任务控制> 当前搜索任务;
    std::mutex 搜索线程锁;              // 保护 搜索线程/当前搜索对象；Query 换代与 Destroy 都先停旧线程
    std::thread 搜索线程;
    std::thread::id 搜索线程ID{};        // 搜索线程自身 ID：CancelSearch(waitStop) 不能在搜索线程内 join 自己
    xjs_result* 当前搜索对象 = nullptr;  // 受 搜索线程锁 保护
    std::atomic<bool> 搜索线程停止{false};
    // B2 搜索代次：每次 Query 换代 +1。搜索线程收尾只在自己那一代复位状态，
    // 避免「宿主在事件回调里重入 Query」时旧线程把新一代的状态清掉。
    std::atomic<std::uint64_t> 搜索代次{0};
    // 测试钩子：搜索线程在收尾（复位 正在搜索 / 当前搜索结果）之前调用一次。
    // 默认 nullptr（Release 下只多一次空指针判断，不加同步原语、不进搜索热路径）；
    // 仅供并发审查用例把旧线程确定性地卡在收尾前，不参与任何业务逻辑。
    using 搜索收尾前钩子类型 = void (*)(void* 用户数据, int 代次);
    搜索收尾前钩子类型 搜索收尾前钩子 = nullptr;
    void* 搜索收尾前钩子用户数据 = nullptr;
    // D-232：改 atomic——异步加载完成线程（自动恢复同步）与宿主首查并发读写裸 bool 是 UB。
    // 注意：真正调用 索引->重建() 必须持引擎写锁（统一走 确保索引已重建），这里只是标志位。
    std::atomic<bool> 索引已重建{false};  // 首次 Query 惰性重建；数据库变更接口应置假
    迅捷搜::存储::文件读取限制 读取限制配置;          // 旧源 数据库:42 限制文件读取（运行期，不落库）
    std::unique_ptr<迅捷搜::平台::用户活动评分器> 活动评分器;  // 旧源 快速访问类：Recent 目标 +5
    // 旧源 枚举_评分 的 文件评分类：建库用同一个实例，同步新增/改名也用它算分
    std::unique_ptr<迅捷搜::评分::文件评分器> 文件评分器;
    std::unordered_map<int, std::string> 别名表;      // 旧源 数据库 别名索引（文本旁表，供 Get 直读）
    迅捷搜::存储::别名表 别名索引;                     // ID → 名字池槽；文件名匹配回退用，零文本拷贝
    迅捷搜::存储::自定义字段集 自定义字段;            // 自定义字段独立存储（不占主行宽；随库二进制落盘）
    std::map<std::string, std::string> 路径别名配置;  // 旧源 m_路径别名：绝对路径 -> 别名
    迅捷搜::别名::路径别名匹配器 路径别名匹配器;      // 旧源 系统别名管理器：?/* 路径通配
    std::atomic<int> 图标待处理数{0};  // 旧源 文件图标：图标队列待处理数量
    // 结果对象「就绪待宿主取走」图标 PNG 的实际字节（跨结果合计）。
    // 这些缓存在结果句柄里，不经过引擎字段，必须单独记账，否则内存自报会漏掉。
    std::atomic<std::size_t> 图标缓存字节{0};
    // ── 同步状态/队列/统计 ─────────────────────────────────────────────
    std::set<std::string> 同步监控盘;  // usn 卷键 "C:" / 目录监听键 "C:\\某目录" / POSIX 绝对路径
    // 已登记根里“扫描时确认是卷挂载点”的子集（POSIX 按 st_dev 判；Windows 卷根走 USN，不登记此表）。
    // 卷被拔出时重扫对账不能用“根不存在”去删子树——否则会把 FSEvents 的卸载事件
    // 误当磁盘删除，绕过宿主的“拔出后移除该盘索引”开关。显式清索引仍由宿主的 17 事件走
    // RemovePathEx；普通目录根被真删时仍按根缺失清理。
    std::set<std::string> 同步卷根;
    std::mutex 同步状态锁;
    std::atomic<bool> 同步运行{false};
    // 宿主级总闸 (2026-11-25): 标准权限/仅文件夹索引时宿主置假 —— 此时 USN 开不了卷、
    // 普通 API 监听又是整盘粒度, 继续挂监听只会白烧 CPU 且与"索引只含指定文件夹"语义不符。
    // 与"同步运行"分开: 后者是线程实际状态, 本字段是"允不允许自动起同步"的产品口径。
    std::atomic<bool> 同步自动启动{true};
    bool 本次遍历用MFT = false;    // 本次 xjs_db_ScanPath 是否真的走成了 NTFS $MFT（决定"索引来源"）
    bool 本次遍历有卷根 = false;   // 本次根列表是否含卷根（C:\ 形式）——文件夹根不挂同步
    bool 本次遍历有非卷根 = false; // 本次根列表是否含普通目录 —— 与卷根混合时来源=混合
    // D-326：真正的「全局停止」信号，只给 USN 读线程判断退出用（旧源 停止监视 语义）。
    // 此前误把 同步运行 当全局停止传给读线程——运行==真 被读线程当成「该停」，
    // 于是每个读线程刚进主循环就退出（实测 启动 全局=1、批=0、运行=0）。
    std::atomic<bool> 同步停止{true};
    std::atomic<bool> 同步暂停{false};
    bool 同步启动已通知 = false;  // P1-4：14/15 成对触发（防重复 Start 重复上报）
    // ARCH-001：引擎层不能直接引导出层 xjs_db_ScanPath（否则 xjs_biz 反向依赖
    // DLL 导出符号，链接期只能靠导入库兜底）。接口层在 xjs_Create 注册本回调，
    // 业务层只通过指针发起指定盘增量重扫；未注册时置同步添加失败错误码，不静默成功。
    using 指定盘重扫函数类型 = bool (*)(void* 上下文, const char* 根路径, bool 异步);
    指定盘重扫函数类型 指定盘重扫 = nullptr;
    void* 指定盘重扫上下文 = nullptr;
    // 老库没有盘符数组/USN断点时的首次启动补偿：从 journal FirstUsn 只回放最近24小时的“新增”记录，
    // 把停机期间/旧版未同步的文件补进库；启动线程后关闭，不改变后续实时事件语义。
    std::atomic<bool> 同步补录{false};
    std::atomic<std::int64_t> 同步补录起始{0};
    // 原版在窗口出现后约 8 秒才起后台同步；加载即起会让 USN 回放队列在宿主首屏
    // 阶段多驻留约 20MB。这里同样延迟启动，期间搜索用已加载的库照常工作。
    std::thread 延迟同步线程;
    std::atomic<bool> 延迟同步停止{false};
    std::atomic<bool> 延迟同步已安排{false};
    // 旧源 文件同步更新:193-246 文件属性查询类：按 USN 事件 FRN 直查属性。
    // 每监控盘缓存一个卷句柄，供消费线程在无锁阶段使用（构造消费者时注入引用）。
    迅捷搜::平台::文件属性查询 同步属性查询;
    迅捷搜::同步::同步队列 同步事件队列;
    std::unique_ptr<迅捷搜::同步::同步更新器> 同步更新器对象;
    // 消费线程与重扫线程各持一个同步更新器实例；共享同一份缓存代际计数，
    // 任一方改库后另一方在下一次查重前自动失效自身批内缓存（防重复行/漏判）。
    std::shared_ptr<std::atomic<std::uint64_t>> 同步批内缓存代际 =
        std::make_shared<std::atomic<std::uint64_t>>(0);
    std::unique_ptr<迅捷搜::同步::同步消费者> 同步消费者对象;
    std::unique_ptr<迅捷搜::同步::同步消费线程> 同步消费线程对象;
    // 运行期可调（xjs_SetValue / xjs_GetValue）：消费线程每批出队上限与去抖窗口。
    // 消费线程构造时注入这两个原子地址、循环每拍现读 → 改值立即生效，不必重启同步线程。
    std::atomic<std::size_t> 同步消费每批上限{4096};
    std::atomic<std::int64_t> 同步消费窗口毫秒{100};
    // MFT 遍历参数（下次扫描生效）：0 = 平台默认（流缓冲 16MB 选项值 / 在飞 4 路）。
    std::atomic<std::uint32_t> 扫描MFT流缓冲字节{0};
    std::atomic<int> 扫描MFT在飞读取数{0};
    // 加载后自动恢复同步的延迟（下次加载后安排生效）：0 = 平台默认。
    std::atomic<int> 自动恢复延迟毫秒{0};
    // D-411：监听丢事件（inotify 溢出/FSEvents 丢标志）后的根子树对账。
    // 更新器刻意用**第二个实例**：批内缓存/批内表归它独占，与消费线程互不踩踏；
    // 两者对数据库的写入都经同一把引擎写锁串行化。
    std::unique_ptr<迅捷搜::同步::同步更新器> 重扫更新器对象;
    std::unique_ptr<迅捷搜::同步::重扫对账器> 重扫对账对象;
    // 各盘/各根监听线程容器：平台差异封在 同步监听槽位（外层结构零 #ifdef）。
    迅捷搜::引擎::同步监听槽位 同步监听;
    迅捷搜::工具::性能统计 同步统计表{"同步"};
    std::atomic<bool> 同步统计开关{true};
    // 同步统计表里关键阶段的索引（构造时按名称登记；-1=未登记）。
    // 同前缀字段收进一个子结构（与 加载保存 / 盘变化 同型）：引擎类体只留一个域成员，
    // 新增阶段只改这里与构造登记两处。
    struct 同步统计下标集 {
        int 属性查询 = -1;
        int 同步处理 = -1;
        int 事件总耗时 = -1;
        int 同步后回调 = -1;
        int 等待读锁 = -1;
        int 等待写锁 = -1;
        // 同步处理子阶段（定位查找/落库改库/别名刷新 + 落库内部分解）：性能 API 树形输出的数据源
        int 定位查找 = -1;
        int 落库改库 = -1;
        int 别名刷新 = -1;
        int 添加 = -1;
        int 修改 = -1;
        int 删除子树 = -1;
        int 重命名 = -1;
        int 重算大小 = -1;
        int 评分计算添加 = -1;    // 添加 的子阶段：组路径 + 取文件评分
        int 评分计算重命名 = -1;  // 重命名 的子阶段：组路径 + 取文件评分
        int 结果前 = -1;  // 结果对象“变化前准备”(改库前预移除: 结果登记锁 + 各结果互斥锁)
        int 结果后 = -1;  // 结果对象“变化后完成”(改库后复评估/插回/挂待通知)
        // 批末收尾分段（每批一次，CPU 随批次数线性增长；用"每批微秒"判断固定开销归属）。
        int 批末提交默认序 = -1;
        int 批末名字池 = -1;
        int 批末归还暂存 = -1;
        int 批末批结束 = -1;
        int 批末待重扫 = -1;
        int 结果变化通知 = -1;  // 批末"结果变化回调"（读锁内调宿主）
        // 空闲分支分段（消费线程每 2 秒一拍 × 4 盘 = 每秒 2 拍；用来解释"每批 444µs 空转"）。
        int 空闲提交默认序 = -1;
        int 空闲归还暂存 = -1;
        int 空闲收缩 = -1;
        int 空闲检查 = -1;
    } 同步统计索引;
    bool 别名字段开启 = false;                        // 旧源 m_数据库.m_别名功能开启（AddField("别名") 置真）
    std::atomic<bool> 同步上级目录大小{false};  // 旧源 文件搜索 m_同步上级目录大小（默认关）
    // ── 盘变化监视（U盘/移动硬盘/各卷到达与移除；默认关闭，随同步启停） ──────────
    // 平台事件源只负责“可能有变化”，盘符差异在平台层按位图对账；这里只收事件，
    // 由同步消费线程的空闲拍派发（到达→18；移除→复用 处理分区被移除 的 17）。
    struct 盘变化状态字段 {
        std::atomic<bool> 已启用{false};
        std::mutex 生命周期锁;  // 串行化 启动/停止，避免和 停止同步线程 交叉
        std::unique_ptr<迅捷搜::平台::盘变化监视器> 监视;
        std::mutex 锁;  // 保护 待派发（监视线程写、同步消费线程取）
        std::vector<迅捷搜::平台::卷变化事件> 待派发;
    } 盘变化;

    // ── 结果对象登记/异步删除 ──────────────────────────────────────────
    // 旧源 文件搜索 的 搜索结果_创建/删除/是否存在 登记表；
    // 独立互斥锁，避免与引擎读写锁（可重入/可升级）互相纠缠。
    std::mutex 结果登记锁;
    std::unordered_set<xjs_result*> 结果登记;
    // 旧源 文件搜索 搜索结果_删除：Destroy 只摘登记/置无效并入队，
    // 真正的 delete 与图标线程 join 由引擎内部异步删除线程执行（ABI 头承诺）。
    std::mutex 结果删除锁;
    std::condition_variable 结果删除条件;
    std::deque<xjs_result*> 待删除结果;
    std::thread 结果删除线程;
    std::atomic<bool> 结果删除线程停止{false};
    // 通知结果变化回调 的锁外触发段持有快照指针：>0 时删除线程暂缓 delete，
    // 避免并发 Destroy 摘登记后对象在通知遍历中被释放。
    std::atomic<int> 结果通知进行中{0};
    void 结果删除线程主循环();
    // 旧源 m_正在搜索结果对象：搜索线程正在处理的结果；无搜索时为空。
    std::atomic<xjs_result*> 正在搜索结果对象{nullptr};
};

namespace 迅捷搜::引擎 {

xjs_engine* 创建引擎();
void 销毁引擎(xjs_engine* 引擎);

void 设置默认引擎(xjs_engine* 引擎);
xjs_engine* 取默认引擎();

// 判定某 eventType 是否属于引擎事件（1..8 / 10..21）
bool 是合法引擎事件(int 事件类型);

// 旧源 文件搜索 的 搜索结果_创建/删除/是否存在；登记/注销由 xjs_result 生命周期调用。
void 登记结果(xjs_engine* 引擎, xjs_result* 结果);
bool 注销结果(xjs_engine* 引擎, xjs_result* 结果);
bool 结果已登记(xjs_engine* 引擎, xjs_result* 结果);

// 旧源 m_正在搜索结果对象：搜索线程进入/退出时置位；空=无搜索。
xjs_result* 取正在搜索结果(xjs_engine* 引擎);
void 置正在搜索结果(xjs_engine* 引擎, xjs_result* 结果);

// P0-18：评分增减联动已登记结果（旧源 API:2441-2496 的三段局部重定位）。
// 前段在改库**之前**调（按旧分删候选/预定位摘除结果显示），后段在改库**之后**调（按新分插回）；
// 两段之间必须持引擎写锁，收集到的指针只在引擎持有结果登记锁期间有效。
void 通知评分变更_前(xjs_engine* 引擎, std::int32_t ID,
                     std::vector<xjs_result*>& 待补候选, std::vector<xjs_result*>& 待重插结果);
void 通知评分变更_后(xjs_engine* 引擎, std::int32_t ID,
                     const std::vector<xjs_result*>& 待补候选,
                     const std::vector<xjs_result*>& 待重插结果);

// P1-5：错误码 20 的详情路由——原版 xjs_GetLastErrorMsg 先查引擎侧 SQL 错误详情，
// 非空即返回，否则回退通用文案。取当前搜索对象优先，其次任一登记结果。
std::string 取最近SQL错误(xjs_engine* 引擎);

// P1-7：库内盘符表（属性表“盘符数组”）的盘符列表，供 xjs_sync_GetMonitoredDrives 使用。
void 取库内盘符(xjs_engine* 引擎, std::vector<std::string>& 盘符列表);

// P1-4：同步文件事件（10~13，宿主可返回非0否决）/ 同步生命周期（14/15）/ 同步后（16）。
bool 同步事件_询问(xjs_engine* 引擎, int 事件, const std::string& 路径,
                   const std::string& 新路径);
void 同步事件_触发(xjs_engine* 引擎, int 事件);
void 同步事件_后(xjs_engine* 引擎, const std::string& JSON);
// 引擎级同步错误事件（XJS_EVENT_SYNC_ERROR=19）：路径/文本仅在回调期间有效。
void 同步事件_错误(xjs_engine* 引擎, const std::string& 目标键, int 错误码,
                  const std::string& 错误文本);

// 8-A 搜索线程生命周期：先任务组停止执行，再 join；可在 Query 换代、CancelSearch、
// result 销毁、引擎销毁时调用（内部持 搜索线程锁，幂等）。
void 停止当前搜索(xjs_engine* 引擎);
// 调用方已持 引擎->搜索线程锁：停任务组 + join + 清当前对象（Query 换代/Cancel 用）。
void 停止当前搜索_持锁(xjs_engine* 引擎);
// 停止并等待：waitStop 语义（join 后才返回）。
void 等待当前搜索停止(xjs_engine* 引擎);

// 数据库被整体替换（Load）后重建行源/默认查询序/索引集合；旧行源持有旧库引用，必须换新。
void 重建搜索资源(xjs_engine* 引擎);

// Clear：恢复出厂 4 必建字段（可选字段等用户 AddField 配置一并清除）并重建数据库/搜索资源。
void 重建默认数据库(xjs_engine* 引擎);
// 按 可选字段注册 重建 数据库字段表 + 数据库内存 + 搜索资源。
// 旧源 数据库:1664-1701：必建 4 字段固定，可选字段按 m_数据库字段 注册序追加。
void 按注册字段重建数据库(xjs_engine* 引擎);
// 按当前 筛选配置 重算全库非目录行文件类型（目录保持 255）；调用方须持引擎写锁。
// 返回 true = 至少一行类型发生变化。
bool 按筛选配置重算文件类型(xjs_engine* 引擎);

// ============================================================================
// D-238 内存明细：引擎自报分项。
//   - 一律按容器**容量**计（vector.capacity / 大页数组.预分配容量 / map 节点估算），
//     不用 size —— 容量只增不减，用 size 会系统性少报，正是"明细与任务管理器对不上"的根因；
//   - 只统计引擎自己持有的内存；进程/宿主的其它开销（映像、线程栈、分配器段、UI）
//     由调用方拿 平台::取进程内存占用() 做差额说明；
//   - 调用方应持引擎读锁（或独占访问），本函数只读。
// ============================================================================
struct 内存分项 {
    std::size_t 数据表 = 0;       // 实块：区块容量 + 块表 + 空 ID 队列
    std::size_t 数据表账面 = 0;   // 旧源口径：槽数×行宽 + 空 ID×4（不含区块尾块剩余）
    std::size_t 空ID字节 = 0;     // 数据表子项：空 ID 复用队列（显示用，已含于 数据表）
    std::size_t 空ID数量 = 0;
    std::size_t 文件名池 = 0;
    std::size_t 名字池槽表 = 0;   // 文件名池子项（显示用，已含于 文件名池）
    std::size_t 名字池特征 = 0;
    std::size_t 名字池排序表 = 0;
    std::size_t 名字池成员数 = 0;
    std::size_t 文件编号索引 = 0;  // 目录编号索引 + 父目录子链 + 根 ID 表
    std::size_t 默认查询序 = 0;    // 含乒乓归并暂存容量
    std::size_t 默认序成员数 = 0;
    std::size_t 默认序待归并 = 0;
    std::size_t 别名 = 0;          // 别名旁表（unordered_map）+ 别名索引（map + 位图）
    std::size_t 自定义字段 = 0;    // 独立字段值数组/字符串字典/字段索引（不占主数据表行宽）
    // 以下均为「其它」的细拆（显示用，已含于 其它，不重复计入合计）
    std::size_t 同步字节 = 0;
    std::size_t 同步积压 = 0;
    std::size_t 图标字节 = 0;
    std::size_t 图标待处理 = 0;
    std::size_t 字段表 = 0;
    std::size_t 排除目录 = 0;
    std::size_t 路径别名 = 0;
    std::size_t 附加数据 = 0;
    std::size_t 引擎结构 = 0;
    std::size_t 其它 = 0;          // 引擎结构/字段表/排除目录/路径别名/属性表/同步队列/图标等
    std::size_t 合计() const noexcept {
        return 数据表 + 文件名池 + 文件编号索引 + 默认查询序 + 别名 + 自定义字段 + 其它;
    }
};
内存分项 统计引擎内存(const xjs_engine* 引擎) noexcept;
// 当前活动字段表是否已经等于 4 必建 + 可选字段注册（AddField 后尚未重建时为 false）。
bool 字段布局匹配注册(const xjs_engine* 引擎);

// result 销毁前：仅当该结果正是当前搜索对象时停止并 join（不影响别的结果）。
// 返回 false = 在搜索线程内销毁当前结果，无法 join 自身，调用方必须拒绝删除。
bool 停止结果搜索(xjs_engine* 引擎, xjs_result* 结果);

// 旧源 文件同步更新:1577-1596 两段口径：删除目录时**写锁内**只做结果行批量移除
// （无宿主回调；ID位图=整库槽号待删标记，原版 BitAyyay 同口径）。宿主变化回调由
// 通知结果变化回调 在锁释放后统一触发。调用方必须已持引擎写锁。
void 通知结果批量删除(xjs_engine* 引擎, const std::vector<std::int32_t>& 文件ID数组,
                      const std::uint64_t* ID位图, std::size_t 位图字节数);
// 单文件变化成对通知：写锁内改库前调用“前”，改库后调用“后”；“前”返回是否需要在后置
// 阶段刷新结果（普通修改也返回真）。跨分区同步实现文件共用，调用方必须已持引擎写锁。
bool 通知结果单文件变化前(xjs_engine* 引擎, std::int32_t ID, int 变化类型);
void 通知结果单文件变化后(xjs_engine* 引擎, std::int32_t ID, int 变化类型);
// 旧源 :1584 文件变化事件：锁外（原版持读锁）触发宿主变化回调，每结果至多一次。
// 与 通知结果批量删除 配对使用。宿主回调可在回调内 Create/Destroy 结果（登记锁已释放）。
void 通知结果变化回调(xjs_engine* 引擎);
// 作废全部已登记结果的候选查询序（m_等待查询ID）：默认查询序被重置/整库重建后调用。
// 候选序是旧库快照，非默认排序的窗口若继续拿它扫描，重建后新增/改名的行不会出现，
// 直到宿主重新 SetSortField。调用方必须已持引擎写锁（与 SetFilterJSON 刷新同一口径）。
void 作废结果候选查询序(xjs_engine* 引擎);
// 惰性构建默认查询序：未构建时持写锁刷新一次（重建收尾/删除路径只重置不重建）。
// 本线程已持读锁（搜索函数回调里重入）时直接返回 false——写锁升级会吞掉调用方那层读锁，
// 交给之后正常查询构建。返回是否已构建。
bool 确保默认查询序已构建(xjs_engine* 引擎, int 超时毫秒);
// 惰性重建索引集合（目录编号索引 + 根表 + 子链）：未重建时持写锁重建一次并置位。
// 已为 true 时无锁直接返回；本线程只持读锁时返回 false（交给之后正常查询）；持写锁时重入安全。
bool 确保索引已重建(xjs_engine* 引擎, int 超时毫秒);
// 旧源 枚举文件:1550-1651 同步应用别名：新建行/desktop.ini 修改后，按 desktop.ini
// 语义补目录自身 LocalizedResourceName 与直接子项 LocalizedFileNames（路径别名已命中则跳过）。
// 调用方必须已持引擎写锁。
void 刷新同步别名(xjs_engine* 引擎, std::int32_t 文件ID);
// 同步监视线程组：按 同步监控盘 起 USN 读数线程 + 全局消费线程；停止时先停读数再停消费。
bool 启动同步线程(xjs_engine* 引擎);
// 拔盘检测（旧源 文件同步更新:663 检查分区移除）：仅空闲态，对比 同步监控盘 与系统当前
// 盘符，消失的盘执行 处理分区被移除；返回本次移除的盘数。只允许文件同步线程调用。
int 检查分区移除(xjs_engine* 引擎);
// 单盘移除收尾（旧源 :687）：停其监听 + 清其排队事件 + 盘符状态摘除 + 触发
// XJS_EVENT_SYNC_PARTITION_REMOVED。必须在文件同步线程调用。
void 处理分区被移除(xjs_engine* 引擎, char 被移除盘符,
                    const std::string& 根路径 = {});
// 盘变化监视（U盘/移动硬盘/各卷到达与移除）：启动/停止平台监视器。
// 只会由 启动同步线程/停止同步线程 与 xjs_sync_SetDriveWatch 调用；停止时 join 监视线程。
bool 启动盘变化监视(xjs_engine* 引擎);
void 停止盘变化监视(xjs_engine* 引擎);
// 同步消费线程空闲拍调用：把 盘变化.待派发 里的卷变化派发成 18/17 事件。
// 仅在数据库 IDLE 且已持引擎写锁时派发，避免扫描中回滚盘符表。
void 派发盘变化(xjs_engine* 引擎);
// 旧源：数据库加载完成/分区遍历完成后自动恢复监视（宿主通常不显式调用 sync_AddPath/Start）。
// 盘符来源：已登记盘符优先，其次落盘属性表的“盘符数组”。返回是否至少启动了一个监视盘。
bool 自动恢复同步(xjs_engine* 引擎, bool 数据库加载 = false);
void 安排延迟自动恢复同步(xjs_engine* 引擎);
void 停止同步线程(xjs_engine* 引擎);
void 停止同步盘线程(xjs_engine* 引擎, const std::string& 盘符);
// P1-8：原版 添加指定盘监听 / 文件同步_删除监听 —— 为单个盘起/停监听（USN 或 API），
// 失败返回 false 由 API 层置 61 并回滚。盘符必须已在大写 "C:" 形式集合里。
bool 添加指定盘监听(xjs_engine* 引擎, const std::string& 盘符);
bool 删除指定盘监听(xjs_engine* 引擎, const std::string& 盘符);
// 同盘监听方式互斥：调用方必须已持有 引擎->同步状态锁。
// 已有集合里存在与 新键 同盘但不同监听方式（卷根 USN/系统监听 vs 目录监听）时返回 true 并填冲突键。
bool 同步监听键_冲突已持锁(const std::set<std::string>& 已有键, const std::string& 新键,
                           std::string& 冲突键);
// 触发 XJS_EVENT_SYNC_ERROR 报告同盘监听方式冲突（错误码 XJS_ERROR_SYNC_CONFLICT）。
void 同步监听冲突_报告(xjs_engine* 引擎, const std::string& 已有键, const std::string& 新键);

// ---- 监听状态查询/诊断（平台差异收口在 引擎对象_分区同步.cpp，接口层不再摸容器）----
struct 同步监听查询结果 {
    bool 活动 = false;  // 键在 同步监控盘 登记集合里
    bool 运行 = false;
    int 监听 = 0;  // 0 无 / 1 USN / 2 目录监听 / 3 USN 回退目录监听
};
同步监听查询结果 同步监听_查询(xjs_engine* 引擎, const std::string& 键, bool 目录, int 盘类型);
bool 同步监听_卷运行中(xjs_engine* 引擎, char 盘符字母);
bool 同步监听_取USN诊断(xjs_engine* 引擎, const std::string& 键, bool& 待补齐, bool 运行,
                      int 断点, int& 退出原因, int& 退出错误码);
bool 同步盘权限不足判定(const std::string& 键, bool 目录, int 盘类型, int 监听, bool 活动,
                     bool 运行, bool 当前管理员, bool 索引管理员);
void 追加同步监听性能文本(xjs_engine* 引擎, std::string& 文本, bool& 全部追平);
void 加载完成后补拉监听(xjs_engine* 引擎);
// 盘符记录（属性表“盘符数组”）按文本盘符增/删；Windows 与 POSIX 共用，保证
// xjs_sync_GetMonitoredDrives 与原版同源。
bool 盘符记录_确保(xjs_engine* 引擎, const std::string& 盘符);
bool 盘符记录_删除(xjs_engine* 引擎, const std::string& 盘符);
// 读“盘符数组”快照；调用方必须已持有 引擎->附加数据锁（本函数不重复加锁）。
void 盘符数组_取(const xjs_engine* 引擎, std::vector<迅捷搜::存储::键值表>& 数组);

// 盘符记录里的“自动同步”开关：缺字段视为真（旧库/扫描期新登记默认自动同步）。
bool 盘符自动同步_取(xjs_engine* 引擎, const std::string& 盘符, bool& 自动同步);
bool 盘符自动同步_设置(xjs_engine* 引擎, const std::string& 盘符, bool 自动同步);
// 关闭期间是否可能漏了变化（非 USN/断点失效/无断点）：供设置页“待补齐”与重扫入口。
bool 盘符待补齐_取(xjs_engine* 引擎, const std::string& 盘符, bool& 待补齐);
bool 盘符待补齐_设置(xjs_engine* 引擎, const std::string& 盘符, bool 待补齐);
// 0=不适用（目录/非固定盘）/1=有效 USN 断点/2=已失效/3=无断点（首启或刚建库）。
int 盘符断点状态(xjs_engine* 引擎, const std::string& 盘符);
// 关闭某盘自动同步后重新开启时，若 journal 已回绕，清掉失效断点从当前终点续读，
// 避免 USN 读线程把“断点被覆盖”走成整库清空。
bool 盘符断点清零(xjs_engine* 引擎, const std::string& 盘符);
bool 盘符断点有效(xjs_engine* 引擎, const std::string& 盘符);

// 旧源 数据库:473-535 盘符数组[USN会话/USN编号]：sync AddPath/RemovePath 与
// USN 读数线程进度共用，保证重启后从上次 USN 位置继续，而不是从 FirstUsn 重放全部历史。
bool 盘符状态_确保(xjs_engine* 引擎, char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号);
bool 盘符状态_取(xjs_engine* 引擎, char 盘符字母, std::int64_t& 会话编号, std::int64_t& 起点编号);
void 盘符状态_更新(xjs_engine* 引擎, char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号);
void 盘符状态_删除(xjs_engine* 引擎, char 盘符字母);

// 旧源 文件搜索 `_事件_搜索结果_已创建`：Create 登记后同步回调 XJS_EVENT_RESULT_CREATE。
void 触发结果已创建(xjs_engine* 引擎, xjs_result* 结果);

}  // namespace 迅捷搜::引擎
