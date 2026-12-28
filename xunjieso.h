/*
 * xunjieso.h
 * 迅捷搜 API 原生 C/C++ 头文件
 * 说明：文本编码统一采用 UTF-8
 * 程序必须使用管理员权限或者服务运行
 *
 * === 核心特性 ===
 * 1. 极致性能：采用并行计算架构
 * 2. 多模式搜索：支持通配符(拼音+首拼)、正则表达式、SQL语句等多种查询语法
 * 3. 实时同步：文件系统监控，即时感知创建、修改、移动、删除操作
 * 4. 自定义扩展：可添加自定义字段（如文件大小、创建时间、文件评分等）
 * 5. 异步操作：所有核心操作支持异步模式，不阻塞主线程
 * 6. 快速索引：软件采用解析MFT，实现快速索引全盘文件
 * 7. 安全：SQL语句仅支持SELECT语句，唯一有写入权限的只有 xjs_db_Save()
 *
 * === 注意事项 ===
 * 1.请勿在任何回调事件中, 对数据库进行写操作.
 * 2.公开 API 有线程类型门禁: 引擎内部线程(搜索/加载/扫描/同步/图标等后台线程, 见 xjs_GetCurrentThreadType)
 *   内调用写库 / 改引擎状态 / 加解锁 / 销毁引擎等导出会被显式拒绝并置 XJS_ERROR_THREAD_FORBIDDEN(73),
 *   不再阻塞或死锁; 请把这类调用挪到回调之外(宿主线程)执行. 只读导出不受影响.
 * 3.公开 API 有引擎锁上下文门禁: 宿主回调执行期间若当前线程已持引擎读锁或写锁(如
 *   xjs_db_TraverseChildrenIds 回调持读锁、xjs_db_RemovePath/RemovePathEx 触发的结果变化回调持写锁),
 *   再调用可能自锁/互等/滞留外层锁的公开入口(写库 / 改同步状态 / 改回调表 / 手工加解锁 / 搜索与取消 /
 *   排序与删行 / 加载 / 销毁引擎或写锁回调内销毁任意结果或读锁回调内销毁正在搜索的结果等)同样显式拒绝并置
 *   XJS_ERROR_THREAD_FORBIDDEN(73); 只读导出与只读锁回调内销毁未在搜索中的普通结果仍放行(既有 D-217/D-223 回调语义).
 *   这类调用请记录后回到回调之外(宿主线程/下发队列)执行.

 * === 快速上手 ===
 * 1. xjs_Create()               创建引擎
 * 2. xjs_db_ScanPath()          遍历分区建立索引 (或 xjs_db_Load() 加载已有数据库)
 * 3. xjs_result_Create()        创建搜索结果对象
 * 4. xjs_result_SetCallback()   设置回调事件 (可选)
 * 5. xjs_result_Query()         发起搜索
 * 6. xjs_result_GetCount() / xjs_result_GetFileId() 读取结果
 * 7. 退出前: xjs_sync_AllStop() → xjs_db_Save() → xjs_Destroy()
 
 * === 技术特点 ===
 * - 线程安全：关键操作提供加锁机制
 * - 低内存占用：385 万文件仅占用约 188MB 内存，索引结构紧凑
 * - 高效存储：采用紧凑数据结构，支持海量文件管理
 * - 目前仅支持 Windows
 *
 * 所有返回 const char* 的函数不需要自己释放内存，内部会自动管理内存。
 *      任何情况下它都不会返回`nullptr`只会返回如果失败会返回可读内存 + '\0'
 *      意味着您可以直接使用 std::string() 来接收.
 * 扫描分区/加载数据库, 阶段, 无法读取数据库的文件名, 路径等信息, 统一会返回空文本, 或者失败值
 *      遍历磁盘/加载数据库期间(引擎写锁被全程持有), 所有需要加引擎锁的接口都会立即返回默认值/失败,
 *      不再阻塞等待, 防止调用线程假死; 失败原因: XJS_ERROR_SCANNING=正在遍历磁盘, XJS_ERROR_DB_BUSY=正在加载数据库(详见 xjs_GetLastError)
 * 需要注意的是，所有返回的数据指针，请第一时间获取或拷贝。
 *      同一线程内下一次返回缓冲的调用会直接覆盖上一次的返回内容(文本类共用TLS拷贝缓冲, 路径类 GetPath/GetParentDirectory 共用路径缓冲), 不拷贝即失效。
 * 版本：见 xjs_GetVersion()
 * 官网：https://www.xunjieso.com
 * 表结构: SQL 查询只有 alltable 这一张表, 下面 27 列就是全部可写的列(列名不区分大小写, 每列的中文别名同样能直接写,
 *      如 WHERE 文件类型 = '视频' 等价于 WHERE FileType = '视频'; 完整语法与限制见《迅捷搜SQL文件搜索指南.md》)
 *   - 必建列(ID/ParentID/FileNumber/FileType)建库即有, 无需配置;
 *   - 标 [需开启:xxx] 的 7 列要先用 xjs_db_AddField() 注册(字段名用中文, 且必须在首次遍历建表之前),
 *     没开启时查它不报错, 只是恒返回默认值(数字 0 / 空文本); 已开启哪些列请用 xjs_db_GetEnabledFields() 现查, 别猜;
 *   - Path/FName/FNameNoExt/Ext/ParentName/ParentPath/RootDir/AnyParent/Depth 由父链现算, IsDir 由 文件类型 现算, 都不落盘、无需开关;
 *   - 五列子项计数(Depth 之外)按父目录子链现走现数: 直接子项两列 O(直接子项数), 子树三列栈递归 O(子树行数).
 *     它们不是索引, 是全表每行现算的成本 —— 先用 IsDir=1 / RootDir / Path / Ext 把范围收到目录上, 再拿它们做条件或排序.
    CREATE TABLE alltable (
        ID          INTEGER,  -- 行号(库内内部编号, 与 API 的 fileId 同一个值); 别名: 编号
        ParentID    INTEGER,  -- 直接父目录的行号(-1 = 已无父目录); 别名: 父目录ID
        FileNumber  BIGINT,   -- 文件编号(NTFS 用 8 字节 FILEID: 低 48 位=MFT 记录号, 高 16 位=序列号; 无 FRN 的介质/路径来源用路径托管号: 高 16 位恒 0, 低 48 位从 1 单调递增不复用, U盘根行同样领托管号; 不同 NTFS 分区可能同号，路径托管号全局唯一), 实时同步靠它认行; 别名: 文件编号
        Path        TEXT,     -- 完整文件路径(目录结尾不带反斜杠); 别名: 文件路径
        FName       TEXT,     -- 完整文件名, 含扩展名(report.tar.gz 是整串); 别名: 文件名
        FNameNoExt  TEXT,     -- 主文件名 = 最后一个'.'之前的部分(report.tar.gz 取 report.tar, 名称没有点时=整名, '.gitignore' 取空串); 目录不切(目录没有扩展名的说法, 点属于名字); 别名: 主文件名
        Ext         TEXT,     -- 最后一个'.'之后的后缀, 不含点、保留原样大小写(report.tar.gz 取 gz, 名称没有点时为空), 目录恒为空; 别名: 扩展名
        ParentName  TEXT,     -- 直接父目录的名称; 别名: 父名称
        ParentPath  TEXT,     -- 直接父目录的完整路径; 别名: 父路径
        RootDir     TEXT,     -- 文件所属的盘符根(如 'C:', 不带反斜杠; 入库恒大写, 等值 'd:' 不会命中, 要忽略大小写用 ILIKE); 别名: 根目录
        AnyParent   TEXT,     -- 任意一级祖先目录的名称(= / IN 命中其中任何一层即算, 盘符写成 'C:'); 别名: 任何父名称
        FileType    TEXT,     -- 文件类型分类名(视频/办公/程序... 分类规则由 xjs_filter_* 配置); 别名: 文件类型
        IsDir       INTEGER,  -- 1 = 目录, 0 = 文件; 别名: 是否为目录
        Depth       INTEGER,  -- 层数 = 沿父链上溯到盘的根的步数(盘符根自身=0, 它的直接子项=1); 断链的行返回已走到的层数; 别名: 层数
        ChildFileCount INTEGER, -- 该目录下直接子文件数(非目录行恒 0); 走一层子链 O(直接子项数); 别名: 直接子文件数
        ChildDirCount  INTEGER, -- 该目录下直接子目录数(非目录行恒 0); 别名: 直接子目录数
        TreeFileCount  INTEGER, -- 整棵子树里的文件数(不含各级目录); 栈递归 O(子树行数); 别名: 子树文件数
        TreeDirCount   INTEGER, -- 整棵子树里的目录数(不含自身); 别名: 子树目录数
        TreeItemCount  INTEGER, -- 整棵子树的文件+目录总数 = TreeFileCount + TreeDirCount; 别名: 子树条目数
        Size        BIGINT,   -- 文件大小(字节; 目录恒为 0, 不含子项); 比较时右侧可写 '100M'/'2G' 这类简写; 别名: 文件大小  [需开启: 文件大小]
        CreateTime  BIGINT,   -- 创建时间; WHERE 里比的是库内裸整数=自 1601-01-01 UTC 的秒数(直接写日期字符串 '2026-02-02' 引擎自动解析, 别手写裸数),
                              --   但 SELECT 出来的值已换算成 13 位 Unix 毫秒(与 xjs_db_GetCreateTime 同尺度); 别名: 创建时间  [需开启: 创建时间]
        ModTime     BIGINT,   -- 修改时间(口径同 CreateTime); 别名: 修改时间  [需开启: 修改时间]
        AccessTime  BIGINT,   -- 访问时间(口径同 CreateTime); 别名: 访问时间  [需开启: 访问时间]
        Score       INTEGER,  -- 文件评分(短整数, 上限 XJS_RATING_MAX; 用 xjs_db_GetRating 读、xjs_db_AllRating 增减, 负数为扣分; 文件改名/移动后用户加的分保留); 别名: 文件评分  [需开启: 文件评分]
        Fattr       TEXT,     -- 文件属性字母串, 按固定顺序 A S H R D I O T P C E V N U L G 拼接(有什么写什么, 无任何属性时为空串), 如隐藏+存档 = 'AH'; 别名: 文件属性  [需开启: 文件属性]
        Alias       TEXT,     -- 用户设置的别名(xjs_db_SetAlias), 未设置为空串; 别名: 别名  [需开启: 别名]
        FileContent TEXT,     -- 文件内容, 虚拟列: 只在 WHERE/SELECT 真用到时才打开文件读一遍(不走索引, 放条件的最后),
                              --   读不读得到由 xjs_db_SetFileReadLimitJSON 的黑白名单与大小限制决定, 被拦时为空内容;
                              --   Office 文档(doc/docx/xls/xlsx/ppt/pptx 等)自动抽取正文文本(UTF-8), 加密/损坏按不可读处理;
                              --   别名: 文件内容
    );
*/

#pragma once
#if defined(_WIN32)
// 说明：旧头只包含 windef.h，但 MSVC 下 windef.h 单独包含会因 winnt.h 缺少目标架构宏
// 而报 "No Target Architecture"；这里改用 windows.h（BOOL/LONG 由此可得，签名一字未改）。
#include <windows.h>
#else
// 非 Windows 构建的最小等价类型（只满足 ABI 契约的类型名，不改变任何导出签名）
#ifndef XJS_BASE_TYPES_DEFINED
#define XJS_BASE_TYPES_DEFINED
typedef int BOOL;
typedef long LONG;
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#endif
#endif
#include <stdint.h> // uint64_t

// ============================================================================
// 1. 定义调用约定
// ============================================================================
#if defined(_WIN64) || defined(__x86_64__)
    // 64位下只有一种调用约定，无需指定
    #define XJS_CALL 
#elif defined(_WIN32)
    // 32位 Windows
    #define XJS_CALL __stdcall
#else
    // 非 Windows：无 stdcall 概念（仅为跨平台编译；导出签名以 ABI 文档为准）
    #define XJS_CALL
#endif

// ============================================================================
// 2. 定义导出宏 (注意：这里不要包含 XJS_CALL)
// ============================================================================
#if defined(XJS_BUILD_DEF_EXPORTS)
    // 构建 DLL 时：导出名由 xunjieso.def 统一提供（x86 消除 __stdcall 修饰名，
    // 同时避免 __declspec(dllexport) 与 .def 重复导出告警 LNK4197）。不改动任何签名/枚举/语义。
    #define XJS_API
#elif defined(_WIN32)
    #ifdef XJS_EXPORTS
        #define XJS_API __declspec(dllexport)
    #else
        #define XJS_API __declspec(dllimport)
    #endif
#else
    // 非 Windows：显式可见性，等价 dllexport 语义
    #define XJS_API __attribute__((visibility("default")))
#endif


#ifdef __cplusplus
extern "C" {
#endif

typedef struct xjs_engine xjs_engine;
typedef struct xjs_result xjs_result;

// ============================================================================
// 枚举定义 (消除魔法数字)
// ============================================================================

/* 引擎回调事件类型 (xjs_SetCallback 的 eventType 参数)
   触发线程说明 (按物理线程; 回调内可用 xjs_GetCurrentThreadType(engine) 查当前线程类型):
   - 调用线程:       发起该 API 调用的物理线程; 类型按实际物理线程返回——通常是创建引擎的线程 XJS_THREAD_MAIN
                      或宿主其他线程 XJS_THREAD_EXTERNAL; 若在引擎回调内重入调用 API, 则为该回调所在线程类型
   - 加载线程:       异步 xjs_db_Load 的内部线程 (单线程; 同步加载走调用线程)
   - 扫描线程:       异步 xjs_db_ScanPath 的内部线程 (单线程; 同步扫描走调用线程)
   - 枚举进度线程:   扫描期间独立进度线程 (单线程, 约每 50ms)
   - 文件同步线程:   实时同步事件消费线程 (单线程; SYNC_CREATE/MODIFY/MOVE/DELETE/AFTER/PARTITION_* 在文件同步线程)
   - 其余线程:       USN 读数线程 / 目录变更监听线程 / 盘变化监视线程 / 重扫对账线程 / 延迟同步线程 / 结果删除线程 / 图标线程等, 见逐项注释
   每个事件是单线程触发还是可能来自多条物理线程, 见下方逐项注释. */
enum xjs_event_type {
    XJS_EVENT_LOAD_START       = 1,  /* 正在加载数据库 (单线程: 同步加载=调用线程; 异步加载=加载线程; 入口参数/状态预检失败不启动加载时不触发) */
    XJS_EVENT_LOAD_COMPLETE    = 2,  /* 数据库加载完成 (单线程: 同步加载=调用线程; 异步加载=加载线程, 加载失败也触发且 fileCount=0) */
    XJS_EVENT_ENUM_PARTITION   = 3,  /* 正在枚举某扫描根 (单线程: 异步扫描=扫描线程; 同步扫描=调用线程; 参数为扫描根文本(UTF-8, 仅回调期间有效): Windows 传盘符字母如 "C", POSIX 传根路径如 "/" 或 "/media/...") */
    XJS_EVENT_ENUM_PROGRESS    = 4,  /* 枚举进度 (单线程: 枚举进度线程, 独立于扫描线程的临时线程, 约每50毫秒; 同步/异步扫描相同) */
    XJS_EVENT_ENUM_COMPLETE    = 5,  /* 所有盘符枚举完成 (单线程: 异步扫描=扫描线程; 同步扫描=调用线程) */
    XJS_EVENT_ENUM_TERMINATED  = 6,  /* 遍历已终止 (单线程: 异步扫描=扫描线程; 同步扫描=调用线程; 原因: 见 xjs_enum_terminate_reason) */
    XJS_EVENT_ENUM_FAILED      = 7,  /* 遍历失败 (无可用盘符等入口检查失败; 始终由调用 xjs_db_ScanPath 的调用线程触发, 同步/异步均如此) */
    XJS_EVENT_LOAD_FAILED      = 8,  /* 异步加载失败 (单线程: 加载线程触发; 先触发本事件再触发 LOAD_COMPLETE(fileCount=0);
                                          参数: 加载状态码(xjs_load_state 正数)、错误码(xjs_error_code)、错误文本(UTF-8);
                                          同步加载失败不触发本事件, 直接用 xjs_db_Load 返回码) */
    XJS_EVENT_SYNC_CREATE      = 10, /* 同步_文件创建 (单线程: 文件同步线程触发, 引擎写锁内) */
    XJS_EVENT_SYNC_MODIFY      = 11, /* 同步_文件修改 (单线程: 文件同步线程触发, 引擎写锁内) */
    XJS_EVENT_SYNC_MOVE        = 12, /* 同步_文件移动 (单线程: 文件同步线程触发, 引擎写锁内) */
    XJS_EVENT_SYNC_DELETE      = 13, /* 同步_文件删除 (单线程: 文件同步线程触发, 引擎写锁内) */
    XJS_EVENT_SYNC_START       = 14, /* 同步_启动 (单次触发; 可能来自多条物理线程: 调用线程=xjs_sync_Start/AddPath/AddPathEx/SetDriveAutoSync/db_Clear 等 API 和同步 ScanPath/同步 Load(延迟=0 时);
                                          扫描线程=异步 ScanPath 扫描初始化及收尾启动同步; 加载线程=异步 Load 且延迟=0 时恢复同步; 延迟同步线程=加载完成延迟 8 秒后恢复同步(Windows 模块名 SnailQuickSearch.exe).
                                          回调内可用 xjs_GetCurrentThreadType 查当前物理线程; 调用线程还可能细分 MAIN/EXTERNAL) */
    XJS_EVENT_SYNC_STOP        = 15, /* 同步_停止 (单次触发; 可能来自多条物理线程: 调用线程=xjs_sync_AllStop/SetAutoStart(FALSE)/db_Clear/Destroy 及同步 ScanPath/同步 Load;
                                          扫描线程=异步 ScanPath 起始停止旧同步; 加载线程=异步 Load 停止旧同步; USN 读数线程=检测到 journal 重建/覆盖时的同步恢复失败处置.
                                          该事件位于引擎写锁内, 回调内禁止写库) */
    XJS_EVENT_SYNC_AFTER       = 16, /* 同步后_文件变化 (单线程: 文件同步线程触发, 引擎读锁内, 回调内禁止写库/等待锁; 参数: 变化JSON(UTF-8文本); 返回值忽略) */
    XJS_EVENT_SYNC_PARTITION_REMOVED = 17, /* 同步_分区被移除 (检测到已索引分区从系统消失, U盘拔出/硬盘拔出等; 单线程: 文件同步线程空闲检查触发; 回调内禁止写库/等待引擎锁; 参数: 盘符文本(UTF-8, 如 "E:"); 该盘文件行仍在库中, 是否清理由宿主决定(回调内调写库导出会被拒并置 XJS_ERROR_THREAD_FORBIDDEN, 请在回调外由宿主线程调 xjs_db_RemovePath 传盘符根); 返回值忽略) */
    XJS_EVENT_SYNC_PARTITION_ADDED   = 18, /* 同步_分区到达 (检测到新分区挂载, U盘插入/移动硬盘接入等; 需先 xjs_sync_SetDriveWatch(真); 单线程: 文件同步线程空闲检查派发, 回调内禁止写库/等待引擎锁; 引擎只发事件不自动扫描, 是否建索引由宿主决定(回调内调 xjs_db_ScanPath 会被拒并置 XJS_ERROR_THREAD_FORBIDDEN, 请在回调外由宿主线程调用); 参数: 盘符文本(UTF-8, 如 "E:"); 返回值忽略) */
    XJS_EVENT_SYNC_ERROR        = 19, /* 同步_错误 (可能来自调用线程/扫描线程/加载线程/目录变更监听线程/USN 读数线程等: 同一磁盘监听模式冲突、监听启动失败、
                                          或监听事件因队列达硬上限/内核缓冲溢出/USN 硬天花板被丢弃(错误码 XJS_ERROR_SYNC_EVENT_DROPPED=63, 丢弃类事件按 1 秒节流上报并在文本里带累计条数);
                                          参数: 目标监听路径(UTF-8)、错误码(xjs_error_code)、错误文本(UTF-8, 仅在回调期间有效);
                                          回调内禁止写库/等待引擎锁; 返回值忽略) */
    XJS_EVENT_RESULT_CREATE    = 20, /* 搜索结果_已创建 (单线程: 调用 xjs_result_Create 的物理线程触发; 通常为该引擎的创建线程或宿主其他调用线程, 若在回调内重入则为该回调线程类型) */
    XJS_EVENT_RESULT_DELETE    = 21  /* 搜索结果_即将销毁 (单线程: 引擎内部结果删除线程触发, 不区分调用线程) */
};

/* 数据库状态 (xjs_db_GetEngineState 的返回值) */
enum xjs_db_state {
    XJS_DB_STATE_IDLE    = 0, /* 空闲 */
    XJS_DB_STATE_LOADING = 1, /* 正在加载数据库 */
    XJS_DB_STATE_SAVING  = 2, /* 正在保存数据库 */
    XJS_DB_STATE_SCANNING = 3, /* 正在扫描磁盘(建立索引) */
    XJS_DB_STATE_SYNCING = 4, /* 正在同步文件变化 */
    XJS_DB_STATE_SEARCHING = 5  /* 正在搜索 */
};

/* 性能统计输出格式 (xjs_db_GetPerformanceText / xjs_db_GetScanPerformanceText / xjs_sync_GetPerformanceText 的 format 参数) */
enum xjs_perf_format {
    XJS_PERF_FORMAT_TEXT = 0, /* 树形文本(默认; 与旧版逐字节一致, 复制/日志用) */
    XJS_PERF_FORMAT_JSON = 1  /* 结构化 JSON(节点数组 + 附注, 见 文档/JSON契约.md; 其它值按 TEXT 处理) */
};

/* 数据库加载状态码 (xjs_db_Load 的返回值; 一码一义: 负数=未发起加载, 正数=已发起但失败) */
enum xjs_load_state {
    XJS_LOAD_OK                  =  0, /* 成功(异步加载时=已提交, 真实成败见"加载完成"回调) */
    XJS_LOAD_INVALID_ENGINE      = -1, /* 引擎句柄为空 */
    XJS_LOAD_EMPTY_PATH          = -2, /* 路径为空(错误码 XJS_ERROR_INVALID_ARG) */
    XJS_LOAD_FILE_NOT_FOUND      = -3, /* 数据库文件不存在(错误码 XJS_ERROR_DB_FILE_NOT_FOUND) */
    XJS_LOAD_SCANNING_OR_LOADING = -4, /* 正在遍历/加载, 不能再次加载(错误码 XJS_ERROR_SCANNING/XJS_ERROR_DB_BUSY) */
    XJS_LOAD_BUSY                = -5, /* 数据库正忙, 正在保存/搜索等(错误码 XJS_ERROR_DB_BUSY) */
    XJS_LOAD_WRITELOCK_FAILED    = -6, /* 获取数据库写锁失败(超时/被占用, 错误码 XJS_ERROR_DB_BUSY) */
    XJS_LOAD_THREAD_FORBIDDEN    = -7, /* 引擎内部线程内禁止发起加载/扫描等写状态操作(错误码 XJS_ERROR_THREAD_FORBIDDEN) */
    XJS_LOAD_OPEN_FAILED         =  1, /* 文件打不开/无读取权限/映射创建失败 */
    XJS_LOAD_VERSION_MISMATCH    =  2, /* 格式版本不匹配(旧库拒载), 请重新建立索引 */
    XJS_LOAD_HWID_MISMATCH       =  3, /* 硬件码不匹配(文件来自其他电脑), 请重新建立索引 */
    XJS_LOAD_FIELDTABLE_CORRUPT  =  4, /* 字段表段损坏 */
    XJS_LOAD_ROWDATA_CORRUPT     =  5, /* 行数据段损坏 */
    XJS_LOAD_NAMEBLOB_CORRUPT    =  6, /* 文件名blob段损坏, 半载内存已清空, 请重新建立索引 */
    XJS_LOAD_ALIAS_CORRUPT       =  7, /* 别名溢出表段损坏, 已清库, 请重新建立索引 */
    XJS_LOAD_SYNC_RESTORE_FAILED =  8  /* 加载成功但USN同步监听恢复失败, 已清库, 需重新遍历 */
};

/* 搜索结果回调事件类型 (xjs_result_SetCallback 的 eventType 参数)
   触发线程说明 (按物理线程; 回调内可用 xjs_GetCurrentThreadType(engine) 查当前线程类型):
   - 搜索线程:     搜索线程本体与搜索线程池的并行工作线程, 不区分是否为 TBB 线程;
                   搜索类回调可能多线程触发 (多个物理线程都返回 XJS_THREAD_SEARCH), 见逐项注释
   - 调用线程:     调用相关 API 的物理线程; 若在引擎回调内重入调用 API, 则为该回调所在线程类型
   - 文件同步线程: 实时同步事件消费线程; 结果 CHANGE 还可能来自重扫对账线程/扫描线程/调用线程
   - 异步图标线程: 每个结果对象一条后台图标线程 (单线程; 多个结果对象之间可并发) */
enum xjs_result_event_type {
    XJS_RESULT_EVENT_BEFORE   = 1,  /* 即将搜索，返回非0拦截; 单线程: 搜索线程(搜索线程本体, 非并行工作线程) */
    XJS_RESULT_EVENT_PROCESS  = 2,  /* 搜索过程函数; 可能多线程触发: 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 按物理线程统一为搜索线程) */
    XJS_RESULT_EVENT_WAIT     = 3,  /* 搜索等待; 单线程: 调用线程(按实际物理线程返回; 仅 waitComplete=TRUE 时, 在等待循环中按时间反复触发) */
    XJS_RESULT_EVENT_COMPLETE = 4,  /* 搜索完成; 单线程: 搜索线程(搜索线程本体触发; 即使 waitComplete=TRUE 也不在调用线程触发) */
    XJS_RESULT_EVENT_CHANGE   = 10, /* 搜索结果变化; 可能多线程来源(单次触发在一条物理线程上):
                                          文件同步线程(同步消费批末待定变化通知, 读锁内) /
                                          重扫对账线程(监听丢事件对账后) /
                                          扫描线程(异步 ScanPath 删旧根/排除目录通知结果) /
                                          调用线程(xjs_db_RemovePath/RemovePathEx/AddExcludedDir 及同步 ScanPath 删路径, 按实际物理线程返回);
                                          不是搜索线程回调; 锁上下文随来源不同, 回调内禁止写库/等待锁 */
    XJS_RESULT_EVENT_DRAW_ICON = 11, /* 图标绘制事件; 单线程: 该结果对象的异步图标线程(非主线程; 多个结果对象各有自己的图标线程, 可并发); 末尾参数: 回调信息(UTF-8, 见 xjs_result_GetFileIco) */
    XJS_RESULT_EVENT_FAILED   = 12,  /* 搜索失败(如正则创建失败); 单线程: 搜索线程(搜索线程本体触发), 参数为错误JSON(UTF-8) */
    XJS_RESULT_EVENT_ICON_ASK = 13,  /* 询问继续获取图标; 单线程: 该结果对象的异步图标线程在真实获取图标之前触发(搜索结果读锁内, 回调内禁止写库/等待锁); 返回: 非0=继续获取, 0=放弃当前图标; 参数: 搜索指纹, 文件ID, 表项索引, 图标大小, 回调信息(UTF-8) */
    XJS_RESULT_EVENT_PARTIAL = 14,  /* 结果增量更新; 单线程: 搜索线程(搜索线程本体触发): 搜索进行中已把一批命中追加到结果集尾部, 宿主按[累计数量]刷新行数/追加行, 无需重排(已追加内容始终是最终结果的前缀, [搜索完成]时不会移位)
                                       参数: 搜索指纹, 本次新增数量, 累计结果数量, 已扫描候选数, 候选总数 (后两项给出进度分母, 未读取正文的快查询不触发本事件) */
    XJS_RESULT_EVENT_SNIPPET  = 15, /* 内容片段回调; 可能多线程触发: 搜索线程(搜索线程本体 + 搜索线程池并行工作线程; 文件内容 FileContent 命中时当场推送命中处的上下文片段), 引擎不留存(宿主自己按文件ID建表)
                                       参数: 搜索指纹, 文件ID, 片段UTF8指针, 片段字节长度, 关键词字节偏移(相对片段起点), 关键词字节长度, 行号(1基)
                                       覆盖 ~/~* 与 LIKE/ILIKE/等于 及 LOWER/UPPER 折叠比较; 片段总长<=片段上限(默认 XJS_SNIPPET_LIMIT_DEFAULT, 见 xjs_result_SetSnippetLimit)且关键词完整落在其中
                                       未注册本回调时引擎完全不计算片段; 注册即开启, 与SQL是否带ORDER BY/LIMIT无关 */
    XJS_RESULT_EVENT_PROGRESS = 16, /* 执行进度; 可能多线程触发: 搜索线程(搜索线程本体 + 搜索线程池并行工作线程)触发: 只报进度, 不追加结果.
                                       参数: 搜索指纹, 已扫描数, 候选总数, 标志位(见 xjs_result_progress_flag)
                                       用于 GROUP BY MD5(FileContent) / ORDER BY MD5(FileContent) / SELECT MD5(FileContent) 等
                                        需要读取文件正文、但不会触发 PARTIAL 的慢查询; 计数按阶段重新起算(扫描/排序/输出),
                                       宿主只刷新当前阶段进度, 不得据此改结果行数或清结果快照 */
    XJS_RESULT_EVENT_BEFORE_READ_CONTENT = 17 /* 即将读取文件内容; 可能多线程触发: 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 不区分 TBB).
                                       触发方式: 先调用 xjs_result_SetCallback(result, XJS_RESULT_EVENT_BEFORE_READ_CONTENT, callback, userData) 注册;
                                       仅当本次搜索为判定内容条件而准备读取该文件的 FileContent 正文时触发(通配符/正则“内容包含”过滤、
                                       SQL WHERE 中把 FileContent 用作条件等), 不是每个候选都会触发;
                                       未注册本回调时引擎完全不调用、无额外开销; 纯 SELECT FileContent/MD5(FileContent) 取值、
                                       排序/分组取值、Lua 脚本读取正文和单文件增量复评估(同步线程写锁内)不走本回调.
                                       参数: 搜索指纹, 文件ID, 文件完整路径(UTF-8, 仅回调期间有效), 文件大小(字节, 库内记录值; 未知为 0)
                                       返回: 见 xjs_before_read_content_action (0=保持默认; 1=禁止读取搜索(不命中);
                                             2=跳过黑白名单限制参与搜索; 3=无条件命中(引擎不需要读文件了)); 其它值按 0 处理
                                       searchFingerprint 不等当前指纹/对象失效时不触发; 触发时持引擎读锁且不持搜索结果写锁,
                                       userData 需自行同步; 回调内禁止写库/申请写锁/长时间阻塞 */,
    XJS_RESULT_EVENT_AFTER_READ_CONTENT = 18 /* 读取文件内容完成; 可能多线程触发: 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 不区分 TBB).
                                       触发方式: 先调用 xjs_result_SetCallback(result, XJS_RESULT_EVENT_AFTER_READ_CONTENT, callback, userData) 注册;
                                       仅在与 BEFORE_READ_CONTENT 相同的“内容条件判定”路径中真正发起读取文件正文后触发一次
                                       (读取成功或失败都触发), 不是每个候选都会触发; BEFORE_READ_CONTENT 返回 1/3 未读盘时不触发;
                                       未注册本回调时引擎不记录耗时、不触发、无额外开销;
                                       纯 SELECT FileContent/MD5(FileContent) 取值、排序/分组取值、Lua 脚本读取正文和单文件增量复评估不走本回调.
                                       参数: 搜索指纹, 文件ID, 文件完整路径(UTF-8, 仅回调期间有效), 读取结果状态(xjs_content_read_status),
                                             抽出的正文或读取到的字节数(失败/跳过为 0), 读取耗时毫秒(>=0)
                                       返回: 无
                                       searchFingerprint 不等当前指纹/对象失效时不触发; 触发时持引擎读锁且不持搜索结果写锁,
                                       userData 需自行同步; 回调内禁止写库/申请写锁/长时间阻塞 */
};

/* XJS_RESULT_EVENT_BEFORE_READ_CONTENT 回调的返回值
   0=保持默认: 按当前读取大小限制与黑白名单正常读盘并匹配;
   1=禁止读取搜索(不命中): 不读盘, 该文件本次 FileContent 内容条件直接判不命中(SQL 的 NOT/OR 等逻辑照常组合;
      若该行仍因其它条件命中并投影 FileContent, 则该行正文为空);
   2=跳过黑白名单限制参与搜索: 跳过白名单/黑名单规则(仍受单文件读取大小限制与单次硬上限约束), 读盘后正常匹配;
   3=无条件命中(引擎不需要读文件了): 不读盘, 该文件本次 FileContent 内容条件直接判命中(其它非内容条件仍照常求值;
      不产生内容片段; 若同一查询还有 SELECT FileContent 投影则该行正文为空). */
enum xjs_before_read_content_action {
    XJS_BEFORE_READ_CONTENT_DEFAULT      = 0, /* 保持默认 */
    XJS_BEFORE_READ_CONTENT_FORBID       = 1, /* 禁止读取搜索(不命中) */
    XJS_BEFORE_READ_CONTENT_BYPASS_LIMIT = 2, /* 跳过黑白名单限制参与搜索 */
    XJS_BEFORE_READ_CONTENT_FORCE_MATCH  = 3  /* 无条件命中(引擎不需要读文件了) */
};

/* XJS_RESULT_EVENT_AFTER_READ_CONTENT 回调的读取结果状态 */
enum xjs_content_read_status {
    XJS_CONTENT_READ_OK              = 0, /* 读取成功(普通文件为原样字节; Office 文档为抽取后的 UTF-8 正文) */
    XJS_CONTENT_READ_RULE_SKIPPED    = 1, /* 被文件读取黑白名单/规则拒绝 */
    XJS_CONTENT_READ_TOO_LARGE       = 2, /* 超过单文件读取大小限制 */
    XJS_CONTENT_READ_OPEN_FAILED     = 3, /* 路径/文件信息无效或打开失败(不存在/无权限等) */
    XJS_CONTENT_READ_FAILED          = 4, /* 读取文件阶段失败 */
    XJS_CONTENT_READ_EXTRACT_FAILED  = 5, /* Office 文档正文抽取失败(加密/损坏/不支持等) */
    XJS_CONTENT_READ_CANCELED        = 6, /* 搜索被取消/放弃 */
    XJS_CONTENT_READ_UNSUPPORTED     = 7  /* 不支持读取的文件(如目录) */
};

/* 引擎物理线程类型 (xjs_GetCurrentThreadType 的返回值)
   按当前物理线程实际所属的引擎线程返回, 不按回调事件推断; 搜索线程本体与搜索并行工作线程统一为 XJS_THREAD_SEARCH.
   同步 API 在宿主线程上触发的回调返回调用线程类型 (创建引擎线程=XJS_THREAD_MAIN, 其余=XJS_THREAD_EXTERNAL);
   若在引擎回调内重入调用同步 API, 则返回该回调所在物理线程类型. engine 可传 NULL, 此时只返回当前线程 TLS 标记(未标记返回 XJS_THREAD_EXTERNAL). */
enum xjs_thread_type {
    XJS_THREAD_EXTERNAL = 0,  /* 外部线程: 宿主/调用线程(非创建引擎的线程; 同步 API 回调通常在此) */
    XJS_THREAD_MAIN = 1,      /* 创建引擎的线程(xjs_Create 所在线程) */
    XJS_THREAD_LOAD = 2,      /* 异步加载数据库线程(单线程; 同步加载走调用线程) */
    XJS_THREAD_SCAN = 3,      /* 异步扫描/重建索引线程(单线程; 同步 ScanPath 走调用线程) */
    XJS_THREAD_ENUM_PROGRESS = 4, /* 枚举进度提示线程(扫描期间独立临时线程, 单线程) */
    XJS_THREAD_FILE_SYNC = 5, /* 文件同步线程: 实时同步事件消费线程(单线程; SYNC_CREATE/MODIFY/MOVE/DELETE/AFTER/PARTITION_REMOVED/PARTITION_ADDED 与同步批末结果 CHANGE 在此; SYNC_START/STOP 可能由其他线程触发) */
    XJS_THREAD_USN_READER = 6,/* USN 读数线程(Windows 每监控卷一条; 检测到 journal 重建/覆盖的同步恢复失败处置可能触发 SYNC_STOP) */
    XJS_THREAD_DIR_WATCH = 7, /* 目录变更监听线程(Windows API 监听/POSIX inotify 每监听根一条; macOS FSEvents 为串行队列回调线程) */
    XJS_THREAD_DRIVE_WATCH = 8, /* 盘变化监视线程(平台信号源/系统回调线程 + 对账线程, 可能多条物理线程; 不直接触发宿主回调) */
    XJS_THREAD_SEARCH = 9,    /* 搜索线程: 搜索线程本体 + 搜索线程池并行工作线程(不区分 TBB); 搜索类回调可能多线程触发 */
    XJS_THREAD_RECHECK = 10,  /* 重扫对账线程(监听丢事件后的根子树对账, 单线程) */
    XJS_THREAD_DELAY_SYNC = 11, /* 延迟自动恢复同步线程(仅 Windows 下模块名为 SnailQuickSearch.exe 时加载完成延迟 8 秒恢复, 单线程; 其他进程延迟=0 时直接在加载/调用线程恢复同步) */
    XJS_THREAD_RESULT_DELETE = 12, /* 搜索结果异步删除线程(单线程; 触发 RESULT_DELETE) */
    XJS_THREAD_ICON = 13,     /* 搜索结果异步图标线程(每个结果对象一条; 触发 ICON_ASK/DRAW_ICON) */
    XJS_THREAD_CACHE_CLEAN = 14 /* 图标内存缓存清理线程(Windows 路径/后缀 2 个缓存各一条, 共 2 条; 内部定时清理, 不触发宿主回调) */
};

/* 执行进度标志 (XJS_RESULT_EVENT_PROGRESS 的 flags 参数; 位掩码) */
enum xjs_result_progress_flag {
    XJS_RESULT_PROGRESS_READ_CONTENT = 1 /* 本阶段正在读取文件正文 (宿主可显示"正在读取文件内容…") */
};

/* 搜索关键词类型 (xjs_result_Query 的 keywordType 参数; 类型必须强制指定: 0/1/2 为强制类型, -2 为多重搜索, -3 为Lua过滤, -4 为Lua执行(脚本即程序)) */
enum xjs_keyword_type {
    XJS_KEYWORD_LUA_EXEC = -4, /* Lua执行模式(脚本即程序, 经 xjs_result_Query 以本类型提交): 脚本自主遍历数据库/自主排序/return ID数组=最终结果 */
    XJS_KEYWORD_LUA      = -3, /* Lua过滤(过滤模式, 多线程): 搜索词为Lua脚本, 每文件求值布尔谓词; 宿主多线程驱动, 可作多重搜索阶段 {"搜索模式":"Lua"}; 环境 f 表见 Lua脚本示例 目录 */
    XJS_KEYWORD_MULTI    = -2, /* 多重搜索(JSON链式搜索): 搜索词为JSON数组 [{"搜索模式":"通配符","搜索词":"你好"},...]; 先搜索A再以A的结果为基础继续搜索B; 多重搜索里不允许嵌套多重搜索 */
    XJS_KEYWORD_WILDCARD = 0,  /* 通配符(强制) */
    XJS_KEYWORD_REGEX    = 1,  /* 正则表达式(强制) */
    XJS_KEYWORD_SQL      = 2   /* SQL语句(强制) */
};

/* 子项计数模式 (xjs_db_GetChildrenCount 的 mode 参数) */
enum xjs_children_count_mode {
    XJS_CHILDREN_TREE_FILES   = 0, /* 子树全部文件(递归整个子树, 不含文件夹) */
    XJS_CHILDREN_TREE_DIRS    = 1, /* 子树全部文件夹(递归整个子树) */
    XJS_CHILDREN_TREE_ALL     = 2, /* 子树文件+文件夹(递归整个子树) */
    XJS_CHILDREN_DIRECT_FILES = 3, /* 直接子文件(仅当前目录下的直接子项) */
    XJS_CHILDREN_DIRECT_DIRS  = 4  /* 直接子文件夹(仅当前目录下的直接子项) */
};

/* 盘类型 (xjs_db_GetDrivesJson 的 driveType 参数)
   除 XJS_DRIVE_ALL 外的各档与系统 GetDriveType 的取值一致;
   XJS_DRIVE_ALL 在本 API 的语义是"全部", 与 GetDriveType 的 DRIVE_UNKNOWN 不是一回事, 别拿 DRIVE_UNKNOWN 当"全部"传 */
enum xjs_drive_type {
    XJS_DRIVE_ALL       = 0, /* 全部盘(本 API 专用语义, 不等于 DRIVE_UNKNOWN) */
    XJS_DRIVE_REMOVABLE = 2, /* 可移动磁盘(U盘) */
    XJS_DRIVE_FIXED     = 3, /* 固定硬盘 */
    XJS_DRIVE_REMOTE    = 4, /* 网络盘 */
    XJS_DRIVE_CDROM     = 5, /* 光驱 */
    XJS_DRIVE_RAM       = 6  /* RAM 磁盘 */
};

/* 查询提示词类型 (xjs_Query_GetPrompt 的 promptType 参数) */
enum xjs_prompt_type {
    XJS_PROMPT_SEARCH_PROCESS = 0, /* 搜索过程提示词(过滤模式脚本, 对应 XJS_KEYWORD_LUA) */
    XJS_PROMPT_GLOBAL_SEARCH  = 1, /* 全局搜索提示词(执行模式脚本, 对应 XJS_KEYWORD_LUA_EXEC) */
    XJS_PROMPT_COLLECTION     = 2, /* 合集提示词(前两种的合并去重版) */
    XJS_PROMPT_SQL            = 3  /* SQL 搜索提示词 */
};

/* SQL 输出字段类型 (xjs_result_GetSQLFieldType 的返回值; xjs_result_GetSQLJson 的 "类型" 键同源同值) */
enum xjs_sql_field_type {
    XJS_SQL_FIELD_UNKNOWN   = 0, /* 未知 */
    XJS_SQL_FIELD_TEXT      = 1, /* 文本(text) */
    XJS_SQL_FIELD_INT       = 2, /* 整数(int32) */
    XJS_SQL_FIELD_INT64     = 3, /* 长整数(int64) */
    XJS_SQL_FIELD_BOOL      = 4, /* 布尔(bool) */
    XJS_SQL_FIELD_FLOAT     = 5, /* 单精度浮点(float) */
    XJS_SQL_FIELD_DOUBLE    = 6, /* 双精度浮点(double) */
    XJS_SQL_FIELD_DATE      = 7, /* 日期(date, 内部为 1970-01-01 起天数) */
    XJS_SQL_FIELD_TIME      = 8, /* 时间(time, 内部为当天毫秒) */
    XJS_SQL_FIELD_DATETIME  = 9  /* 日期时间(datetime, 内部为 UTC Unix 毫秒) */
};

/* 自定义字段类型常量 (xjs_field_Create / xjs_field_GetType 使用; 数值与 xjs_sql_field_type 一一对应) */
enum xjs_field_type {
    XJS_FIELD_TYPE_UNKNOWN  = 0,
    XJS_FIELD_TYPE_STRING   = 1, /* UTF-8 字符串(最长 65535 字节) */
    XJS_FIELD_TYPE_INT      = 2, /* 有符号 32 位整数 */
    XJS_FIELD_TYPE_INT64    = 3, /* 有符号 64 位整数 */
    XJS_FIELD_TYPE_BOOL     = 4, /* 布尔值 */
    XJS_FIELD_TYPE_FLOAT    = 5, /* IEEE-754 单精度有限浮点 */
    XJS_FIELD_TYPE_DOUBLE   = 6, /* IEEE-754 双精度有限浮点 */
    XJS_FIELD_TYPE_DATE     = 7, /* 日期: 1970-01-01 起天数(int32) */
    XJS_FIELD_TYPE_TIME     = 8, /* 时间: 当天毫秒 0..86399999(int32) */
    XJS_FIELD_TYPE_DATETIME = 9  /* 日期时间: UTC Unix 纪元毫秒(int64) */
};

/* SQL 排序方向 (xjs_result_GetSQLSortDescending 的返回值) */
enum xjs_sql_sort_dir {
    XJS_SQL_SORT_ASC  = 0, /* 升序(ASC) */
    XJS_SQL_SORT_DESC = 1  /* 降序(DESC) */
};

/* 图标获取参数常量 (xjs_result_GetFileIco 的 itemIndex / iconSize 参数) */
enum xjs_icon_opt {
    XJS_ICON_SYNC_GET = -1, /* itemIndex 传本值 = 同步获取(直接返回真实图标, 不触发回调事件) */
    XJS_ICON_SIZE_16  = 16, /* 常用图标边长 16 */
    XJS_ICON_SIZE_32  = 32  /* 常用图标边长 32 */
};

/* XJS_RESULT_EVENT_PROCESS 回调的返回值
   1 (XJS_SEARCH_PROCESS_STOP_KEEP) = 预留值，当前版本等同 0 继续搜索；
   -1 (STOP_DISCARD) = 停止并丢弃已产出结果 */
enum xjs_search_process_action {
    XJS_SEARCH_PROCESS_CONTINUE     = 0,  /* 继续搜索 */
    XJS_SEARCH_PROCESS_STOP_DISCARD = -1, /* 停止搜索并抛弃已搜到的全部结果 */
    XJS_SEARCH_PROCESS_STOP_KEEP    = 1   /* 预留值：等同 CONTINUE（当前版本不实现停止保留） */
};

/* XJS_RESULT_EVENT_WAIT 回调的返回值
   -1 为正式口径; 历史口径 1 亦按停止等待处理(兼容保留), 新代码请统一用 -1 */
enum xjs_search_wait_action {
    XJS_SEARCH_WAIT_CONTINUE = 0,  /* 继续等待 */
    XJS_SEARCH_WAIT_STOP     = -1  /* 停止等待(搜索本身继续) */
};

/* XJS_EVENT_ENUM_TERMINATED 回调的 reason 参数 (遍历终止原因) */
enum xjs_enum_terminate_reason {
    XJS_ENUM_TERMINATE_USER = 0, /* 用户调用停止遍历(xjs_db_StopScan)主动终止 */
    XJS_ENUM_TERMINATE_EXIT = 1  /* 程序退出 */
};

/* xjs_db_TraverseChildrenCallback 的返回值 (子项遍历) */
enum xjs_traverse_action {
    XJS_TRAVERSE_CONTINUE = 0, /* 继续遍历 */
    XJS_TRAVERSE_STOP     = 1  /* 停止遍历 */
};

/* XJS_EVENT_SYNC_AFTER 回调 JSON 的 "变化类型" 键取值 (JSON 里是十进制数, 此处为具名对照) */
enum xjs_sync_change_kind {
    XJS_SYNC_CHANGE_CREATE = 1, /* 新建 */
    XJS_SYNC_CHANGE_DELETE = 2, /* 删除 */
    XJS_SYNC_CHANGE_MODIFY = 3, /* 修改 */
    XJS_SYNC_CHANGE_RENAME = 4  /* 重命名 */
};

/* 文件类型编号的保留值与自定义区间 (数据库 文件类型 字段、筛选器配置的 类型 键、筛选分类列表的 类型 键同一套) */
enum xjs_file_type_reserved {
    XJS_FILETYPE_ALL        = 0,   /* 全部(系统保留) */
    XJS_FILETYPE_CUSTOM_MIN = 1,   /* 自定义分类编号下界 */
    XJS_FILETYPE_CUSTOM_MAX = 254, /* 自定义分类编号上界 */
    XJS_FILETYPE_DIR        = 255  /* 目录(系统保留) */
};

/* 内容片段字节上限 (xjs_result_SetSnippetLimit 的 byteLimit 参数) */
enum xjs_snippet_limit {
    XJS_SNIPPET_LIMIT_DEFAULT = 1024, /* 默认片段字节上限 */
    XJS_SNIPPET_LIMIT_MIN     = 64,   /* 入参钳制下界 */
    XJS_SNIPPET_LIMIT_MAX     = 8192  /* 入参钳制上界 */
};

/* SQL 结果 JSON 的分页参数 (xjs_result_GetSQLJson 的 maxRows 参数) */
enum xjs_sqljson_rows {
    XJS_SQLJSON_ROWS_DEFAULT = 1000,   /* <=0 时按本值 */
    XJS_SQLJSON_ROWS_MAX     = 100000  /* 超过本值被截断 */
};

/* 字段容量上限 (两处语义不同, 各自使用, 不要混用) */
enum xjs_field_limit {
    XJS_RATING_MAX      = 32767, /* 文件评分上限(短整数上限) */
    XJS_ALIAS_MAX_BYTES = 32767  /* 别名 UTF-8 字节上限(落盘长度字段仅15位可用, bit15为占位标记) */
};

/* 自定义字段容量上限 (与引擎内部存储/二进制段落上限一致) */
enum xjs_custom_field_limit {
    XJS_FIELD_MAX_COUNT        = 4096,  /* 最多字段定义数 */
    XJS_FIELD_MAX_NAME_BYTES   = 64,    /* 字段名 UTF-8 字节上限 */
    XJS_FIELD_MAX_STRING_BYTES = 65535  /* 字符串值 UTF-8 字节上限 */
};

// ============================================================================
// 辅助函数
// ============================================================================
// 格式化文件大小(返回"5.2 GB")
// size: 文件大小(字节)
XJS_API const char* XJS_CALL xjs_util_FormatFileSize(long long size);


// 格式化时间(返回:"2023-10-24 15:30:00"; 传入0返回空字符串)
// msTimestamp: 毫秒时间戳
XJS_API const char* XJS_CALL xjs_util_FormatTimestamp(long long msTimestamp);

/* 通配符匹配开关掩码 (xjs_util_WildcardMatch 的 flags 参数; 按位或, 位为0=该功能关闭)
   两个现成的组合(见枚举成员 XJS_WILD_SEARCH_DEFAULT / XJS_WILD_KERNEL_DEFAULT):
     XJS_WILD_SEARCH_DEFAULT —— 本引擎[通配符搜索]的默认口径(不分大小写, 不开同音/简繁/缩写), 想让单条判定与搜索结果一致就传这个
     XJS_WILD_KERNEL_DEFAULT —— 匹配内核自己的默认掩码(含区分大小写与拼音整词对齐)
   注: XJS_WILD_RESERVED_SHAPE(形近字) 为内核保留位, 请勿使用 */
enum xjs_wildcard_flag {
    XJS_WILD_QUESTION     = 1,    /* ? 匹配单个字符 */
    XJS_WILD_STAR         = 2,    /* * 匹配任意长度(含空) */
    XJS_WILD_CASE         = 4,    /* 区分大小写; 位为0时 ASCII 不分大小写 */
    XJS_WILD_FULLWIDTH    = 8,    /* 全角/半角互认(Ｗｉｎｄｏｗｓ ≈ Windows) */
    XJS_WILD_TRADITIONAL  = 16,   /* 简繁互搜(臺≈台; 仅 BMP 内单字对应) */
    XJS_WILD_PINYIN_FIRST = 32,   /* 拼音首字母("ws" 命中 "文书") */
    XJS_WILD_PINYIN_ALL   = 64,   /* 拼音全拼("wenshu" 命中 "文书") */
    XJS_WILD_PINYIN_EXACT = 128,  /* 拼音须整词对齐: 置真时 "算" 只被 "suan" 命中("sua" 不算); 置假时允许前缀("sua" 也命中 "算") */
    XJS_WILD_ABBREV       = 256,  /* 英文混合缩写("vs2022" 命中 "Visual Studio 2022"; 会迫使字母类查询放弃字面快路径, 较慢) */
    XJS_WILD_HOMOPHONE    = 512,  /* 同音别字容错(汉字按同音互为相等; 中文查询一律走模糊匹配, 较慢) */
    XJS_WILD_SEARCH_DEFAULT = XJS_WILD_QUESTION | XJS_WILD_STAR | XJS_WILD_FULLWIDTH | XJS_WILD_PINYIN_FIRST | XJS_WILD_PINYIN_ALL, /* 搜索端默认口径: 不分大小写, 不开同音/简繁/缩写 */
    XJS_WILD_KERNEL_DEFAULT = XJS_WILD_QUESTION | XJS_WILD_STAR | XJS_WILD_CASE | XJS_WILD_FULLWIDTH | XJS_WILD_PINYIN_EXACT, /* 匹配内核自己的默认掩码(含区分大小写与拼音整词对齐) */
    XJS_WILD_RESERVED_SHAPE = 1024  /* 形近字保留位(内核保留, 请勿使用) */
};

// 通配符(模糊)匹配单条判定: 与引擎[通配符搜索]同一套匹配内核, 纯计算, 不碰引擎与数据库, 无需加锁, 任意线程可调
// text: 被匹配文本(UTF-8, 以结束符收尾); NULL 按不匹配处理
// pattern: 匹配模式(UTF-8, 以结束符收尾); NULL 按不匹配处理
// flags: 参见 xjs_wildcard_flag 按位或; 整串口径 —— 模式不含 * ? 时要求整条文本匹配,
//        "pdf" 只命中恰为 pdf 的文本, 想判"包含"请自己写 "*pdf*";
//        竖线或 / 空格且 / 纯文本自动加星 是搜索词预处理(文本条件匹配器)的事, 本函数不做
// matchScore: 输出参数, 指向 float, 匹配成功时写入匹配度(0.0-100.0); 传 NULL 则不统计; 未命中时归 0(同旧源 vpkg_文本操作.cpp:3985 入口写 0)
// 返回 TRUE=匹配, FALSE=不匹配或指针参数为 NULL
// 要和[通配符搜索]的判定口径一致(或/且/加星)并顺带取高亮片段, 用下面的 xjs_util_WildcardMatchEX
XJS_API BOOL XJS_CALL xjs_util_WildcardMatch(const char* text, const char* pattern, unsigned int flags, float* matchScore);

// 通配符匹配的高亮版: 判定与[通配符搜索]界面同口径(文本条件匹配器一趟过), 命中后额外抽出"文本里该点亮的片段", 返回 JSON 数组文本, 供宿主画高亮(不必自己按 * 拆模式)
// 与 xjs_util_WildcardMatch 的差别就在搜索词预处理: 竖线或 / 空格且 / 引号分组 / 纯文本自动加星 ——
//   "报表" 在本函数能命中 "12月报表.xlsx"(等价 "*报表*"), 在 xjs_util_WildcardMatch 里要求整串相等
//   判定与抽段是同一次匹配的两个产物, 不会出现"判定命中却抽不到片段"
//   不做斜杠归一与路径拆段(那是搜索端按 文件名/父目录 分列提取时的预处理), 传进来什么模式就按什么模式抽段
// text/pattern/flags/matchScore: 同 xjs_util_WildcardMatch; flags 建议传搜索端这一趟的同一份掩码(引擎默认 XJS_WILD_SEARCH_DEFAULT), 传内核默认 XJS_WILD_KERNEL_DEFAULT(含区分大小写|拼音完全匹配)会与界面高亮不一致
//   英文缩写位由内核按扩展名白名单自行收口, 调用方不必先收紧掩码; matchScore 命中时写入累加匹配度(贡献=得分×命中长度/总长, 逐个且项累加)
// 返回值(UTF-8): 空字符串=未命中或 text/pattern 为 NULL; 命中=JSON数组, 如 ["文档",".txt"]
//   元素是文本中真实命中的片段: 拼音/首拼命中时给出被吃掉的整词或词首字母段(如 "ws" 命中 "文档" 给出 "文档"), 英文缩写命中会切成 D/S/H 这类多段, 模式里没有字面段时数组为空(如整串 "*")
//   注意: 返回指针是线程本地缓冲, 同线程下一次返回缓冲的调用会覆盖, 请第一时间拷贝
XJS_API const char* XJS_CALL xjs_util_WildcardMatchEX(const char* text, const char* pattern, unsigned int flags, float* matchScore);

// ============================================================================
// 异常捕获
// ============================================================================
// 异常回调 (xjs_EnableException 的 exceptionCallback 参数)
// 签名同系统异常过滤器: 收到异常信息指针, 返回处理结果; 不处理的异常必须返回 EXCEPTION_CONTINUE_SEARCH(0) 放行
// 注意: 该回调会同时注册为"首个VEH+未处理异常过滤器", 因此也会先于 __try 收到首次机会异常
//      (含断点/单步/OutputDebugString 等良性异常), 需自行识别放行, 详见内置默认处理的白名单行为
// 触发线程: 在发生异常的物理线程上同步触发(不汇总、不切换线程; 可能是任意宿主线程或引擎内部线程, 含搜索并行工作线程);
//      回调签名无 engine 参数, 需要线程类型可调 xjs_GetCurrentThreadType(NULL) 取 TLS 标记(未标记的宿主线程返回 XJS_THREAD_EXTERNAL)
typedef LONG (XJS_CALL* xjs_ExceptionCallback)(struct _EXCEPTION_POINTERS* exceptionPointers);

// 启用异常捕获 (全局SEH异常处理器, 对全部API/全部线程生效; 默认关闭)
// 默认处理: 捕获到异常时写崩溃日志(xunjieso_捕获崩溃N.txt)并弹出错误框, 避免进程直接崩溃; 捕获后继续执行旧异常处理器
// enableTry: 是否启用内部try-catch保护
// exceptionCallback: 外部自定义异常回调(见 xjs_ExceptionCallback); 传 NULL(0) 使用内置默认处理
XJS_API void XJS_CALL xjs_EnableException(BOOL enableTry, xjs_ExceptionCallback exceptionCallback);

// 禁用异常捕获 (卸载全局SEH异常处理器)
XJS_API void XJS_CALL xjs_DisableException();

// ============================================================================
// 引擎 API
// ============================================================================

// 创建引擎，返回文件引擎句柄
// 别名/筛选器配置不再在创建时传入, 改为运行期设置:
//   别名:     xjs_alias_SetAliasJSON / xjs_alias_GetAliasJSON
//   筛选器:   xjs_filter_SetFilterJSON / xjs_filter_GetFilterJSON
//   读取限制: xjs_db_SetFileReadLimitJSON / xjs_db_GetFileReadLimitJSON (同样不随数据库保存, 每次启动都要重设)
XJS_API xjs_engine* XJS_CALL xjs_Create(void);

// 销毁引擎 (会先等待内部各线程退出, 并自动销毁所有未释放的 xjs_result*; 销毁后请勿再使用该引擎句柄)
// 引擎内部线程(搜索/加载/扫描/同步/图标等后台线程)内或宿主回调持引擎读/写锁期间调用会被拒绝: 引擎保持存活并置 XJS_ERROR_THREAD_FORBIDDEN(73), 请在回调外销毁
XJS_API void XJS_CALL xjs_Destroy(xjs_engine* engine);

// 设置用户设定的默认文件引擎句柄 (仅供上层便捷使用, 内部API不隐式消费; 引擎销毁时会自动清空)
XJS_API void XJS_CALL xjs_SetDefaultEngine(xjs_engine* engine);

// 获取用户设定的默认文件引擎句柄 (未设置时返回 NULL)
XJS_API xjs_engine* XJS_CALL xjs_GetDefaultEngine(void);

// 获取版本号，读取模块版本资源, 格式如 "1.2.0.1"
XJS_API const char* XJS_CALL xjs_GetVersion(void);

// 获取最近的操作错误码 (线程独立; 错误码从不清零, 仅失败操作时写入)
// 取值参见 xjs_error_code 枚举(见文件底部"搜索类型与错误信息接口"区域)
XJS_API int XJS_CALL xjs_GetLastError(xjs_engine* engine);

// 获取最近的操作错误文本 (全部错误码均有专属文本, 未识别码返回"未知的错误")
XJS_API const char* XJS_CALL xjs_GetLastErrorMsg(xjs_engine* engine);

// 清零当前线程的错误码 (成功操作不会自动清零, 需要重置旧错误时调用)
// 错误码按线程存储, 本函数只影响调用线程; engine 参数当前不参与判定, 可为 NULL
XJS_API void XJS_CALL xjs_ClearLastError(xjs_engine* engine);

// 设置回调 (返回 FALSE 的情况: 引擎无效/引擎内部线程内调用(置 XJS_ERROR_THREAD_FORBIDDEN)/宿主回调持引擎读或写锁期间调用(置 XJS_ERROR_THREAD_FORBIDDEN, 含遍历回调与 RemovePath 触发的结果变化回调)/正在遍历磁盘或加载数据库(错误码 XJS_ERROR_SCANNING/XJS_ERROR_DB_BUSY, 回调应在发起遍历前设置好))
// callback=NULL 表示注销该事件; 同一事件只保留最后一个回调 (后注册覆盖先注册, 不做多播)
// 线程约定: 按实际物理线程触发; 回调内可调 xjs_GetCurrentThreadType(engine) 查当前线程类型.
//   本函数注册的引擎事件每次触发均在单条物理线程上完成, 不会跨线程并发触发同一事件;
//   部分事件(SYNC_START/SYNC_STOP 等)的来源随调用路径不同, 可能来自多条物理线程, 逐项注释列出全部来源.
//   搜索结果对象事件(PROCESS/SNIPPET/PROGRESS 等, 可能多线程并发)见 xjs_result_SetCallback 的线程说明.
XJS_API BOOL XJS_CALL xjs_SetCallback(
    xjs_engine* engine, 
    int eventType, /* 参见 xjs_event_type 枚举 */
    const void* callback, /*
                            XJS_EVENT_LOAD_START (1):
                                typedef void (*LoadStartCallback)(void* userData, xjs_engine* engine);
                                // 触发线程(单线程): 同步加载=调用线程(进入执行阶段前); 异步加载=加载线程(线程启动后、读取正文前)
                                // 入口预检失败(参数无效/正忙/异步缺库文件/线程创建失败)不启动加载时不触发; 触发时未持引擎写锁
                            XJS_EVENT_LOAD_COMPLETE (2):
                                typedef void (*LoadCompleteCallback)(void* userData, xjs_engine* engine, int fileCount);
                                // 触发线程(单线程): 同步加载=调用线程; 异步加载=加载线程(异步失败也触发, fileCount=0)
                            XJS_EVENT_LOAD_FAILED (8):
                                typedef void (*LoadFailedCallback)(void* userData, xjs_engine* engine, int loadState, int errorCode, const char* errorText);
                                // 触发线程(单线程): 异步加载=加载线程; 同步加载失败不触发本事件
                                // 异步加载失败时先触发本事件, 再触发 LOAD_COMPLETE(fileCount=0); 同步加载失败不触发
                                // loadState: xjs_load_state 正数(1..8); errorCode: xjs_error_code; errorText 仅在回调期间有效
                                // 注册本事件后, 宿主可区分"空库加载成功"与"加载失败"; 未注册时行为与旧版一致
                            XJS_EVENT_ENUM_PARTITION (3):
                                typedef void (*EnumPartitionCallback)(void* userData, xjs_engine* engine, const char* partition/rootPath);
                                // 触发线程(单线程): 异步扫描=扫描线程; 同步扫描=调用线程; 每个扫描根开始枚举前触发一次
                                // 参数(UTF-8, 仅回调期间有效): Windows 传盘符字母(如 "C"); Linux/macOS 传扫描根路径(如 "/" 或 "/media/...")
                            XJS_EVENT_ENUM_PROGRESS (4):
                                typedef INT (*EnumProgressCallback)(void* userData, xjs_engine* engine, const char* driveLetter, int totalCount, int enumeratedCount);
                                // 触发线程(单线程): 枚举进度线程(扫描期间独立临时线程, 不是扫描线程本身); 同步/异步扫描相同
                                // 在遍历时，每隔50毫秒触发一次, 返回 非0,则会停止遍历
                            XJS_EVENT_ENUM_COMPLETE (5):
                                typedef void (*EnumCompleteCallback)(void* userData, xjs_engine* engine, int elapsedMs);
                                // 触发线程(单线程): 异步扫描=扫描线程; 同步扫描=调用线程
                            XJS_EVENT_ENUM_TERMINATED (6):
                                typedef void (*EnumTerminatedCallback)(void* userData, xjs_engine* engine, int reason);
                                // 触发线程(单线程): 异步扫描=扫描线程; 同步扫描=调用线程
                                // reason: 见 xjs_enum_terminate_reason (XJS_ENUM_TERMINATE_USER=用户调用停止遍历(xjs_db_StopScan)主动终止, XJS_ENUM_TERMINATE_EXIT=程序退出)
                            XJS_EVENT_ENUM_FAILED (7):
                                typedef void (*EnumFailedCallback)(void* userData, xjs_engine* engine);
                                // 触发线程(单线程): 调用 xjs_db_ScanPath 的调用线程(同步/异步均由入口触发, 不是扫描线程)
                                // 没有可用盘符, 遍历未开始即失败
                            XJS_EVENT_SYNC_CREATE (10):
                                typedef INT (*SyncFileCreateCallback)(void* userData, xjs_engine* engine, const char* filePath);
                                // 触发线程(单线程): 文件同步线程(同步事件消费线程), 引擎写锁内; 返回 非0,则会拦截本次同步
                            XJS_EVENT_SYNC_MODIFY (11):
                                typedef INT (*SyncFileModifyCallback)(void* userData, xjs_engine* engine, const char* filePath);
                                // 触发线程(单线程): 文件同步线程, 引擎写锁内; 返回 非0,则会拦截本次同步
                            XJS_EVENT_SYNC_MOVE (12):
                                typedef INT (*SyncFileMoveCallback)(void* userData, xjs_engine* engine, const char* srcPath, const char* destPath);
                                // 触发线程(单线程): 文件同步线程, 引擎写锁内; 返回 非0,则会拦截本次同步
                            XJS_EVENT_SYNC_DELETE (13):
                                typedef INT (*SyncFileDeleteCallback)(void* userData, xjs_engine* engine, const char* filePath);
                                // 触发线程(单线程): 文件同步线程, 引擎写锁内; 返回 非0,则会拦截本次同步
                            XJS_EVENT_SYNC_START (14):
                                typedef void (*SyncStartCallback)(void* userData, xjs_engine* engine);
                                // 实时同步监控启动成功; 单次触发, 可能来自多条物理线程:
                                // 调用线程(xjs_sync_Start/AddPath/AddPathEx/SetDriveAutoSync/db_Clear 等 API, 同步 ScanPath, 同步/异步 Load 且延迟=0 时),
                                // 扫描线程(异步 ScanPath 扫描初始化及收尾), 加载线程(异步 Load 且延迟=0 时), 延迟同步线程(加载完成延迟 8 秒后恢复)
                            XJS_EVENT_SYNC_STOP (15):
                                typedef void (*SyncStopCallback)(void* userData, xjs_engine* engine);
                                // 实时同步监控停止; 单次触发, 可能来自多条物理线程:
                                // 调用线程(xjs_sync_AllStop/SetAutoStart(FALSE)/db_Clear/Destroy, 同步 ScanPath/同步 Load),
                                // 扫描线程(异步 ScanPath 起始), 加载线程(异步 Load 停止旧同步), USN 读数线程(同步恢复失败处置)
                                // 该事件位于引擎写锁内, 回调内禁止写库
                            XJS_EVENT_SYNC_AFTER (16):
                                typedef INT (*SyncAfterCallback)(void* userData, xjs_engine* engine, const char* json);
                                // 触发线程(单线程): 文件同步线程, 引擎读锁内, 回调内禁止写库/等待锁, 返回值忽略
                                // json: {"修订号":N,"变化类型":XJS_SYNC_CHANGE_CREATE(新建)/XJS_SYNC_CHANGE_DELETE(删除)/XJS_SYNC_CHANGE_MODIFY(修改)/XJS_SYNC_CHANGE_RENAME(重命名),"ID":..,"路径":"..","是否目录":bool,
                                //        "旧路径":".."(重命名),"子树":true(目录删除/重命名：代表整棵子树),
                                //        "被删除子ID数量":n(删除),"被删除ID":[..](删除，含目录自身/单文件自身，最多回传 256 条),
                                //        "被删除ID已截断":true(目录子树超过 256 条时省略其余 ID，下游按路径前缀整棵子树失效),
                                //        "大小前"/"大小后","修改时间前"/"修改时间后","创建时间前"/"创建时间后",
                                //        "访问时间前"/"访问时间后","文件属性前"/"文件属性后"} (UTF-8)
                                //        "修订号"逐条递增；宿主可据此发现漏通知（跳号 = 有变化未送达，按整代失效处理）
                                //        仅包含已开启的数据库字段; 时间为13位毫秒时间戳(自1970-01-01); 修改时"前"为同步前数据库旧值,"后"为磁盘新值
                            XJS_EVENT_SYNC_PARTITION_REMOVED (17):
                                typedef INT (*SyncPartitionRemovedCallback)(void* userData, xjs_engine* engine, const char* driveLetter);
                                // 触发线程(单线程): 文件同步线程空闲检查触发; 回调内禁止写库/等待引擎锁, 返回值忽略
                                // 分区被移除(拔出U盘/硬盘等): 引擎已停止该盘全部监听并清理其排队同步事件;
                                // driveLetter: 盘符文本(UTF-8, 如 "E:");
                                // 该盘的文件行仍在库中, 是否清理由宿主决定(可调 xjs_db_RemovePath 传盘符根)
                            XJS_EVENT_SYNC_PARTITION_ADDED (18):
                                typedef INT (*SyncPartitionAddedCallback)(void* userData, xjs_engine* engine, const char* driveLetter);
                                // 触发线程(单线程): 文件同步线程空闲检查派发盘变化监视线程攒下的插入事件(仅空闲态生效, 盘变化监视线程只入队)
                                // 回调内禁止写库/等待引擎锁, 返回值忽略
                            XJS_EVENT_SYNC_ERROR (19):
                                typedef void (*SyncErrorCallback)(void* userData, xjs_engine* engine, const char* path, int errorCode, const char* errorText);
                                // 触发线程: 可能来自调用线程(同步 AddPath/AddPathEx/SetDriveAutoSync)、扫描线程(ScanPath 自动登记)、加载线程(自动恢复)等;
                                //   丢弃类(错误码 63)来自目录变更监听线程 / USN 读数线程
                                // 回调内禁止写库/等待引擎锁; path: 目标监听路径(UTF-8); errorCode: xjs_error_code
                                // (XJS_ERROR_SYNC_CONFLICT=62 同盘监听方式冲突 / XJS_ERROR_SYNC_ADD_FAILED=61 监听启动失败
                                //  / XJS_ERROR_SYNC_EVENT_DROPPED=63 监听事件被丢弃: 队列达硬上限/内核缓冲溢出/USN 硬天花板);
                                // 丢弃类按 1 秒节流上报(文本带累计丢弃条数), 宿主可据此调 xjs_SetValue 放宽队列上限或安排重扫
                                // errorText 仅在回调期间有效
                            XJS_EVENT_RESULT_CREATE (20):
                                typedef void (*ResultCreateCallback)(void* userData, xjs_engine* engine, xjs_result* result);
                                // 触发线程(单线程): 调用 xjs_result_Create 的物理线程(通常为创建引擎线程 XJS_THREAD_MAIN 或宿主调用线程 XJS_THREAD_EXTERNAL; 回调内重入则为该回调线程类型)
                            XJS_EVENT_RESULT_DELETE (21):
                                typedef void (*ResultDeleteCallback)(void* userData, xjs_engine* engine, xjs_result* result);
                                // 触发线程(单线程): 结果异步删除线程(引擎内部唯一的删除线程; 即使销毁由宿主线程发起也在此线程触发)
        */
    void* userData
);

// 获取用户设定的值，运行时的值，不会保存到数据库中
XJS_API void* XJS_CALL xjs_GetUserValue(xjs_engine* engine);

// 设置用户设定的值，运行时的值，不会保存到数据库中(非线程安全)
// userData: 用户自定义值
XJS_API void XJS_CALL xjs_SetUserValue(xjs_engine* engine, void* userData);

/*
    锁类。通常是不需要锁的，除非需要完整的同步才需要考虑使用锁。通常来说只允许读。
    它是一个高级锁，支持锁升级：读过程中可以升级为写锁，但解锁时请务必配对解锁(类型与加锁一致, 否则锁状态会错乱)。
    加锁返回 FALSE 的情况: 引擎无效; 当前线程是引擎内部线程(搜索/加载/扫描/同步/图标等后台线程, 置 XJS_ERROR_THREAD_FORBIDDEN); 当前线程已持引擎读/写锁且不是本线程通过 xjs_Lock 配对加的锁层(即在宿主回调锁上下文中重入加锁/升级, 置 XJS_ERROR_THREAD_FORBIDDEN; 在回调内升级写锁会替换外层读锁、回调内加读层会在外层解写后泄漏); 写锁升级条件不满足;
                           正在遍历磁盘/加载数据库(遍历线程全程持有写锁, 等待会阻塞到遍历结束导致假死, 故直接失败, 错误码 XJS_ERROR_SCANNING/XJS_ERROR_DB_BUSY)。
    如果您没有完全理解读写锁，请不要使用。
*/

// 判断当前线程是否再读锁内(如果在写锁内, 也返回TRUE)
XJS_API BOOL XJS_CALL xjs_IsReadLock(xjs_engine* engine);


// 判断当前线程是否再写锁内(如果在读锁内, 也返回FALSE)
XJS_API BOOL XJS_CALL xjs_IsWriteLock(xjs_engine* engine);


// 加锁
// isReadOnly: 真=读锁, 假=写锁
XJS_API BOOL XJS_CALL xjs_Lock(xjs_engine* engine, BOOL isReadOnly);

// 解锁
// isReadOnly: 解锁类型, 必须与加锁时一致
// 引擎内部线程内调用会被拒绝并置 XJS_ERROR_THREAD_FORBIDDEN (内部线程不得操作宿主锁, 避免提前释放引擎读锁)
// 宿主回调持引擎读/写锁期间调用非本线程 xjs_Lock 配对加的锁层也会被拒绝并置 XJS_ERROR_THREAD_FORBIDDEN(73), 避免提前释放外层回调锁
XJS_API BOOL XJS_CALL xjs_Unlock(xjs_engine* engine, BOOL isReadOnly);

// 判断一个搜索结果对象是否仍存在于文件引擎中(即`xjs_result*`是否有效; 搜索中调用安全)
// result: 要判断的搜索结果对象
XJS_API BOOL XJS_CALL xjs_ResultIsExist(xjs_engine* engine, xjs_result* result);

// 获取引擎内部当前正被搜索线程处理的结果对象(不一定是"最近发起搜索的"那个)
// 没有搜索在运行时返回 nullptr
// 并发契约: 返回的是裸指针, 引用计次由搜索线程持有——返回后该对象的搜索随时可能结束并被并发销毁,
//          指针不可解引用; 只可与 xjs_Lock 作用域/xjs_ResultIsExist 配对使用(同值校验)或仅作身份比较
XJS_API xjs_result* XJS_CALL xjs_GetCurrentSearchObject(xjs_engine* engine);

// 判断引擎是否正在搜索.返回 TRUE=正在搜索
XJS_API BOOL XJS_CALL xjs_IsSearching(xjs_engine* engine);

// 获取当前物理线程的引擎线程类型 (返回 enum xjs_thread_type 值; 任意时刻可调, 线程安全, 不读写引擎状态)
// 按“当前物理线程”实际所属的线程返回, 不是按回调事件推断:
//   - 引擎内部线程返回对应 XJS_THREAD_* (搜索线程本体与搜索线程池并行工作线程统一返回 XJS_THREAD_SEARCH);
//   - 文件同步线程触发的 SYNC_CREATE/MODIFY/MOVE/DELETE/AFTER/PARTITION_* 与同步批末结果 CHANGE 返回 XJS_THREAD_FILE_SYNC;
//   - 同步 API 在宿主线程触发的回调返回调用线程类型: 创建引擎的线程=XJS_THREAD_MAIN, 其他宿主线程=XJS_THREAD_EXTERNAL;
//   - 若在引擎回调内重入调用同步 API, 则返回该回调所在物理线程类型;
//   - 非引擎内部线程/回调之外的宿主线程返回 XJS_THREAD_EXTERNAL.
// 各回调可能单线程还是多线程触发, 见 xjs_event_type / xjs_result_event_type 逐项注释.
// engine: 引擎句柄, 用于识别创建引擎的线程(XJS_THREAD_MAIN); 可为 NULL(此时创建线程也返回 XJS_THREAD_EXTERNAL).
XJS_API int XJS_CALL xjs_GetCurrentThreadType(xjs_engine* engine);

// ============================================================================
// 数据库 API
// ============================================================================

// 添加数据库字段 (必须在遍历之前添加; 仅在下次遍历建表时生效; 重复添加同名字段会覆盖, 无副作用)
// 返回 FALSE 时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API BOOL XJS_CALL xjs_db_AddField(
    xjs_engine* engine, 
    const char* fieldName, // 字段名: 文件大小 | 修改时间 | 文件评分 | 别名 | 文件属性 | 创建时间 | 访问时间
    const char* fieldType  // 保留参数, 目前自动忽略(存储类型由引擎硬编码), 传递任何值都没用
);

// 获取数据库已开启的全部字段, 返回 JSON 数组, 例如: ["文件名索引","文件大小","修改时间","文件评分"]
// 4个必建字段(文件名索引/父索引/文件类型/文件编号)排在前, 7个可选字段随后; 数据库尚未建立(未遍历/未加载)时返回空数组
XJS_API const char* XJS_CALL xjs_db_GetEnabledFields(xjs_engine* engine);

// 判断指定字段是否已开启 (可判断字段: 4个必建字段 + 7个可选字段)
// 返回 TRUE=已开启, FALSE=未开启或字段名无效
XJS_API BOOL XJS_CALL xjs_db_IsFieldEnabled(xjs_engine* engine, const char* fieldName);

// 获取数据库内存占用大小 (字节; 含数据表、文件名池、索引、默认查询序、别名、自定义字段与其它引擎结构)
XJS_API long long XJS_CALL xjs_db_GetMemorySize(xjs_engine* engine);

// 获取数据库内存占用大小 (字符串, 多行详情报告, 含各分项内存、自定义字段占用与总占用)
XJS_API const char* XJS_CALL xjs_db_GetMemorySizeString(xjs_engine* engine);

// ============================================================================
// 自定义字段 API (每字段独立稀疏/稠密自适应存储；单值读写全部为强类型原生 API)
// ============================================================================

// 创建自定义字段定义（空字段）；fieldType 传 xjs_field_type 数值常量，不接受字符串类型名。
// 名称大小写不敏感匹配、禁止与内置列/别名冲突；失败返回 FALSE 并置 XJS_ERROR_INVALID_ARG。
XJS_API BOOL XJS_CALL xjs_field_Create(xjs_engine* engine, const char* name, int fieldType);
// 删除字段定义及其全部值；字段不存在返回 FALSE。
XJS_API BOOL XJS_CALL xjs_field_Drop(xjs_engine* engine, const char* name);
// 重命名字段并保留全部值与字段内部代号；旧名不存在、新名非法/冲突返回 FALSE。
XJS_API BOOL XJS_CALL xjs_field_Rename(xjs_engine* engine, const char* oldName, const char* newName);
// 判断字段定义是否存在（不要求有值）。
XJS_API BOOL XJS_CALL xjs_field_Exists(xjs_engine* engine, const char* name);
// 获取字段类型常量（xjs_field_type）；字段不存在返回 XJS_FIELD_TYPE_UNKNOWN(0)。
XJS_API int XJS_CALL xjs_field_GetType(xjs_engine* engine, const char* name);
// 获取字段有效条目数；字段不存在返回 -1，空字段返回 0。
XJS_API int XJS_CALL xjs_field_GetValueCount(xjs_engine* engine, const char* name);
// 清空字段全部文件值，保留字段定义；字段不存在返回 FALSE。
XJS_API BOOL XJS_CALL xjs_field_ClearValues(xjs_engine* engine, const char* name);

// 判断某个文件 ID 在指定字段中是否存在值条目；字段不存在、文件 ID 无效、无条目返回 FALSE。
// 值本身为 0、0.0、false、空串时仍返回 TRUE（无值与假值严格区分）。
XJS_API BOOL XJS_CALL xjs_field_HasValue(xjs_engine* engine, const char* name, int fileId);
// 删除单个文件在该字段的值；字段不存在、fileId 无效或本来无值返回 FALSE。
XJS_API BOOL XJS_CALL xjs_field_RemoveValue(xjs_engine* engine, const char* name, int fileId);
// 获取字段内所有有条目的文件 ID：返回总条目数；字段不存在返回 -1；
// outIDs 非空且 capacity>0 时按升序写入至多 capacity 个 ID，调用方可用 capacity=0 先探数量。
XJS_API int XJS_CALL xjs_field_GetValueIDs(xjs_engine* engine, const char* name, int* outIDs, int capacity);

// 单值强类型 setter（字段类型不匹配、fileId 无效、值非法均返回 FALSE 且不修改原值）
XJS_API BOOL XJS_CALL xjs_field_SetBool(xjs_engine* engine, const char* name, int fileId, BOOL value);
XJS_API BOOL XJS_CALL xjs_field_SetInt(xjs_engine* engine, const char* name, int fileId, int value);
XJS_API BOOL XJS_CALL xjs_field_SetInt64(xjs_engine* engine, const char* name, int fileId, int64_t value);
XJS_API BOOL XJS_CALL xjs_field_SetFloat(xjs_engine* engine, const char* name, int fileId, float value);
XJS_API BOOL XJS_CALL xjs_field_SetDouble(xjs_engine* engine, const char* name, int fileId, double value);
// value 为 UTF-8 字节；byteLength 为字节数(0..65535，0 可传 NULL 或空串)；禁止内嵌 NUL。
XJS_API BOOL XJS_CALL xjs_field_SetString(xjs_engine* engine, const char* name, int fileId, const char* value, int byteLength);
// epochDays = 自 1970-01-01 起天数(0001-01-01..9999-12-31)。
XJS_API BOOL XJS_CALL xjs_field_SetDate(xjs_engine* engine, const char* name, int fileId, int epochDays);
// millisecondsOfDay = 0..86399999。
XJS_API BOOL XJS_CALL xjs_field_SetTime(xjs_engine* engine, const char* name, int fileId, int millisecondsOfDay);
// epochMillisecondsUtc = UTC Unix 纪元毫秒。
XJS_API BOOL XJS_CALL xjs_field_SetDateTime(xjs_engine* engine, const char* name, int fileId, int64_t epochMillisecondsUtc);

// 单值强类型 getter：返回 TRUE 表示字段存在、类型匹配且该 fileId 有值；FALSE 时不修改出参。
XJS_API BOOL XJS_CALL xjs_field_GetBool(xjs_engine* engine, const char* name, int fileId, BOOL* outValue);
XJS_API BOOL XJS_CALL xjs_field_GetInt(xjs_engine* engine, const char* name, int fileId, int* outValue);
XJS_API BOOL XJS_CALL xjs_field_GetInt64(xjs_engine* engine, const char* name, int fileId, int64_t* outValue);
XJS_API BOOL XJS_CALL xjs_field_GetFloat(xjs_engine* engine, const char* name, int fileId, float* outValue);
XJS_API BOOL XJS_CALL xjs_field_GetDouble(xjs_engine* engine, const char* name, int fileId, double* outValue);
// outValue 指向字段字典内部 UTF-8 字节(空串为非空指针且长度 0)；有效期至下一次修改/清空/删除该字段或关闭引擎，跨写操作请自行复制。
XJS_API BOOL XJS_CALL xjs_field_GetString(xjs_engine* engine, const char* name, int fileId, const char** outValue, int* outByteLength);
XJS_API BOOL XJS_CALL xjs_field_GetDate(xjs_engine* engine, const char* name, int fileId, int* outEpochDays);
XJS_API BOOL XJS_CALL xjs_field_GetTime(xjs_engine* engine, const char* name, int fileId, int* outMillisecondsOfDay);
XJS_API BOOL XJS_CALL xjs_field_GetDateTime(xjs_engine* engine, const char* name, int fileId, int64_t* outEpochMillisecondsUtc);

// 获取字段定义数量；失败返回 -1，空为 0。
XJS_API int XJS_CALL xjs_field_GetCount(xjs_engine* engine);
// 按定义顺序（创建顺序，删除字段后自动顺延）获取字段名；索引越界/失败返回空字符串。
// 返回线程本地文本缓冲，同线程后续调用其它返回文本指针的 API 会被覆盖，请立即拷贝。
XJS_API const char* XJS_CALL xjs_field_GetNameAt(xjs_engine* engine, int index);
// 按定义顺序获取字段类型常量（xjs_field_type）；索引越界/失败返回 XJS_FIELD_TYPE_UNKNOWN(0)。
XJS_API int XJS_CALL xjs_field_GetTypeAt(xjs_engine* engine, int index);

// 加载数据库
// 返回加载状态码(enum xjs_load_state, 一码一义; 负数=未发起加载, 正数=已发起但失败):
//   XJS_LOAD_OK(0)=成功 / XJS_LOAD_INVALID_ENGINE(-1)=句柄为空 / XJS_LOAD_EMPTY_PATH(-2)=路径为空 /
//   XJS_LOAD_FILE_NOT_FOUND(-3)=文件不存在 / XJS_LOAD_SCANNING_OR_LOADING(-4)=正在遍历或加载 /
//   XJS_LOAD_BUSY(-5)=数据库正忙 / XJS_LOAD_WRITELOCK_FAILED(-6)=写锁获取失败 /
//   XJS_LOAD_THREAD_FORBIDDEN(-7)=引擎内部线程(搜索/加载/扫描/同步/图标等后台线程)内或宿主回调持引擎读/写锁期间禁止发起加载(置 XJS_ERROR_THREAD_FORBIDDEN=73) /
//   XJS_LOAD_OPEN_FAILED(1)=文件打不开 / XJS_LOAD_VERSION_MISMATCH(2)=格式版本不匹配 /
//   XJS_LOAD_HWID_MISMATCH(3)=硬件码不匹配 / XJS_LOAD_FIELDTABLE_CORRUPT(4)=字段表段损坏 /
//   XJS_LOAD_ROWDATA_CORRUPT(5)=行数据段损坏 / XJS_LOAD_NAMEBLOB_CORRUPT(6)=文件名blob段损坏 /
//   XJS_LOAD_ALIAS_CORRUPT(7)=别名溢出表段损坏 / XJS_LOAD_SYNC_RESTORE_FAILED(8)=USN同步监听恢复失败(已清库)
// 失败时亦可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取错误码与详情
// 异步加载时立即返回 XJS_LOAD_OK, 真实成败需通过"加载完成"回调或后续查询判断
// 加载期间其他数据库接口暂不可用; 加载成功后自动按保存的断点恢复同步监控
// path: 数据库文件路径
// async: 真=异步加载, 不阻塞调用线程
XJS_API int XJS_CALL xjs_db_Load(xjs_engine* engine, const char* path, BOOL async);

// 保存数据库(如果程序要退出,那么请在保存之前,务必调用xjs_sync_AllStop,否则下次加载数据库不会断点续传的方式同步更新文件.)
// 保存期间持有写锁, 搜索等操作会被阻塞
// 返回假时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_DB_SAVE_FAILED=保存失败/XJS_ERROR_DB_BUSY=数据库正忙/XJS_ERROR_THREAD_FORBIDDEN=引擎内部线程或宿主回调持引擎读/写锁期间禁止保存(73))
// path: 数据库文件路径
XJS_API BOOL XJS_CALL xjs_db_Save(xjs_engine* engine, const char* path);

// ============================================================================
// 加载/保存性能统计 API (数据库加载/保存各阶段耗时统计, 诊断用)
// ============================================================================

/** @brief 设置"加载/保存性能统计"开关
    enable: 真=采集数据(默认开, 加载/保存为低频操作, 开销可忽略), 假=各阶段跳过采集零开销
    - 关闭后已累计的数据保留, 可配合 xjs_db_ClearPerformanceText 使用.
    @return 真=设置成功; 假=引擎无效/引擎内部线程或宿主回调持引擎读/写锁期间调用(置 XJS_ERROR_THREAD_FORBIDDEN=73), 或引擎正忙(遍历/保存/加载中)未取得写锁——此时开关保持原值不变,
            可用 xjs_GetLastError() 确认(XJS_ERROR_DB_BUSY=数据库正忙 / XJS_ERROR_INVALID_ARG=参数无效), 稍后重试. */
XJS_API BOOL XJS_CALL xjs_db_SetPerformanceSwitch(xjs_engine* engine, BOOL enable);

/** @brief 获取"加载/保存性能统计"开关当前状态 */
XJS_API BOOL XJS_CALL xjs_db_IsPerformanceSwitch(xjs_engine* engine);

// 取数据库加载/保存各阶段的性能计时统计文本 (UTF-8, \r\n分隔; 每行: 阶段名: 总耗时 [次数] 平均:平均耗时)
// 统计树唯一根: 加载保存; 下挂 加载_总耗时(文件载入/导入文件名/默认查询顺序/重置默认查询/文件编号排序/文件编号索引/排除目录恢复/刷新字段索引)
//            与 保存_总耗时(等待写锁/属性表镜像/整理文件名/行区写出/文件名blob/默认查询顺序/文件编号索引/落盘); 没发生过的阶段次数为0
// 根节点只作树容器、不计时；加载/保存两棵子树都在同一个根下，不再各做根，也没有分隔符节点。
// 开关可用 xjs_db_SetPerformanceSwitch 切换(默认开); 采样流程建议: Clear → Save/Load → Get
// format: XJS_PERF_FORMAT_TEXT=树形文本(默认); XJS_PERF_FORMAT_JSON={"节点":[{"名称","层数","父索引","调用次数",
//         "耗时纳秒","平均纳秒","自身纳秒","父占比","吞吐量","耗时","平均","自身","占父","吞吐"}...],"附注":[]}
//         (字段口径见 文档/JSON契约.md; 其它值按 TEXT 处理)
// 返回的文本位于调用线程的临时缓冲区, 下次在该线程调用返回文本的API前会失效, 需长期保存请自行复制
// 引擎无效或数据库正在遍历/加载中时返回空字符串""
XJS_API const char* XJS_CALL xjs_db_GetPerformanceText(xjs_engine* engine, int format);

// 清零所有加载/保存性能统计阶段(诊断采样用): 建议采样流程=清零→触发一次保存/加载→取结果文本
// 引擎无效、数据库正在遍历/加载中、引擎内部线程或宿主回调持引擎读/写锁期间调用时无效果(后两者置 XJS_ERROR_THREAD_FORBIDDEN=73)
XJS_API void XJS_CALL xjs_db_ClearPerformanceText(xjs_engine* engine);

// ============================================================================
// 遍历性能统计 API (遍历分区/重建数据库各阶段耗时统计, 诊断用)
// ============================================================================

// 取遍历分区(xjs_db_ScanPath 重建数据库)各阶段的性能计时统计文本 (UTF-8, \r\n分隔)
// 树形带├/└前缀, 每行: 名称: 累计耗时 [次数] 平均:平均耗时 自身:自身耗时(不含子阶段) 占父:占父阶段%
// 统计树唯一根为 遍历；其下挂:
//   枚举_NTFS→MFT扫描→{回调_文件名转换/回调_后缀与大小/回调_取时间, 入库_添加文件→(查重/文件名池/行插入/父编号登记/映射表), 枚举后处理→(父目录ID与目录大小/刷新评分/Desktop别名/路径别名/EXE别名/lnk别名)}
//   枚举_U盘, USN监听添加, 枚举收尾→(文件名映射排序/文件编号排序/排除目录重删/默认查询顺序), 结果顺序重建; 没发生过的阶段次数为0
// 根节点只作树容器、不计时；所有阶段都在同一个根下，不再出现多个顶层根。
// 多盘遍历各阶段为跨盘累计; U盘路径的刷新段也计入 枚举后处理 节点(此时不在 枚举_U盘 子树内)
// 开关默认开, 可用 xjs_db_SetScanPerformanceSwitch 切换(假=各阶段跳过采集零开销); 采样流程建议: ClearScan → ScanPath → GetScanPerformanceText
// 遍历进行中也可调用: 此时写锁被重建线程持有, 改为无锁直读统计表快照(仅诊断用途), 可在扫描过程中轮询观察各阶段耗时
// format: 同 xjs_db_GetPerformanceText (TEXT=树形文本; JSON=结构化树, 附加附注为空数组)
// 返回的文本位于调用线程的临时缓冲区, 下次在该线程调用返回文本的API前会失效, 需长期保存请自行复制
// 引擎无效时返回空字符串""
XJS_API const char* XJS_CALL xjs_db_GetScanPerformanceText(xjs_engine* engine, int format);

// 清零所有遍历性能统计阶段(诊断采样用): 建议采样流程=清零→遍历分区→取结果文本
// 引擎无效、数据库正在遍历/加载中、引擎内部线程或宿主回调持引擎读/写锁期间调用时无效果(后两者置 XJS_ERROR_THREAD_FORBIDDEN=73)
XJS_API void XJS_CALL xjs_db_ClearScanPerformanceText(xjs_engine* engine);

/** @brief 设置"遍历性能统计"开关 (统计阶段见 xjs_db_GetScanPerformanceText)
    enable: 真=采集数据(默认开; 逐文件仅2次时钟读, 开销可忽略), 假=各阶段跳过采集零开销
    - 关闭后已累计的数据保留, 可配合 xjs_db_ClearScanPerformanceText 使用.
    - 遍历进行中不可切换(开关在遍历线程持写锁时读取, 修改同样要求写锁).
    @return 真=设置成功; 假=引擎无效/引擎内部线程或宿主回调持引擎读/写锁期间调用(置 XJS_ERROR_THREAD_FORBIDDEN=73), 或引擎正忙(遍历/保存/加载中)未取得写锁——此时开关保持原值不变,
            可用 xjs_GetLastError() 确认(XJS_ERROR_DB_BUSY=数据库正忙 / XJS_ERROR_INVALID_ARG=参数无效), 稍后重试. */
XJS_API BOOL XJS_CALL xjs_db_SetScanPerformanceSwitch(xjs_engine* engine, BOOL enable);

/** @brief 获取"遍历性能统计"开关当前状态 */
XJS_API BOOL XJS_CALL xjs_db_IsScanPerformanceSwitch(xjs_engine* engine);

// 清空数据库 (清空后文件ID从0重新分配; 用户注册的字段配置也会被清除)
// 返回假时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_DB_BUSY=数据库正忙/XJS_ERROR_SCANNING=正在遍历磁盘/XJS_ERROR_THREAD_FORBIDDEN=引擎内部线程或宿主回调持引擎读/写锁期间调用)
XJS_API BOOL XJS_CALL xjs_db_Clear(xjs_engine* engine);

// 遍历分区
// 遍历完成后会自动启动同步监控; 需要管理员权限; 遍历进行中重复调用返回假
// POSIX: 显式传入的文件夹根会在遍历前自动登记监听(D-412), 遍历期间的增删改名留队列、解锁后消费;
//        Windows: 卷根在遍历前起 USN; 显式文件夹根在遍历前起目录级 ReadDirectoryChangesW 监听(D-413),
//        同样先监听后扫描、遍历期间消费者暂停。宿主用 xjs_sync_SetAutoStart 置假时两者都不自动登记。
// 返回假时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_ENUM_FAILED=遍历失败/XJS_ERROR_DB_BUSY=数据库正忙/XJS_ERROR_DB_REBUILDING=不能重复建立/XJS_ERROR_THREAD_CREATE=线程创建失败/XJS_ERROR_ADMIN_REQUIRED=需要管理员权限/XJS_ERROR_EXIT_REQUIRED=程序需要退出/XJS_ERROR_THREAD_FORBIDDEN=引擎内部线程内禁止发起遍历)
// 线程门禁: 引擎内部线程(含搜索/加载/扫描/同步回调所在线程)与宿主回调持引擎读/写锁期间调用返回假并置 XJS_ERROR_THREAD_FORBIDDEN(73); 分区增删(SYNC_PARTITION_ADDED/REMOVED)等回调里如需重扫, 请记录后回到宿主线程调用本函数
XJS_API BOOL XJS_CALL xjs_db_ScanPath(
    xjs_engine* engine, 
    const char* pathjson, // 盘符JSON数组, 例如 ["C:\\", "D:\\"]; 传 nullptr 或空数组则遍历电脑上所有可用的磁盘分区并清空原有数据
    BOOL async            // 真=异步遍历, 不阻塞调用线程
);

// 停止当前的遍历/扫描操作 (仅通知扫描线程尽快退出, 不会等待其结束; 不在遍历过程中返回 false)
// 注意: 在写锁内或扫描线程内调用返回 false
// 返回假时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_NOT_SCANNING=并没有在遍历磁盘)
XJS_API BOOL XJS_CALL xjs_db_StopScan(xjs_engine* engine);

// 取遍历进度 - 仅NTFS分区遍历时有效(非NTFS遍历进度恒为0, 完成后跳100); 未在遍历时返回 -1
XJS_API double XJS_CALL xjs_db_GetScanProgress(xjs_engine* engine);

/* 取当前数据库状态 (返回值参见 xjs_db_state 枚举; 多项操作并发时返回最后写入的状态)
   判"枚举类忙"(加载数据库或扫描分区): 状态 == XJS_DB_STATE_LOADING || 状态 == XJS_DB_STATE_SCANNING
   (2026-12-10 删除原合并谓词 xjs_IsScanning, 需要精确语义时一律按状态枚举判断) */
XJS_API int XJS_CALL xjs_db_GetEngineState(xjs_engine* engine);


// 从数据库中删除索引: 文件/目录 (返回实际删除的ID数量; 删除目录时其全部子项一并删除; 路径不存在返回0)
// 注意: 本方法只删一次索引, 若目录仍存在于磁盘且处于同步监控中, 其内新建的文件会被同步线程重新加入数据库,
//       如需"永久不再索引该目录", 请改用原生排除目录 API: xjs_db_AddExcludedDir (删除数据 + 同步拦截 + 遍历兜底 + 属性表持久化)
// 线程门禁: 引擎内部线程或宿主回调持引擎读/写锁期间调用返回 0 并置 XJS_ERROR_THREAD_FORBIDDEN(73)
// 返回 0 且引擎可访问时, 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_DB_BUSY=数据库正忙); 路径不存在删除数量为0不视为失败
// Path: 要删除索引的文件/目录路径
XJS_API int XJS_CALL xjs_db_RemovePath(xjs_engine* engine, const char* Path);


// 删除索引: 文件/目录 (与 xjs_db_RemovePath 的区别: 可分别控制是否同步查询顺序/搜索结果)
// 返回实际删除的ID数量; 删除目录时其全部子项一并删除; 路径不存在返回0
// syncQueryOrder: 真=同步删除各搜索结果的查询顺序(推荐真, 防止删除后二分查找读到已释放的数据库行触发崩溃)
// syncResult:     真=同步从各搜索结果中移除被删ID并触发"搜索结果变化"事件(非SQL查询)
// 线程门禁: 引擎内部线程或宿主回调持引擎读/写锁期间调用返回 0 并置 XJS_ERROR_THREAD_FORBIDDEN(73); 触发的结果变化回调本身持引擎写锁, 回调内请勿再调用会加/等锁的公开 API
// 返回 0 且引擎可访问时, 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_DB_BUSY=数据库正忙)
// Path: 要删除索引的文件/目录路径
XJS_API int XJS_CALL xjs_db_RemovePathEx(xjs_engine* engine, const char* Path, BOOL syncQueryOrder, BOOL syncResult);


// 设置数据库级别的元信息文本 (key-value)
// 此接口用于写入数据库全局元数据，而非针对某个文件/目录。
// 可用于存储版本号、构建时间、摘要信息、插件扩展字段等。
// 注意：此元信息与文件索引无关，不会影响搜索结果。
// 元信息会随同数据库一起被保存。
// 返回 FALSE 时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_THREAD_FORBIDDEN=引擎内部线程或宿主回调持引擎读/写锁期间调用(73))
XJS_API BOOL XJS_CALL xjs_db_SetMetaText(xjs_engine* engine, const char* key, const char* value);


// 获取数据库级别的元信息文本 (key-value)
// 此接口用于读取数据库全局元数据，而非针对某个文件/目录。
// 可用于获取版本号、构建时间、摘要信息、插件扩展字段等。
// 注意：此元信息与文件索引无关，不会影响搜索结果。
// 返回值为 UTF-8 文本指针；若 key 不存在，返回 空字符串,而非 NULL。
// key 为 NULL 时同样返回空字符串, 且错误码为 XJS_ERROR_INVALID_ARG=参数无效。
// 元信息会随同数据库一起被保存。
XJS_API const char* XJS_CALL xjs_db_GetMetaText(xjs_engine* engine, const char* key);


// 删除数据库级别的元信息文本 (key-value)
// 此接口用于删除数据库全局元数据，而非针对某个文件/目录。
// 可用于移除版本号、构建时间、摘要信息、插件扩展字段等。
// 注意：此元信息与文件索引无关，不会影响搜索结果。
// 元信息会随同数据库一起被保存。
// 返回 TRUE 表示删除成功；FALSE 表示 key 不存在或删除失败(可用 xjs_GetLastError 获取原因, key 为 NULL 时为 XJS_ERROR_INVALID_ARG=参数无效, 引擎内部线程或宿主回调持引擎读/写锁期间为 XJS_ERROR_THREAD_FORBIDDEN=73)。
XJS_API BOOL XJS_CALL xjs_db_DelMeta(xjs_engine* engine, const char* key);


// 判断数据库级别的元信息文本 (key-value) 是否存在
// 此接口用于检测数据库全局元数据是否存在指定 key。
// 可用于判断版本号、构建时间、摘要信息、插件扩展字段等是否已写入。
// 注意：此元信息与文件索引无关，不会影响搜索结果。
// 元信息会随同数据库一起被保存。
// 返回 TRUE 表示存在；FALSE 表示不存在(可用 xjs_GetLastError 获取原因, key 为 NULL 时为 XJS_ERROR_INVALID_ARG=参数无效)。
XJS_API BOOL XJS_CALL xjs_db_HasMeta(xjs_engine* engine, const char* key);



// 取文件总数 (包含文件夹、驱动器等; 为有效记录数)
// 取文件总数EX (文件ID槽位总数, 含已删除文件的空槽; 约等于当前最大文件ID+1)
XJS_API int XJS_CALL xjs_db_GetFileCount(xjs_engine* engine);
XJS_API int XJS_CALL xjs_db_GetFileCountEX(xjs_engine* engine);

// 复制所有文件ID (按ID升序, 自动跳过已删除的空槽; 返回已复制的文件ID数量)
// 返回 0 时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_INVALID_ARG=参数无效(idArray为NULL或bufferCount<=0)/XJS_ERROR_DB_BUSY=数据库正忙)
// idArray: 输出缓冲区(整数数组)
// bufferCount: 缓冲区容量(元素个数)
XJS_API int XJS_CALL xjs_db_CopyAllFileId(xjs_engine* engine, int* idArray, int bufferCount);

// 判断文件ID是否为文件夹(驱动器); 无效ID返回 FALSE
XJS_API BOOL XJS_CALL xjs_db_IsDir(xjs_engine* engine, int fileId);

// 判断文件ID是否有效 (越界或已删除的空槽均无效)
XJS_API BOOL XJS_CALL xjs_db_IsFileIdValid(xjs_engine* engine, int fileId);

// 取文件大小 (无效ID返回 -1; 字段未开启返回 0)
XJS_API long long XJS_CALL xjs_db_GetFileSize(xjs_engine* engine, int fileId);

// 取文件修改时间 (毫秒时间戳, 无效ID或字段未开启返回 0)
XJS_API long long XJS_CALL xjs_db_GetModifyTime(xjs_engine* engine, int fileId);

// 取文件夹层数 (0: 当前文件夹下, >=1: 子文件, -1:不属于当前文件夹或文件夹ID无效)
// FolderId: 文件夹ID
// fileId: 要判断的文件ID
XJS_API int XJS_CALL xjs_db_GetPathDepth(xjs_engine* engine, int FolderId, int fileId);

// 取文件名 (无效ID返回空字符串; 返回的指针为内部缓冲, 请立即拷贝)
XJS_API const char* XJS_CALL xjs_db_GetName(xjs_engine* engine, int fileId);

// 取父目录 (返回直接父目录的完整路径; 无效ID或根目录返回空字符串)
XJS_API const char* XJS_CALL xjs_db_GetParentDirectory(xjs_engine* engine, int fileId);

// 取文件创建时间 (需要添加字段: "创建时间", 无效ID或字段未开启返回 0)
XJS_API long long XJS_CALL xjs_db_GetCreateTime(xjs_engine* engine, int fileId);

// 取文件访问时间 (需要添加字段: "访问时间", 无效ID或字段未开启返回 0)
XJS_API long long XJS_CALL xjs_db_GetAccessTime(xjs_engine* engine, int fileId);

// 取文件评分 (需要添加字段: "文件评分"; 字段未开启或无效ID返回 0)
XJS_API short XJS_CALL xjs_db_GetRating(xjs_engine* engine, int fileId);

// 增加文件评分 (需要添加字段: "文件评分"), 负数为扣分, 返回计算后的分数; 内部自动申请写入权限; 评分上限 XJS_RATING_MAX
// 失败(引擎正忙/文件ID无效)时返回0, 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因(XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API short XJS_CALL xjs_db_AllRating(xjs_engine* engine, int fileId, short Rating);

// 取文件别名 (需要添加字段: "别名"; 无别名或无效ID返回空字符串)
XJS_API const char* XJS_CALL xjs_db_GetAlias(xjs_engine* engine, int fileId);

// 取文件属性 (需要添加字段: "文件属性"; 值为Windows标准属性位, 字段未开启或无效ID返回 0)
XJS_API int XJS_CALL xjs_db_GetFileAttributes(xjs_engine* engine, int fileId);

// 置文件别名 (需要添加字段: "别名")
// 如果 alias 为 nullptr，那么则是删除当前文件的别名; 传入空字符串会写入空别名(不是删除)
// 别名 UTF-8 编码长度不得超过 XJS_ALIAS_MAX_BYTES 字节(数据库落盘长度字段仅15位可用, bit15为占位标记), 超长返回 FALSE(XJS_ERROR_INVALID_ARG=参数无效)
// 返回 FALSE 时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API BOOL XJS_CALL xjs_db_SetAlias(
    xjs_engine* engine,
    int fileId, 
    const char* alias // 如果 alias 为 nullptr，那么则是删除当前文件的别名
);

// 取文件类型 (数值分类; 目录=XJS_FILETYPE_DIR, 无效ID返回 XJS_FILETYPE_ALL)
XJS_API unsigned char XJS_CALL xjs_db_GetFileType(xjs_engine* engine, int fileId);

// 取文件编号: NTFS 分区内为 FILEID（不同分区可能同号）; 无 FRN/路径来源为全局唯一的路径托管号（高 16 位恒 0）; 无效 ID 返回 0
// 一般是用不上的, 属于`xunjieso.dll`开发者调试使用
XJS_API uint64_t XJS_CALL xjs_db_GetFileNumber(xjs_engine* engine, int fileId);

// 取文件类型字符串 (目录返回"目录"; 未知类型或无效ID返回"全部")
XJS_API const char* XJS_CALL xjs_db_GetFileTypeStr(xjs_engine* engine, int fileId);

// 取文件扩展名 (如果是目录, 或者文件没有扩展名, 或ID无效, 将会返回空字符串)
XJS_API const char* XJS_CALL xjs_db_GetFileExt(xjs_engine* engine, int fileId);

// 取文件路径 (无效ID返回空字符串; 路径尾部无反斜杠, 目录也不带; 返回的指针为内部缓冲, 请立即拷贝)
XJS_API const char* XJS_CALL xjs_db_GetPath(xjs_engine* engine, int fileId);

// 获取某个文件夹下的子项ID (返回实际复制的ID数量; 文件夹ID无效或不是目录时返回0; buffer不足时返回截断后的数量)
// 数据库正忙(正在加载/保存/遍历)或读锁获取失败时返回0, 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因(XJS_ERROR_DB_BUSY=数据库正忙)
// folderId: 文件夹ID
// recursive: 真=递归遍历所有子目录
// buffer: 接收文件ID的整数缓冲区
// bufferSize: 缓冲区容量(元素个数)
XJS_API int XJS_CALL xjs_db_GetChildrenIds(xjs_engine* engine, int folderId, BOOL recursive, int* buffer, int bufferSize);

// 子项遍历回调 (xjs_db_TraverseChildrenIds 的 callback 参数)
// 返回: 见 xjs_traverse_action (XJS_TRAVERSE_CONTINUE=继续遍历, XJS_TRAVERSE_STOP=停止遍历)
// userData/param2/param3: 由 xjs_db_TraverseChildrenIds 的 userData/param2/param3 参数原样回传, 不用可忽略
// 触发线程(单线程): 在调用 xjs_db_TraverseChildrenIds 的同一物理线程上同步触发, 不切换线程
//      (宿主调用通常为 XJS_THREAD_MAIN/XJS_THREAD_EXTERNAL; 在引擎回调内重入则为该回调所在物理线程类型)
typedef int (XJS_CALL* xjs_db_TraverseChildrenCallback)(xjs_engine* engine, int fileId, void* userData, void* param2, void* param3);

// 通过回调逐个枚举文件夹下的子项ID (不确定子项数量、不想预分配缓冲区时使用)
// 语义与 xjs_db_GetChildrenIds 一致: 不含 folderId 自身; recursive=真 时递归所有子目录
// 回调在引擎读锁内被同步调用: 回调内可调用其他只读接口(读锁可重入), 禁止调用写库接口/等待引擎锁, 禁止销毁引擎
// 返回本次回调被调用的ID数量(含回调返回 XJS_TRAVERSE_STOP 触发停止的那一个); 引擎无效/folderId无效或不是目录/callback为NULL时返回0(错误码 XJS_ERROR_INVALID_ARG=参数无效)
// 数据库正忙(正在加载/保存/遍历)或读锁获取失败时返回0, 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因(XJS_ERROR_DB_BUSY=数据库正忙/XJS_ERROR_SCANNING=正在遍历磁盘)
// folderId: 文件夹ID
// recursive: 真=递归遍历所有子目录
// callback: 子项遍历回调函数, 见 xjs_db_TraverseChildrenCallback
// userData: 用户自定义参数, 原样作为回调的第3参数回传
// param2/param3: 原样作为回调的第4/5参数回传, 不用传 NULL
XJS_API int XJS_CALL xjs_db_TraverseChildrenIds(xjs_engine* engine, int folderId, BOOL recursive, xjs_db_TraverseChildrenCallback callback, void* userData, void* param2, void* param3);

// 统计文件夹内的子项数量 (不含 folderId 自身; 递归模式栈递归深入子目录, 零堆分配, O(子树行数); 非递归模式仅走一层子链, O(直接子项数))
// 返回统计数量; 引擎无效/folderId无效或不是目录/mode越界/数据库正忙时返回0, 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因(XJS_ERROR_INVALID_ARG=参数无效, XJS_ERROR_DB_BUSY=数据库正忙/XJS_ERROR_SCANNING=正在遍历磁盘)
// folderId: 文件夹ID
// mode: 统计模式, 见 xjs_children_count_mode (XJS_CHILDREN_TREE_FILES / XJS_CHILDREN_TREE_DIRS / XJS_CHILDREN_TREE_ALL / XJS_CHILDREN_DIRECT_FILES / XJS_CHILDREN_DIRECT_DIRS)
XJS_API int XJS_CALL xjs_db_GetChildrenCount(xjs_engine* engine, int folderId, int mode);

// 取根目录ID (沿父链取根; 对根目录自身返回自身; 无效ID返回0, 引擎无效返回-1)
XJS_API int XJS_CALL xjs_db_GetRootDirectoryId(xjs_engine* engine, int fileId);

// 获取父目录ID (返回 -1 代表没有父目录了(根目录)或ID无效)
XJS_API int XJS_CALL xjs_db_GetParentDirectoryId(xjs_engine* engine, int fileId);

// 批量获取父目录ID：一次加锁取多行，父目录/无效ID统一回 -1；返回实际处理行数
// fileIds/parentIds 均由调用方提供，parentIds[i] 对应 fileIds[i]；容量不足时不越界。
XJS_API int XJS_CALL xjs_db_GetParentDirectoryIds(
    xjs_engine* engine,
    const int* fileIds,      // 输入文件ID数组
    int count,               // 数组长度
    int* parentIds           // 输出父目录ID数组
);

// 取文件路径ID (如果返回 -1，代表数据库中不存在这个路径。需要注意的是，它区分大小写; 路径尾部带反斜杠会查不到)
// path: 完整文件路径(区分大小写)
XJS_API int XJS_CALL xjs_db_GetFileIdByPath(xjs_engine* engine, const char* path);

// 取文件路径ID(不区分大小写版): 盘符/目录/文件名/后缀的任意大小写写法都能命中(c:\dir\FILE.txt 与 C:\Dir\File.TXT 等价)
// 与 xjs_db_GetFileIdByPath 的区别只有大小写; 同样不支持通配符, 但连续/尾部反斜杠按同一分隔符处理(目录带不带尾部反斜杠都能命中)
// 复杂度同为自顶向下走链(根ID表 + 逐层子链), O(各层兄弟数之和), 无全表扫描; 段切分直接在传入的路径缓冲上扫描, 不额外分配
// 返回文件ID; -1=数据库中不存在该路径(非盘符绝对路径/相对路径/路径为空同样返回-1)
// path: 完整文件路径(UTF-8, 不区分大小写)
XJS_API int XJS_CALL xjs_db_GetFileIdByPathIgnoreCase(xjs_engine* engine, const char* path);

// 取文件ID所在的盘符 (返回大写盘符字符, 例如 'C'; 未找到返回 '\0')
// 注意: 底层对无效ID无越界防护, 请先用 xjs_db_IsFileIdValid 确认ID有效
XJS_API char XJS_CALL xjs_db_GetDriveLetter(xjs_engine* engine, int fileId);

// 取文件ID所在的盘符根目录ID (例如 C:\ 的ID; 未找到返回 -1; 对根目录自身返回自身)
// 注意: 底层对无效ID无越界防护, 请先用 xjs_db_IsFileIdValid 确认ID有效
XJS_API int XJS_CALL xjs_db_GetDriveRootId(xjs_engine* engine, int fileId);

// 取盘符列表(JSON数组, UTF-8文本指针), 按 盘类型 过滤, 取值见 xjs_drive_type: XJS_DRIVE_ALL=全部(本 API 专用语义, 不等于 GetDriveType 的 DRIVE_UNKNOWN), XJS_DRIVE_REMOVABLE=可移动磁盘(U盘), XJS_DRIVE_FIXED=固定硬盘, XJS_DRIVE_REMOTE=网络盘, XJS_DRIVE_CDROM=光驱, XJS_DRIVE_RAM=RAM磁盘(这几个物理盘档位与 GetDriveType 取值一致); 其它值返回空并置错误码 XJS_ERROR_INVALID_ARG
// 条目字段: 盘符("C:") + 盘类型(整数); 盘符表登记的盘(USN监视中的固定盘)额外带 USN会话/USN编号, 未登记的物理盘(U盘等)只有前两个字段
// 返回UTF-8文本指针, 例如: [{"盘符":"C:","盘类型":3,"USN会话":134099682460551943,"USN编号":0},{"盘符":"F:","盘类型":2}]
XJS_API const char* XJS_CALL xjs_db_GetDrivesJson(xjs_engine* engine, int driveType);

// 获取根目录遍历指纹: 卷根接受 "C:"/"C:\\"/"c:" 或 POSIX "/", 也接受已扫描的文件夹根; 路径规范化后查表.
// 每次 ScanPath 遍历/重扫该根后指纹更新为新 GUID(带连字符 36 位小写 UUID); 全量重建未扫的根旧指纹清除.
// 日常 USN 增量同步与监听丢事件对账不改指纹; 指纹随数据库 Save/Load 持久化, xjs_db_Clear 清空.
// 返回: 36 位 GUID 字符串(无需释放, 指针指向当前线程缓冲); 未遍历过/旧库尚无指纹返回 "", 不置错误码;
//       engine/rootPath 为空或 rootPath 非法返回 "" 并置 XJS_ERROR_INVALID_ARG. 遍历中也可读取(只取附加数据锁).
XJS_API const char* XJS_CALL xjs_db_GetRootFingerprint(xjs_engine* engine, const char* rootPath);

// 判断文件ID是否存在断层 (沿父链向上查找, 遇到无效ID/空槽视为断层)
// 返回 TRUE=有断层, FALSE=正常
XJS_API BOOL XJS_CALL xjs_db_IsFileIdBroken(xjs_engine* engine, int fileId);

// 取数据库结构版本号 (编译期常量, 当前1.44; 数据库结构改变时递增; 引擎无效返回 0)
XJS_API double XJS_CALL xjs_db_GetDatabaseVersion(xjs_engine* engine);


// ============================================================================
// 同步 API
// ============================================================================

/** @brief 同步_一组写/启停接口的统一门禁: 引擎内部线程或宿主回调持引擎读/写锁期间调用会被显式拒绝并置 XJS_ERROR_THREAD_FORBIDDEN(73); 返回 BOOL 的接口返回 FALSE, 无返回接口不产生任何效果. */

/** @brief 同步_添加监控路径 (返回非0代表成功; 注意: 非硬盘盘符(光盘/软盘等)也会返回成功但不实际监控; 重复添加同一盘符返回成功且不覆盖) */
// 返回0时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_SYNC_ADD_FAILED=添加监控失败/XJS_ERROR_SYNC_CONFLICT=同一磁盘已存在另一种监听方式)
// driveLetter: 盘符字符, 如 'C'
XJS_API BOOL XJS_CALL xjs_sync_AddPath(xjs_engine* engine, char driveLetter);

/** @brief 同步_移除监控路径 (停止该盘符的USN监视, 并从属性表盘符数组删除该盘的记录, 重启后不会再恢复该盘监视) */
// 只影响监视与盘符记录, 不删除该盘已入库的数据; 删除分区数据请配合 xjs_db_RemovePath(传盘符根, 如 "D:")
// 返回0时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_SYNC_ADD_FAILED=移除监控失败)
// driveLetter: 盘符字符, 如 'C'
XJS_API BOOL XJS_CALL xjs_sync_RemovePath(xjs_engine* engine, char driveLetter);

/** @brief 同步_添加监控路径(完整路径版) (返回非0代表成功; 重复添加同一路径返回成功且不覆盖) */
// POSIX: path 必须是绝对目录，监听该目录及其子目录；Windows: 卷根("C:")走 USN，
// 显式目录("C:\\Users")走目录级 ReadDirectoryChangesW 监听（D-413），不再截成盘符。
// 两平台的显式文件夹根在 xjs_db_ScanPath 时也会自动登记监听（D-412/D-413），无需先调本接口。
// 返回0时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_SYNC_ADD_FAILED=添加监控失败/XJS_ERROR_SYNC_CONFLICT=同一磁盘已存在另一种监听方式)
// path: 绝对路径(UTF-8), 如 "/home/user/Documents" 或 "C:\\Users"
XJS_API BOOL XJS_CALL xjs_sync_AddPathEx(xjs_engine* engine, const char* path);

/** @brief 同步_移除监控路径(完整路径版) (停止该路径/盘符的监视; 不删除已入库数据) */
// 返回0时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_SYNC_ADD_FAILED=移除监控失败)
// path: 与 xjs_sync_AddPathEx 相同的绝对路径(UTF-8)
XJS_API BOOL XJS_CALL xjs_sync_RemovePathEx(xjs_engine* engine, const char* path);

// 同步_开始监控
// 通常不需要调用。遍历完分区后，程序会自动添加同步，除非您调用过 xjs_sync_RemovePath 或 xjs_sync_Stop
// 注意: 无防重入保护, 请勿重复调用
// 返回假时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_THREAD_CREATE=线程创建失败)
XJS_API BOOL XJS_CALL xjs_sync_Start(xjs_engine* engine);

// 同步_暂停同步 
// 需要注意的是，暂停同步后，所有文件的变化信息会保留在内存中。如果不打算恢复同步，不应该使用此方法，
// 而应该使用：xjs_sync_RemovePath || xjs_sync_Start || xjs_sync_Stop
// pause: 真=暂停, 假=恢复
XJS_API void XJS_CALL xjs_sync_Pause(xjs_engine* engine, BOOL pause); 

// 全部停止监视 (停止监听并清空队列; 停机期间的文件变化会丢失, 之后可 AddPath+Start 重新开启)
// waitQueueComplete: 当前版本该参数无效, 无论真假都不等待队列
XJS_API void XJS_CALL xjs_sync_AllStop(xjs_engine* engine, BOOL waitQueueComplete); 

// 获取当前同步队列中积压的待处理文件数量 (用于判断磁盘高负载是否结束; 计数可能包含处于去抖等待中的事件)
XJS_API int XJS_CALL xjs_sync_GetPendingCount(xjs_engine* engine);

// 获取引擎当前所有仍在图标队列中等待处理的任务数量
// 已被异步图标线程弹出但尚未完成的任务不计入
XJS_API int XJS_CALL xjs_icon_GetPendingCount(xjs_engine* engine);

// 判断同步监视是否正在运行 (返回 TRUE=正在监视; 注意: 添加了NTFS盘符监听但尚未 Start 时也已返回TRUE)
XJS_API BOOL XJS_CALL xjs_sync_IsRunning(xjs_engine* engine);

// 获取数据库登记的全部盘符/监听路径（含“自动同步=关”的项，设置列表用），返回JSON数组: Windows 卷根带冒号如 ["C:","D:"],
// 目录监听项为完整路径且反斜杠已 JSON 转义如 ["C:\\Users"]; POSIX 为绝对路径如 ["/home/user"]
XJS_API const char* XJS_CALL xjs_sync_GetMonitoredDrives(xjs_engine* engine);

/** @brief 当前实际在监听的盘/路径集合（同步监控盘，已排除自动同步=关闭的项）
    与 xjs_sync_GetMonitoredDrives（库内登记全集，含关闭项）区分；设置列表用后者。 */
XJS_API const char* XJS_CALL xjs_sync_GetActiveDrives(xjs_engine* engine);

/** @brief 取某盘/监听路径的“自动同步”开关 (缺字段/未登记返回 TRUE=默认自动同步)
    path: 与 xjs_sync_AddPathEx 相同的绝对路径(UTF-8)，如 "C:"、"C:\\Users" */
XJS_API BOOL XJS_CALL xjs_sync_GetDriveAutoSync(xjs_engine* engine, const char* path);

/** @brief 设置某盘/监听路径的“自动同步”开关 (默认 TRUE)
    - 关闭: 只停止该键的实时监听并从监控集合移除，保留索引与 USN 断点（不删除盘符记录），
            重启/重新开启后从已保存断点续读；关闭期间 journal 被回绕时不补该段变化。
    - 开启: 重新加入监控集合；同步运行中会立即起监听，未运行则等下次 Start/自动恢复。
    返回 FALSE 时用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因
    (XJS_ERROR_INVALID_ARG=路径无效 / XJS_ERROR_SYNC_ADD_FAILED=开启监听失败，设置已回滚
     / XJS_ERROR_SYNC_CONFLICT=同一磁盘已存在另一种监听方式，设置已回滚) */
XJS_API BOOL XJS_CALL xjs_sync_SetDriveAutoSync(xjs_engine* engine, const char* path, BOOL enable);

/** @brief 逐盘同步状态（设置页“文件同步”列表用），返回 JSON 数组，每项：
    - 盘符: 库内登记的键（"C:" 或完整目录）
    - 目录: 是否为文件夹级监听（非卷根）
    - 盘类型: Windows GetDriveType 值（2 可移动 / 3 固定 / 4 网络 / 5 光驱 / 6 内存 / 0 未知）
    - 监听: 0 无实时监听 / 1 USN / 2 目录监听 / 3 USN 打开失败回退目录监听
    - 活动: 是否在 同步监控盘；运行: 监听线程是否实际运行
    - USN: 是否 USN 直读（监听==1）
    - 权限不足: 固定盘、当前非管理员，且库内索引由管理员建立 / USN 已回退 / 监听起不来
    - 索引管理员: 库内是否含管理员权限遍历产生的索引；索引管理员已知: 旧库无标记时为假
    - 当前管理员: 当前进程是否管理员
    - 状态: 0 正常 / 1 已关闭 / 2 已开启但未运行 / 3 权限不足 / 4 无实时监听 */
XJS_API const char* XJS_CALL xjs_sync_GetDriveStatusJson(xjs_engine* engine);

// 取文件同步各阶段的性能计时统计文本 (UTF-8, \r\n分隔; 每行: 阶段名: 总耗时秒 [次数] 平均:平均毫秒)
// 统计树唯一根为 同步；其下挂 取文件ID/取父目录ID/取文件路径(查库)、属性查询(磁盘I/O)、等待读锁/等待写锁(锁竞争)、
//           同步处理(写锁内增删改；下挂 定位查找/落库改库/别名刷新；落库改库再下挂 评分计算/添加/修改/删除子树/重命名/重算目录大小)、
//           同步后回调(事件通知)、事件总耗时；没发生过的阶段次数为0不显示平均。根节点只作树容器、不计时。
// 开关默认开, 可用 xjs_sync_SetPerformanceSwitch 切换(假=各阶段跳过采集零开销); 采样流程建议: ClearSync → 触发文件变化 → GetSyncPerformanceText
// format: 同 xjs_db_GetPerformanceText; JSON 的"附注"数组 = 文本模式树后追加的 同步运行/USN 诊断/已消费/同步完成 各行
// 返回的文本位于调用线程的临时缓冲区, 下次在该线程调用返回文本的API前会失效, 需长期保存请自行复制
// 引擎无效或数据库正在遍历/加载中时返回空字符串""
XJS_API const char* XJS_CALL xjs_sync_GetPerformanceText(xjs_engine* engine, int format);

// 清零所有同步性能统计阶段(诊断采样用): 清零后重新累计, 便于对比优化前后
// 引擎无效、数据库正在遍历/加载中、引擎内部线程或宿主回调持引擎读/写锁期间无效果(后两者置 XJS_ERROR_THREAD_FORBIDDEN=73)
XJS_API void XJS_CALL xjs_sync_ClearPerformanceText(xjs_engine* engine);

/** @brief 设置"同步性能统计"开关 (统计阶段见 xjs_sync_GetPerformanceText)
    enable: 真=采集数据(默认开; 每事件各阶段仅2次时钟读, 开销可忽略), 假=各阶段跳过采集零开销
    - 关闭后已累计的数据保留, 可配合 xjs_sync_ClearPerformanceText 使用.
    @return 真=设置成功; 假=引擎无效/引擎内部线程或宿主回调持引擎读/写锁期间调用(置 XJS_ERROR_THREAD_FORBIDDEN=73), 或引擎正忙(遍历/保存/加载中)未取得写锁——此时开关保持原值不变,
            可用 xjs_GetLastError() 确认(XJS_ERROR_DB_BUSY=数据库正忙 / XJS_ERROR_INVALID_ARG=参数无效), 稍后重试. */
XJS_API BOOL XJS_CALL xjs_sync_SetPerformanceSwitch(xjs_engine* engine, BOOL enable);

// 同步自动启动总闸 (2026-11-25): 假 = 本进程不再自动恢复/启动 USN·API 监听
// (标准权限或"仅索引指定文件夹"时由宿主置假; 已有的监听会立即停止)。
// 只影响自动启动; 宿主显式 xjs_sync_AddPath/Start 时仍按显式调用执行。
XJS_API BOOL XJS_CALL xjs_sync_SetAutoStart(xjs_engine* engine, BOOL enable);

/** @brief 获取"同步性能统计"开关当前状态 */
XJS_API BOOL XJS_CALL xjs_sync_IsPerformanceSwitch(xjs_engine* engine);

// 盘变化监视开关 (默认关): 真 = 监听 U 盘/移动硬盘/各卷的插入与移除,
// 到达触发 XJS_EVENT_SYNC_PARTITION_ADDED(18), 移除复用 XJS_EVENT_SYNC_PARTITION_REMOVED(17)。
// - 只发事件、不自动扫描/建索引; 宿主收到 18 后自行决定是否 xjs_db_ScanPath。
// - 随同步域启停: 同步未运行时置真只记开关, xjs_sync_Start 成功后生效;
//   xjs_sync_AllStop/Stop/Destroy 会一并停监视。不依赖窗口/消息泵。
// @return 真=设置成功; 假=引擎无效或平台监视器创建失败(错误码 XJS_ERROR_SYNC_ADD_FAILED)
XJS_API BOOL XJS_CALL xjs_sync_SetDriveWatch(xjs_engine* engine, BOOL enable);

/** @brief 取盘变化监视开关当前值(不表示监视线程正在运行; 运行状态随同步域) */
XJS_API BOOL XJS_CALL xjs_sync_IsDriveWatch(xjs_engine* engine);

// ============================================================================
// 引擎内部参数 API (运行期调整引擎内部阈值; 不写库、不加引擎锁, 任意线程可调)
// ============================================================================

/* 可调参数类型 (xjs_SetValue / xjs_GetValue 的 valueType 参数; 编号只追加不改号) */
enum xjs_value_type {
    XJS_VALUE_SYNC_API_QUEUE_LIMIT   = 1, /* 目录监听(ReadDirectoryChangesW)事件队列硬上限(条): 队列达到即丢弃本次变化并投递溢出重扫对账; 默认 20000; 软上限自动 = 该值/4 */
    XJS_VALUE_SYNC_API_QUEUE_WAIT_MS = 2, /* 目录监听队列背压等待上限(毫秒): 仅等待路径使用(生产监听线程不等待); 默认 3000; 0 = 不等待 */
    XJS_VALUE_SYNC_USN_QUEUE_LIMIT   = 3, /* USN 卷根监听队列背压软上限(条): 超过即在读线程内等待消费; 硬天花板 = 该值×16; 默认 3000 */
    XJS_VALUE_SYNC_CONSUME_BATCH_LIMIT = 4, /* 同步消费线程每批出队上限(条): 默认 4096; 1..100000000; 立即生效(下一批) */
    XJS_VALUE_SYNC_CONSUME_WINDOW_MS   = 5, /* 同步消费去抖窗口(毫秒): 队首事件距压入时刻不足该值不出队; 默认 100; 1..60000; 立即生效; 想去抖请设 1 */
    XJS_VALUE_SYNC_WATCH_BUFFER_BYTES  = 6, /* 目录监听内核缓冲(字节): 0 = 平台默认(本地固定盘 1MB / 网络盘与可移动盘 64KB); 4096..67108864; 下次启动该监听线程生效 */
    XJS_VALUE_SCAN_MFT_STREAM_BUFFER_BYTES = 7, /* MFT 遍历流缓冲(字节): 0 = 默认; 33554432..536870912(遍历层同口径钳制); 下次扫描生效 */
    XJS_VALUE_SCAN_MFT_INFLIGHT_READS  = 8, /* MFT 遍历在飞读取路数: 0 = 默认 4; 1..64; 下次扫描生效 */
    XJS_VALUE_AUTO_RESUME_DELAY_MS     = 9, /* 加载后自动恢复同步的延迟(毫秒): 0 = 平台默认; 1..600000; 下次加载后安排生效 */
    XJS_VALUE_PERF_SWITCH_LOADSAVE     = 10, /* 加载/保存性能统计开关: 0=关 1=开(默认 1); 立即生效; 与 xjs_db_SetPerformanceSwitch 同一份值 */
    XJS_VALUE_PERF_SWITCH_SCAN         = 11, /* 遍历性能统计开关: 0=关 1=开(默认 1); 立即生效; 与 xjs_db_SetScanPerformanceSwitch 同一份值 */
    XJS_VALUE_PERF_SWITCH_SYNC         = 12, /* 同步性能统计开关: 0=关 1=开(默认 1); 立即生效; 与 xjs_sync_SetPerformanceSwitch 同一份值 */
    XJS_VALUE_DEFAULT_QUERY_SAVE       = 13, /* 默认查询顺序落盘开关: 0=保存只写未落盘标记(加载端重建) 1=落盘(默认 1); 下次保存生效 */
    XJS_VALUE_FILE_READ_LIMIT_MB       = 14  /* 内容读取单文件大小限制(MB): 0=不限制(内部 200MB 硬上限); 0..100000000; 立即生效; 与 xjs_db_SetFileReadLimitJSON 的"读取大小限制"同一份值 */
};

/** @brief 设置引擎内部参数值 (运行期生效, 不随数据库保存, 每次启动需重设)
    valueType: 见 xjs_value_type; value: 新值(条数/毫秒/字节)
    - 不写库、不加引擎锁, 任意线程(含引擎回调内, 如 XJS_EVENT_SYNC_ERROR)均可调用; 立即生效,
      对队列里已积压的事件不追溯(只影响之后的入队判定).
    - 上限类取值范围 1..100000000; 等待毫秒 0..100000000; 4~9 号值传 0 = 恢复内置/平台默认;
      10~13 号为布尔(0/1, 越界返回假); 14 号 0 = 不限制; 其余取值范围见各值注释; 越界或未知 valueType 返回假.
    @return 真=设置成功; 假=引擎无效/未知 valueType/取值越界(错误码 XJS_ERROR_INVALID_ARG=参数无效) */
XJS_API BOOL XJS_CALL xjs_SetValue(xjs_engine* engine, int valueType, unsigned long long value);

/** @brief 读取引擎内部参数当前值 (与 xjs_SetValue 同一套 valueType)
    value: 输出当前值; 不写库、不加引擎锁, 任意线程可调.
    - 1~5 号返回当前生效值(队列/消费线程参数源; 未设置即内置默认);
      6~9 号未覆盖时返回 0(0 = 按平台默认, 见各值注释);
      10~13 号返回 0/1; 14 号返回当前限制(MB, 0 = 不限制).
    @return 真=读取成功; 假=引擎无效/未知 valueType/value 为空(错误码 XJS_ERROR_INVALID_ARG=参数无效) */
XJS_API BOOL XJS_CALL xjs_GetValue(xjs_engine* engine, int valueType, unsigned long long* value);

// ============================================================================
// 目录大小同步 API (目录占用大小是否级联同步到上级目录)
// ============================================================================

/** @brief 设置"同步上级目录大小"开关
    enable: 真=开启, 假=关闭(默认)
    - 开启后: 目录大小 = 其下所有后代文件大小之和(排除目录本身); 文件同步(创建/修改/删除/移动)时, 目录大小变更自动级联到所有上级目录.
    - 关闭(默认): 目录大小只统计当前目录下的直接子文件.
    - 遍历前设置效果最佳; 遍历中途或事后开启, 会立即对现有数据重算生效.
    @return 真=设置成功(开启时已重算); 假=引擎无效/引擎内部线程或宿主回调持引擎读/写锁期间调用(置 XJS_ERROR_THREAD_FORBIDDEN=73), 或引擎正忙(遍历/保存/加载中)未取得写锁——此时开关保持原值不变,
            可用 xjs_GetLastError() 确认(XJS_ERROR_DB_BUSY=数据库正忙 / XJS_ERROR_INVALID_ARG=参数无效), 稍后重试或重新遍历. */
XJS_API BOOL XJS_CALL xjs_db_SetParentSizeSync(xjs_engine* engine, BOOL enable);

/** @brief 获取"同步上级目录大小"开关当前状态 */
XJS_API BOOL XJS_CALL xjs_db_IsParentSizeSync(xjs_engine* engine);

// ============================================================================
// 默认查询顺序落盘 API (空搜索词展示的默认顺序数组是否随数据库文件保存)
// ============================================================================

/** @brief 设置"默认查询顺序落盘"开关
    enable: 真=落盘, 假=不落盘(默认)
    - 开启(默认): 默认查询顺序已构建时随数据库保存, 下次加载直接使用, 零重建耗时;
      代价是数据库文件变大(约4字节/文件, 450万文件约18MB).
    - 关闭: 保存时只写"未落盘"标记, 数据库文件更小; 加载时按当前默认排序字段排序重建
      (450万行毫秒级~百毫秒级, 与遍历完成时的重建同路径).
    - 任何时候设置都即时生效, 影响下一次保存; 与 xjs_db_Save/自动保存配合使用.
    @return 真=设置成功; 假=引擎无效/引擎内部线程内调用(置 XJS_ERROR_THREAD_FORBIDDEN), 或引擎正忙(遍历/保存/加载中)未取得写锁——此时开关保持原值不变,
            可用 xjs_GetLastError() 确认(XJS_ERROR_DB_BUSY=数据库正忙 / XJS_ERROR_INVALID_ARG=参数无效), 稍后重试. */
XJS_API BOOL XJS_CALL xjs_db_SetDefaultQuerySave(xjs_engine* engine, BOOL enable);

/** @brief 获取"默认查询顺序落盘"开关当前状态 */
XJS_API BOOL XJS_CALL xjs_db_IsDefaultQuerySave(xjs_engine* engine);

// ============================================================================
// 排除目录 API (指定目录不入索引: 该目录及其全部子内容不在搜索结果中显示)
// ============================================================================

/** @brief 添加一个排除目录.
    path: UTF-8文本, 支持 'F' / 'F:' / 'F:\' / 'F:\abc' / 'F:\abc\' 等写法, 盘符字母自动转大写,
            统一规范为 'F:' 或 'F:\abc' 形式(不含尾部反斜杠); 仅支持盘符绝对路径, 网络路径/相对路径返回失败.
    - 添加成功后立即生效: 该目录(含整个子树)在数据库中的已有数据被立即删除, 搜索结果/默认查询顺序/目录大小级联同步联动;
      删除数据期间持有引擎写锁, 大库(数百万文件)下可能耗时数秒, 此期间搜索与查找被阻塞属预期.
    - 文件同步实时生效: 同步线程遇到位于排除目录下(含排除目录本身被重新创建)的创建/重命名事件会直接跳过入库;
      重命名进入排除区域的文件会从索引中按删除语义移出.
    - 遍历兜底: 枚举扫描(MFT平铺遍历无法逐条跳过)重新带入库的排除目录数据, 会在遍历收尾统一重删.
    - 配置持久化: 排除目录列表保存在数据库属性表(附加数据, 键"排除目录"), 随数据库保存/加载自动持久化;
      重建/清库/加载失败等会清空属性表数据的路径均有镜像写回, 配置不会因清库丢失.
    - 幂等: 已存在同目录(Windows 忽略大小写/书写差异; POSIX 按文件系统区分大小写)时直接返回真, 不会重复添加或重复删除.
    @return 真=添加成功(已生效并删除已有数据); 假=引擎无效/路径不是盘符绝对路径(XJS_ERROR_INVALID_ARG=参数无效)/引擎内部线程或宿主回调持引擎读/写锁期间调用(XJS_ERROR_THREAD_FORBIDDEN=73), 或
            引擎正忙(遍历/保存/加载中)未取得写锁(XJS_ERROR_DB_BUSY=数据库正忙)——此时排除列表未改变, 可稍后重试. */
XJS_API BOOL XJS_CALL xjs_db_AddExcludedDir(xjs_engine* engine, const char* path);

/** @brief 移除一个排除目录(Windows 忽略大小写/书写差异匹配; POSIX 按文件系统区分大小写).
    - 移除后该目录重新参与索引, 但已删除的旧数据不会立即恢复, 需在下次遍历(重建索引)时才重新入索引.
    @return 真=移除成功; 假=目录不在排除列表中(错误码保持成功), 或引擎无效/参数非法(XJS_ERROR_INVALID_ARG=参数无效)/引擎内部线程或宿主回调持引擎读/写锁期间调用(XJS_ERROR_THREAD_FORBIDDEN=73)/引擎正忙(XJS_ERROR_DB_BUSY=数据库正忙). */
XJS_API BOOL XJS_CALL xjs_db_RemoveExcludedDir(xjs_engine* engine, const char* path);

/** @brief 获取全部排除目录列表.
    @return 返回JSON数组(UTF-8), 例如: ["D:\\temp","F:"]; 引擎无效或读取失败时返回空文本.
            返回的指针由内部管理, 无需释放, 请第一时间拷贝. */
XJS_API const char* XJS_CALL xjs_db_GetExcludedDirs(xjs_engine* engine);

// ============================================================================
// 路径别名配置 API (系统别名管理器: 路径别名与 desktop.ini 别名冲突时优先, 管理器为空时 desktop.ini 正常生效)
// ============================================================================

/** @brief 整体替换路径别名配置.
    json_utf8: UTF-8 JSON对象文本, 形如 {"D:\\示例\\app.exe":"工具"}.
    - 键=完整路径, 值=别名; 键支持 <系统盘> 与 <用户名> 占位符, 路径中的 '/' 自动统一为 '\\'.
    - 整体替换语义: 先解析, 解析成功才清空重建(失败时原配置保持不变并返回假).
    - 仅运行期生效: 不写回 Config\\路径别名.json, 引擎下次创建时仍从该文件加载.
    - 生效范围: 后续的搜索匹配与文件同步即时可见; 遍历期间调用会失败(扫描线程正并发读取).
    sync_existing_db: 是否同步现有数据库.
    - 假(默认): 仅替换配置, 已入库文件不变(旧行为).
    - 真: 配置生效后立即应用到现有库: 遍历全部已入库文件, 命中新配置且当前"无别名"的行写入该别名并评分+5;
      已有别名的行一律不动(不覆盖 desktop.ini/EXE/lnk/用户设置的现存别名);
      应用后重建默认查询顺序并刷新各搜索结果的排序数组(当前结果顺序不变, 重新搜索后生效).
    - 同步执行: 持引擎写锁遍历全库, 大库可能耗时数百毫秒~数秒, 期间并发 API 会等待; 别名功能未开启时此步无操作(仍返回真).
    refresh_results: 是否刷新现有搜索结果(仅 sync_existing_db=真 时生效, 默认真).
    - 真: 库内有行变化时重导各搜索结果的排序数组, 排序字段为别名/评分的结果立即按新值重排(当前结果集行数不变).
    - 假: 不动任何现有结果(最快), 重新搜索后生效.
    @return 真=已生效; 假=引擎无效/JSON为空或解析失败(XJS_ERROR_INVALID_ARG=参数无效)/引擎正忙(遍历/保存/加载中, XJS_ERROR_DB_BUSY=数据库正忙). */
XJS_API BOOL XJS_CALL xjs_alias_SetAliasJSON(xjs_engine* engine, const char* alias_json, BOOL sync_existing_db, BOOL refresh_results);

/** @brief 获取当前路径别名配置.
    @return 返回JSON对象文本(UTF-8), 形如 {"D:\\示例\\app.exe":"工具"}; 路径为已展开的绝对路径
            ({C} 等占位符不保留). 引擎无效或读取失败时返回空文本.
            返回的指针由内部管理, 无需释放, 请第一时间拷贝. */
XJS_API const char* XJS_CALL xjs_alias_GetAliasJSON(xjs_engine* engine);

// ============================================================================
// 筛选器 API
// ============================================================================

/** @brief 整体替换筛选器配置(文件类型分类与后缀表).
    filter_json: UTF-8 JSON数组文本, 形如 [{"名称":"程序","类型":99,"后缀":"EXE,BAT,MSI","图标":"内置:EXE"}, ...].
    默认“程序”后缀按平台：Windows EXE,BAT,MSI；Linux ELF,SH,APPIMAGE,DEB,RPM,BIN,RUN；macOS APP,DMG,PKG,COMMAND,SH,BIN.
    “快捷方式”同样按平台：Windows LNK；Linux DESKTOP；macOS WEBLOC.
    - 类型: XJS_FILETYPE_ALL=全部文件(系统保留), XJS_FILETYPE_DIR=目录(系统保留), 其余 XJS_FILETYPE_CUSTOM_MIN~XJS_FILETYPE_CUSTOM_MAX 自定义且不可重复.
    - 图标: 可省, 不透明字符串主键, 引擎只原样存取不解释; 约定 内置:<后缀|文件夹|全部> 或 插件:<插件id>/<图标标识>, 空 = 未选.
      旧 Filter.json 没有这个键时按空处理; GetFilterJSON 会原样带回这个键(非空才输出).
    - 解析失败时自动回退内置默认配置(仍返回真).
    sync_existing_db: 是否同步现有数据库.
    - 假(默认): 仅替换配置, 已入库文件的类型不会重算, 需重建索引才生效(旧行为).
    - 真: 配置生效后立即重算现有库全部非目录行的文件类型(目录保持 XJS_FILETYPE_DIR; 口径与枚举入库一致, 类型未变化的行不写),
      随后刷新各搜索结果的排序数组(当前结果顺序不变, 重新搜索后生效).
    - 同步执行: 持引擎写锁遍历全库, 大库可能耗时数百毫秒~数秒, 期间并发 API 会等待.
    - 遍历期间调用会失败(扫描/同步线程正并发读取).
    refresh_results: 是否刷新现有搜索结果(仅 sync_existing_db=真 时生效, 默认真).
    - 真: 类型有变化时联动现有搜索结果: 重导排序数组(排序字段为文件类型的结果立即重排),
      并对开启类型筛选(选中≠全部)的结果重新筛选, 类型不再命中的行移出当前结果集并触发结果变化事件
      (新命中的行非本次搜索命中, 待重新搜索后出现).
    - 假: 不动任何现有结果(最快), 重新搜索后生效.
    @return 真=已生效; 假=引擎无效/JSON为空(XJS_ERROR_INVALID_ARG=参数无效)/引擎内部线程或宿主回调持引擎读/写锁期间调用(XJS_ERROR_THREAD_FORBIDDEN=73)/引擎正忙(遍历/保存/加载中, XJS_ERROR_DB_BUSY=数据库正忙). */
XJS_API BOOL XJS_CALL xjs_filter_SetFilterJSON(xjs_engine* engine, const char* filter_json, BOOL sync_existing_db, BOOL refresh_results);

/** @brief 获取当前筛选器配置.
    @return 返回JSON数组文本(UTF-8), 格式同 xjs_filter_SetFilterJSON 的入参.
            返回的指针由内部管理, 无需释放, 请第一时间拷贝. */
XJS_API const char* XJS_CALL xjs_filter_GetFilterJSON(xjs_engine* engine);

// ============================================================================
// 文件内容读取限制 API (读取文件内容前的黑白名单 + 大小上限)
// 作用范围: 只拦"读取文件内容"(内部收口在 数据库_取文件内容视图, 如 SQL 的 文件内容 字段), 被拦时返回空内容;
//          文件名搜索/索引本身不受影响, 文件是否入库请用 xjs_db_AddExcludedDir.
// ★ 数据库不会保存此设置: 纯运行期配置, xjs_Destroy 后重建引擎即回到内置默认, 宿主每次启动都要重新设置.
//   内置默认 = 大小上限5M; 白名单=纯文本/文档/配置/工程构建/网页样式/代码/脚本/字幕清单/Office 文档等常见后缀;
//   黑名单=按编译平台给默认值: Windows 为回收站/System Volume Information/Windows 各缓存/组件仓库/AppData 缓存等;
//            macOS 为 /System、用户 Library 缓存、Time Machine、.Trash/.Spotlight 等; Linux 为 /proc /sys /var/cache
//            等系统目录; 三平台共用 .git/.svn、node_modules、__pycache__、包缓存、虚拟机与游戏库规则.
// ============================================================================

/** @brief 设置文件内容读取的白名单/黑名单与大小限制.
    json_utf8: UTF-8 JSON对象文本, 形如
    {"读取大小限制":5,"白名单":[{"通配符":"*.txt","说明":"文本文档"}],"黑名单":[{"通配符":"*:\\Windows\\Temp\\*","说明":"Windows 临时与日志目录"}]}.
    - 部分更新: 只替换JSON里出现的字段, 未出现的字段保持原值.
    - 读取大小限制: 单位M, 非负; 超过该大小的文件不读内容. 0=不设置大小限制(此时单次最多仍只读 200M, 防止整份巨型文件进内存).
    - 白名单: 规则数组, 整体替换语义; 传空数组 [] 即清空 —— 白名单为空表示不再限制哪些文件可读(全部放行).
    - 黑名单: 规则数组, 命中即拒, 优先级高于白名单; 按惯例只用来屏蔽目录(扩展名不在白名单里本来就读不到, 无需重复写).
    - 规则对象字段: 通配符(必填) / 说明(这条规则干什么用, 供界面列表显示, 不参与匹配, Get 会原样回显) /
      限制大小(单位M, 仅白名单规则生效, 且只能在 读取大小限制 之下再收紧, 省略=跟随全局).
    - 比文件名还是比完整路径不需要开关: 通配符里带当前平台分隔符(Windows 如 *:\\Windows\\Temp\\*, macOS/Linux 如 /System/Applications)
      就比对完整路径, 只写文件名模式(如 *.txt)只比对文件名;
      通配符里的正斜杠与反斜杠都会统一成当前平台分隔符(Windows 为 \, POSIX 为 /).
    - 通配符匹配忽略大小写, 支持 * 与 ?.
    - 线程安全(内部互斥锁), 不取引擎读写锁: 宿主线程在遍历/加载/搜索期间同样可调用, 对之后的内容读取立即生效;
      但在引擎内部线程或宿主回调持引擎读/写锁期间调用会被显式拒绝并置 XJS_ERROR_THREAD_FORBIDDEN(73).
    @return 真=已生效; 假=引擎无效/JSON为空、解析失败或限制值为负(XJS_ERROR_INVALID_ARG=参数无效)/引擎内部线程或宿主回调持引擎读/写锁期间调用(XJS_ERROR_THREAD_FORBIDDEN=73)——此时配置未变. */
XJS_API BOOL XJS_CALL xjs_db_SetFileReadLimitJSON(xjs_engine* engine, const char* json_utf8);

/** @brief 获取当前的文件内容读取限制配置.
    @return 返回JSON对象文本(UTF-8), 字段与 xjs_db_SetFileReadLimitJSON 入参一致; 每条规则固定带 通配符/限制大小/说明 三个键
            (匹配口径是内部按通配符算的, 不外露), 内置默认规则的说明是中文分组名(如"源代码"、"版本库与依赖目录"),
            可以直接摊给使用者看, 改完原样置回即可. 引擎无效返回空文本. 返回的指针由内部管理, 无需释放, 请第一时间拷贝. */
XJS_API const char* XJS_CALL xjs_db_GetFileReadLimitJSON(xjs_engine* engine);

// ============================================================================
// Lua 扩展 API
// ============================================================================

/** Lua C 函数指针: 与 lua.h 的 lua_CFunction(int (*)(lua_State*)) 二进制兼容;
    火山侧即 @LUA_CALL 静态方法(参数 L 类型=LUA虚拟机, 取静态方法地址 后传入). */
typedef int (XJS_CALL* xjs_lua_CFunction)(void* L);

/** @brief 注册用户自定义 Lua C 函数(进程级).
    class_name: UTF-8, 挂载表名, 不允许含'.', 传"" = method_name 直接注册为全局变量;
    同 class_name 的多个方法自动归并到同一张表, 表在首次挂载时自动创建.
    method_name: UTF-8, 函数名, 不允许含'.'且不可为空;
    重复注册同 类名.方法名 后者覆盖前者(可遮蔽内置名, 自担).
    脚本内直接 类名.方法(...) 或 方法(...) 调用.
    func: C 函数指针(签名 int (*)(void* L) 即 lua_CFunction);
    触发线程(物理线程均返回 XJS_THREAD_SEARCH, 不区分 TBB):
      - Lua执行(-4): 在搜索线程本体上单线程触发;
      - Lua过滤(-3): 在搜索并行循环中按工作线程分 VM 并发执行, 可能多线程同时触发, func 须自行线程安全.
    须遵守 Lua C API 约定(入参在栈上, 返回值=返回值个数), 不得长期阻塞(受看门狗约束).
    - 生效时机: 每个虚拟机随每次 Lua 搜索/执行创建(即用即毁), 注册对之后创建的虚拟机生效, 对运行中的脚本无影响.
    - 线程安全(内部锁); 不持引擎锁, 遍历/搜索期间也可调用; 注册表进程级共享, engine 仅用于校验与错误码.
    @return 真=已登记; 假=引擎无效/method_name为空/类名或方法名含'.'/func为空(XJS_ERROR_INVALID_ARG=参数无效). */
XJS_API BOOL XJS_CALL xjs_lua_RegisterFunction(xjs_engine* engine, const char* class_name, const char* method_name, xjs_lua_CFunction func);

/** @brief 注销进程级注册的用户自定义 Lua C 函数(xjs_lua_RegisterFunction 的逆操作).
    method_name 为 NULL = 注销该 class_name 下全部方法; class_name 不允许为 NULL(传"" = 全局变量区).
    - 生效时机: 对之后创建的虚拟机生效, 对运行中的脚本无影响(VM 即用即毁).
    - 线程安全(内部锁); 从未注册过返回假(不算错误).
    @return 真=至少注销一项; 假=引擎无效/class_name为NULL(XJS_ERROR_INVALID_ARG=参数无效)/无匹配. */
XJS_API BOOL XJS_CALL xjs_lua_UnregisterFunction(xjs_engine* engine, const char* class_name, const char* method_name);

/** @brief 注册用户自定义 Lua C 函数(结果对象级): 仅对该结果对象之后的 -3(Lua过滤)/-4(Lua执行) 创建的虚拟机生效.
    不同结果对象互不相通(各挂各的); 同名 类名.方法名 时对象级覆盖进程级(装配时先挂进程级后挂对象级, 更具体的注册生效);
    对象销毁时其对象级注册随之消失, 无需逐个注销.
    其余语义(类名/方法名规则、func 签名、生效时机、线程安全)与 xjs_lua_RegisterFunction 完全一致.
    @return 真=已登记; 假=结果对象无效/method_name为空/类名或方法名含'.'/func为空(XJS_ERROR_INVALID_ARG=参数无效). */
XJS_API BOOL XJS_CALL xjs_result_LuaRegisterFunction(xjs_result* result, const char* class_name, const char* method_name, xjs_lua_CFunction func);

/** @brief 注销结果对象级注册的用户自定义 Lua C 函数(xjs_result_LuaRegisterFunction 的逆操作).
    method_name 为 NULL = 注销该 class_name 下全部方法; class_name 不允许为 NULL(传"" = 全局变量区).
    - 生效时机: 对该结果对象之后创建的虚拟机生效, 对运行中的脚本无影响; 线程安全(内部锁).
    @return 真=至少注销一项; 假=结果对象无效/class_name为NULL(XJS_ERROR_INVALID_ARG=参数无效)/无匹配. */
XJS_API BOOL XJS_CALL xjs_result_LuaUnregisterFunction(xjs_result* result, const char* class_name, const char* method_name);

// ---- Lua 栈辅助: 供注册函数(xjs_lua_CFunction)内部取参数/压返回值使用 ----
// 宿主静态编译拿不到引擎内部的 Lua 时, 用这组 API 代替 lua_* 操作栈;
// 栈索引遵守 Lua 惯例: 1=第1个参数, 负数=从栈顶倒数(-1=栈顶); L=注册函数收到的第一个参数原样传入.

// 栈顶索引(当前元素个数); C 函数被调用时 = 传入的参数个数
XJS_API int XJS_CALL xjs_lua_GetTop(void* L);

// 取栈上整数/数字; 不可转时返回 0
XJS_API long long XJS_CALL xjs_lua_ToInteger(void* L, int index);

// 取栈上数字(整数也可); 不可转时返回 0
XJS_API double XJS_CALL xjs_lua_ToNumber(void* L, int index);

// 取栈上文本的 UTF-8 指针(数字会临时转文本); 不可转时返回 NULL;
// 仅本次 C 函数调用内有效(栈变动/GC 后可能失效), 需保存请自行拷贝
XJS_API const char* XJS_CALL xjs_lua_ToString(void* L, int index);

// nil/假 返回假, 其余全为真
XJS_API BOOL XJS_CALL xjs_lua_ToBoolean(void* L, int index);

// 以下为压入(返回值/数据): C 函数的返回值 = 本次压入的个数
XJS_API void XJS_CALL xjs_lua_PushInteger(void* L, long long value);
XJS_API void XJS_CALL xjs_lua_PushNumber(void* L, double value);

// 压入 UTF-8 文本; utf8 必须以 '\0' 结尾, 传 NULL 则压入 nil; Lua 侧会拷贝一份, 调用后指针可立即释放
XJS_API void XJS_CALL xjs_lua_PushString(void* L, const char* utf8);

XJS_API void XJS_CALL xjs_lua_PushBoolean(void* L, BOOL value);
XJS_API void XJS_CALL xjs_lua_PushNil(void* L);

// 解析 JSON 文本(顶层为对象或数组)并压入对应的 Lua 表(嵌套结构整体转换, 深度上限64);
// 失败返回假且不压入任何值
XJS_API BOOL XJS_CALL xjs_lua_PushJson(void* L, const char* json_utf8);

// 把栈上指定值序列化为 JSON 文本(UTF-8, '\0'结尾)写入调用方缓冲; 表按内容转换:
// rawlen>0=数组, 否则=对象(非文本键跳过); 深度上限64; 函数/用户数据等不可序列化.
// buffer=NULL 或 bufferCount 不足 → 返回所需字节数(含'\0'), 可先传0量尺寸再调一次;
// 成功 → 返回实际写入字节数(含'\0'); 序列化失败 → 0
XJS_API int XJS_CALL xjs_lua_ToJson(void* L, int index, char* buffer, int bufferCount);

// 把本次 C 函数收到的全部参数([1..栈顶])序列化为 JSON 数组文本写入调用方缓冲("参数表");
// 返回契约同 xjs_lua_ToJson
XJS_API int XJS_CALL xjs_lua_ArgsToJson(void* L, char* buffer, int bufferCount);

/** @brief 取查询提示词文本(UTF-8, '\0'结尾).
    引擎内嵌的查询提示词(AI 投喂用), 按类型返回其一:
    XJS_PROMPT_SEARCH_PROCESS：搜索过程提示词(《搜索过程提示词.md》: -3 过滤模式脚本——宿主多线程逐文件调用的单文件谓词, f 表 API/两种脚本形态/性能规则);
    XJS_PROMPT_GLOBAL_SEARCH：全局搜索提示词(《ExecuteLua脚本生成提示词.md》: -4 执行模式脚本——脚本自主遍历数据库/排序/生成结果, db/f/res 三表 API 全集);
    XJS_PROMPT_COLLECTION：合集提示词(《Lua提示词合集.md》: 前两种的合并去重版——公共章节只讲一遍, 一次投喂即可生成 -3/-4 两种模式脚本, 节约 token);
    XJS_PROMPT_SQL：SQL搜索提示词(《迅捷搜SQL文件搜索指南.md》: alltable 单表 SQL 查询能力参考——语法支持与限制/表结构/结果返回格式/示例).
    宿主可将其作为系统提示词投喂给大模型.
    promptType: 取值见 xjs_prompt_type (XJS_PROMPT_SEARCH_PROCESS=搜索过程, XJS_PROMPT_GLOBAL_SEARCH=全局搜索, XJS_PROMPT_COLLECTION=合集, XJS_PROMPT_SQL=SQL搜索); 其它值返回空字符串("").
    @return UTF-8 文本指针; 指向进程级静态缓冲, 进程生命期内有效, 无需释放、请勿改写. */
XJS_API const char* XJS_CALL xjs_Query_GetPrompt(int promptType);

// ============================================================================
// 搜索结果 API
// ============================================================================

// 创建搜索结果对象(如果程序处于遍历阶段, 将会返回nullptr)
// 每次搜索前创建; 一个引擎可同时持有多个搜索结果对象, 用于不同搜索任务
// 返回 nullptr 时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_DB_BUSY=数据库正忙/XJS_ERROR_SCANNING=正在遍历磁盘/XJS_ERROR_RESULT_INVALID=结果对象无效)
XJS_API xjs_result* XJS_CALL xjs_result_Create(xjs_engine* engine);

// 搜索结果_设置回调 (非线程安全; callback=NULL 注销该事件)
// 线程约定: 按实际物理线程触发; 回调内可调 xjs_GetCurrentThreadType(engine) 查当前线程类型.
//   搜索线程 = 搜索线程本体 + 搜索线程池并行工作线程(不区分 TBB); PROCESS/SNIPPET/PROGRESS/BEFORE_READ_CONTENT 可能多线程并发触发, userData 需自行同步.
//   CHANGE 的触发线程来源随路径不同, 可能为文件同步线程/重扫对账线程/扫描线程/调用线程, 详见逐项注释.
XJS_API BOOL XJS_CALL xjs_result_SetCallback(
    xjs_result* result,
    int eventType, /* 参见 xjs_result_event_type 枚举
                    XJS_RESULT_EVENT_BEFORE (1): 即将搜索，返回非0拦截; 触发线程(单线程): 搜索线程(搜索线程本体)
                        typedef int (*SearchBeforeCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, const char* keyword);

                    XJS_RESULT_EVENT_PROCESS (2): 搜索过程函数，返回值见 xjs_search_process_action: XJS_SEARCH_PROCESS_CONTINUE=继续搜索, XJS_SEARCH_PROCESS_STOP_DISCARD=停止搜索(抛弃所有), XJS_SEARCH_PROCESS_STOP_KEEP=预留(当前版本未实现, 等同 CONTINUE 继续)
                        // 触发线程(可能多线程触发): 搜索线程(搜索线程本体 + 搜索线程池并行工作线程; 并行循环每 16383 候选回调一次, Lua执行模式脚本遍历在搜索线程)
                        typedef int (*SearchProcessCallback)(void* userData, xjs_engine* engine, xjs_result* result, const char* keyword);

                    XJS_RESULT_EVENT_WAIT (3): 搜索等待，返回值见 xjs_search_wait_action: XJS_SEARCH_WAIT_CONTINUE=继续等待, XJS_SEARCH_WAIT_STOP=停止等待(会继续搜索; 历史口径 1 亦停止等待)
                        // 触发线程(单线程): 调用线程(按实际物理线程返回; 仅 waitComplete=TRUE 时, 在等待循环里反复触发)
                        typedef int (*SearchWaitCallback)(void* userData, xjs_engine* engine, xjs_result* result, int elapsedMs);

                    XJS_RESULT_EVENT_COMPLETE (4): 搜索完成; 触发线程(单线程): 搜索线程(搜索线程本体; 即使 waitComplete=TRUE 也不在调用线程触发)
                        typedef int (*SearchCompleteCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, const char* keyword, BOOL discarded);

                    XJS_RESULT_EVENT_CHANGE (10): 搜索结果变化; 触发线程(可能多线程来源, 单次在一条物理线程上): 文件同步线程(同步消费批末待定变化通知, 读锁内) / 重扫对账线程 / 扫描线程(异步 ScanPath 删旧根或排除目录) / 调用线程(xjs_db_RemovePath/RemovePathEx/AddExcludedDir 及同步 ScanPath, 按实际物理线程返回); 不是搜索线程回调
                        typedef int (*SearchChangeCallback)(void* userData, xjs_engine* engine, xjs_result* result, BOOL resetCount);

                    XJS_RESULT_EVENT_DRAW_ICON (11): 图标绘制事件; 触发线程(单线程): 该结果对象的异步图标线程(非主线程; 多个结果对象之间可并发)
                        typedef void (*SearchDrawIconCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int id, int itemIndex, const void* iconData, int iconLength, const char* callbackInfo);
                        // iconData 指向内部管理的PNG数据, 回调返回后可能被释放, 请立即深拷贝后再跨线程使用
                        // callbackInfo: 调用 xjs_result_GetFileIco 时传入的异步回调信息(UTF-8)原样回传; 未提供时为空字符串, 指针仅在回调期间有效

                    XJS_RESULT_EVENT_FAILED (12): 搜索失败(正则创建失败/SQL解析或编译失败); 触发线程(单线程): 搜索线程(搜索线程本体)
                        typedef int (*SearchFailedCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, const char* errorJson);
                        // errorJson: 错误信息JSON文本(UTF-8编码), 如 {"错误类型":"正则错误","错误信息":"正则表达式编译失败...","出错位置":5}
                        //            或 {"错误类型":"SQL错误","错误信息":"PG SQL解析失败..."} (SQL解析/编译失败时触发, 此时[搜索完成]事件不会触发)
                        //            SQL错误时额外携带: "出错位置":n, "出错长度":n —— 均为原始SQL文本(UTF-8)中的字节偏移/跨度,
                        //            用于在输入框/编辑器中高亮出错部分(位置=-1表示无法定位到具体节点, 仅以错误信息文字为准)
                        //            指针为回调期间有效, 请立即拷贝(或解析)后再使用

                    XJS_RESULT_EVENT_ICON_ASK (13): 询问继续获取图标，触发线程(单线程): 该结果对象的异步图标线程, 在真实获取图标之前触发(搜索结果读锁内, 回调内禁止写库/等待锁)
                        typedef INT (*IconAskCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int fileId, int itemIndex, int iconSize, const char* callbackInfo);
                        // callbackInfo: 同[图标绘制事件], 调用 xjs_result_GetFileIco 时传入的异步回调信息(UTF-8)原样回传; 未提供时为空字符串
                        // 返回: 非0=继续获取图标, 0=放弃当前图标(不获取也不触发[图标绘制事件])
                        // 未设置此回调时默认继续获取

                    XJS_RESULT_EVENT_PARTIAL (14): 结果增量更新; 触发线程(单线程): 搜索线程(搜索线程本体, 搜索进行中分批追加命中)
                        typedef INT (*SearchPartialCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int addedCount, int totalCount, int scannedCount, int candidateCount);
                        // 仅慢查询(需要读取文件内容的SQL搜索)才会触发; 纯属性过滤/文件名搜索仍是一次性出结果, 不会触发本事件
                        // addedCount: 本批新增命中数; totalCount: 追加后的结果集总行数(可直接用它刷新列表行数)
                        // scannedCount/candidateCount: 进度分子/分母(已扫描候选数/候选总数)
                        // 已追加内容恒为最终结果的前缀: 只需在表尾补行, 不要重排 —— [搜索完成]换入全量时已显示的行不会移位
                        // 回调在搜索结果写锁之外触发, 可安全调用 xjs_result_CopyFileIdsByRange 等读取接口

                    XJS_RESULT_EVENT_SNIPPET (15): 内容片段回调; 触发线程(可能多线程触发): 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 不区分 TBB; 文件内容 FileContent 命中时当场推送)
                        typedef INT (*ContentSnippetCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int fileId, const char* snippetUtf8, int snippetLen, int keywordOffset, int keywordLen, int lineNumber);
                        // 引擎不记录任何片段: 命中那一刻直接把片段推给外部, 由宿主按 fileId 自己建表(建议用命中数上限/淘汰策略控制内存)
                        // snippetUtf8/snippetLen: 命中所在那一行的上下文片段, UTF-8, **总长不超过 xjs_result_SetSnippetLimit 设定的字节数(默认 XJS_SNIPPET_LIMIT_DEFAULT)**, 两端已退到完整字符边界
                        //   命中位置来源: ~/~* 取正则 ovector; LIKE/ILIKE/等于 取模式串里最长的字面片段(按 % 与 _ 切段)在正文中定位;
                        //   LOWER/UPPER(FileContent) 折叠比较走同一条定位路径(此时 ovector 量的是折叠副本的位置, 不能索引原始正文)
                        //   否定类(非正则/非LIKE/不等于)与顺序比较没有可定位的词, 不会触发本事件
                        //   窗口已是合法UTF-8时原样透传; 否则按系统ANSI(简体中文即GBK)转码; 转码不出可用片段时不触发(而非推空串)
                        // keywordOffset/keywordLen: 命中段在片段中的字节偏移/长度 —— 用 (snippetUtf8 + keywordOffset, keywordLen) 切出的子串
                        //   就是本次真正匹配到的文本(忽略大小写时是正文里的实际写法), 宿主据此切片高亮即可, 无需再另取关键词串
                        //   预算分配: 窗口锚在命中那一行 —— 先留足关键词, 关键词前最多 48 字节前置上下文(且不越过行首), 剩余预算全部给关键词之后;
                        //   关键词本身超过上限时上下文归零(如 foo.*bar 这类跨度巨大的正则)
                        // lineNumber: 命中所在行号(1基, 统计命中点之前的换行数); -1=未取到
                        // 生命周期: 片段指针与正文缓冲仅在回调期间有效, 必须立即深拷贝
                        // 线程与锁: 可能由多个搜索线程/并行工作线程并发回调(userData 需自行同步); 触发时持有引擎读锁且不持有搜索结果写锁; 回调内禁止写库/申请写锁/长时间阻塞, 否则拖慢扫描
                        // 未注册本回调时引擎不做窗口计算与转码(零成本); searchFingerprint 不等当前指纹的回调不会触发

                    XJS_RESULT_EVENT_PROGRESS (16): 执行进度回调; 触发线程(可能多线程触发): 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 不区分 TBB; 只报进度，不追加结果)
                        typedef INT (*SearchProgressCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int scannedCount, int candidateCount, int flags);
                        // 用途: GROUP BY MD5(FileContent) / ORDER BY MD5(FileContent) / SELECT MD5(FileContent) 这类
                        //   需要读取文件正文、但 SQL 是聚合/排序/纯输出、不会触发 PARTIAL 的慢查询。
                        // scannedCount/candidateCount: 当前阶段已处理数/总数; 不同阶段(扫描/排序/输出)会重新起算。
                        // flags: XJS_RESULT_PROGRESS_READ_CONTENT (1) = 本阶段在读文件正文。
                        // 本事件只更新进度显示: 不得据此改结果行数、清防抖快照或把列表切到实时结果;
                        //   真正的增量结果仍走 XJS_RESULT_EVENT_PARTIAL。
                        // searchFingerprint 不等当前指纹的回调不会触发。

                    XJS_RESULT_EVENT_BEFORE_READ_CONTENT (17): 即将读取文件内容回调; 触发线程(可能多线程触发): 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 不区分 TBB)
                        typedef int (*BeforeReadContentCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int fileId, const char* filePath, long long fileSize);
                        // 触发时机: 仅当本次搜索为判定内容条件而准备读取该文件的 FileContent 正文前触发(例如通配符/正则“内容包含”过滤、
                        //   SQL WHERE 中把 FileContent 用作条件); 同一搜索阶段对同一文件至多触发一次, 多阶段/后置过滤可能再次触发;
                        //   未注册时不触发、无额外开销;
                        //   纯 SELECT FileContent/MD5(FileContent) 取值、排序/分组取值、Lua 脚本读取正文和单文件增量复评估(同步线程写锁内)不走本回调
                        // filePath: 文件完整路径(UTF-8, 仅回调期间有效, 跨线程/延后使用需立即深拷贝); fileSize: 库内记录的文件大小(字节, 未知为 0)
                        // 返回: 见 xjs_before_read_content_action (0=保持默认; 1=禁止读取搜索(不命中); 2=跳过黑白名单限制参与搜索; 3=无条件命中(引擎不需要读文件了)); 其它值按 0 处理
                        // 线程与锁: 可能由多个搜索线程/并行工作线程并发回调(userData 需自行同步); 触发时持有引擎读锁且不持有搜索结果写锁; 回调内禁止写库/申请写锁/长时间阻塞
                        // searchFingerprint 不等当前指纹或结果对象失效时不触发

                    XJS_RESULT_EVENT_AFTER_READ_CONTENT (18): 读取文件内容完成回调; 触发线程(可能多线程触发): 搜索线程(搜索线程本体 + 搜索线程池并行工作线程, 不区分 TBB)
                        typedef void (*AfterReadContentCallback)(void* userData, xjs_engine* engine, xjs_result* result, int searchFingerprint, int fileId, const char* filePath, int status, long long contentBytes, long long elapsedMs);
                        // 触发时机: 与 BEFORE_READ_CONTENT 同覆盖面: 仅当本次搜索为判定内容条件而真正发起读取文件正文后触发(成功/失败均触发一次);
                        //   BEFORE_READ_CONTENT 返回 1(禁止)或 3(无条件命中)未读盘时不触发; 同一搜索阶段对同一文件至多触发一次;
                        //   未注册时不记录耗时、不触发、无额外开销;
                        //   纯 SELECT FileContent/MD5(FileContent) 取值、排序/分组取值、Lua 脚本读取正文和单文件增量复评估不走本回调
                        // filePath: 文件完整路径(UTF-8, 仅回调期间有效); status: 见 xjs_content_read_status;
                        // contentBytes: 读取/抽取后的 UTF-8 正文字节数(失败/跳过为 0); elapsedMs: 本次读取耗时(毫秒, >=0)
                        // 返回: 无
                        // 线程与锁: 可能由多个搜索线程/并行工作线程并发回调(userData 需自行同步); 触发时持有引擎读锁且不持有搜索结果写锁; 回调内禁止写库/申请写锁/长时间阻塞
                        // searchFingerprint 不等当前指纹或结果对象失效时不触发
            */
    const void* callback, 
    const void* userData
);

// 销毁搜索结果对象 (一律由内部异步删除线程执行删除; 返回 FALSE 的情况: 正在遍历枚举中(错误码=XJS_ERROR_SCANNING)/在搜索线程内调用(错误码=XJS_ERROR_THREAD_FORBIDDEN)/结果删除线程自身回调内调用(错误码=XJS_ERROR_THREAD_FORBIDDEN)/宿主回调持引擎写锁期间销毁任意结果(停止结果搜索需取搜索线程锁, 会与外层写锁互等, 置 XJS_ERROR_THREAD_FORBIDDEN=73)/宿主回调持引擎读锁期间销毁正在搜索中的结果(会 join 搜索线程, 置 73)/对象指针为空(错误码不会被写入))
// 线程门禁: 搜索线程(本体 + 并行工作线程)内不可销毁结果对象(会与搜索线程 join 自锁), 请把销毁挪到搜索完成回调之外的宿主线程; 图标线程回调内销毁自身结果对象保持原有拒绝语义并置 XJS_ERROR_THREAD_FORBIDDEN
// 宿主回调持引擎只读锁期间销毁未在搜索中的普通结果仍按既有 D-217/D-223 口径放行(如同步 CHANGE 回调内 Create/Destroy 普通结果)
XJS_API BOOL XJS_CALL xjs_result_Destroy(xjs_result* result);

// 搜索结果对象是否有效 (已进入销毁队列或已从引擎移除时, 返回 FALSE)
XJS_API BOOL XJS_CALL xjs_result_IsEffective(xjs_result* result);


// 搜索 (返回本次的搜索指纹; 指纹从1开始逐次递增, 用于停止/判断完成/判断是否被覆盖)
// 如果当前已经在搜索中, 会通知旧任务停止(旧任务的"搜索完成"回调仍会触发, 但 discarded=TRUE)
// 返回 -1 的情况(失败原因见 xjs_GetLastError()/xjs_GetLastErrorMsg()):
//   XJS_ERROR_INVALID_ARG=参数无效(keyword 为 NULL)   XJS_ERROR_DB_BUSY=数据库正忙(正在加载/保存)   XJS_ERROR_SCANNING=正在遍历磁盘   XJS_ERROR_MAIN_THREAD_WAIT=当前是主线程且 waitComplete=TRUE
//   XJS_ERROR_THREAD_FORBIDDEN=搜索并行工作线程内调用, 或引擎内部线程内以 waitComplete=TRUE 重入, 或宿主回调持引擎读锁期间调用 waitComplete=TRUE, 或宿主回调持引擎写锁期间调用(无论 waitComplete, 停止旧搜索的 join/等待搜索都会与本线程持有的写锁互等; 置 73; 读锁回调里的 waitComplete=FALSE 与搜索线程本体回调内 waitComplete=FALSE 仍放行)
// 注意: result 为 NULL 时引擎句柄不可得, 错误码不会被写入
XJS_API int XJS_CALL xjs_result_Query(
    xjs_result* result, 
    const char* keyword, // 搜索词(UTF-8, 不可为NULL)：keywordType=0/1/2 时 100% 按指定类型执行(类型必须强制指定)
                         //   通配符示例: "*.txt" 或 "文档"
                         //   正则示例:   "^[0-9]+$"
                         //   SQL示例:    "SELECT Path FROM alltable WHERE IsDir=0"
    int keywordType,     // 搜索词类型(必须强制指定)：参见 xjs_keyword_type 枚举 (-2=多重搜索(JSON链式搜索), -3=Lua过滤(过滤模式), -4=Lua执行(脚本即程序), 0=通配符(强制), 1=正则(强制), 2=SQL语句(强制))
                         // keywordType=-2 时 searchWord 为 JSON 阶段数组: [{"搜索模式":"通配符","搜索词":"你好"},{"搜索模式":"SQL","搜索词":"SELECT ..."},{"搜索模式":"正则","搜索词":"[0-9]+"}]
                         //   通配符/正则阶段可加 "匹配目标"(搜索词比对到哪段文本): "路径" | "完整文件名" | "主文件名" | "扩展名"
                         //     不写该键(或写"自动")=自动检测: 搜索词带路径分隔符按完整路径比对, 否则按完整文件名比对(与旧行为一致)
                         //     主文件名=最后一个"."之前的部分(a.tar.gz 取 a.tar, 名称没有点时即整名); 扩展名=最后一个"."之后的部分且不含点(a.tar.gz 取 gz, 与SQL列 Ext 同口径)
                         //     SQL/Lua 阶段写了 "匹配目标" 视为错误(SQL 用 WHERE 列、Lua 用脚本字段自选比对文本), 触发 SearchFailed
                         //   Lua过滤 阶段可加 "排序字段":"列名" —— 该阶段脚本执行完成后**立刻**按这个统计列重排本阶段输出(统计列由脚本产出, 所以标记跟着脚本走, 不做成全局配置)
                         //     配 "排序升序":true/false 控方向(缺省 false=从大到小, 计数多的在前); 后面的阶段只保序, 所以最终结果序=链上最后一个标了的阶段
                         //     只认列名, 现查列: 该阶段脚本没建这列就原序不动(不拿上一轮旧列硬排), 也不跨轮存活; 没写过的行按 0 参与排序
                         //     排过之后结果算"乱序"(顺序≠数据库字段序), 文件同步维护自动走线性分支, 与 SQL ORDER BY 同规矩; 若本轮真排过, 路径/后缀加分的搜索后二次重排会给列序让路
                         //     非 Lua过滤 阶段写了 "排序字段" 视为错误(和 匹配目标 反向: 那个只许通配符/正则, 这个只许 Lua), 一并触发 SearchFailed
                         //     单发 keywordType=-3(不包进多重搜索)没有地方标 "排序字段": 要按统计列排序就把它包成单阶段多重搜索 [{"搜索模式":"Lua","搜索词":"<脚本>","排序字段":"列名"}]
                         // 多重搜索先搜索A再以A的结果为基础继续搜索B, 依此类推, 最终结果=最后阶段的输出; 不允许嵌套多重搜索; 失败时触发 SearchFailed 事件(错误JSON含 错误类型="多重搜索错误"/错误信息/阶段)
                         // keywordType=-4 时 searchWord 为 Lua 脚本(UTF-8): 脚本自主遍历数据库(db表)/读取当前结果(res表)/自主排序, return 的 ID 数组(及其顺序)就是最终搜索结果;
                         // 搜索线程单线程驱动, 全程引擎读锁, 看门狗时间预算默认不限(见下方 SearchFilterConfig 的 "Lua时间预算毫秒"); 结果顺序=脚本自定义序(乱序), 删除同步走乱序位图, 新建/修改/重命名不同步(重新执行刷新);
                         // 失败触发 SearchFailed 事件(错误JSON 错误类型="Lua执行错误"); 脚本环境见 Lua脚本示例 目录
    const char* SearchFilterConfig, // 可空(NULL=不过滤); 一旦给了范围条件, 不在条件内的路径都不参与本次搜索
                                    //   除了`Lua执行`, 其余均支持`搜索范围`
                                    //   `搜索范围`(路径白名单), 路径区分大小写, 不支持通配符; `Lua时间预算毫秒` 仅 keywordType=-3/-4 读取; JSON 文本(UTF-8)如下:
                                    //   {
                                    //      "搜索范围":[
                                    //         {
                                    //            "路径": "C:\\",     // 起始目录
                                    //            "递归子目录":true  // true: 匹配任意层级子目录内的数据; false: 仅匹配当前目录
                                    //         }
                                    //      ],
                                    //      "Lua时间预算毫秒":5000   // 本次搜索的 Lua 看门狗时间预算: -3=单文件预算(超时该文件按不匹配), -4=整趟脚本总预算(超时=搜索失败);
                                    //                               // 不写/0/负=不限(默认); 不限时纯 Lua 死循环只能靠用户重搜或 xjs_StopSearch 收敛, 内存上限(5GB/VM)仍然生效
                                    //   }
    BOOL waitComplete    // 真=阻塞等待搜索完成; 主线程禁止使用(会被拦截返回-1, 错误码=XJS_ERROR_MAIN_THREAD_WAIT)
);

// 取最新搜索指纹(每次 Query 递增; 若与某次 Query 的返回值不一致, 说明那次搜索已被覆盖)
XJS_API int XJS_CALL xjs_result_GetFingerprint(xjs_result* result);


// 取当前搜索词 (返回的指针为线程本地缓存, 同线程内再调用任何返回文本的API都会被覆盖, 请立即拷贝)
XJS_API const char* XJS_CALL xjs_result_GetKeyword(xjs_result* result);


// 停止搜索 (返回 FALSE 的情况: 结果对象无效、未在搜索、指纹不匹配或搜索已结束)
// 返回 FALSE 时可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_STOP_SEARCH_FAILED=停止搜索失败/XJS_ERROR_THREAD_FORBIDDEN=搜索并行工作线程内调用或引擎内部线程内 waitStop=TRUE 重入)
// 注意: result 为 NULL 时引擎句柄不可得, 错误码不会被写入
// searchFingerprint: xjs_result_Query() 的返回值
// waitStop: 真=等待搜索线程完全停止后再返回(搜索线程本体回调内调用不会自等, 保留既有跳过 join 语义; 其他引擎内部线程内 waitStop=真或宿主回调持引擎读/写锁期间调用(无论 waitStop 真假, 取搜索线程锁可能成环)会被拒并置 XJS_ERROR_THREAD_FORBIDDEN=73); 取消后已产生的结果保留
XJS_API BOOL XJS_CALL xjs_result_CancelSearch(xjs_result* result, int searchFingerprint, BOOL waitStop);

// 获取指定搜索轮次中仍在图标队列里等待处理的任务数量
// searchFingerprint: xjs_result_Query() 返回的搜索指纹; 已被异步线程弹出的任务不计入
XJS_API int XJS_CALL xjs_result_GetPendingIconCount(xjs_result* result, int searchFingerprint);

// 判断指定文件的图标任务是否仍在当前搜索轮次的队列中等待处理
// 返回 TRUE 只代表任务尚未被弹出; FALSE 也可能表示未入队、已被弹出或搜索结果无效, 不代表图标获取成功
XJS_API BOOL XJS_CALL xjs_result_IsIconPending(xjs_result* result, int searchFingerprint, int fileId);

// 获取文件图标 (PNG格式, 内部提供图标缓存, 返回的数据指针由内部管理, 无需释放)
// itemIndex>=0(异步模式)时, 首次取到的是临时默认图标, 真实图标会通过"图标绘制事件"(XJS_RESULT_EVENT_DRAW_ICON)异步回调; itemIndex==XJS_ICON_SYNC_GET(同步模式)时直接返回真实图标
// iconSize 无限制(未缓存时按尺寸动态获取); 返回的数据指针为线程本地缓存, 同线程内再次调用任何返回文本/数据的API都会被覆盖, 请立即拷贝
// callbackInfo: 异步回调信息(UTF-8, 可为NULL); 任务进入异步图标队列时内部深拷贝, 触发"询问继续获取图标"(XJS_RESULT_EVENT_ICON_ASK)/"图标绘制事件"(XJS_RESULT_EVENT_DRAW_ICON)回调时原样回传
//               (同一文件在同一搜索轮次内重复入队会被去重, 以首次入队时提供的 callbackInfo 为准)
// SDK 内部已经在取图标时做了 CoInitializeEx 处理
XJS_API const void* XJS_CALL xjs_result_GetFileIco(
    xjs_result* result,
    int fileId,
    int itemIndex,      // 从0开始。如果提供 XJS_ICON_SYNC_GET 代表同步获取，不会触发回调事件
    int iconSize,       // 建议 XJS_ICON_SIZE_16 / XJS_ICON_SIZE_32; 其余尺寸未缓存时动态获取
    int* outIconLength,
    const char* callbackInfo  // 异步回调信息(UTF-8), 可为NULL; 同步模式(itemIndex==XJS_ICON_SYNC_GET)下不使用
);


// 判断搜索是否完成 (指纹已被新的搜索覆盖、或该指纹从未开始搜索时, 也返回 TRUE)
XJS_API BOOL XJS_CALL xjs_result_IsCompleted(
    xjs_result* result, 
    int searchFingerprint // 搜索指纹为 xjs_result_Query() 的返回值
);

// 取迅捷搜引擎 (也就是父对象的句柄)
XJS_API xjs_engine* XJS_CALL xjs_result_GetXjsEngine(xjs_result* result);

// 取搜索耗时, 单位毫秒; 正在搜索时返回 -1
XJS_API int XJS_CALL xjs_result_GetElapsed(xjs_result* result);

// 取匹配关键词 (比如搜 *.txt，需要高亮 .txt) 返回 JSON: [".txt"]
//  文件名:"xunjieso1.0.dll"
//   正则:"[0-9]+" 返回:["1", "0"]
//   通配符:"*.txt" 返回:[".txt"]
//   SQL:"SELECT * WHERE Fname LIKE '%1.0%'" 返回:["1.0"] (LIKE/ILIKE按%_拆分取常量片段; ~正则按正则提取; =/IN等取整串)
// textToHighlight: 待高亮的原始文本(UTF-8)
XJS_API const char* XJS_CALL xjs_result_GetMatchKeywords(xjs_result* result, const char* textToHighlight);

// 取匹配关键词EX: 按字段分类返回高亮关键词, 返回 JSON 对象, 例如:
// {"文件名":[".txt"],"文件夹":["Windows"],"别名":[]}
//   "文件名": 文件名列需要高亮的关键词
//   "文件夹": 父目录路径需要高亮的关键词 (仅当搜索词含'\'、即搜索匹配路径时才非空)
//   "别名":   别名列需要高亮的关键词 (仅当开启了"别名"字段时才非空)
// 调用方只需在对应列对对应分组做高亮, 避免全部文本一起高亮
XJS_API const char* XJS_CALL xjs_result_GetMatchKeywordsEx(xjs_result* result, int fileId);

// 取搜索设置: 返回 JSON 对象文本, 字段名如下:
// {"支持首拼":true,"支持全拼":true,"拼音完整匹配":false,"支持星号":true,"支持问号":true,
//  "匹配全角":true,"区分大小写":false,"且":" ","或":"|","删搜索词首尾空":true,"搜索词为空时显示所有文件":true}
XJS_API const char* XJS_CALL xjs_result_GetSearchSettings(xjs_result* result);

// 置搜索设置: 传入 JSON 对象文本, 字段名与 xjs_result_GetSearchSettings 一致
// 可只包含需要修改的字段, 未包含的字段保持原值
// 返回 TRUE=设置成功, FALSE=参数无效或JSON解析失败或加锁失败(可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因, XJS_ERROR_INVALID_ARG=参数无效/XJS_ERROR_DB_BUSY=数据库正忙)
// json: UTF-8 JSON对象文本
XJS_API BOOL XJS_CALL xjs_result_SetSearchSettings(xjs_result* result, const char* json);

// 取结果数量 (线程安全, 搜索中可调用; 搜索过程中返回0, 搜索完成后才返回最终数量)
// 配合 xjs_result_GetFileId() 按索引遍历全部结果
XJS_API int XJS_CALL xjs_result_GetCount(xjs_result* result);

// 按索引取文件ID (索引从0开始, 与列表显示顺序一致; 越界返回 -1)
// index: 结果索引, 从0开始; 配合 xjs_result_GetCount() 遍历结果
XJS_API int XJS_CALL xjs_result_GetFileId(xjs_result* result, int index);


// 根据文件ID取索引 (按当前排序字段二分查找, 找不到再线性查找; 未找到返回 -1)
// 用于文件数量变化时, 刷新UI, 保证显示用户当前显示/选中的表项
// FileId: 文件ID
XJS_API int XJS_CALL xjs_result_GetFileIdIndex (xjs_result* result, int FileId);


// 复制所有文件ID (返回已复制的数量, 即 min(bufferCount, 实际数量); bufferCount 不足时不会报错)
XJS_API int XJS_CALL xjs_result_CopyAllFileId(
    xjs_result* result, 
    int* idArray,       // 事先分配好的整数缓冲区
    int bufferCount     // 缓冲区成员数
);

// 按范围复制文件ID (完美适配 UI 虚拟列表/分页控件)
// 返回值：实际拷贝的数量; startIndex 越界或 bufferCount=0 时返回 0
XJS_API int XJS_CALL xjs_result_CopyFileIdsByRange(
    xjs_result* result, 
    int startIndex,     // 从第几个开始取 (比如下拉框滚到第 500 条，就传 500)
    int* buffer,        // 接收数据的缓冲区 (只需要分配 50 * 4 = 200 字节即可)
    int bufferCount     // 要读取多少个，就写多少个
);

// 搜索结果并行行回调 (xjs_result_ParallelForEach 的 callback 参数)
// 触发线程: 引擎并行工作线程 (由 threadCount 决定的多个物理线程并发调用, 不切换回调用线程);
//   回调内可调用只读导出 (xjs_db_Get* / xjs_result_Get* / xjs_result_CopyFileIdsByRange 等),
//   禁止写库/改搜索结果/改引擎状态/加解锁/销毁引擎或结果/嵌套调用 xjs_result_ParallelForEach.
// 参数: engine/result 为原样回传的引擎与结果对象; index=结果行号(0 起); fileId=该行文件ID;
//       userData=调用 xjs_result_ParallelForEach 时传入的回调参数.
// 返回值: 0 = 继续; 非 0 = 请求提前停止 (其余工作线程在各自下一行检查点退出).
// 注意: index 顺序不保证 (多线程并行处理); 需要按行写输出时请用 index 定位到各自槽位.
typedef int (XJS_CALL* xjs_result_ParallelRowCallback)(
    xjs_engine* engine, xjs_result* result, int index, int fileId, void* userData);

// 对已有搜索结果按范围逐行并行触发回调 (通用并行遍历/聚合原语; 结果须已完成搜索).
// 参数:
//   engine: 引擎对象 (必须与 result 所属引擎一致, 可传 xjs_result_GetXjsEngine(result))
//   result: 搜索结果对象
//   threadCount: 工作线程数; <=0 自动取 CPU 硬件并发数; 内部钳制到 [1, 64]
//   callback: 每行回调 (见 xjs_result_ParallelRowCallback)
//   userData: 原样回传给回调
//   startIndex: 起始结果行号 (0 起, 与 xjs_result_GetFileId 的行号一致)
//   rowCount: 要处理的行数; 0 = 从 startIndex 到结果末尾; <0 视为参数错误
// 返回: 实际调用回调的次数 (提前停止时含仍在并发内的少量已进入行).
//       参数错误或命中门禁时返回 0 并写线程错误码 (xjs_GetLastError 可查);
//       空结果或 startIndex 超出结果末尾正常返回 0, 不写错误码 (沿用 ABI 成功不清零错误码约定).
// 执行: 复用引擎常驻搜索线程池 (并发回调数不超过钳制后的 threadCount), 不每次新建/销毁临时线程池.
// 门禁: 引擎内部线程/持有引擎读或写锁/正在遍历或加载/结果正在搜索 时拒绝调用 (置错误码); 调用期间禁止销毁或修改 result/engine.
// 线程数=1 或本范围行数很小时仍走同一语义 (不保证性能); 多线程不改变 engine/result 内部状态.
XJS_API int XJS_CALL xjs_result_ParallelForEach(
    xjs_engine* engine,
    xjs_result* result,
    int threadCount,
    xjs_result_ParallelRowCallback callback,
    void* userData,
    int startIndex,
    int rowCount
);

// 搜索结果排序: 立即重排内部排序数组, 但当前结果不变, 也不触发任何事件, 需重新搜索后才按新顺序返回结果
// 并发约定: 搜索进行中调用会阻塞到该次搜索结束(内部取引擎写锁, 防止排序数组重建与并行扫描撕裂);
//           引擎内部线程(搜索/加载/扫描/同步/图标等后台线程)内或宿主回调持引擎读/写锁期间调用直接返回(不变更排序状态, 置 XJS_ERROR_THREAD_FORBIDDEN=73), 遍历/加载期间调用直接返回(错误码 XJS_ERROR_SCANNING/XJS_ERROR_DB_BUSY)
// fieldName 只接受下列 26 个数据库字段名, **不接受 Lua output 统计列名**:
//   按统计列排序不走本函数: 由 多重搜索 的 Lua过滤 阶段标 "排序字段"(见 xjs_result_Query 的 keywordType=-2 说明);
//   传未知字段名 => 置错误码 参数无效(XJS_ERROR_INVALID_ARG) 并直接返回, 不改排序状态(旧口径"静默降级到文件评分"会让拼错的名字看起来排了其实没排);
//   本轮 Lua 阶段真按统计列排过时, GetSortField 回显该列名、GetSortway 回显该列方向, 与数据库字段共用这两个回显口(列不存在而没排成时回显的还是字段序)。
XJS_API void XJS_CALL xjs_result_SetSortField(
    xjs_result* result, 
    const char* fieldName, // 字段名(26个数据库字段): 文件评分|文件名|文件夹|创建时间|修改时间|访问时间|文件大小|文件属性|文件类型|别名
                          // 扩展字段(v1.44, 与SQL列同源): 扩展名|主文件名|父名称|任何父名称|父路径|文件路径|根目录|编号|是否为目录|文件编号|层数|子树文件数|子树目录数|子树条目数|直接子文件数|直接子目录数
                          // 未知字段名一律拒绝(错误码 XJS_ERROR_INVALID_ARG=参数无效)且不改动排序状态; 文件评分字段未开启时降级为"文件名"; 别名功能未开启时"别名"降级为"文件名"; 文件编号字段未开启时"文件编号"降级为默认排序
                          // "别名": 有别名的文件按别名排,无别名回退文件名
                          // 文本类字段(扩展名/主文件名/父路径/文件路径)按UTF-8字节序比较(同SQL文本列), 与文件名的自然序(数字按数值比)不同
    BOOL ascending        // 真=从小到大(升序), 假=从大到小(降序)
);


// 取排序字段 (默认为"文件评分"; 默认方向为从大到小/降序; 当前按 Lua output 统计列排序时, 返回该列名)
XJS_API const char* XJS_CALL xjs_result_GetSortField(xjs_result* result);

// 取排序方向: TRUE=从小到大(升序), FALSE=从大到小(降序); 默认 FALSE(降序); 按 output 列排序时取的是该列自己的方向
XJS_API BOOL XJS_CALL xjs_result_GetSortway (xjs_result* result);

// 取全部排序字段, 返回JSON: 内建10字段(按字段开关增减, 别名仅别名功能开启时) + 扩展16字段(仅"文件编号"需字段开启, 其余恒在)
//   只列数据库字段——这份清单就是 SetSortField 的可选值来源, 摆进 Lua 统计列等于给用户一个点了会被拒的项;
//   脚本建了哪些统计列请单独问 xjs_result_GetLuaKeyArray, 按列排序走 多重搜索 Lua过滤 阶段的"排序字段"键
XJS_API const char* XJS_CALL xjs_result_GetAllSortFieldArray(xjs_result* result);


// ===== Lua output 统计列的展示出口(搜索完成后填列表框) =====
// 统计列由脚本在 -3 过滤/-4 执行模式用 output.GetKeyIndex/output.GetTextKeyIndex 创建, 值按文件ID存
// 生命周期: 统计列隶属结果对象, 每轮新搜索开始(搜索线程里)随"清空搜索结果"整套清空——列名、列类型、列缓冲一起销毁, 下一轮脚本 GetKeyIndex 重新建列重新分配;
//           所以下面这些出口只会给出**本轮**脚本建过/写过的列, 不会挂着上一轮的死列; -4 只保留结果数组当 res 输入, 统计列同样清空
//
// 取本轮脚本建过的全部统计列, 返回JSON数组文本(UTF-8):
//   [{"主键":"视频数量","类型":"数值"},{"主键":"来源","类型":"文本"}]
// 类型只有 "数值" | "文本" 两种; 脚本没建列时返回 []; 结果对象无效/遍历加载中返回 []
XJS_API const char* XJS_CALL xjs_result_GetLuaKeyArray(xjs_result* result);

// 取某个文件ID在全部统计列上的值, 引擎内部拼成: "主键:值 主键2:值2 ..." (空格分隔、冒号连接, UTF-8)
// 只拼这个ID真正写过的列——没写过的不会编一个 0 出来显示; 一列都没写过返回空串
// 文本值本身含空格时这条串不可逆解析; 要逐列取值请按 GetLuaKeyArray 的清单分别取
// 统计列按文件ID存, 与它是否在当前结果集里无关(传目录ID同样能取到挂在它身上的统计值)
XJS_API const char* XJS_CALL xjs_result_GetLuaStats(xjs_result* result, int fileId);

// 按 主键名+文件ID 取单列的值(列表要一列一格显示时用这两个, 组合串 GetLuaStats 不适合分列)
// 列名取自 GetLuaKeyArray 的 "主键" 字段; 类型不匹配(拿数值 getter 读文本列)一律回默认值
// 注意: 数值 getter 的 0 与文本 getter 的空串, 都分不清"这个ID没写过"和"写过且值就是0/空" —— 要区分用下面的 IsLuaValueWritten
XJS_API int64_t XJS_CALL xjs_result_GetLuaNumber(xjs_result* result, const char* key, int fileId);
XJS_API const char* XJS_CALL xjs_result_GetLuaText(xjs_result* result, const char* key, int fileId);

// 这个ID在这一列上写没写过(统计列的 nil 口径的唯一判据)
// 返回 TRUE=写过; FALSE=列名不存在/这个ID没写过
XJS_API BOOL XJS_CALL xjs_result_IsLuaValueWritten(xjs_result* result, const char* key, int fileId);


// 置当前筛选分类: 支持同时选中多个分类(多选), 传入JSON数组文本(UTF-8), 元素为分类名, 如 ["图片","视频","压缩包"]; ["全部"] 表示全部.
// 也兼容传入单个分类名(如 "全部"/"文件夹"), 按单选处理.
// 需要注意的是，不会触发任何事件，也不会改变搜索结果。如果需要结果产生变化，需要重新进行搜索.
XJS_API BOOL XJS_CALL xjs_result_SetSelectedFilter(
    xjs_result* result,
    const char* categoryName // JSON数组: ["图片","视频"] || 单个分类名: "全部" || "文件夹"...
);

// 取当前筛选分类, 返回JSON数组文本(UTF-8), 元素为选中的分类名, 如 ["图片","视频"]; 未做筛选(全部)时为 ["全部"] (默认)
XJS_API const char* XJS_CALL xjs_result_GetSelectedFilter(xjs_result* result);



/* 取全部筛选分类 返回JSON:
[
    {
        "名称":"压缩包", 
        "类型":95, 
        "后缀":"RAR,ZIP,ZIPX,7Z,ISO,IMG,ISZ,CAB,ARJ,ACE,ALZ,UUE,TAR,GZ,GZIP,TGZ,TPZ,BZIP2,BZ2,BZ,TBZ,XPI,WIM,SWM,XAR,DEB,DMG,HFS,CPIO,LZMA,LZMA86,SPLIT,001"
    }
]
*/
XJS_API const char* XJS_CALL xjs_result_GetAllFilter(xjs_result* result);


/* 取全部筛选分类 + 当前结果集中各分类的文件数量(在 GetAllFilter 的每项上补 "数量" 字段):
[
    {
        "名称":"全部", 
        "类型":0, 
        "数量":66666666
    },
    {
        "名称":"快捷方式", 
        "类型":100, 
        "后缀":"LNK", 
        "数量":0
    }
]
// "数量" = 当前结果集中该分类的文件数(按数据库 文件类型 字段逐项累加, 与 "类型" 编号同一套)
// 结果对象为 NULL、引擎遍历/加载中、拿不到读锁时返回**空字符串 ""**(不是 NULL, 判空请用 *p == '\0'); 统计读取失败(结果集被写锁占用)时返回空JSON数组 "[]"
*/
XJS_API const char* XJS_CALL xjs_result_GetFileTypeStats(xjs_result* result);


// 根据路径调整评分, 需要注意的是, 当前搜索对象, 排序方式必须是:'文件评分', 且搜索词不为空, 如果是SQL语句会忽略当前排序.
// 负数是降低排名.需要注意的是, 添加后需要重新搜索才会生效.
// 可以是目录, 文件.注意, 区分大小写哦.也不支持通配符.目录内的所有子目录, 子文件都会被影响.
// 返回 -1 表示参数无效(结果对象为空/路径为空/增减评分为0), 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因(XJS_ERROR_INVALID_ARG=参数无效); 注意: 结果对象为 NULL 时错误码不会被写入
// Path: 目录或文件路径(区分大小写, 不支持通配符)
// delta_score: 增减分数, 负数为降低排名
XJS_API int XJS_CALL xjs_result_AddBoostPath(xjs_result* result, const char* Path, short delta_score);



// 根据扩展名调整评分, 需要注意的是, 当前搜索对象, 排序方式必须是:'文件评分', 且搜索词不为空, 如果是SQL语句会忽略当前排序.
// 负数是降低排名.需要注意的是, 添加后需要重新搜索才会生效.
// 扩展名, 不包含"."哦
// 返回 -1 表示参数无效(结果对象为空/扩展名为空/增减评分为0), 可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取原因(XJS_ERROR_INVALID_ARG=参数无效); 注意: 结果对象为 NULL 时错误码不会被写入
// Ext: 扩展名(不含"."号)
// delta_score: 增减分数, 负数为降低排名
XJS_API int XJS_CALL xjs_result_AddBoostExt(xjs_result* result, const char* Ext, short delta_score);



// 移除搜索结果 从搜索结果中，移除指定ID, 返回实际移除数量.
// idArray: 文件ID数组
// count: 数组长度
// 注意: idArray==NULL 时忽略 count, 语义为"清空整个结果集"(SDK 层对此有防护注释); 传 NULL,0 不会是"移除0个"
// 搜索线程(本体 + 并行工作线程)内或宿主回调持引擎读/写锁期间调用会被拒绝并置 XJS_ERROR_THREAD_FORBIDDEN(73), 返回 0 且不改结果集
XJS_API int XJS_CALL xjs_result_RemoveFileId(xjs_result* result, const int* idArray, int count);

// 重置搜索结果ID, 不可在搜索过程中调用.通常用于`搜索完成事件`
// 通常它用于对搜索结果, 自定义排序后, 设置进来.
// 搜索完成回调(搜索线程本体)内可调用; 搜索并行工作线程内调用会被拒绝并置 XJS_ERROR_THREAD_FORBIDDEN, 返回 0
// idArray: 新的文件ID数组
// count: 数组长度
XJS_API int XJS_CALL xjs_result_ResetFileId(xjs_result* result, const int* idArray, int count);

// 清空搜索结果: 清空 结果数组/SQL输出+排序列名/SQL错误区间/聚合位/乱序标记/直读视图/选中位/Lua output 统计列, 并复位"禁止创建更新"; 不触发任何事件
//   注意**不清查询顺序**(排序数组是跨轮复用的重建缓存, 由排序字段接口自己重建/清空)——旧注释把它列进来是笔误, 依赖过这条的宿主请改调对应接口
// releaseMemory: 真=同时释放内部大页内存(下次搜索时重新分配), 假=仅清空计数(容量保留, 下次搜索更快)
//   SQL 输出（列式值/分组数组）的容量不参与下一轮复用，无论 releaseMemory 真假都会归还，避免上一轮
//   百万级 GROUP BY 的整表容量常驻。
// 正在搜索/正在遍历时返回 FALSE (此时内部搜索线程持有锁, 获取写锁超时失败),
//   可用 xjs_GetLastError()/xjs_GetLastErrorMsg() 获取失败原因(XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API BOOL XJS_CALL xjs_result_Clear(xjs_result* result, BOOL releaseMemory);

// 设置搜索结果是否同步文件变化 (文件系统新建/删除/修改/重命名时, 是否自动更新本搜索结果并触发"搜索结果变化"事件)
// sync: 真=同步(默认), 假=不同步(本搜索结果保持静态, 文件同步不再影响它)
// 典型配合: 清空结果后置假, 可防止文件同步把新文件重新加入本搜索结果
// 返回 FALSE 仅表示结果对象无效
XJS_API BOOL XJS_CALL xjs_result_SetSyncFileChange(xjs_result* result, BOOL sync);

// 取搜索结果是否同步文件变化 (默认返回 TRUE)
XJS_API BOOL XJS_CALL xjs_result_IsSyncFileChange(xjs_result* result);

// 设置/获取 [内容片段回调](XJS_RESULT_EVENT_SNIPPET)每次推送的片段字节上限(UTF-8字节数)
//   预算分配: 窗口锚在命中那一行 —— 关键词前最多留48字节前置上下文(且不越过行首), 剩余预算全部给关键词之后; 关键词本身超过上限时上下文归零
//   byteLimit: 0=恢复默认(见 XJS_SNIPPET_LIMIT_DEFAULT); 入参钳制在[XJS_SNIPPET_LIMIT_MIN, XJS_SNIPPET_LIMIT_MAX]; 返回实际生效值(结果对象为空返回0)
//   对进行中的搜索即时生效(只影响之后的命中), 不影响已推出去的片段
XJS_API int XJS_CALL xjs_result_SetSnippetLimit(xjs_result* result, int byteLimit);
XJS_API int XJS_CALL xjs_result_GetSnippetLimit(xjs_result* result);


// ============================================================
// 选中状态接口
// 选中状态按"文件ID"存入数组, 与列表索引无关,
//   因此新建文件/重新排序/更换排序都不会影响已选中项(内存只随选中数量增长).
// 磁盘文件被删除后(文件同步/移除搜索结果/清空/重置), 对应选中位会自动清除.
// ============================================================

// 将指定文件ID加入选中集合
// FileId: 文件ID
// 返回 TRUE=新增成功, FALSE=已存在/ID无效/结果对象为空/加锁失败(加锁失败时错误码=XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API BOOL XJS_CALL xjs_result_SelectAdd(xjs_result* result, int FileId);

// 将指定文件ID从选中集合移除
// FileId: 文件ID
// 返回 TRUE=删除成功, FALSE=原本未选中/ID无效/结果对象为空/加锁失败(加锁失败时错误码=XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API BOOL XJS_CALL xjs_result_SelectRemove(xjs_result* result, int FileId);

// 清空全部选中状态 (不触发任何事件)
XJS_API void XJS_CALL xjs_result_SelectClear(xjs_result* result);

// 判断指定文件ID是否被选中
// FileId: 文件ID
// 返回 TRUE=已选中, FALSE=未选中/ID无效/结果对象为空
XJS_API BOOL XJS_CALL xjs_result_IsSelected(xjs_result* result, int FileId);

// 按列表索引判断该表项是否被选中 (绘制界面时用)
// index: 列表索引, 从0开始
// 返回 TRUE=已选中, FALSE=未选中/索引越界/结果对象为空
XJS_API BOOL XJS_CALL xjs_result_IsSelectedByIndex(xjs_result* result, int index);

// 取当前选中的文件数量
// 返回 选中数量; 结果对象为空返回 0
XJS_API int XJS_CALL xjs_result_GetSelectedCount(xjs_result* result);

// 复制所有选中文件ID到缓冲区 (返回已复制数量, 即 min(bufferCount, 选中数量); bufferCount 不足时不会报错)
XJS_API int XJS_CALL xjs_result_CopySelectedFileId(
    xjs_result* result,
    int* idArray,       // 事先分配好的整数缓冲区
    int bufferCount     // 缓冲区成员数
);

// 全选当前搜索结果的全部文件
// 返回 TRUE=成功, FALSE=结果对象为空/加锁失败(错误码=XJS_ERROR_DB_BUSY=数据库正忙)
XJS_API BOOL XJS_CALL xjs_result_SelectAll(xjs_result* result);


// 获取用户设定的值，运行时的值，不会保存到数据库中
XJS_API void* XJS_CALL xjs_result_GetUserValue(xjs_result* result);

// 设置用户设定的值，运行时的值，不会保存到数据库中
// userData: 用户自定义值
XJS_API void XJS_CALL xjs_result_SetUserValue(xjs_result* result, void* userData);

// ============================================================
// SQL 输出列表接口
// 以下接口用于读取 SQL 查询的输出字段和值（SELECT 列名 / GROUP BY 聚合 等场景）
// 字段索引从 0 开始，行索引从 0 开始
// 内部已通过读写锁保护，线程安全
// 典型取值流程: 先用 xjs_result_IsSQLAggregate() 判断是否聚合查询,
//   非聚合查询(普通SELECT): 取字段数量 -> 逐字段取字段名/字段类型 -> 按行取文本值/整数值/长整数值
//   聚合查询(GROUP BY):     使用下方"SQL 聚合分组接口"取分组数据
// ============================================================

// 获取 SQL 查询输出字段的列数
// 返回值：字段列数；0 表示无 SQL 输出（普通文件名搜索）
// 典型取值: 取字段数量 -> 逐字段取字段名/字段类型 -> 按行索引取文本值/整数值/长整数值
XJS_API int XJS_CALL xjs_result_GetSQLFieldCount(xjs_result* result);

// 获取 SQL 查询输出的数据行数（即第一个字段数组的长度）
// 返回值：数据行数；0 表示无数据
XJS_API int XJS_CALL xjs_result_GetSQLRowCount(xjs_result* result);

// 按字段索引获取 SQL 输出字段的名称
// 参数 fieldIndex：字段列索引，从 0 开始
// 返回值：UTF-8 文本指针，无需释放；空字符串表示索引越界
XJS_API const char* XJS_CALL xjs_result_GetSQLFieldName(
    xjs_result* result,
    int fieldIndex          // 字段列索引，从 0 开始
);

// 按字段索引获取 SQL 输出字段的数据类型
// 参数 fieldIndex：字段列索引，从 0 开始
// 返回值：字段类型, 见 xjs_sql_field_type (0..9, 与 xjs_field_type 数值一一对应)
XJS_API int XJS_CALL xjs_result_GetSQLFieldType(
    xjs_result* result,
    int fieldIndex          // 字段列索引，从 0 开始
);

// 判断 SQL 输出单元格是否为 NULL（自定义字段无值时返回 TRUE）
XJS_API BOOL XJS_CALL xjs_result_GetSQLIsNull(
    xjs_result* result,
    int fieldIndex,         // 字段列索引，从 0 开始
    int rowIndex            // 数据行索引，从 0 开始
);

// 获取 SQL 输出的布尔值（仅 XJS_SQL_FIELD_BOOL 有效，非零返回 TRUE，否则返回 FALSE）
XJS_API BOOL XJS_CALL xjs_result_GetSQLBoolValue(
    xjs_result* result,
    int fieldIndex,
    int rowIndex
);

// 获取 SQL 输出的浮点值（FLOAT/DOUBLE，以及 INT/INT64/BOOL/DATE/TIME/DATETIME 转 double；其余类型返回 0.0）
XJS_API double XJS_CALL xjs_result_GetSQLDoubleValue(
    xjs_result* result,
    int fieldIndex,
    int rowIndex
);

// 按字段索引和行索引获取 SQL 输出的文本值
// 仅当字段类型为 XJS_SQL_FIELD_TEXT 时有效，否则返回空字符串
// 参数 fieldIndex：字段列索引，从 0 开始
// 参数 rowIndex：数据行索引，从 0 开始
// 返回值：UTF-8 文本指针，无需释放；空字符串表示索引越界或类型不匹配
XJS_API const char* XJS_CALL xjs_result_GetSQLTextValue(
    xjs_result* result,
    int fieldIndex,         // 字段列索引，从 0 开始
    int rowIndex            // 数据行索引，从 0 开始
);

// 按字段索引和行索引获取 SQL 输出的长整数值
// 适用于 INT64 / DATETIME 以及 INT / BOOL / DATE / TIME（int32 扩宽到 int64）；其余类型返回 0
// 参数 fieldIndex：字段列索引，从 0 开始
// 参数 rowIndex：数据行索引，从 0 开始
// 返回值：长整数值；0 表示索引越界或类型不匹配
XJS_API int64_t XJS_CALL xjs_result_GetSQLInt64Value(
    xjs_result* result,
    int fieldIndex,         // 字段列索引，从 0 开始
    int rowIndex            // 数据行索引，从 0 开始
);

// 按字段索引和行索引获取 SQL 输出的整数值
// 适用于 INT / BOOL / DATE / TIME，其余类型返回 0
// 参数 fieldIndex：字段列索引，从 0 开始
// 参数 rowIndex：数据行索引，从 0 开始
// 返回值：整数值；0 表示索引越界或类型不匹配
XJS_API int XJS_CALL xjs_result_GetSQLIntValue(
    xjs_result* result,
    int fieldIndex,         // 字段列索引，从 0 开始
    int rowIndex            // 数据行索引，从 0 开始
);

// ============================================================
// SQL 聚合分组接口
// 以下接口用于读取 GROUP BY 聚合分组的结果
// 分组索引从 0 开始；内部已通过读写锁保护，线程安全
// 使用步骤: 先 xjs_result_GetSQLGroupCount() 取分组数量,
//   再按分组索引取键/计数/求和/最值, 最后用"组内成员"系列展开每个分组的文件ID
//   要的是"这一组总共多大、几个文件、几个文件夹"这类固定语义的量, 走下面的 xjs_result_GetSQLGroupStat 编号口子,
//   不必先让 SQL 里写 SUM/COUNT 再去猜 求和/计数 槽装的是哪一列
// ============================================================

// 获取 GROUP BY 聚合分组数量
// 返回值：分组数量；0 表示无分组数据
XJS_API int XJS_CALL xjs_result_GetSQLGroupCount(xjs_result* result);

// 按分组索引获取整数分组键
// 文本键时返回该组首个文件ID（可用于 UI 显示）
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：整数分组键；0 表示索引越界
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupKeyInt64(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取文本分组键
// 整数键时返回空字符串
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：UTF-8 文本指针，无需释放；空字符串表示整数键或索引越界
XJS_API const char* XJS_CALL xjs_result_GetSQLGroupKeyText(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取 COUNT(*) 计数值
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：COUNT 计数值；0 表示索引越界
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupCountValue(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取 SUM 求和值
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：SUM 求和值；0 表示索引越界
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupSum(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取 MIN 最小值
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：MIN 最小值；0 表示索引越界
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupMin(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取 MAX 最大值
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：MAX 最大值；0 表示索引越界
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupMax(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// ============================================================
// SQL 聚合分组扩展字段接口
// 访问多聚合值数组、去重计数、组内成员ID
// ============================================================

// 按分组索引获取多聚合结果数组的长度
// 当 SQL 包含多个聚合函数（如 SUM + AVG + MIN）时，结果按顺序存储在数组中
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：聚合值数量；0 表示无聚合值数组
XJS_API int XJS_CALL xjs_result_GetSQLGroupAggCount(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引+聚合索引获取多聚合结果值
// 聚合值按 SQL 中聚合函数的出现顺序存储（如 SUM=0, AVG=1, MIN=2）
// 参数 groupIndex：分组索引，从 0 开始
// 参数 aggIndex：聚合值索引，从 0 开始
// 返回值：聚合结果值；0 表示索引越界
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupAggValue(
    xjs_result* result,
    int groupIndex,         // 分组索引，从 0 开始
    int aggIndex            // 聚合值索引，从 0 开始
);

// 按分组索引获取 COUNT(DISTINCT 文本列) 的去重计数
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：去重文本数量；0 表示无去重集合
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupDistinctTextCount(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取 COUNT(DISTINCT 数值列) 的去重计数
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：去重整数数量；0 表示无去重集合
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupDistinctIntCount(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引获取组内文件ID数量
// 用于展开 GROUP BY 结果，获取每个分组内的所有文件ID
// 参数 groupIndex：分组索引，从 0 开始
// 返回值：成员数量；0 表示无成员ID数组
XJS_API int XJS_CALL xjs_result_GetSQLGroupMemberCount(
    xjs_result* result,
    int groupIndex          // 分组索引，从 0 开始
);

// 按分组索引+成员索引获取组内文件ID
// 参数 groupIndex：分组索引，从 0 开始
// 参数 memberIndex：组内成员索引，从 0 开始
// 返回值：文件ID；-1 表示索引越界
XJS_API int XJS_CALL xjs_result_GetSQLGroupMemberId(
    xjs_result* result,
    int groupIndex,         // 分组索引，从 0 开始
    int memberIndex         // 组内成员索引，从 0 开始
);

// 按分组索引批量获取组内文件ID（只读指针，避免逐成员跨 DLL 调用）
// 参数 groupIndex：分组索引，从 0 开始
// 参数 memberCount：输出组内成员数量；0 表示无成员
// 返回值：组内文件ID数组首地址；指针由结果对象持有，下一次结果变更前有效，调用方应立即拷走
XJS_API const int* XJS_CALL xjs_result_GetSQLGroupMemberIds(
    xjs_result* result,
    int groupIndex,         // 分组索引，从 0 开始
    int* memberCount        // 输出成员数量
);

// SQL 分组摘要：一次取齐路径树建树需要的键/计数/合计/极值/成员数
// keyText 指向结果对象内部 UTF-8 文本，下一次结果变更前有效；调用方应立即拷走。
typedef struct xjs_sql_group_summary {
    int64_t     key;          // 组键整数
    const char* keyText;      // 组键文本（UTF-8，内部只读）
    int64_t     count;        // 组内成员数
    int64_t     sum;          // SUM 聚合槽
    int64_t     min;          // MIN 聚合槽
    int64_t     max;          // MAX 聚合槽
    int         memberCount;  // 组内成员ID数量
} xjs_sql_group_summary;

// 按分组索引取摘要；成功返回 TRUE，索引越界/无结果返回 FALSE
XJS_API BOOL XJS_CALL xjs_result_GetSQLGroupSummary(
    xjs_result* result,
    int groupIndex,                   // 分组索引，从 0 开始
    xjs_sql_group_summary* summary    // 输出摘要
);

// 批量分组行：摘要 + 组内成员ID只读指针，供路径树一次搬多组
// keyText/memberIds 均由结果对象持有，下一次结果变更前有效；调用方应立即拷走。
typedef struct xjs_sql_group_batch_row {
    int64_t     key;          // 组键整数
    int         parentKey;    // ParentPath 直出：组的父目录行号；其他分组成员为 -1
    const char* keyText;      // 组键文本（UTF-8，内部只读）
    int64_t     count;        // 组内成员数
    int64_t     sum;          // SUM 聚合槽
    int64_t     min;          // MIN 聚合槽
    int64_t     max;          // MAX 聚合槽
    int         memberCount;  // 组内成员ID数量
    const int*  memberIds;    // 组内成员ID首地址；memberCount=0 时可为 NULL
} xjs_sql_group_batch_row;

// 按起始组号批量取分组行；返回实际写入 rows 的行数（0 = 越界/无结果）
// 一次加锁取多组，避免逐组跨 DLL 调用；调用方按返回值遍历，不要读未写入的尾行。
XJS_API int XJS_CALL xjs_result_GetSQLGroupBatch(
    xjs_result* result,
    int startGroup,                   // 起始分组索引，从 0 开始
    int maxGroups,                    // 本次最多取几组（rows 容量）
    xjs_sql_group_batch_row* rows     // 输出行数组
);

// ============================================================
// SQL 分组统计接口
// 一条口子按编号取某个分组的文件级统计: 成员数、文件数、目录数、总字节、最大/最小字节、
//   时间极值、评分、属性计数……不必为每个量再开一个 getter
// 与 GetSQLGroupSum/Min/Max 的分工: 那三个是 **SQL 聚合函数的结果槽**，取到什么取决于 SELECT 里写了什么；
//   下面这批是**固定语义**——分组执行期每个成员并入组时顺手累加，不要求 SQL 写过 SUM/COUNT，
//   所以 `SELECT SUM(Size) FROM alltable` 这种无 GROUP BY 的全局聚合也能取到总字节
// 时间类单位: 13 位 Unix 毫秒，与 SELECT 出来的 ModTime 同尺度
// 体积类(totalSize/maxSize/minSize/emptyFileCount/maxSizeFileId)**只统计文件**：目录不计入空间，
//   所以整组都是目录时 totalSize=0、maxSizeFileId=-1；成员数/时间/评分/属性计数 这些不分类别，文件与目录一起算
// 平均字节 = totalSize / fileCount，由调用方自己除（不占编号，避免出现两个口径同源的值）
// 依赖可选字段的项，在字段没开启时**值无意义**（不是恒为 0：emptyFileCount 会等于 fileCount、maxSizeFileId 会是组内首个文件ID、maxModTimeFileId 保持 -1），
//   必须先调 xjs_result_IsSQLGroupStatEnabled 判可用，返回 FALSE 就别读值
// ============================================================

// 统计项编号（与 xjs_result_GetSQLGroupStatName 的键名、SQL 结果 JSON 里"统计"对象的键、Lua sql.groupstat 的项号同源）
enum xjs_group_stat_type {
    XJS_GROUP_STAT_ITEM_COUNT            = 0,   /* itemCount 组内成员数(文件+目录) */
    XJS_GROUP_STAT_FILE_COUNT            = 1,   /* fileCount 文件数 */
    XJS_GROUP_STAT_DIR_COUNT             = 2,   /* dirCount 文件夹数 */
    XJS_GROUP_STAT_TOTAL_SIZE            = 3,   /* totalSize 占用字节合计：只累加文件，目录不计入 [需: 文件大小] */
    XJS_GROUP_STAT_MAX_SIZE              = 4,   /* maxSize 单个文件最大字节 [需: 文件大小] */
    XJS_GROUP_STAT_MIN_SIZE              = 5,   /* minSize 单个文件最小字节，目录不参与 [需: 文件大小] */
    XJS_GROUP_STAT_EMPTY_FILE_COUNT      = 6,   /* emptyFileCount Size=0 的文件数 [需: 文件大小] */
    XJS_GROUP_STAT_MAX_SIZE_FILE_ID      = 7,   /* maxSizeFileId 最大文件的文件ID，-1=组内无文件 [需: 文件大小] */
    XJS_GROUP_STAT_MIN_MOD_TIME          = 8,   /* minModTime 最早修改(毫秒) [需: 修改时间] */
    XJS_GROUP_STAT_MAX_MOD_TIME          = 9,   /* maxModTime 最晚修改(毫秒) [需: 修改时间] */
    XJS_GROUP_STAT_MAX_MOD_TIME_FILE_ID  = 10,  /* maxModTimeFileId 最晚修改那个文件的ID，-1=组内无时间 [需: 修改时间] */
    XJS_GROUP_STAT_MIN_CREATE_TIME       = 11,  /* minCreateTime 最早创建(毫秒) [需: 创建时间] */
    XJS_GROUP_STAT_MAX_CREATE_TIME       = 12,  /* maxCreateTime 最晚创建(毫秒) [需: 创建时间] */
    XJS_GROUP_STAT_MIN_ACCESS_TIME       = 13,  /* minAccessTime 最早访问(毫秒) [需: 访问时间] */
    XJS_GROUP_STAT_MAX_ACCESS_TIME       = 14,  /* maxAccessTime 最晚访问(毫秒) [需: 访问时间] */
    XJS_GROUP_STAT_MAX_SCORE             = 15,   /* maxScore 最高评分，可为负(扣分项) [需: 文件评分] */
    XJS_GROUP_STAT_MIN_SCORE             = 16,   /* minScore 最低评分 [需: 文件评分] */
    XJS_GROUP_STAT_TOTAL_SCORE           = 17,   /* totalScore 评分之和 [需: 文件评分] */
    XJS_GROUP_STAT_RATED_COUNT           = 18,   /* ratedCount 评分!=0 的成员数 [需: 文件评分] */
    XJS_GROUP_STAT_HIDDEN_OR_SYSTEM      = 19,   /* hiddenOrSystemCount 属性含 H 或 S 的成员数 [需: 文件属性] */
    XJS_GROUP_STAT_REPARSE_COUNT         = 20,   /* reparseCount 属性含 U(符号链接/目录交接点/挂载点) [需: 文件属性] */
    XJS_GROUP_STAT_COMPRESSED_OR_ENCRYPTED = 21, /* compressedOrEncryptedCount 属性含 C 或 E(NTFS压缩/EFS) [需: 文件属性] */
    XJS_GROUP_STAT_COUNT                 = 22    /* 统计项个数，即 statId 的取值上界；新增项只在尾部追加编号 */
};

// 获取分组统计项个数（statId 的取值范围）
// 返回值：统计项个数；0 表示搜索结果对象无效
XJS_API int XJS_CALL xjs_result_GetSQLGroupStatCount(xjs_result* result);

// 按统计项编号获取英文键名（列头/日志用，与 JSON 的"统计"键、Lua sql.groupstatname 同一张表）
// 参数 statId：统计项编号，从 0 开始
// 返回值：UTF-8 文本指针，无需释放；空字符串表示编号越界
XJS_API const char* XJS_CALL xjs_result_GetSQLGroupStatName(
    xjs_result* result,
    int statId              // 统计项编号，从 0 开始
);

// 按分组索引+统计项编号获取本组统计值
// 参数 groupIndex：分组索引，从 0 开始
// 参数 statId：统计项编号，从 0 开始（见 xjs_group_stat_type）
// 返回值：统计值；0 表示分组越界、本组没并入过成员，或该项依赖的字段未开启（用 IsSQLGroupStatEnabled 区分）
XJS_API int64_t XJS_CALL xjs_result_GetSQLGroupStat(
    xjs_result* result,
    int groupIndex,         // 分组索引，从 0 开始
    int statId              // 统计项编号，从 0 开始
);

// 判断某统计项本轮算不算得出
// 条目数/文件数/目录数 只吃必建的 文件类型，恒为 TRUE；其余分段依赖可选字段:
//   3~7 需 文件大小，8~10 需 修改时间，11~12 需 创建时间，13~14 需 访问时间，15~18 需 文件评分，19~21 需 文件属性
// 参数 statId：统计项编号，从 0 开始
// 返回值：TRUE=该项有真实数据；FALSE=依赖字段未开启或编号越界（此时 GetSQLGroupStat 恒回 0）
XJS_API BOOL XJS_CALL xjs_result_IsSQLGroupStatEnabled(
    xjs_result* result,
    int statId              // 统计项编号，从 0 开始
);

// 分组字段值的"每组一行"开关（宿主分组视图专用，必须在下次查询前设置）：
//   TRUE  = 聚合 SQL 的字段值按组输出一行，不再把每个成员重复展开；分组接口/成员ID接口不变；
//           同时不再累加每组 22 项组统计（宿主分组视图只读计数/大小/成员，省 184B/组），
//           此时 xjs_result_IsSQLGroupStatEnabled 返回 FALSE；
//   FALSE = 保持原语义：每个成员一行（SQL 结果同时作为逐文件展示数据），组统计照常累加。
// 适用于 `@分组`、路径树等只读 xjs_result_GetSQLGroup* 的宿主；普通 SQL/Lua/插件默认不要开启。
// 返回 TRUE=设置成功；FALSE=结果对象为空。
XJS_API BOOL XJS_CALL xjs_result_SetSQLCompactGroupOutput(
    xjs_result* result,
    BOOL compact
);

// 紧凑分组“不物化投影列”开关（宿主分组视图专用，必须与
// xjs_result_SetSQLCompactGroupOutput(TRUE) 同时使用，且在下次查询前设置）：
//   TRUE  = 聚合后处理不填字段数组，GetSQLFieldCount/GetSQLRowCount 均返回 0；
//           分组键/计数/求和/极值、成员 ID 与分组键文本接口保持可用，
//           宿主可直接用 xjs_result_GetSQLGroupBatch / GetSQLGroupAt 建树或分组行。
//           注意：ParentPath 分组键文本会退化为目录叶名（根目录仍回完整路径），
//           这是为路径树省去 58 万条完整路径的协议约定；需要完整路径的调用方不要开启。
//   FALSE = 保持紧凑模式的“每组一行字段值”语义。
// 只给已确认不读投影列的路径树/分组行宿主用；需要在结果上读字段值的调用方不要开启。
// 返回 TRUE=设置成功；FALSE=结果对象为空。
XJS_API BOOL XJS_CALL xjs_result_SetSQLCompactGroupNoProjection(
    xjs_result* result,
    BOOL noProjection
);

// 宿主分组视图只读 xjs_result_GetSQLGroup* 时，可释放按成员展开的 SQL 投影列
// （字段值数组），保留列名、分组与成员。57 万组路径树可少挂约 100MB 小字符串。
// 返回 TRUE=释放成功；FALSE=结果对象为空。
XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLFieldValues(xjs_result* result);

// 目录树已建好后，组键文本（每组完整路径）不再需要。释放后
// xjs_result_GetSQLGroupKeyText 返回空串；分组成员/计数等仍可用。
// 返回 TRUE=释放成功；FALSE=结果对象为空。
XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLGroupKeys(xjs_result* result);

// 路径树已把成员文件 ID 搬进树后，整块释放 SQL 分组数组（每组 22 项统计容器
// 是最大常驻项；58 万组约 204MB）。释放后 GetSQLGroupCount 归零，组键/成员/
// 统计接口不可再读；宿主需自行保存组数用于预览区计数。
// 返回 TRUE=释放成功；FALSE=结果对象为空或没有可释放内容。
XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLGroups(xjs_result* result);

// 流式建树：释放 [startGroup, startGroup+maxGroups) 的组键文本、键文本数组、
// 成员 ID 数组与聚合值数组，保留组键整数/计数/求和/极值（图表与“共 N 项”仍可用）。
// 释放后该批 xjs_result_GetSQLGroupBatch 的 keyText 为空串、memberCount=0；
// 调用方只能在自己已把名称与成员搬进树、且确认后续不再按完整路径兜底时调用。
// 返回 TRUE=至少释放一组；FALSE=越界/结果为空。
XJS_API BOOL XJS_CALL xjs_result_ReleaseSQLGroupBatch(
    xjs_result* result,
    int startGroup,
    int maxGroups
);

// ============================================================
// SQL 排序字段接口
// 用于读取 SQL ORDER BY 排序字段信息
// 排序索引从 0 开始
// 内部已通过读写锁保护，线程安全
// ============================================================

// 获取 SQL ORDER BY 排序列数量
// 返回值：排序列数量；0 表示无排序（普通文件名搜索或无 ORDER BY）
XJS_API int XJS_CALL xjs_result_GetSQLSortColumnCount(xjs_result* result);

// 按排序索引获取排序列的英文名
// 参数 sortIndex：排序列索引，从 0 开始
// 返回值：UTF-8 文本指针，无需释放；如 "Size"、"ModTime"、"Path" 等；空字符串表示索引越界
XJS_API const char* XJS_CALL xjs_result_GetSQLSortColumnName(
    xjs_result* result,
    int sortIndex           // 排序列索引，从 0 开始
);

// 按排序索引获取排序方向
// 参数 sortIndex：排序列索引，从 0 开始
// 返回值：见 xjs_sql_sort_dir (XJS_SQL_SORT_DESC=降序, XJS_SQL_SORT_ASC=升序)
XJS_API int XJS_CALL xjs_result_GetSQLSortDescending(
    xjs_result* result,
    int sortIndex           // 排序列索引，从 0 开始
);

// ============================================================
// 搜索类型与错误信息接口
// ============================================================

/* 搜索类型 (xjs_result_GetSearchType 的返回值)
   与 xjs_keyword_type 同值域: xjs_keyword_type 是发起搜索的入参(xjs_result_Query 的 keywordType),
   本枚举是搜索完成后的回显(结果对象报告这一轮实际执行了什么类型); 两者并存, 值一一对应 */
enum xjs_search_type {
    XJS_SEARCH_TYPE_LUA_EXEC = -4, /* Lua执行模式(脚本即程序, 经 xjs_result_Query 以本类型提交, 脚本自定义序) */
    XJS_SEARCH_TYPE_LUA      = -3, /* Lua过滤(过滤模式, 多线程宿主驱动谓词过滤) */
    XJS_SEARCH_TYPE_MULTI    = -2, /* 多重搜索(JSON链式搜索, 见 xjs_keyword_type::XJS_KEYWORD_MULTI) */
    XJS_SEARCH_TYPE_WILDCARD = 0,  /* 通配符搜索 */
    XJS_SEARCH_TYPE_REGEX    = 1,  /* 正则搜索 */
    XJS_SEARCH_TYPE_SQL      = 2   /* SQL语句查询 */
};

/* 错误码 (xjs_GetLastError 的取值; 从不清零, 仅失败操作时写入) */
enum xjs_error_code {
    XJS_ERROR_OK                  = 0,   /* 成功 */
    XJS_ERROR_UNKNOWN_CALLBACK    = 10,  /* 未知的回调常量 */
    XJS_ERROR_SQL_COMPILE         = 20,  /* SQL编译失败(可用 xjs_result_GetSQLErrorMessage 获取详情; 用 xjs_result_GetSQLErrorPosition/GetSQLErrorLength 定位出错部分) */
    XJS_ERROR_INVALID_ARG         = 30,  /* 参数无效(参数为空或非法, 如文件路径为空) */
    XJS_ERROR_DB_FILE_NOT_FOUND   = 31,  /* 数据库文件不存在 */
    XJS_ERROR_DB_LOAD_FAILED      = 32,  /* 数据库加载失败(文件损坏或加载失败) */
    XJS_ERROR_DB_SAVE_FAILED      = 33,  /* 数据库保存失败 */
    XJS_ERROR_ENUM_FAILED         = 34,  /* 遍历失败(没有可用盘符, 遍历未开始即失败) */
    XJS_ERROR_DB_BUSY             = 35,  /* 数据库正忙(正在加载/保存, 暂不允许该操作; 遍历/加载期间对需要加锁的接口统一返回 XJS_ERROR_SCANNING/XJS_ERROR_DB_BUSY) */
    XJS_ERROR_DB_REBUILDING       = 50,  /* 正在建立数据库, 不能重复建立 */
    XJS_ERROR_THREAD_CREATE       = 51,  /* 线程创建失败 */
    XJS_ERROR_NOT_SCANNING        = 52,  /* 并没有在遍历磁盘 */
    XJS_ERROR_ADMIN_REQUIRED      = 53,  /* 此操作需要管理员权限 */
    XJS_ERROR_SCANNING            = 60,  /* 正在遍历磁盘(遍历/加载期间, 需要加引擎锁的接口立即返回默认值/失败并置此错误码, 不阻塞) */
    XJS_ERROR_SYNC_ADD_FAILED     = 61,  /* 同步_添加监控失败(添加/移除同步监控盘符失败/监听启动失败) */
    XJS_ERROR_SYNC_CONFLICT       = 62,  /* 同步_监听方式冲突(同一磁盘不能同时使用卷根监听与目录监听: 两者文件编号体系不同) */
    XJS_ERROR_SYNC_EVENT_DROPPED  = 63,  /* 同步_监听事件丢弃(队列达硬上限/内核缓冲溢出/USN 硬天花板, 变化已丢弃并触发重扫对账; 经 XJS_EVENT_SYNC_ERROR 上报) */
    XJS_ERROR_RESULT_INVALID      = 70,  /* 结果对象无效(搜索结果对象为空或已失效) */
    XJS_ERROR_MAIN_THREAD_WAIT    = 71,  /* 主线程禁止搜索等待(主线程调用搜索时不能等待搜索完成) */
    XJS_ERROR_STOP_SEARCH_FAILED  = 72,  /* 停止搜索失败(未在搜索/指纹不匹配/搜索已结束) */
    XJS_ERROR_THREAD_FORBIDDEN    = 73,  /* 当前线程禁止此操作(引擎内部线程回调内禁止写库/改引擎状态/加解锁/销毁引擎等; 线程类型见 xjs_GetCurrentThreadType) */
    XJS_ERROR_EXIT_REQUIRED       = 500  /* 程序需要退出 */
};

// 获取当前搜索结果的查询类型（搜索完成后才有效）
// 返回值：XJS_SEARCH_TYPE_LUA_EXEC / XJS_SEARCH_TYPE_LUA / XJS_SEARCH_TYPE_MULTI / XJS_SEARCH_TYPE_WILDCARD / XJS_SEARCH_TYPE_REGEX / XJS_SEARCH_TYPE_SQL
XJS_API int XJS_CALL xjs_result_GetSearchType(xjs_result* result);

// 判断 SQL 查询是否包含 GROUP BY 聚合（搜索完成后才有效）
// 返回值：1=聚合查询（含 GROUP BY）  0=非聚合查询（普通 SELECT *）
// 用途: 据此选择取数方式——聚合查询用"SQL 聚合分组接口", 非聚合查询用"SQL 输出列表接口"
XJS_API int XJS_CALL xjs_result_IsSQLAggregate(xjs_result* result);

// 获取 SQL 编译/执行错误信息
// 返回值：UTF-8 文本指针，无需释放；空字符串表示无错误（查询成功或非 SQL 查询）
XJS_API const char* XJS_CALL xjs_result_GetSQLErrorMessage(xjs_result* result);

// 获取 SQL 错误在原始SQL文本中的起始字节偏移（对应 PG AST 节点 location，-1=无位置信息）
// 用途：配合 xjs_result_GetSQLErrorLength 在输入框/编辑器中高亮 SQL 出错部分
// 注意：偏移/跨度均为 UTF-8 字节单位（与 PG AST location、正则错误的"出错位置"语义一致），文本按字符索引时需先转换
XJS_API int XJS_CALL xjs_result_GetSQLErrorPosition(xjs_result* result);

// 获取 SQL 错误跨度字节数（高亮长度；0=无跨度信息）
// 跨度从出错位置向后扫描到下一个顶层分隔符/AND/OR/子句关键字等为止（跳过括号内嵌套）
XJS_API int XJS_CALL xjs_result_GetSQLErrorLength(xjs_result* result);

// 获取 SQL 查询结果并序列化为 JSON 文本（分页/限量，防止一次性导出几百万行）
// 非聚合查询返回 "行" 数组；聚合查询返回 "分组" 数组（每组一行，不展开成员）
// 参数 startRow：起始行/分组索引，从 0 开始
// 参数 maxRows：本次最多返回的行/分组数量；<=0 按 XJS_SQLJSON_ROWS_DEFAULT，超过 XJS_SQLJSON_ROWS_MAX 被截断
// 返回值：UTF-8 JSON 文本指针，无需释放；空字符串=搜索结果对象无效
// JSON 结构：
//   {"聚合":bool,"字段数量":N,"字段":[...],"类型":[...取值见 xjs_sql_field_type],
//    "总数量":T,"起始":s,"限制":k,
//    "行":[[v,v,...],...]}                                 // 非聚合
//    "分组":[{"键整数":..,"键文本":"..","计数":..,"求和":..,"最小值":..,"最大值":..,
//             "聚合值":[...],"成员数量":..,"统计":{"itemCount":..,"totalSize":..,...}},...]}  // 聚合
//    统计 的键名与 xjs_result_GetSQLGroupStatName 同源；本组一个成员都没并入过时没有 统计 键
XJS_API const char* XJS_CALL xjs_result_GetSQLJson(
    xjs_result* result,
    int startRow,           // 起始行/分组索引，从 0 开始
    int maxRows             // 本次最多返回的行/分组数；<=0 默认 XJS_SQLJSON_ROWS_DEFAULT，上限 XJS_SQLJSON_ROWS_MAX
);

#ifdef __cplusplus
}
#endif