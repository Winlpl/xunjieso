#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <string_view>

namespace mft
{
// =========================================================================================
// 基础类型定义
// =========================================================================================

/// @brief 文件标识符类型（64位：高16位序列号 + 低48位记录号）
using FILEID = std::int64_t;

/// @brief 描述非驻留属性（如大文件的 $DATA）在磁盘上的物理簇映射
/// @details 这是一个运行列表（Run List）条目，用于定位文件内容在磁盘上的实际位置
struct Run
{
    std::uint64_t lcn = 0;         ///< 逻辑簇号 (Logical Cluster Number)：起始簇的磁盘绝对地址
    std::uint64_t lenClusters = 0; ///< 长度：该片段占用的连续簇数量
    bool sparse = false;           ///< 是否为稀疏簇 (Sparse)：即文件空洞，不占用实际磁盘空间
};

// =========================================================================================
// 配置与选项
// =========================================================================================

/// @brief MFT 枚举选项配置
struct EnumerateOptions
{
    /// @brief 内存加载策略
    /// @details 
    /// - true:  一次性将整个 MFT 加载到内存。速度最快，适合 MFT 不大（<几GB）的场景。
    /// - false: 流式分块读取。内存占用极低（由 streamBufferBytes 控制），适合超大卷或内存受限环境。
    bool loadWholeMftToMemory = true;

    /// @brief 是否跳过标记为"已删除"的文件记录
    bool skipDeletedFiles = false;

    /// @brief 是否按 $MFT 的 $BITMAP 属性跳过整段空闲的 MFT 记录(整段不读盘、不解析)
    /// @details 枚举开始前先读取 $MFT(记录 0)的 $BITMAP 属性(0xB0, 位 i = 记录 i 是否
    ///          已分配; 注意这不是 6 号记录的 $Bitmap 文件——那是"簇"分配位图, 与记录
    ///          号无关)中覆盖全部记录位的前缀字节, 把连续空闲(位=0, 即已删除/未分配)
    ///          且长度 >= skipFreeMinRecords 的记录段整段跳过——空闲记录在解析时本来
    ///          就会被丢弃, 唯一的代价是白读这些磁盘字节。
    ///          位图未覆盖到的记录一律按"在用"处理(保守, 不漏文件); 每个待跳段还会
    ///          抽样一条记录验证其"在用"标志, 位图与记录头冲突时整批放弃回退全量读取;
    ///          位图读取/解析失败同样自动回退, 绝不因优化失败而漏文件。
    ///          注意: 遍历开始后新建并复用了空闲记录的文件可能落在被跳过的段里,
    ///          需由实时 USN 同步兜底; 要求绝对完整快照时关闭本项。
    bool skipFreeRecords = false;

    /// @brief 触发整段跳过的最小连续空闲记录数
    /// @details 过小会把顺序读切碎、反而变慢; 内部下限为 8(一个位图字节)。
    std::uint32_t skipFreeMinRecords = 256;

    /// @brief 顺序读 $MFT 的并发在飞读取数(读盘与解析重叠的流水线深度)
    /// @details 1 = 退化为"读完一块解析一块"的同步模式; >=2 时磁盘读第 N 块的同时 CPU
    ///          解析第 N-1 块, 总耗时趋近 max(读盘, 解析) 而不是二者之和。
    ///          NVMe 实测 4 比 2 再快 9~16%(16MB 缓冲预算), 默认 4。
    int readsInFlight = 4;

    /// @brief 顺序读 $MFT 是否绕过系统文件缓存(FILE_FLAG_NO_BUFFERING 直读)
    /// @details 免掉缓存管理器的一次整块内存拷贝, 也不把别的进程正在用的热文件挤出缓存。
    ///          无缓冲要求读取偏移/长度/缓冲地址都按扇区对齐: 读取计划按记录边界对齐、
    ///          缓冲按 4096 对齐分配, 这里只需记录尺寸是扇区整数倍——不满足(罕见几何)
    ///          或句柄打开失败时自动退回缓冲读, 不影响正确性。
    bool unbufferedRead = true;

    /// @brief 是否解析非驻留 $DATA 属性的运行列表 (Data Runs)
    /// @details 开启后，MftAttributeInfo::dataRuns 将包含文件碎片的物理位置信息。
    bool includeDataRuns = false;

    /// @brief 是否把扩展记录里的 $DATA 大小合并回基记录
    /// @details true: 基记录回调前补齐扩展记录中的匿名 $DATA 大小；false: 只回调主记录
    ///          自带的 $DATA，扩展记录的大小由调用方顺序扫描时按 BaseFileRecord 归并。
    ///          关闭后 MftRecordInfo::hasUnnamedData 只表示主记录是否带 $DATA，调用方
    ///          必须依赖扩展记录的 hasUnnamedData 才能区分「0 字节」与「大小未知」。
    bool mergeExtensionDataSizeForFiles = true;

    /// @brief 是否把扩展记录里的 $FILE_NAME 合并回基记录
    /// @details true: 基记录回调时已带齐主记录+扩展记录的全部文件名，调用方可直接入库；
    ///          false: 只为基记录补齐扩展记录里的 $DATA 大小，文件名由调用方在顺序扫描时
    ///          收集扩展记录并自行按 BaseFileRecord 归并。目录仍会合并扩展文件名，
    ///          因为目录扩展记录不能作为普通硬链接行入库。
    bool mergeExtensionNamesForFiles = true;

    /// @brief 是否在 MFT 层合并「没有可用主文件名」的目录扩展记录
    /// @details 仅当 mergeExtensionNamesForFiles=false 时生效。false 表示目录扩展名也交给
    ///          索引层：基目录已有可用名时跳过扩展名；基目录无可用名时由扩展目录行补建。
    bool mergeExtensionNamesForDirectories = true;

    /// @brief 是否捕获原始 MFT 记录数据
    /// @details 开启后，MftRecordInfo::rawRecordBytes 将包含完整的 1KB/4KB 原始记录字节。
    bool captureRawRecord = false;

    /// @brief 流式读取缓冲区大小 (字节)
    /// @note 仅当 loadWholeMftToMemory = false 时生效。建议 >= 16MB 以保证顺序 I/O 性能。
    std::uint32_t streamBufferBytes = 16u * 1024u * 1024u;

    /// @brief 枚举统计信息结构体
    struct EnumerateStats
    {
        // =========================================================================
        // 基础统计字段
        // =========================================================================
        
        std::uint64_t recordsTotal = 0;    ///< 处理的 MFT 记录总数
        std::uint64_t recordCapacity = 0;  ///< 记录容量 = $MFT 已分配字节 / 记录大小(即回调 totalFiles)
        std::uint64_t usaFixupFailed = 0;  ///< USA (Update Sequence Array) 修复失败数（通常表示扇区损坏）
        std::uint64_t parseFailed = 0;     ///< 结构解析失败数（例如签名不匹配）
        std::uint64_t callbackStopped = 0; ///< 用户回调返回 false 导致的中止次数
        
        // =========================================================================
        // 扩展统计字段 - 用于诊断文件遗漏问题
        // =========================================================================
        
        /// @brief MFT 数据读取失败次数
        std::uint64_t mftReadFailed = 0;
        
        /// @brief 批量 USA Fixup 失败次数（触发逐条回退处理）
        std::uint64_t batchFixupFailed = 0;
        
        /// @brief 跳过的已删除记录数（仅当 skipDeletedFiles=true 时统计）
        std::uint64_t deletedSkipped = 0;

        /// @brief 按 $Bitmap 跳过的空闲记录数（仅当 skipFreeRecords=true 时统计; 这些记录不计入 recordsTotal）
        std::uint64_t freeRecordsSkipped = 0;

        /// @brief 跳过的空闲段数量（位图构建时确定; 0 表示未启用或没有可跳的段）
        std::uint64_t freeSkipRanges = 0;

        /// @brief $Bitmap 位图读取/解析失败次数（失败时自动回退全量读取, 不影响正确性）
        std::uint64_t bitmapReadFailed = 0;
        
        /// @brief 无效签名的记录数（签名不为 'FILE'/'ELIF'）
        std::uint64_t invalidSignature = 0;
        
        // -------------------------------------------------------------------------
        // 属性列表 (Attribute List) 相关统计
        // -------------------------------------------------------------------------
        
        /// @brief 非驻留属性列表 ($ATTRIBUTE_LIST) 读取失败次数
        /// @details 失败时，扩展记录中的属性将丢失，可能导致文件名或大小信息缺失
        std::uint64_t attrListReadFailed = 0;
        
        /// @brief 无效的属性列表（偏移/长度超出边界）
        std::uint64_t attrListInvalid = 0;
        
        /// @brief 属性列表读取失败的文件记录数
        /// @note 一个文件可能有多个属性列表，此字段统计受影响的文件数而非属性数
        std::uint64_t recordsWithFailedAttrList = 0;
        
        // -------------------------------------------------------------------------
        // 扩展记录 (Extension Record) 相关统计
        // -------------------------------------------------------------------------
        
        /// @brief 扩展记录读取失败次数
        std::uint64_t extRecordReadFailed = 0;
        
        /// @brief 扩展记录 USA Fixup 失败次数
        std::uint64_t extRecordFixupFailed = 0;
        
        /// @brief 扩展记录签名无效次数
        std::uint64_t extRecordInvalidSig = 0;
        
        /// @brief 扩展属性未找到次数（属性 ID 不匹配）
        std::uint64_t extAttrNotFound = 0;
        
        /// @brief 无效的扩展记录引用次数
        /// @details 包括：引用为 0（指向 $MFT 自身）、引用超出 MFT 范围
        std::uint64_t invalidExtRecordRef = 0;
        
        // -------------------------------------------------------------------------
        // 特殊属性处理统计
        // -------------------------------------------------------------------------
        
        /// @brief 跳过的分段属性 (Fragmented Attribute) 数量
        /// @details 当属性列表条目的 LowestVcn != 0 时，表示该属性跨多个记录分段存储
        ///          当前版本暂不支持此类属性，跳过并统计
        std::uint64_t fragmentedAttrSkipped = 0;
        
        // =========================================================================
        // 辅助方法
        // =========================================================================
        
        /// @brief 检查是否存在可能导致文件遗漏的错误
        /// @return true 表示存在问题，建议检查日志
        bool hasPotentialDataLoss() const {
            return attrListReadFailed > 0 
                || recordsWithFailedAttrList > 0
                || extRecordReadFailed > 0 
                || extRecordFixupFailed > 0
                || extRecordInvalidSig > 0
                || invalidExtRecordRef > 0;
        }
        
        /// @brief 获取扩展记录处理失败的属性总数
        /// @details 用于评估可能丢失的属性数量
        std::uint64_t totalExtensionFailures() const {
            return extRecordReadFailed + extRecordFixupFailed + extRecordInvalidSig + extAttrNotFound;
        }
        
        /// @brief 重置所有统计值
        void reset() {
            recordsTotal = 0;
            recordCapacity = 0;
            usaFixupFailed = 0;
            parseFailed = 0;
            callbackStopped = 0;
            mftReadFailed = 0;
            batchFixupFailed = 0;
            deletedSkipped = 0;
            freeRecordsSkipped = 0;
            freeSkipRanges = 0;
            bitmapReadFailed = 0;
            invalidSignature = 0;
            attrListReadFailed = 0;
            attrListInvalid = 0;
            recordsWithFailedAttrList = 0;
            extRecordReadFailed = 0;
            extRecordFixupFailed = 0;
            extRecordInvalidSig = 0;
            extAttrNotFound = 0;
            invalidExtRecordRef = 0;
            fragmentedAttrSkipped = 0;
        }
    };

    /// @brief 统计信息输出指针 (可选)
    /// @details 如果非空，函数执行完毕后将填充统计数据。
    EnumerateStats* stats = nullptr;
};

// =========================================================================================
// 属性信息结构体
// =========================================================================================

/// @brief MFT 属性摘要信息
/// @details 仅描述属性头信息与大小，不包含属性对应的数据流内容（除非是 Resident 属性且很小）。
struct MftAttributeInfo
{
    /// @brief 该属性所属的 MFT 记录号
    /// @details 当文件因属性过多而使用 ATTRIBUTE_LIST 分散到多个扩展记录时，此字段指向实际存储该属性的记录。
    std::uint64_t sourceRecordNumber = 0;

    // -------------------------------------------------------------------------------------
    // 标准属性头 (ATTR_HEADER_COMMON) 字段
    // -------------------------------------------------------------------------------------

    std::uint32_t type = 0;        ///< 属性类型 (e.g., 0x10=$STANDARD_INFORMATION, 0x30=$FILE_NAME, 0x80=$DATA)
    std::uint32_t length = 0;      ///< 属性在记录内的总长度（字节）
    std::uint16_t attributeId = 0; ///< 属性实例 ID (区分同类型的不同属性)
    
    /// @brief 是否为非驻留属性 (Non-Resident)
    /// - false: 数据小，直接存储在 MFT 记录中
    /// - true:  数据大，存储在磁盘簇中，通过 RunList 索引
    bool nonResident = false;

    std::uint8_t nameLength = 0;   ///< 属性名长度（字符数）
    std::uint16_t nameOffset = 0;  ///< 属性名偏移（相对于属性起始位置）
    std::uint16_t flags = 0;       ///< 属性标志 (e.g., Compressed, Encrypted, Sparse)

    /// @brief 属性名 (可选)
    /// @details 只有命名流 (ADS) 或特定系统属性才有名字。例如 "StreamName:$DATA"。
    /// @note 使用 std::wstring 避免拷贝开销（如果底层支持 view，此处仍为 string 以保证生命周期安全）。
    std::wstring name;

    // -------------------------------------------------------------------------------------
    // 驻留/非驻留 特有字段
    // -------------------------------------------------------------------------------------

    // [Resident Only]
    std::uint32_t residentValueLength = 0; ///< 驻留数据值的长度
    std::uint16_t residentValueOffset = 0; ///< 驻留数据值的偏移

    // [Non-Resident Only]
    std::uint64_t lowestVcn = 0;   ///< 起始虚拟簇号 (Virtual Cluster Number)
    std::uint64_t highestVcn = 0;  ///< 结束虚拟簇号
    std::uint16_t runListOffset = 0; ///< RunList 在属性中的偏移
    std::uint16_t compressionUnit = 0; ///< 压缩单元大小 (2^N 簇)，0 表示未压缩

    // -------------------------------------------------------------------------------------
    // 尺寸信息
    // -------------------------------------------------------------------------------------

    /// @brief 数据的逻辑大小 (Logical Size)
    /// @details Resident: 等于 residentValueLength; Non-Resident: 等于文件实际大小
    std::uint64_t dataSize = 0;

    /// @brief 占用磁盘物理空间大小 (Allocated Size)
    /// @details 包含簇对齐后的填充，如果是稀疏文件则可能小于 dataSize
    std::uint64_t allocatedSize = 0;

    /// @brief 已初始化大小 (Initialized Size)
    /// @details 也就是 Valid Data Length (VDL)，通常等于 dataSize
    std::uint64_t initializedSize = 0;

    /// @brief 数据运行列表 (Data Runs)
    /// @details 仅当 nonResident==true 且 includeDataRuns==true 时有效。
    std::vector<Run> dataRuns;
};

/// @brief $FILE_NAME 属性包含的详细信息
/// @note 一个文件可能有多个 $FILE_NAME 属性（例如：长文件名 + 8.3 短文件名，或硬链接）。
struct MftFileNameInfo
{
    /// @brief 父目录的文件引用 (File Reference)
    /// @details 高 16 位为序列号，低 48 位为记录号
    std::uint64_t parentFileReference = 0;

    /// @brief 文件名命名空间
    /// - 0x00: POSIX (大小写敏感)
    /// - 0x01: Win32
    /// - 0x02: DOS (8.3 格式)
    /// - 0x03: Win32 & DOS
    std::uint8_t nameSpace = 0;

    std::uint32_t fileAttributes = 0; ///< 文件属性 (ReadOnly, Hidden, System 等，仅供参考，以 StdInfo 为准)
    
    std::uint64_t realSize = 0;       ///< 逻辑文件大小
    std::uint64_t allocatedSize = 0;  ///< 物理占用大小

    // 时间戳 (Windows FILETIME 格式: 100ns intervals since 1601-01-01 UTC)
    std::uint64_t creationTime = 0;   ///< 创建时间
    std::uint64_t changeTime = 0;     ///< MFT 记录修改时间
    std::uint64_t lastWriteTime = 0;  ///< 内容最后写入时间
    std::uint64_t lastAccessTime = 0; ///< 最后访问时间

    std::wstring name; ///< 文件名 (不含路径)
};

// =========================================================================================
// 记录详细信息结构体
// =========================================================================================

/// @brief MFT 文件记录完整元数据
/// @details 聚合了 Base Record 和所有 Extension Records 的信息，提供文件视角的完整视图。
struct MftRecordInfo
{
    // -------------------------------------------------------------------------------------
    // 记录定位与基础信息
    // -------------------------------------------------------------------------------------

    std::uint64_t recordNumber = 0;    ///< 记录索引号 (Index)
    std::uint16_t sequenceNumber = 0;  ///< 序列号 (Sequence Number)，用于检测复用
    FILEID fileId = 0;                 ///< 完整文件标识符 (Seq << 48 | Index)

    bool isExtensionRecord = false;    ///< 是否为扩展记录 (BaseFileRecord != 0)
    std::uint64_t baseFileRecord = 0;  ///< 如果是扩展记录，指向主记录的引用

    // -------------------------------------------------------------------------------------
    // 原始头部字段 (FILE_RECORD_HEADER)
    // -------------------------------------------------------------------------------------
    
    std::uint32_t signature = 0;       ///< 签名 ('FILE' / 'ELIF')
    std::uint16_t fixupOffset = 0;     ///< USA 偏移
    std::uint16_t fixupCount = 0;      ///< USA 数量
    std::uint64_t lsn = 0;             ///< 日志序列号 ($LogFile LSN)
    std::uint16_t hardLinkCount = 0;   ///< 硬链接计数
    std::uint16_t firstAttributeOffset = 0; ///< 第一个属性偏移
    std::uint16_t flags = 0;           ///< 原始标志位
    std::uint32_t usedSize = 0;        ///< 记录实际使用大小
    std::uint32_t allocatedSize = 0;   ///< 记录分配大小 (通常 1024)
    std::uint16_t nextAttributeId = 0; ///< 下一个可用属性 ID
    std::uint32_t recordNumberInHeader = 0; ///< 头部记录的 Self Index (通常应等于 recordNumber)

    // -------------------------------------------------------------------------------------
    // 状态标志
    // -------------------------------------------------------------------------------------
    
    bool inUse = false;       ///< 标志位 0x0001 (FileRecordFlagInUse)
    bool isDirectory = false; ///< 标志位 0x0002 (FileRecordFlagDirectory)

    /// @brief 记录是否有效且是主记录
    /// @return true = 是主记录(Base Record)且处于 InUse 状态
    /// @return false = 已删除，或者是扩展记录
    bool isValid = false;

    // -------------------------------------------------------------------------------------
    // 可选：文件存在性验证 (OpenFileById)
    // -------------------------------------------------------------------------------------

    bool openByIdAttempted = false;     ///< 是否尝试过 ID 打开测试
    bool openByIdOk = false;            ///< ID 打开测试是否成功 (确认文件未被覆盖)
    std::uint32_t openByIdWin32Error = 0; ///< 失败时的错误码

    // -------------------------------------------------------------------------------------
    // 聚合属性信息
    // -------------------------------------------------------------------------------------

    // $STANDARD_INFORMATION 属性摘要
    bool hasStandardInformation = false;
    std::uint64_t siCreationTime = 0;
    std::uint64_t siLastWriteTime = 0;
    std::uint64_t siLastAccessTime = 0;
    std::uint32_t siFileAttributes = 0;

    // 聚合的时间戳信息 (优先取自 Win32 命名空间的 $FILE_NAME，否则回退到 StdInfo)
    std::uint64_t creationTime = 0;
    std::uint64_t lastWriteTime = 0;
    std::uint64_t lastAccessTime = 0;
    std::uint64_t changeTime = 0;

    std::uint64_t lastWriteTime2 = 0; ///< 备用时间戳，用于对比分析

    /// @brief 文件名列表
    /// @details 包含所有解析出的 $FILE_NAME 属性 (如 Long Name, Short Name, Hard Links)
    std::vector<MftFileNameInfo> fileNames;

    // 主数据流 ($DATA, Unnamed) 信息
    bool hasUnnamedData = false;
    std::uint64_t unnamedDataSize = 0; ///< 文件实际大小

    /// @brief 所有属性的摘要列表
    std::vector<MftAttributeInfo> attributes;

    /// @brief 原始记录数据
    /// @details 仅当 captureRawRecord == true 时填充
    std::vector<std::uint8_t> rawRecordBytes;
};

// =========================================================================================
// API 接口定义
// =========================================================================================

/// @brief MFT 枚举回调函数原型
/// @param userCtx 用户上下文指针
/// @param info 当前解析出的 MFT 记录信息
/// @param currentIndex 当前处理的记录索引
/// @param totalFiles 卷上的总记录数估计
/// @return true: 继续枚举; false: 停止枚举
using EnumMftCallbackExFn = bool(__stdcall *)(void* userCtx, const MftRecordInfo& info, int currentIndex, int totalFiles);

/// @brief 高性能 NTFS MFT 枚举函数
/// @details 直接读取卷设备，绕过文件系统 API，极速遍历所有文件（包括隐藏、系统、已删除文件）。
/// @param driveLetter 目标盘符 (例如 L'C')
/// @param userCtx 用户上下文，将传递给回调函数
/// @param callback 处理每条记录的回调函数
/// @param opt 枚举配置选项
/// @return true: 成功完成; false: 初始化失败或发生 I/O 错误
bool EnumerateNtfsMftEx(wchar_t driveLetter, void* userCtx, EnumMftCallbackExFn callback, const EnumerateOptions& opt = {});

/// @brief 取最近一次 EnumerateNtfsMftEx 的统计文本(诊断/核验用, 每次调用后刷新)
/// @details 完整性核验: 记录总数(recordsTotal) + 空闲段跳过记录(freeRecordsSkipped)
///          应等于 记录容量(recordCapacity, 即回调 totalFiles); 不等且 读取失败块
///          (mftReadFailed)>0 说明有整块记录两次读取(无缓冲+缓冲重试)都失败。
std::wstring GetLastEnumerateStatsText();

} // namespace mft
