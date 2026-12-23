// 平台/平台.h
// 平台抽象层（PAL）：业务层只许依赖本头文件，全部 OS 差异收敛在 平台/Windows、平台/Linux、平台/macOS。
// 纪律（提示词第五节）：
//   - 业务代码零 OS 宏；每个接口都有 Windows 完整实现 + Linux/macOS 桩 + 可注入的 Mock。
//   - 接口以纯虚类 + 工厂函数注入，禁止单例蔓延。
//   - 内部一律 UTF-8；宽字符只在平台实现内部出现。
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "内存.h"  // 统一内存分配层（D-312）：业务层经 平台.h 即可使用 平台::内存

namespace 迅捷搜::平台 {

// ============================================================================
// 通用小类型
// ============================================================================

// 卷类型：与 ABI 的 xjs_drive_type 同值（2/3/4/5/6），0 仅表示"未识别"，
// 注意 ABI 里的 XJS_DRIVE_ALL=0 是"全部"的专用语义，不是本枚举的"未识别"。
enum class 卷类型 : int {
    未识别 = 0,
    可移动 = 2,
    固定 = 3,
    网络 = 4,
    光驱 = 5,
    内存盘 = 6,
};

struct 卷信息 {
    char 盘符 = '\0';          // 大写字母；非 Windows 平台按挂载顺序映射 'A'~'Z'
    int 类型 = 0;              // 卷类型 的整数值
    std::string 根路径;         // Windows "C:"（不带尾分隔符）；Linux "/"、"/mnt/data"
};

// 目录枚举项：字段与 WIN32_FIND_DATA 同源语义，非 Windows 平台对应位填 0。
struct 目录项 {
    std::string 名称;           // UTF-8，不含路径
    bool 是目录 = false;
    std::uint64_t 大小 = 0;
    std::uint64_t 文件编号 = 0;  // NTFS FILEID（低48位记录号+高16位序列号）；无此概念的介质为 0
    std::uint32_t 属性 = 0;      // Windows FILE_ATTRIBUTE_* 原始位；非 Windows 为 0
    std::int64_t 创建时间 = 0;    // FILETIME 口径（自 1601-01-01 的 100ns）
    std::int64_t 修改时间 = 0;
    std::int64_t 访问时间 = 0;
};

// 基础文件信息：扫描入库所需的最小元数据。
// 时间统一用 FILETIME 口径（自 1601-01-01 的 100ns），由调用方按数据库时间列换算；
// 属性是 Windows FILE_ATTRIBUTE_* 原始位，POSIX 只映射可表达的目录/只读位。
struct 基础文件信息 {
    std::uint64_t 大小 = 0;       // 目录恒 0
    std::int64_t 创建时间 = 0;
    std::int64_t 修改时间 = 0;
    std::int64_t 访问时间 = 0;
    std::uint32_t 属性 = 0;
    bool 是目录 = false;
    // 硬链接数（0 = 未知/该查询路径取不到）。USN 修改事件只有硬链接数 > 1 才需要
    // 枚举同源路径同步兄弟行；GetFileAttributesExW 路径不提供，保持 0。
    std::uint32_t 硬链接数 = 0;
};

// 读取基础文件信息；目标不存在/无权限返回 false。POSIX 用 stat（跟随符号链接），Windows 用
// GetFileAttributesExW。仅扫描/同步路径使用，不替代 Shell 属性库。
bool 读取基础文件信息(std::string_view 路径UTF8, 基础文件信息& 信息);

// 枚举与给定路径同源的硬链接完整路径（含自身）；仅当硬链接数 > 1 时填 列表，
// 单链接/非 NTFS/失败返回 false 且 列表 为空。Windows 走 FindFirstFileNameW；POSIX 无此概念恒 false。
bool 枚举文件硬链接路径(std::string_view 路径UTF8, std::vector<std::string>& 完整路径列表);

// 路径当前是否是卷挂载点（POSIX 比较自身与父目录 st_dev；Windows 认盘符根 "X:" / "X:\"）。
// 只用于“这个已登记根是卷根还是普通目录”的口径判断，不参与扫描遍历。
bool 路径是挂载点(std::string_view 路径UTF8);

// 按文件编号(FRN)查询基础信息（旧源 文件同步更新:193-246 文件属性查询类 /
// USN:1688 按ID打开文件）。USN 事件自带 FRN，无需拼路径：NTFS 直接读 MFT 文件记录，
// 其余情况走 OpenFileById + GetFileInformationByHandle。
// 返回 false 时调用方不会改走按路径查询：USN 新建/修改事件直接拒入库（不写脏值），
// 重命名保留旧行值。
//
// 每个盘符缓存一个卷句柄（\\.\X:），随同步启停 添加盘/移除盘——拔盘必须 移除盘，
// 否则重新插入同一盘符会复用已失效的句柄。句柄表由内部读写锁保护：查询持共享锁做 I/O
// （查询之间不互斥，同步风暴期不会被串成一条线），换句柄持独占锁。线程安全。
class 文件属性查询 {
public:
    文件属性查询();
    ~文件属性查询();
    文件属性查询(const 文件属性查询&) = delete;
    文件属性查询& operator=(const 文件属性查询&) = delete;

    bool 添加盘(char 盘符字母);   // 打开并缓存卷句柄；重复添加幂等返回 true
    void 移除盘(char 盘符字母);
    void 清空();

    // 成功填充 信息 并返回 true；失败返回 false（调用方按事件类型处置，不会改走按路径查询）。
    bool 查询(char 盘符字母, std::uint64_t 文件编号, 基础文件信息& 信息) const;

    // 按卷+文件编号枚举同源硬链接完整路径（含调用方已知的路径在内全部条目）。
    // USN 轨硬链接行共享文件编号，修改事件需据此同步其余兄弟行；仅多链接时调用。
    // 失败/卷未登记/文件已删返回 false 且不改 完整路径列表。
    bool 枚举硬链接路径(char 盘符字母, std::uint64_t 文件编号,
                        std::vector<std::string>& 完整路径列表) const;

    // 读 MFT 记录没成功的次数（不含"记录已删"这种正常结局），按盘计数，供 /stats 观察。
    std::uint64_t 读记录失败数(char 盘符字母) const;
    // 其中因"记录结构异常"回退按句柄查询的次数；长期为 0 就可以彻底去掉回退。
    std::uint64_t 结构异常回退数(char 盘符字母) const;

private:
    struct 实现;
    std::unique_ptr<实现> m_实现;
};

// MFT 记录：直接对应 $MFT 解析结果（提示词 7.2）。
struct MFT记录 {
    std::uint64_t 文件编号 = 0;   // 合并(序列号,记录号)
    std::uint64_t 父编号 = 0;
    std::uint32_t 属性 = 0;
    std::uint64_t 大小 = 0;       // 目录恒 0
    std::int64_t 创建时间 = 0;
    std::int64_t 修改时间 = 0;
    std::int64_t 访问时间 = 0;
    std::string 名称;             // UTF-8
    bool 是目录 = false;
    bool 已删除 = false;          // 记录 flags & 0x01
    bool 是扩展记录 = false;      // 硬链接溢出记录，调用方须改用主记录编号
};

enum class 变更类型 : std::uint8_t {
    新建 = 1,
    删除 = 2,
    修改 = 3,
    重命名 = 4,
    硬链接 = 5,
    // D-411：监听实现自己丢了事件（inotify IN_Q_OVERFLOW / FSEvents MustScanSubDirs 等），
    // 名称 = 需要重新对账的已登记根路径。**不是行级变化**：消费者必须把该根子树整体
    // 排队重扫（独立后台线程），不能按一条“修改”处理。除 POSIX 监听外没有实现会发它。
    需要重扫 = 6,
};

struct 变更事件 {
    变更类型 类型 = 变更类型::新建;
    char 盘符 = '\0';
    std::uint64_t 文件编号 = 0;
    std::uint64_t 父编号 = 0;
    std::uint64_t 会话 = 0;       // USN 会话
    std::uint64_t 编号 = 0;       // USN 编号
    std::string 名称;             // UTF-8（新建/重命名的新名）
    std::string 旧名称;           // UTF-8（重命名的旧名）
    std::uint32_t 属性 = 0;
};

// 变更监听的断点：USN 轨用 会话+编号；无续传能力的实现把 可续传 置 false。
struct 变更断点 {
    bool 可续传 = false;
    std::uint64_t 会话 = 0;
    std::uint64_t 编号 = 0;
};

// ============================================================================
// 1. 编码转换
// ============================================================================
class 编码转换 {
public:
    virtual ~编码转换() = default;
    // UTF-16LE -> UTF-8；返回写入目标的字节数（不含结尾 0）；目标以 '\0' 收尾。
    virtual std::size_t 宽转窄(const wchar_t* 源, std::size_t 源字符数, std::string& 目标) const = 0;
    // UTF-8 -> UTF-16LE；返回写入目标的字符数（不含结尾 0）；目标以 L'\0' 收尾。
    virtual std::size_t 窄转宽(std::string_view 源, std::wstring& 目标) const = 0;
};

// 系统本地代码页（ANSI）字节 → UTF-8（内容片段按 ACP 解析旧文本文件用，2026-12-17 自
// 查询/内容片段.cpp 下沉）。Windows：CP_ACP→UTF-16→UTF-8；POSIX：无系统 ANSI 口径，
// 按 Latin-1 单字节映射成 UTF-8（平台差异 D-091）。
bool 本地编码转UTF8(const char* 源, int 长度, std::string& 输出);

// 本地编码窗口起止位置的多字节边界对齐：Windows 按 CP_ACP 双字节字符前后校正；
// POSIX 无可变长本地编码，无操作。
void 本地编码对齐窗口(const char* 缓冲, std::int64_t 总长, std::int64_t 行首,
                    std::int64_t& 窗起, std::int64_t& 窗止) noexcept;

// 文本映射（旧源 Lua 五表里 f/db 文本访问器的可选末位 模式；Lua_API手册 §4/§5）：
//   1=小写 2=大写 3=半角 4=全角；其余值 = 原样。源/目标均 UTF-8。
// Windows：UTF-8 → UTF-16 → LCMapStringW(LOCALE_INVARIANT, LCMAP_LOWERCASE/UPPERCASE/HALFWIDTH/FULLWIDTH)。
// POSIX：大小写只折 ASCII；全/半角按 U+FF01..U+FF5E 与 U+3000 精确换算，其余码点原样
//        （POSIX 无 invariant casing 表；差异见 文档/待确认问题.md Q-014）。
// 模式 1=小写 2=大写 3=半角 4=全角；源为空返回真且目标清空。
bool 转换文本(std::string_view 源, int 模式, std::string &目标);

// ============================================================================
// 2. 路径语义
// ============================================================================
class 路径语义 {
public:
    virtual ~路径语义() = default;
    virtual bool 大小写敏感() const = 0;
    // 指定路径所在卷是否区分大小写；默认回退到全局口径（POSIX 可覆写为按卷判断）。
    virtual bool 路径大小写敏感(std::string_view 路径) const {
        (void)路径;
        return 大小写敏感();
    }
    virtual char 分隔符() const = 0;
    // 统一分隔符、折叠重复分隔符、去掉尾部（根路径除外）。不改变大小写。
    // X10（2026-12-07）：**只做分隔符规范化，不解析 "." / ".."**——`/a/../b` 与 `/b` 不会被
    // 判等。调用方要「词法等价」请自行用 std::filesystem::path::lexically_normal()
    // （同步\重扫对账.cpp 就是这么做的），不要把本接口当路径去重/比较的唯一口径。
    virtual std::string 规范化(std::string_view 路径) const = 0;
    // 盘符/卷根：Windows "C" -> "C:"；Linux "A"(槽位) -> "/" 或对应挂载点。
    virtual std::string 卷根(char 盘符) const = 0;
    virtual bool 是绝对路径(std::string_view 路径) const = 0;
    // 路径所属卷槽位；识别不了返回 '\0'。
    virtual char 取盘符(std::string_view 路径) const = 0;
};

// ============================================================================
// 3. 卷提供器（发现/类型/拔盘位图）
// ============================================================================
class 卷提供器 {
public:
    virtual ~卷提供器() = default;
    virtual std::vector<卷信息> 枚举卷() const = 0;
    // 位图：bit0='A' … bit25='Z'；拔盘检测每 3 秒位比对（提示词 7.3）。
    virtual std::uint32_t 取卷位图() const = 0;
    virtual bool 卷存在(char 盘符) const = 0;
};

// 单盘卷类型（2026-12-17 收口）：与 卷信息.类型 / xjs_drive_type 同值（2/3/4/5/6），
// 其余返回值保留平台原值（Windows=GetDriveType 的 0/1），POSIX 无盘符概念恒 0。
int 取盘符卷类型(char 盘符字母);

// 探测该盘卷句柄能否由当前权限打开（Windows 试开 \\.\X:，与 USN 读线程同权限口径；
// 非 Windows / 无 USN 概念恒 false）。供同步状态页"未起监听线程"时的权限不足判定。
bool 可打开卷句柄(char 盘符字母);

// ---- 同步监听辅助（2026-12-17 自 引擎/引擎对象_同步恢复.cpp 收口）----
// 该监听键是否目录级监听根（Windows 文件夹根；POSIX 所有监听根都是目录级）；
// 整卷键（"C:"）返回 false。
bool 监控键是目录(const std::string& 键);

// 两个监听键是否属于同一磁盘但监听方式冲突（卷根/USN 监听 与 目录/系统监听 互斥，
// 两者文件编号体系不同不能混用）；同盘多个目录监听彼此兼容；POSIX 恒 false。
bool 监听键模式冲突(const std::string& 已有键, const std::string& 新键);

// 该监听键是否需要卷级 USN 断点（Windows 非目录键；POSIX 无 USN 恒 false）。
bool 监控键需要盘符断点(const std::string& 键);

// 卷级 USN 断点是否仍有效：打开卷失败返回 true（不算覆盖，交由读线程按错误处理）；
// 查询 USN journal 失败返回 false（保守按断点失效处理）；POSIX 恒 true。
bool 卷USN断点有效(char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号);

// 从库内“盘符数组”读取到的监听键恢复判定（Windows=卷根/现存目录；POSIX=绝对路径/现存目录）。
enum class 恢复监听键结果 : std::uint8_t {
    忽略 = 0,   // 不是可恢复的监听键（不删记录）
    有效 = 1,   // 规范键 可用
    失效 = 2,   // 目录已不存在：调用方删掉该条失效记录
};
恢复监听键结果 恢复监听键判定(const std::string& 文本, std::string& 规范键);

// 加载后自动恢复同步的延迟毫秒：Windows 正式宿主 8000（对齐首屏后约 8 秒），
// 测试/探针进程及其它平台 0。
int 自动恢复同步延迟毫秒();

// 枚举本机默认应自动恢复监听的盘（Windows 固定盘+可移动盘，写成 "X:"）；
// 平台没有“默认整盘监听”语义（POSIX）时返回 false 且不改 盘符列表。
bool 枚举自动监听盘(std::vector<std::string>& 盘符列表);

// ============================================================================
// 3.1 盘变化监视器（卷到达/移除；事件驱动 + 位图对账）
//     平台实现只报“可能有变化”，盘符差异由平台层共用实现按 取卷位图 对账，
//     避免 Windows 卷接口到达早于盘符挂载、Linux uevent 只给内核设备名这类语义差。
// ============================================================================
enum class 卷变化类型 : std::uint8_t {
    到达 = 1,
    移除 = 2,
};

struct 卷变化事件 {
    卷变化类型 类型 = 卷变化类型::到达;
    char 盘符 = '\0';      // 大写字母；识别不了为 '\0'
    int 类型值 = 0;        // 卷类型 2/3/4/5/6，与 xjs_drive_type 同值；移除时可能为 0
    std::string 根路径;     // UTF-8；Windows "C:"（不带尾分隔符），POSIX 为挂载点；移除时为空
};

class 盘变化监视器 {
public:
    virtual ~盘变化监视器() = default;
    // 回调在本监视器自己的线程触发；实现内部只做对账，禁止在回调里扫描/等锁。
    virtual bool 启动(const std::function<void(const 卷变化事件&)>& 回调, std::string* 错误) = 0;
    virtual void 停止() = 0;
    virtual bool 正在运行() const = 0;
};

// ============================================================================
// 4. 目录遍历器（通用 FindFirstFile / readdir 口径）
// ============================================================================
class 目录遍历器 {
public:
    virtual ~目录遍历器() = default;
    // 回调收到 "." / ".." 之外的项；返回 false 提前结束。目录打不开返回 false。
    virtual bool 枚举(std::string_view 目录,
                      const std::function<bool(const 目录项&)>& 回调) = 0;
};

// ============================================================================
// 5. 卷快速索引器（NTFS $MFT 直读；非 NTFS 平台退化为全目录遍历）
// ============================================================================
class 卷快速索引器 {
public:
    virtual ~卷快速索引器() = default;
    virtual bool 可用(char 盘符) const = 0;
    // 整载=false 时按流式逐批回调（内存受限场景）。回调返回 false 提前中止。
    virtual bool 枚举(char 盘符,
                      const std::function<bool(const MFT记录&)>& 回调,
                      bool 整载 = true) = 0;
};

// ============================================================================
// 6. 变更监听器（NTFS=USN 可续传；其它=目录监视，无续传需全量重扫）
// ============================================================================
class 变更监听器 {
public:
    virtual ~变更监听器() = default;
    virtual bool 启动(char 盘符,
                      const 变更断点& 起始,
                      const std::function<bool(const 变更事件&)>& 回调,
                      std::string* 错误) = 0;

    // 目录级监听（POSIX 绝对路径；Windows 默认退回盘符启动，保持旧 ABI 语义）。
    virtual bool 启动路径(std::string_view 根路径,
                         const 变更断点& 起始,
                         const std::function<bool(const 变更事件&)>& 回调,
                         std::string* 错误) {
        (void)根路径;
        return 启动('\0', 起始, 回调, 错误);
    }

    virtual void 停止() = 0;
    virtual bool 正在运行() const = 0;
    virtual 变更断点 当前位置() const = 0;
};

// ============================================================================
// 7. 原子落盘器（同卷 .tmp -> 校验字节数 -> 落盘 -> 原子替换）
// ============================================================================
class 原子写出流 {
public:
    virtual ~原子写出流() = default;
    virtual bool 写(const void* 数据, std::size_t 字节数) = 0;
    // 校验实际写出字节数 -> 强制落盘 -> 原子替换正式文件；失败时删临时文件，正式文件保持原样。
    // 唯一例外：原子替换已成功、但「重命名本身是否持久化」确认失败（目录落盘失败）时，
    // 正式文件已是新内容、不会被回滚，返回假只表示未确认落盘，调用方可安全重试整次保存。
    virtual bool 提交(std::string* 错误) = 0;
    virtual void 放弃() = 0;
};

class 原子落盘器 {
public:
    virtual ~原子落盘器() = default;
    // 临时文件由实现自选（POSIX 用唯一名 + O_EXCL，避免被预置符号链接劫持），调用方不得假设其名字。
    virtual std::unique_ptr<原子写出流> 开始(const std::string& 目标路径, std::string* 错误) = 0;
};

// ============================================================================
// 8. 内存映射文件（加载不整读）
// ============================================================================
class 内存映射文件 {
public:
    virtual ~内存映射文件() = default;
    virtual bool 打开(const std::string& 路径, std::string* 错误) = 0;
    virtual const void* 数据() const = 0;
    virtual std::size_t 长度() const = 0;
    virtual void 关闭() = 0;
};

// ============================================================================
// 9. 大页分配器（统一内存层 `内存::申请大块 / 释放大块` 的薄封装）
//    各平台不再各写一套 VirtualAlloc / mmap，OS 原语只在 平台/内存.cpp 一处。
// ============================================================================
class 大页分配器 {
public:
    virtual ~大页分配器() = default;
    // 失败返回 nullptr。
    // 允许大页=假：只做普通提交/mmap（旧源 数据库:8700 对行区块明确传“假”，
    // 避免大页对齐造成大量额外内存浪费）；允许大页=真：先尝试大页，失败静默回退普通分配。
    virtual void* 分配(std::size_t 字节数, bool 允许大页 = true) = 0;
    // 释放必须带原始长度：POSIX 的 munmap 需要长度，Windows 侧忽略该参数。
    virtual void 释放(void* 指针, std::size_t 字节数) = 0;
    // 块内页归还/再提交（数据表整页回收用；语义见 内存::归还大块页 / 内存::提交大块页）。
    // 返回假 = 系统不支持/拒绝，调用方按"该页仍已提交"处理。
    virtual bool 归还页(void* 指针, std::size_t 字节数) = 0;
    virtual bool 提交页(void* 指针, std::size_t 字节数) = 0;
};

// ============================================================================
// 9.1 文件内容读取（旧源 文件句柄类.打开文件/取文件大小/读取全部数据 的跨平台收口）
//     收口点：数据库_取文件内容视图（文件读取限制在这里一律先判）。
// ============================================================================
// 只取盘上真实大小（不读数据）；假=不存在/是目录/无权限。
bool 取文件大小(const std::string& 路径, std::size_t& 字节数);
// 按偏移顺序读取文件（大库加载用）：直接用系统大块读取，要求精确读满字节数。
// 偏移/长度越界、短读或 IO 失败返回假；路径为 UTF-8。
class 随机读文件 {
public:
    virtual ~随机读文件() = default;
    virtual bool 打开(const std::string& 路径, std::string* 错误 = nullptr) = 0;
    virtual std::uint64_t 长度() const = 0;
    virtual bool 读取(std::uint64_t 偏移, void* 目标, std::size_t 字节数) = 0;
    virtual void 关闭() = 0;
};
std::unique_ptr<随机读文件> 创建随机读文件();
// 整份读入：只读打开 → 取盘上真实大小 → 超过 最大字节 就不读（返回假）→ 读全部字节。
// 目标 先清空；成功时长度为文件实际字节数，内容原样（UTF-8 不做任何转码）。
// 取消回调可为空；大文件读取循环内每块检查一次，返回假表示被取消。
bool 读取文件内容(const std::string& 路径, std::size_t 最大字节, std::string& 目标,
                  const std::function<bool()>& 取消 = {});

// 流式计算整文件 MD5（不受读取上限约束；旧源 数据库_取文件内容MD5 口径）。
// 取消回调可为空；返回假表示目录/打不开/读失败/被取消，摘要保持空。
bool 计算文件MD5(const std::string& 路径, std::string& 摘要大写,
                 const std::function<bool()>& 取消 = {});

// ============================================================================
// 10. 机器标识（硬件码绑定，失败返回哨兵 "?"）
// ============================================================================
std::string 取机器标识();

// ============================================================================
// 10.1 时区偏移（分钟；Bias 约定 UTC = 本地 + Bias，东八区 = -480）
// ============================================================================
// 旧源：数据转换:15/27（w_系统_取时区 的分钟口径）。只服务时间戳的存储口径，
// 不用于展示层时区换算；POSIX 取 tm_gmtoff 的相反数。
int 取时区偏移分钟();

// ============================================================================
// 11. 图标提供器
// ============================================================================
class 图标提供器 {
public:
    virtual ~图标提供器() = default;
    // 输出 PNG 字节；失败返回 false。
    virtual bool 取图标(std::string_view 路径, int 边长, std::vector<unsigned char>& PNG) = 0;
};

// ============================================================================
// 12. 用户活动评分器（Recent\\*.lnk 命中 +5）
// ============================================================================
class 用户活动评分器 {
public:
    virtual ~用户活动评分器() = default;
    virtual void 刷新() = 0;
    virtual bool 命中(std::string_view 完整路径) const = 0;
    // 最近访问列表里的真实目标路径（Windows 解析 Recent\*.lnk；POSIX 取 xbel href）。
    // 用于扫描结束后按旧源 快速访问类 口径给目标文件 +5 分。
    virtual std::vector<std::string> 取最近目标路径() const = 0;
};

// ============================================================================
// 13. 别名来源（用户 API / desktop.ini / EXE 产品名 / lnk）
// ============================================================================
class 别名来源 {
public:
    virtual ~别名来源() = default;
    // 按优先级返回候选别名（UTF-8）；无候选返回空数组。
    virtual std::vector<std::string> 取别名(std::string_view 完整路径) = 0;
    // desktop.ini 所在目录自身的文件夹别名（[.ShellClassInfo] LocalizedResourceName）。
    // 原版 枚举文件:1488-1510 与文件别名同源；默认空=平台不支持。
    virtual std::string 取目录别名(std::string_view desktop_ini路径) {
        (void)desktop_ini路径;
        return {};
    }
    // desktop.ini 被同步修改后，清掉按目录缓存的旧内容；默认实现无缓存。
    virtual void 清空缓存() {}
};

// ============================================================================
// 15. 工厂
// ============================================================================
class 崩溃捕获器 {
public:
    virtual ~崩溃捕获器() = default;
    // 回调签名与 ABI 的 xjs_ExceptionCallback 兼容：返回 1=已处理，0=放行。
    using 异常回调 = long long (*)(void* 异常信息);
    virtual void 启用(bool 启用内部保护, 异常回调 回调) = 0;
    virtual void 停用() = 0;
};

// ============================================================================
// 14.5 文件属性（Shell 属性系统；旧源 Lua搜索:6483-6733 meta 表专用）
// ============================================================================
// 与资源管理器「详细信息」同源。每次读取/枚举都真实打开磁盘文件并加载属性处理器，
// 慢且分配内存：只给 meta.get/meta.names 用，禁止逐文件热路径调用。
// Windows 为真实实现（propsys 动态加载，免链接 propsys.lib）；POSIX 无等价实现 → 返回假/空。
enum class 属性值类型 : std::uint8_t {
    无 = 0,     // 该属性不存在，或类型引擎用不上（CLSID/BLOB/SAFEARRAY）→ Lua nil
    布尔,
    整数,       // 含 VT_FILETIME（已换算 13 位 Unix 毫秒，与 f.mtime 同尺度）
    小数,
    文本,       // UTF-8
};

struct 属性值 {
    属性值类型 类型 = 属性值类型::无;
    bool 布尔值 = false;
    std::int64_t 整数值 = 0;
    double 小数值 = 0.0;
    std::string 文本值;
    bool 是多值 = false;             // VT_VECTOR：Lua 侧压成数组表（1 起，逐元素按各自类型）
    std::vector<属性值> 多值;         // 元素 类型 可能为 无（旧源对不支持元素压 nil 占位）
};

// key 为属性规范名（如 "System.Media.Duration"）；大小写不敏感由实现层处理。
// 返回 false = 目标无效/打开失败/无此属性（Lua 侧统一 nil）。
bool 读取文件属性(std::string_view 路径UTF8, std::string_view 键名, 属性值& 值);

// 列出该文件属性库当前提供的全部属性规范名（UTF-8）。返回 false = 目标无效/打开失败（Lua 侧空表）。
bool 枚举文件属性名(std::string_view 路径UTF8, std::vector<std::string>& 键名);

// ============================================================================
// 工厂：由 平台/<系统>/平台_注册.cpp 提供唯一实现
// ============================================================================
std::unique_ptr<编码转换> 创建编码转换();
std::unique_ptr<路径语义> 创建路径语义();
std::unique_ptr<卷提供器> 创建卷提供器();
std::unique_ptr<目录遍历器> 创建目录遍历器();
std::unique_ptr<卷快速索引器> 创建卷快速索引器();
std::unique_ptr<变更监听器> 创建变更监听器();
// 盘变化监视器：平台根目录 平台/盘变化.cpp 提供唯一实现（平台子目录只供信号源）。
std::unique_ptr<盘变化监视器> 创建盘变化监视器();
std::unique_ptr<原子落盘器> 创建原子落盘器();
std::unique_ptr<内存映射文件> 创建内存映射文件();
std::unique_ptr<大页分配器> 创建大页分配器();
std::unique_ptr<图标提供器> 创建图标提供器();
std::size_t 取图标提供器缓存内存();
std::unique_ptr<用户活动评分器> 创建用户活动评分器();
std::unique_ptr<别名来源> 创建别名来源();
std::unique_ptr<崩溃捕获器> 创建崩溃捕获器();

// 路径分隔符：只在平台层收口 OS 差异，业务代码不再写死 '\\' 或 '/'。
// POSIX 根为 "/"，Windows 根为 "C:\\"；调用方仍以路径语义做根判断。
constexpr char 路径分隔符() noexcept {
#ifdef _WIN32
    return '\\';
#else
    return '/';
#endif
}

// 当前平台是否有盘符概念（Windows true；POSIX false）。
constexpr bool 平台有盘符() noexcept { return 路径分隔符() == '\\'; }

// 文件系统路径是否默认大小写不敏感（Windows true；POSIX 按原实现走精确比较）。
constexpr bool 默认路径大小写不敏感() noexcept { return 路径分隔符() == '\\'; }

// 单字符是否本平台路径分隔符。POSIX 下 '\' 是合法文件名字符，不能当分隔符；
// Windows 下 '/' 与 '\' 都接受（读 Windows 库/用户粘贴的路径两种写法都可能出现）。
constexpr bool 是路径分隔符(char 字符) noexcept {
#ifdef _WIN32
    return 字符 == '/' || 字符 == '\\';
#else
    return 字符 == '/';
#endif
}

// 路径是否 Windows 形态（盘符 `C:` 或 UNC `\\...`）：Windows 上恒 true；
// POSIX 下只有这两类才可能是读 Windows 库得到的路径，仍按双分隔符处理。
// 原生 POSIX 路径的 '\' 是合法文件名字符，不能当分隔符。
inline bool 是Windows形路径(std::string_view 路径) noexcept {
#ifdef _WIN32
    (void)路径;
    return true;
#else
    if (路径.size() >= 2 && 路径[1] == ':') {
        const char 首 = 路径[0];
        if ((首 >= 'A' && 首 <= 'Z') || (首 >= 'a' && 首 <= 'z')) return true;
    }
    return 路径.size() >= 2 && 路径[0] == '\\' && 路径[1] == '\\';
#endif
}

// 文本是否呈路径形态（查询“含路径条件”判定）：
// Windows 看首个 UTF-8 码点之后是否紧跟 ":\"；POSIX 含 '/' 或 Windows 形路径。
inline bool 文本含路径形态(std::string_view 内容) noexcept {
#ifdef _WIN32
    if (内容.size() < 3) return false;
    std::size_t 首长 = 1;
    const unsigned char 首 = static_cast<unsigned char>(内容[0]);
    if ((首 & 0xE0u) == 0xC0u) {
        首长 = 2;
    } else if ((首 & 0xF0u) == 0xE0u) {
        首长 = 3;
    } else if ((首 & 0xF8u) == 0xF0u) {
        首长 = 4;
    }
    return 内容.size() >= 首长 + 2 && 内容[首长] == ':' && 内容[首长 + 1] == '\\';
#else
    if (内容.find('/') != std::string_view::npos) return true;
    return 内容.size() >= 3 && 是Windows形路径(内容);
#endif
}

// 按路径形态判断单字符是否分隔符：Windows 形路径接受 '/' 与 '\'，
// 原生 POSIX 路径只接受本机分隔符。
inline bool 是路径分隔符(std::string_view 路径, char 字符) noexcept {
    if (是Windows形路径(路径)) return 字符 == '/' || 字符 == '\\';
    return 是路径分隔符(字符);
}

// 按路径形态取分隔符字符集（可直接给 string_view::find_last_of / find_last_not_of）。
inline const char* 路径分隔符字符集(std::string_view 路径) noexcept {
    return 是Windows形路径(路径) ? "\\/" : "/";
}

// 最后一个本平台路径分隔符的位置；没有返回 std::string_view::npos。
// 按路径形态判断：POSIX 下 Windows 形路径里的 '\' 仍算分隔符。
inline std::size_t 最后一个路径分隔符(std::string_view 路径) noexcept {
    for (std::size_t i = 路径.size(); i > 0; --i) {
        if (是路径分隔符(路径, 路径[i - 1])) return i - 1;
    }
    return std::string_view::npos;
}


// 拼接路径：业务代码拼文件路径一律走这里，不手写 base + "/" + name。
// - 基路径尾部已有可识别分隔符时不重复加；
// - Windows 形路径（盘符 / UNC）及其后代固定用 '\\'，与 Windows 库同构；Linux 读 Windows 库时也不改写；
// - 其余根用平台分隔符（Windows '\\'，POSIX '/'）。POSIX 下 '\' 是合法文件名字符，
//   不能当分隔符（`dir\` 必须拼成 `dir\/a`）。
inline std::string 拼接路径(std::string_view 基, std::string_view 尾) {
    if (基.empty()) {
        return std::string(尾);
    }
    if (尾.empty()) {
        return std::string(基);
    }
    std::string 结果(基);
    const char 末 = 结果.back();
    const bool windows形 = 是Windows形路径(结果);
    if (windows形) {
        if (末 != '/' && 末 != '\\') 结果.push_back('\\');
    } else {
        if (!是路径分隔符(末)) 结果.push_back(路径分隔符());
    }
    结果.append(尾);
    return 结果;
}

// 当前平台名（诊断/日志用，不参与业务分支）："Windows" / "Linux" / "macOS"
std::string_view 平台名();

// ============================================================================
// 15.1 系统文件关联后缀（2026-12-17 自 工具/系统关联后缀.cpp 下沉）
// Windows：读 HKCR（64/32 视图合并）判定已关联后缀；POSIX：无系统关联后缀表，恒返回空。
// ============================================================================
std::vector<std::string> 枚举系统已关联后缀();

// ---- 同步监听键规范化/分类（2026-12-17 自 接口/实现_同步.cpp 收口）----
// Windows：盘符字母 → "X:"；POSIX：只接受根 '/'。
bool 规范盘符键(char 盘符, std::string& 输出);
// Windows：卷根规范成 "C:"，文件夹根规范成绝对路径并去尾部分隔符；
// POSIX：只接受绝对路径并去尾部多余 '/'。
bool 规范监控路径(const char* 路径, std::string& 输出);
// 关闭自动同步后重开时是否需要标“待补齐”（目录/非固定盘/POSIX 恒 true）。
bool 路径需要补齐(const std::string& 键);
// 监听键卷类型：Windows 仅 "X:" 形态查 取盘符卷类型，其余 0；POSIX 恒 3（固定盘口径）。
int 监听键卷类型(const std::string& 键);

// ---- 同步/权限/卷探测平台原语（2026-12-17 自 引擎对象_分区同步.cpp 收口）----
// 当前进程是否拥有管理员权限（Windows=Administrators 组令牌；POSIX 恒 false）。
bool 进程是管理员();
// 当前进程令牌是否已提权（Windows 只读 TokenElevation，不改令牌；POSIX 恒 false）。
bool 进程已提权();
// 时间戳转本地时间（Windows localtime_s；POSIX localtime_r）；失败返回 false。
bool 本地时间(const std::time_t* 秒, std::tm& 输出);
// 读取环境变量：存在返回 true 并写 值；不存在返回 false。
bool 读取环境变量(const char* 名称, std::string& 值);
// 别名展开用的系统盘标识：Windows SystemDrive 或 "C:"；POSIX "/"。
std::string 系统盘别名值();
// 当前用户名：Windows USERNAME；POSIX USER。
std::string 当前用户名();
// 扫描空参数时的默认根列表：Windows 固定/可移动盘根；POSIX {"/"}。
std::vector<std::string> 枚举默认扫描根();
// 各平台默认文件筛选后缀预设与系统目录黑名单数据（业务层只读取，不写 OS 宏）。
std::string_view 默认快捷方式后缀预设();
std::string_view 默认程序后缀预设();
std::string_view 默认压缩包后缀预设();
struct 默认黑名单组 {
    std::string_view 通配符;
    std::string_view 说明;
};
std::vector<默认黑名单组> 平台默认黑名单组();
// 该盘能否建立 USN 监听：卷可打开（不要求提权）+ 文件系统为 NTFS；POSIX 恒 false。
bool 卷支持USN(char 盘符字母);
// 当前卷存在位图：bit0='A'…bit25='Z'（Windows=GetLogicalDrives，POSIX=卷提供器按挂载映射）。
std::uint32_t 取卷存在位图();
// 监听键是否属于指定盘符（大写字母）：Windows 按 "X:" 前缀；POSIX 根路径非空时按路径前缀。
bool 监听键同卷(const std::string& 键, char 大写字母, const std::string& 根路径);
// 卷级同步是否以 USN 为主（Windows true；POSIX false → 目录监听/启动即备重扫对账）。
bool 平台使用USN同步();
// 该盘文件系统是否 NTFS（Windows 查 GetVolumeInformationW 首字母 N；POSIX false）。
bool 卷是NTFS(char 盘符字母);
// 规范“文件夹监听根”：Windows 仅接受规范化后的文件夹目录（拒绝卷根）；POSIX 只收绝对路径。
bool 规范文件夹监听根(const std::string& 原始路径, std::string& 规范路径);

// ---- 应用包/应用别名平台原语（2026-12-17 自 引擎/别名维护.cpp 与 扫描_路径入库.cpp 收口）----
// 该平台是否把 .app/.desktop 等应用项纳入别名刷新（Windows false；POSIX true）。
constexpr bool 平台有应用别名刷新() noexcept { return !平台有盘符(); }
// 该平台是否按 Finder 包目录语义把 .app/.framework 等目录当叶子项（仅 macOS true）。
constexpr bool 平台有应用包目录() noexcept {
#if defined(__APPLE__)
    return true;
#else
    return false;
#endif
}
// 目录名是否属于本平台的应用包（macOS 按 Finder 包后缀表；其余 false）。
bool 是应用包目录名(std::string_view 名称);
// 文件名是否本平台应用项（macOS .app；Linux .desktop；Windows false；后缀不区分大小写）。
bool 是应用文件名(std::string_view 文件名);

// ============================================================================
// 16. 进程内存（诊断用：内存明细报告要和系统"实际占用"对账）
//   - 专用字节 = 进程已提交的私有内存（Windows PrivateUsage / Linux VmData / macOS 同 resident）
//   - 工作集   = 当前驻留物理内存（Windows WorkingSetSize / Linux VmRSS / macOS resident_size）
// 取不到时各项为 0（调用方按"未提供"处理，不得当成 0 参与差额计算）。
// ============================================================================
struct 进程内存 {
    std::size_t 专用字节 = 0;
    std::size_t 工作集字节 = 0;
};
进程内存 取进程内存占用() noexcept;

}  // namespace 迅捷搜::平台
