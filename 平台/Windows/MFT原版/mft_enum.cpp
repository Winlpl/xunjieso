#include "mft_enum.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <malloc.h>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace mft
{

namespace
{
#pragma pack(push, 1)
typedef struct
{
    BYTE Jump[3];
    BYTE OemId[8];
    WORD BytesPerSector;
    BYTE SectorsPerCluster;
    WORD ReservedSectors;
    BYTE Zero1[3];
    WORD Zero2;
    BYTE MediaDescriptor;
    WORD Zero3;
    WORD SectorsPerTrack;
    WORD NumberOfHeads;
    DWORD HiddenSectors;
    DWORD Unused1;
    DWORD Unused2;
    ULONGLONG TotalSectors;
    ULONGLONG MftLcn;
    ULONGLONG MftMirrLcn;
    CHAR ClustersPerFileRecordSegment;
    BYTE Unused3[3];
    CHAR ClustersPerIndexBuffer;
    BYTE Unused4[3];
    ULONGLONG VolumeSerialNumber;
    DWORD Checksum;
    BYTE Bootstrap[426];
    WORD EndOfSectorMarker;
} NTFS_BPB;

typedef struct
{
    DWORD Type;
    DWORD Length;
    BYTE NonResident;
    BYTE NameLength;
    WORD NameOffset;
    WORD Flags;
    WORD AttributeId;
} ATTR_HEADER_COMMON;

typedef struct
{
    ATTR_HEADER_COMMON Common;
    DWORD ValueLength;
    WORD ValueOffset;
    BYTE ResidentFlags;
    BYTE Reserved;
} ATTR_HEADER_RESIDENT;

typedef struct
{
    ATTR_HEADER_COMMON Common;
    ULONGLONG LowestVcn;
    ULONGLONG HighestVcn;
    WORD RunListOffset;
    WORD CompressionUnit;
    DWORD Padding;
    ULONGLONG AllocatedSize;
    ULONGLONG DataSize;
    ULONGLONG InitializedSize;
    ULONGLONG CompressedSize;
} ATTR_HEADER_NONRESIDENT;

typedef struct
{
    DWORD Signature;
    WORD FixupOffset;
    WORD FixupCount;
    ULONGLONG Lsn;
    WORD SequenceNumber;
    WORD HardLinkCount;
    WORD FirstAttributeOffset;
    WORD Flags;
    DWORD UsedSize;
    DWORD AllocatedSize;
    ULONGLONG BaseFileRecord;
    WORD NextAttributeId;
    WORD Align;
    DWORD RecordNumber;
} FILE_RECORD_HEADER;

// 注意:字段顺序必须严格对齐 NTFS $FILE_NAME (0x30) 磁盘布局,否则 realSize/fileAttributes 会读到错位数据
// (例如把 FileAttributes=0x20(存档) 误当 RealSize,导致 1GB 文件显示 32 字节)。
typedef struct
{
    ULONGLONG ParentDirectory;   // 0x00 父目录文件引用
    ULONGLONG CreationTime;      // 0x08 创建时间
    ULONGLONG LastWriteTime;     // 0x10 内容最后修改时间(资源管理器"修改日期")
    ULONGLONG ChangeTime;        // 0x18 MFT 记录修改时间
    ULONGLONG LastAccessTime;    // 0x20 最后访问时间
    ULONGLONG AllocatedSize;     // 0x28 分配大小
    ULONGLONG RealSize;          // 0x30 实际(逻辑)大小
    DWORD FileAttributes;        // 0x38 文件属性
    DWORD ReparseOrEa;           // 0x3C 重解析点/EAs 联合(忽略)
    BYTE FileNameLength;         // 0x40 文件名长度(字符)
    BYTE FileNameType;           // 0x41 命名空间
    WCHAR FileName[1];           // 0x42 文件名(UTF-16)
} FILE_NAME_ATTR;

typedef struct
{
    ULONGLONG CreationTime;
    ULONGLONG LastWriteTime;
    ULONGLONG ChangeTime;
    ULONGLONG LastAccessTime;
    DWORD FileAttributes;
    DWORD MaxVersions;
    DWORD VersionNumber;
    DWORD ClassId;
    DWORD Reserved1[4];
} STANDARD_INFORMATION_ATTR;

typedef struct
{
    DWORD Type;
    WORD RecordLength;
    BYTE NameLength;
    BYTE NameOffset;
    ULONGLONG LowestVcn;
    ULONGLONG BaseFileReference;
    WORD AttributeId;
} ATTRIBUTE_LIST_ENTRY;
#pragma pack(pop)

static const DWORD ATTR_TYPE_STANDARD_INFORMATION = 0x10;
static const DWORD ATTR_TYPE_ATTRIBUTE_LIST = 0x20;
static const DWORD ATTR_TYPE_FILE_NAME = 0x30;
static const DWORD ATTR_TYPE_DATA = 0x80;
static const DWORD ATTR_TYPE_BITMAP = 0xB0; // $BITMAP: MFT 记录分配位图($MFT 记录 0 内, 不是 6 号 $Bitmap 簇位图)
static const DWORD ATTR_TYPE_END = 0xFFFFFFFF;

static const WORD FILE_RECORD_FLAG_IN_USE = 0x0001;
static const WORD FILE_RECORD_FLAG_DIRECTORY = 0x0002;

// I/O 优化常量
static const DWORD kSeqIoChunkSize = 64 * 1024 * 1024;
static const DWORD kRandIoChunkSize = 1024 * 1024;
static const DWORD kDefaultStreamBufferBytes = 32 * 1024 * 1024;
static const DWORD kMaxStreamBufferBytes = 512 * 1024 * 1024;
static const DWORD kMaxNonResidentNameSize = 64 * 1024;
static const DWORD kSmallReadThreshold = 64 * 1024;
static const DWORD kLargeReadThreshold = 1024 * 1024;

static thread_local std::vector<BYTE> g_NameDataBuffer;

struct RunExtent
{
    ULONGLONG vbo;
    ULONGLONG lenBytes;
    ULONGLONG lcn;
    bool sparse;
};

struct RunExtentIndex
{
    std::vector<ULONGLONG> vbos;
    const std::vector<RunExtent>* extents = nullptr;

    void Build(const std::vector<RunExtent>& exts)
    {
        extents = &exts;
        vbos.clear();
        vbos.reserve(exts.size());
        for (const auto& e : exts)
            vbos.push_back(e.vbo);
    }

    __forceinline const RunExtent* Find(ULONGLONG offset) const
    {
        if (!extents || vbos.empty()) return nullptr;
        auto it = std::upper_bound(vbos.begin(), vbos.end(), offset);
        if (it == vbos.begin()) return nullptr;
        --it;
        size_t idx = std::distance(vbos.begin(), it);
        const RunExtent& ex = (*extents)[idx];
        if (offset < ex.vbo + ex.lenBytes)
            return &ex;
        return nullptr;
    }
};

// $Bitmap 位图标记出的连续空闲 MFT 记录段(按 $MFT 内 VBO 寻址, 记录对齐)
struct FreeStretch
{
    ULONGLONG startVbo;
    ULONGLONG endVbo; // 开区间
};

// ============================================================================
// 辅助函数声明
// ============================================================================
static __forceinline bool ReadAt(HANDLE h, ULONGLONG offset, void* buf, DWORD bytes);
static __forceinline bool ApplyUsaFixup(BYTE* record, DWORD recordSize, DWORD bytesPerSector);
static bool ApplyUsaFixupBatch(BYTE* buffer, DWORD totalBytes, DWORD recordSize, DWORD bytesPerSector);
static __forceinline FILEID MakeFileId(std::uint64_t recordNumber, std::uint16_t seq);
static __forceinline const BYTE* FindAttribute(const BYTE* record, DWORD recordSize, DWORD type);
static __forceinline const BYTE* FindAttributeById(const BYTE* record, DWORD recordSize, DWORD type, WORD attrId);
static __forceinline bool ExtractDataSize(const BYTE* attr, ULONGLONG& outSize);
static __forceinline bool ExtractStandardInfoFull(const BYTE* attr, DWORD recordSize, ULONGLONG& c, ULONGLONG& ch, ULONGLONG& m, ULONGLONG& a, std::uint32_t& fileAttrs);
static __forceinline bool ExtractFileNameFull(HANDLE hRand, const NTFS_BPB& bpb, const BYTE* attr, DWORD recordSize, ULONGLONG& parentFileReference, std::wstring& name, BYTE& nameSpace, ULONGLONG& c, ULONGLONG& ch, ULONGLONG& m, ULONGLONG& a, ULONGLONG& realSize, ULONGLONG& allocSize, DWORD& fileAttrs);
static bool ReadNonResidentValue(HANDLE hRand, const NTFS_BPB& bpb, const ATTR_HEADER_NONRESIDENT* nh, std::vector<BYTE>& out);
static bool ReadMftBytesByExtents(HANDLE h, const NTFS_BPB& bpb, const RunExtentIndex& extentIndex, ULONGLONG vbo, BYTE* dst, ULONGLONG bytes, bool isSeq);
static void BuildRunExtents(const std::vector<Run>& runs, ULONGLONG clusterSize, std::vector<RunExtent>& out);
static __forceinline std::uint64_t FileRefToRecordNumber(ULONGLONG fileRef);
static __forceinline bool ParseRunList(const BYTE* runlist, DWORD runlistLen, std::vector<Run>& outRuns);

// ============================================================================
// 批量预读取函数
// ============================================================================
static std::unordered_map<std::uint64_t, std::vector<BYTE>> LoadExtensionRecordsBatch(
    HANDLE hRandExt,
    const NTFS_BPB& bpb,
    const RunExtentIndex& mftExtentIndex,
    DWORD recordSize,
    const std::vector<std::uint64_t>& recordNumbers,
    std::uint64_t totalRecordCount,
    EnumerateOptions::EnumerateStats* stats)
{
    std::unordered_map<std::uint64_t, std::vector<BYTE>> localMap;

    if (recordNumbers.empty()) return localMap;

    // 排序以减少磁头运动
    std::vector<std::uint64_t> sortedIds = recordNumbers;
    std::sort(sortedIds.begin(), sortedIds.end());

    // 去重
    sortedIds.erase(std::unique(sortedIds.begin(), sortedIds.end()), sortedIds.end());

    // 过滤无效记录号
    sortedIds.erase(
        std::remove_if(sortedIds.begin(), sortedIds.end(),
            [totalRecordCount](std::uint64_t id) {
                return id == 0 || id >= totalRecordCount;
            }),
        sortedIds.end());

    if (sortedIds.empty()) return localMap;

    std::unordered_set<std::uint64_t> neededIds(sortedIds.begin(), sortedIds.end());

    auto insertToMap = [&localMap, recordSize](std::uint64_t id, const BYTE* data) {
        auto& vec = localMap[id];
        vec.assign(data, data + recordSize);
    };

    auto processRange = [&](std::uint64_t start, std::uint64_t end) {
        std::uint64_t currentStart = start;
        std::vector<BYTE> batchBuf;  // 复用缓冲区,避免循环内每次重新分配并清零
        while (currentStart <= end)
        {
            std::uint64_t count = end - currentStart + 1;
            ULONGLONG bytesToRead = count * recordSize;
            
            const ULONGLONG kMaxPrefetchBytes = 16 * 1024 * 1024; 
            if (bytesToRead > kMaxPrefetchBytes) bytesToRead = kMaxPrefetchBytes;
            
            std::uint64_t readCount = bytesToRead / recordSize;
            if (readCount == 0) readCount = 1;
            
            bytesToRead = readCount * recordSize;

            ULONGLONG startVbo = currentStart * recordSize;
            batchBuf.resize(static_cast<size_t>(bytesToRead));
            
            if (ReadMftBytesByExtents(hRandExt, bpb, mftExtentIndex, startVbo, batchBuf.data(), bytesToRead, false))
            {
                for (std::uint64_t r = currentStart; r < currentStart + readCount; ++r)
                {
                    if (!neededIds.count(r)) continue;
                    size_t offset = static_cast<size_t>((r - currentStart) * recordSize);
                    if (ApplyUsaFixup(batchBuf.data() + offset, recordSize, bpb.BytesPerSector))
                    {
                        const FILE_RECORD_HEADER* extFr =
                            reinterpret_cast<const FILE_RECORD_HEADER*>(batchBuf.data() + offset);
                        if (extFr->Signature != 'ELIF' ||
                            (extFr->Flags & FILE_RECORD_FLAG_IN_USE) == 0)
                        {
                            if (stats) ++stats->extRecordInvalidSig;
                            continue;
                        }
                        insertToMap(r, batchBuf.data() + offset);
                    }
                    else
                    {
                        if (stats) ++stats->extRecordFixupFailed;
                    }
                }
            }
            else
            {
                if (stats) {
                    for (std::uint64_t r = currentStart; r < currentStart + readCount; ++r)
                        if (neededIds.count(r)) ++stats->extRecordReadFailed;
                }
            }
            currentStart += readCount;
        }
    };

    std::uint64_t rangeStart = sortedIds[0];
    std::uint64_t rangeEnd = sortedIds[0];

    for (size_t i = 1; i < sortedIds.size(); ++i)
    {
        std::uint64_t current = sortedIds[i];
        
        if (current != rangeEnd + 1)
        {
            processRange(rangeStart, rangeEnd);
            rangeStart = current;
            rangeEnd = current;
        }
        else
        {
            rangeEnd = current;
        }
    }

    processRange(rangeStart, rangeEnd);

    return localMap;
}

// ============================================================================
// 核心函数：构建MFT记录信息
// ============================================================================
static bool BuildMftRecordInfoFast(
    HANDLE hRandAttr,
    HANDLE hRandExt,
    const NTFS_BPB& bpb,
    const RunExtentIndex& mftExtentIndex,
    DWORD recordSize,
    std::uint64_t recordNumber,
    std::uint64_t totalRecordCount,
    const BYTE* record,
    const EnumerateOptions& opt,
    MftRecordInfo& out)
{
    const FILE_RECORD_HEADER* fr = reinterpret_cast<const FILE_RECORD_HEADER*>(record);
    if (fr->Signature != 'ELIF') return false;

    // 初始化输出结构
    out.fileNames.clear();
    out.attributes.clear(); 
    out.rawRecordBytes.clear(); 
    if (opt.captureRawRecord) {
        out.rawRecordBytes.assign(record, record + recordSize);
    } 

    out.recordNumber = recordNumber;
    out.sequenceNumber = fr->SequenceNumber;
    out.fileId = MakeFileId(recordNumber, fr->SequenceNumber);
    out.baseFileRecord = fr->BaseFileRecord;
    out.isExtensionRecord = (fr->BaseFileRecord != 0);
    out.signature = fr->Signature;
    out.fixupOffset = fr->FixupOffset;
    out.fixupCount = fr->FixupCount;
    out.lsn = fr->Lsn;
    out.firstAttributeOffset = fr->FirstAttributeOffset;
    out.flags = fr->Flags;
    out.usedSize = fr->UsedSize;
    out.allocatedSize = fr->AllocatedSize;
    out.nextAttributeId = fr->NextAttributeId;
    out.recordNumberInHeader = fr->RecordNumber;
    out.inUse = (fr->Flags & FILE_RECORD_FLAG_IN_USE) != 0;
    out.isDirectory = (fr->Flags & FILE_RECORD_FLAG_DIRECTORY) != 0;
    out.isValid = !out.isExtensionRecord;
    out.hardLinkCount = fr->HardLinkCount;
    
    out.hasStandardInformation = false;
    out.hasUnnamedData = false;
    out.unnamedDataSize = 0;
    out.siFileAttributes = 0;
    out.siCreationTime = 0; 
    out.siLastWriteTime = 0; 
    out.siLastAccessTime = 0;

    out.fileNames.reserve(8); 

    DWORD off = fr->FirstAttributeOffset;
    // 严格边界检查
    if (off >= recordSize || off >= fr->UsedSize) return true;

    bool gotSi = false;
    bool gotData = false;
    
    const BYTE* attrListPtr = nullptr;
    size_t attrListLen = 0;
    std::vector<BYTE> attrListBytes; 
    std::vector<std::uint64_t> extRefsToFetch;
    
    bool attrListReadFailed = false;
    bool hasAttributeList = false;
    bool 目录有可用基名 = false;
    const bool 需要扩展记录 = opt.mergeExtensionNamesForFiles ||
                               opt.mergeExtensionNamesForDirectories ||
                               opt.mergeExtensionDataSizeForFiles;

    // Pass 1: 处理主记录中的属性
    while (off + sizeof(ATTR_HEADER_COMMON) <= recordSize && off < fr->UsedSize)
    {
        const ATTR_HEADER_COMMON* ah = reinterpret_cast<const ATTR_HEADER_COMMON*>(record + off);
        if (ah->Type == ATTR_TYPE_END) break;
        
        if (ah->Length == 0) break;
        if (static_cast<ULONGLONG>(off) + ah->Length > recordSize) break;
        if (static_cast<ULONGLONG>(off) + ah->Length > fr->UsedSize) break;

        const BYTE* attr = record + off;
        
        if (ah->Type != ATTR_TYPE_STANDARD_INFORMATION && 
            ah->Type != ATTR_TYPE_FILE_NAME && 
            ah->Type != ATTR_TYPE_DATA && 
            ah->Type != ATTR_TYPE_ATTRIBUTE_LIST)
        {
            off += ah->Length;
            continue;
        }

        if (ah->Type == ATTR_TYPE_DATA)
        {
            if (ah->NameLength == 0 && !gotData)
            {
                if (!ah->NonResident)
                {
                    const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(attr);
                    out.hasUnnamedData = true;
                    out.unnamedDataSize = rh->ValueLength;
                    gotData = true;
                }
                else
                {
                    const ATTR_HEADER_NONRESIDENT* nh = reinterpret_cast<const ATTR_HEADER_NONRESIDENT*>(attr);
                    out.hasUnnamedData = true;
                    out.unnamedDataSize = nh->DataSize;
                    gotData = true;
                }
            }
        }
        else if (ah->Type == ATTR_TYPE_STANDARD_INFORMATION && !gotSi)
        {
            ULONGLONG ch_time = 0;
            if (ExtractStandardInfoFull(attr, recordSize, out.siCreationTime, ch_time, out.siLastWriteTime, out.siLastAccessTime, out.siFileAttributes))
            {
                out.hasStandardInformation = true;
                gotSi = true;
            }
        }
        else if (ah->Type == ATTR_TYPE_FILE_NAME)
        {
            ULONGLONG parentRef = 0;
            std::wstring nm; 
            BYTE ns = 0;
            ULONGLONG c = 0, ch_time = 0, m = 0, a = 0, rs = 0, as = 0;
            DWORD at = 0;
            if (ExtractFileNameFull(hRandAttr, bpb, attr, recordSize, parentRef, nm, ns, c, ch_time, m, a, rs, as, at))
            {
                MftFileNameInfo fni;
                fni.parentFileReference = parentRef;
                fni.nameSpace = ns;
                fni.fileAttributes = at;
                fni.realSize = rs;
                fni.allocatedSize = as;
                fni.creationTime = c;
                fni.changeTime = ch_time;
                fni.lastWriteTime = m;
                fni.lastAccessTime = a;
                fni.name = std::move(nm); 
                out.fileNames.push_back(std::move(fni));
            }
        }
        else if (ah->Type == ATTR_TYPE_ATTRIBUTE_LIST && attrListPtr == nullptr &&
                 需要扩展记录)
        {
            hasAttributeList = true;
            
            if (ah->NonResident == 0)
            {
                const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(attr);
                
                if (rh->ValueOffset >= rh->Common.Length) {
                    if (opt.stats) ++opt.stats->attrListInvalid;
                    attrListReadFailed = true;
                }
                else if (static_cast<ULONGLONG>(rh->ValueOffset) + rh->ValueLength > rh->Common.Length) {
                    if (opt.stats) ++opt.stats->attrListInvalid;
                    attrListReadFailed = true;
                }
                else {
                    attrListPtr = attr + rh->ValueOffset;
                    attrListLen = rh->ValueLength;
                }
            }
            else
            {
                const ATTR_HEADER_NONRESIDENT* nh = reinterpret_cast<const ATTR_HEADER_NONRESIDENT*>(attr);
                if (!ReadNonResidentValue(hRandAttr, bpb, nh, attrListBytes))
                {
                    attrListReadFailed = true;
                    if (opt.stats) ++opt.stats->attrListReadFailed;
                }
                else
                {
                    attrListPtr = attrListBytes.data();
                    attrListLen = attrListBytes.size();
                }
            }
        }
        off += ah->Length;
    }

    if (hasAttributeList && attrListReadFailed)
    {
        if (opt.stats) ++opt.stats->recordsWithFailedAttrList;
    }
    
    // Pass 2: 处理属性列表（扩展记录）
    if (out.isDirectory) {
        for (const auto& 名项 : out.fileNames) {
            if (名项.nameSpace != 2) {  // 2 = DOS 8.3 短名，索引层本来就不入库
                目录有可用基名 = true;
                break;
            }
        }
    }
    const bool 允许目录扩展名 =
        out.isDirectory && opt.mergeExtensionNamesForDirectories && !目录有可用基名;
    if (attrListPtr != nullptr && attrListLen >= sizeof(ATTRIBUTE_LIST_ENTRY))
    {
        const BYTE* p = attrListPtr;
        size_t left = attrListLen;
        
        // Pass 2.1: 收集扩展记录号
        while (left >= sizeof(ATTRIBUTE_LIST_ENTRY))
        {
            const ATTRIBUTE_LIST_ENTRY* e = reinterpret_cast<const ATTRIBUTE_LIST_ENTRY*>(p);
            
            if (e->RecordLength == 0) break;
            if (e->RecordLength < sizeof(ATTRIBUTE_LIST_ENTRY)) break;
            if (e->RecordLength > left) break;

            bool needProcess = false;
            
            if (e->LowestVcn != 0) {
                if (e->Type == ATTR_TYPE_FILE_NAME || 
                    (e->Type == ATTR_TYPE_DATA && e->NameLength == 0)) {
                    if (opt.stats) ++opt.stats->fragmentedAttrSkipped;
                }
            }
            else {
                if (e->Type == ATTR_TYPE_DATA && e->NameLength == 0 && !gotData &&
                    opt.mergeExtensionDataSizeForFiles) {
                    needProcess = true;
                }
                else if (e->Type == ATTR_TYPE_FILE_NAME &&
                         (opt.mergeExtensionNamesForFiles || 允许目录扩展名)) {
                    needProcess = true;
                }
            }

            if (needProcess)
            {
                std::uint64_t extRecNum = FileRefToRecordNumber(e->BaseFileReference);
                
                if (extRecNum == 0 || extRecNum >= totalRecordCount) {
                    if (opt.stats) ++opt.stats->invalidExtRecordRef;
                }
                else {
                    extRefsToFetch.push_back(extRecNum);
                }
            }
            
            p += e->RecordLength;
            left -= e->RecordLength;
        }

        bool usePrefetch = (extRefsToFetch.size() >= 2);
        std::unordered_map<std::uint64_t, std::vector<BYTE>> localCache;

        if (usePrefetch)
        {
            localCache = LoadExtensionRecordsBatch(hRandExt, bpb, mftExtentIndex, recordSize, 
                extRefsToFetch, totalRecordCount, opt.stats);
        }

        // Pass 2.2: 处理属性列表条目
        p = attrListPtr;
        left = attrListLen;
        
        while (left >= sizeof(ATTRIBUTE_LIST_ENTRY))
        {
            const ATTRIBUTE_LIST_ENTRY* e = reinterpret_cast<const ATTRIBUTE_LIST_ENTRY*>(p);
            
            if (e->RecordLength == 0) break;
            if (e->RecordLength < sizeof(ATTRIBUTE_LIST_ENTRY)) break;
            if (e->RecordLength > left) break;

            if (e->Type != ATTR_TYPE_DATA && e->Type != ATTR_TYPE_FILE_NAME)
            {
                p += e->RecordLength;
                left -= e->RecordLength;
                continue;
            }

            if (e->LowestVcn != 0) {
                p += e->RecordLength;
                left -= e->RecordLength;
                continue;
            }

            // 2.1 只为需要处理的条目收集了扩展记录号；这里同步跳过不需要的条目，
            // 否则即使不合并文件名，仍会逐条回读 $FILE_NAME 扩展记录，反而更慢。
            if (e->Type == ATTR_TYPE_FILE_NAME &&
                !(opt.mergeExtensionNamesForFiles || 允许目录扩展名)) {
                p += e->RecordLength;
                left -= e->RecordLength;
                continue;
            }
            if (e->Type == ATTR_TYPE_DATA &&
                (!opt.mergeExtensionDataSizeForFiles || gotData)) {
                p += e->RecordLength;
                left -= e->RecordLength;
                continue;
            }

            std::uint64_t extRecNum = FileRefToRecordNumber(e->BaseFileReference);
            
            if (extRecNum == 0 || extRecNum >= totalRecordCount) {
                p += e->RecordLength;
                left -= e->RecordLength;
                continue;
            }

            const BYTE* extRecord = nullptr;
            std::vector<BYTE> tempBuf;

            if (usePrefetch)
            {
                auto it = localCache.find(extRecNum);
                if (it != localCache.end()) {
                    extRecord = it->second.data();
                }
            }

            if (!extRecord)
            {
                tempBuf.resize(recordSize);
                ULONGLONG vbo = extRecNum * recordSize;
                
                if (!ReadMftBytesByExtents(hRandExt, bpb, mftExtentIndex, vbo, tempBuf.data(), recordSize, false))
                {
                    if (opt.stats) ++opt.stats->extRecordReadFailed;
                }
                else if (!ApplyUsaFixup(tempBuf.data(), recordSize, bpb.BytesPerSector))
                {
                    if (opt.stats) ++opt.stats->extRecordFixupFailed;
                }
                else
                {
                    const FILE_RECORD_HEADER* extFr = reinterpret_cast<const FILE_RECORD_HEADER*>(tempBuf.data());
                    if (extFr->Signature != 'ELIF')
                    {
                        if (opt.stats) ++opt.stats->extRecordInvalidSig;
                    }
                    else
                    {
                        extRecord = tempBuf.data();
                    }
                }
            }

            if (extRecord)
            {
                const FILE_RECORD_HEADER* extFr =
                    reinterpret_cast<const FILE_RECORD_HEADER*>(extRecord);
                const std::uint64_t expectedBase =
                    out.isExtensionRecord ? FileRefToRecordNumber(out.baseFileRecord) : recordNumber;
                const bool isBaseSelf = (extRecNum == expectedBase);
                if (extFr->Signature != 'ELIF' ||
                    (extFr->Flags & FILE_RECORD_FLAG_IN_USE) == 0 ||
                    (!isBaseSelf && FileRefToRecordNumber(extFr->BaseFileRecord) != expectedBase))
                {
                    if (opt.stats) ++opt.stats->extRecordInvalidSig;
                    extRecord = nullptr;
                }
            }

            if (extRecord)
            {
                const BYTE* extAttr = FindAttributeById(extRecord, recordSize, e->Type, e->AttributeId);
                if (extAttr)
                {
                    if (e->Type == ATTR_TYPE_DATA && e->NameLength == 0 && !gotData)
                    {
                        ULONGLONG dataSize = 0;
                        if (ExtractDataSize(extAttr, dataSize))
                        {
                            out.hasUnnamedData = true;
                            out.unnamedDataSize = dataSize;
                            gotData = true;
                        }
                    }
                    else if (e->Type == ATTR_TYPE_FILE_NAME &&
                             (opt.mergeExtensionNamesForFiles || 允许目录扩展名))
                    {
                        ULONGLONG parentRef = 0;
                        std::wstring nm; 
                        BYTE ns = 0;
                        ULONGLONG c = 0, ch_time = 0, m = 0, a = 0, rs = 0, as = 0;
                        DWORD at = 0;
                        if (ExtractFileNameFull(hRandAttr, bpb, extAttr, recordSize, parentRef, nm, ns, c, ch_time, m, a, rs, as, at))
                        {
                            bool exists = false;
                            for (const auto& fn : out.fileNames)
                            {
                                if (fn.nameSpace == ns && fn.parentFileReference == parentRef && fn.name == nm)
                                {
                                    exists = true;
                                    break;
                                }
                            }
                            
                            if (!exists)
                            {
                                MftFileNameInfo fni;
                                fni.parentFileReference = parentRef;
                                fni.nameSpace = ns;
                                fni.fileAttributes = at;
                                fni.realSize = rs;
                                fni.allocatedSize = as;
                                fni.creationTime = c;
                                fni.changeTime = ch_time;
                                fni.lastWriteTime = m;
                                fni.lastAccessTime = a;
                                fni.name = std::move(nm); 
                                out.fileNames.push_back(std::move(fni));
                            }
                        }
                    }
                }
                else
                {
                    if (opt.stats) ++opt.stats->extAttrNotFound;
                }
            }
            
            p += e->RecordLength;
            left -= e->RecordLength;
        }
    }

    return true;
}

// ============================================================================
// 读取计划: 把 $MFT 按记录边界切成一段段顺序块, 空闲段在此整段剔除
// ============================================================================
static const ULONGLONG kMinPlanBlockBytes = 1ull * 1024 * 1024;
static const ULONGLONG kMaxPlanBlockBytes = 32ull * 1024 * 1024;

// 一段连续的 $MFT 读取块(记录对齐): 执行时可同步读、异步在飞或稀疏补零
struct PlannedRead
{
    ULONGLONG vbo;        // $MFT 内逻辑偏移(记录对齐, 记录号 = vbo / recordSize)
    ULONGLONG physOffset; // 卷内物理偏移(sparse 时无效)
    DWORD bytes;          // 块长(记录对齐)
    bool sparse;          // 稀疏块: 不发 IO, 出队时补零
};

static void BuildMftReadPlan(const std::vector<RunExtent>& mftExtents, const NTFS_BPB& bpb,
    ULONGLONG mftBytes, std::uint64_t recordCount, DWORD recordSize,
    const std::vector<FreeStretch>* skips, ULONGLONG blockBytes,
    EnumerateOptions::EnumerateStats* stats, std::vector<PlannedRead>& out)
{
    out.clear();
    const ULONGLONG mftLimitVbo = std::min<ULONGLONG>(mftBytes, recordCount * recordSize);
    if (mftLimitVbo == 0) return;

    const ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
    size_t skipIdx = 0;

    for (const auto& extent : mftExtents)
    {
        // extent 可用区间对齐到记录边界: $MFT 在 VBO 上全局连续编址, 首尾不足一条
        // 完整记录的残段本就解析不出, 对齐后记录号与物理偏移才严格对应(记录尺寸不是
        // 簇整数倍的罕见几何下也对得上)
        ULONGLONG a = (extent.vbo + recordSize - 1) / recordSize * recordSize;
        ULONGLONG b = std::min<ULONGLONG>(extent.vbo + extent.lenBytes, mftLimitVbo);
        b = b / recordSize * recordSize;

        while (a < b)
        {
            // 消费已完全落在 a 之前的空闲段
            while (skips && skipIdx < skips->size() && (*skips)[skipIdx].endVbo <= a)
                ++skipIdx;

            if (skips && skipIdx < skips->size() && (*skips)[skipIdx].startVbo <= a)
            {
                // a 处于空闲段内: 整段剔除(不进读取计划), 至多推进到本 extent 末尾
                const ULONGLONG end = std::min<ULONGLONG>((*skips)[skipIdx].endVbo, b);
                if (stats) stats->freeRecordsSkipped += (end - a) / recordSize;
                a = end;
                continue;
            }

            ULONGLONG chunkEnd = std::min<ULONGLONG>(a + blockBytes, b);
            if (skips && skipIdx < skips->size() && (*skips)[skipIdx].startVbo < chunkEnd)
                chunkEnd = (*skips)[skipIdx].startVbo; // 空闲段起点截短本块(两端均记录对齐)

            PlannedRead r;
            r.vbo = a;
            r.bytes = static_cast<DWORD>(chunkEnd - a);
            r.sparse = extent.sparse;
            r.physOffset = extent.sparse ? 0 : extent.lcn * clusterSize + (a - extent.vbo);
            out.push_back(r);
            a = chunkEnd;
        }
    }
}

// 解析一块已读入的记录缓冲并逐条回调; 返回 false = 用户回调要求停止
static bool ParseMftRecordBlock(const BYTE* buf, std::uint64_t firstRec, std::uint64_t recsInBuffer,
    std::uint64_t recordCount, HANDLE hRandAttr, HANDLE hRandExt, const NTFS_BPB& bpb,
    const RunExtentIndex& mftExtentIndex, DWORD recordSize, void* userCtx, EnumMftCallbackExFn cb,
    const EnumerateOptions& opt, EnumerateOptions::EnumerateStats* stats, MftRecordInfo& info)
{
    for (std::uint64_t j = 0; j < recsInBuffer; ++j)
    {
        const std::uint64_t currentRec = firstRec + j;
        if (currentRec >= recordCount) break;
        if (stats) ++stats->recordsTotal;

        BYTE* recordPtr = const_cast<BYTE*>(buf) + static_cast<size_t>(j * recordSize);

        if (!ApplyUsaFixup(recordPtr, recordSize, bpb.BytesPerSector))
        {
            if (stats) ++stats->usaFixupFailed;
            continue;
        }

        const FILE_RECORD_HEADER* fr = reinterpret_cast<const FILE_RECORD_HEADER*>(recordPtr);
        if (fr->Signature != 'ELIF')
        {
            if (stats) ++stats->invalidSignature;
            continue;
        }
        if (opt.skipDeletedFiles && (fr->Flags & FILE_RECORD_FLAG_IN_USE) == 0)
        {
            if (stats) ++stats->deletedSkipped;
            continue;
        }

        if (!BuildMftRecordInfoFast(hRandAttr, hRandExt, bpb, mftExtentIndex, recordSize,
            currentRec, recordCount, recordPtr, opt, info))
        {
            if (stats) ++stats->parseFailed;
            continue;
        }

        if (!cb(userCtx, info, static_cast<int>(currentRec), static_cast<int>(recordCount)))
        {
            if (stats) ++stats->callbackStopped;
            return false;
        }
    }
    return true;
}

// 执行读取计划: readsInFlight 路读在飞, 解析第 i 块时磁盘已在读第 i+1..i+K-1 块,
// 总耗时趋近 max(读盘, 解析) 而不是二者之和(同步读则严格等于二者之和)
static bool ExecuteMftReadPlan(HANDLE hSeq, HANDLE hRandAttr, HANDLE hRandExt,
    const std::vector<PlannedRead>& plan, DWORD blockBytes, DWORD recordSize,
    std::uint64_t recordCount, const NTFS_BPB& bpb, const RunExtentIndex& mftExtentIndex,
    void* userCtx, EnumMftCallbackExFn cb, const EnumerateOptions& opt,
    EnumerateOptions::EnumerateStats* stats, int readsInFlight, MftRecordInfo& info)
{
    if (plan.empty()) return true;
    if (readsInFlight < 1) readsInFlight = 1;
    if (readsInFlight > 64) readsInFlight = 64;
    const size_t slotCount = static_cast<size_t>(readsInFlight);
    const size_t total = plan.size();

    struct Slot
    {
        BYTE* buf = nullptr;
        OVERLAPPED ov {};
        bool pending = false; // ERROR_IO_PENDING 中, 出队时 GetOverlappedResult
        bool failed = false;  // 提交即失败, 出队时计数
        bool zero = false;    // 稀疏块: 不发 IO, 出队时补零
    };
    std::vector<Slot> slots(slotCount);

    // 无缓冲读要求缓冲地址按扇区对齐; 缓冲读下对齐同样无害
    const DWORD align = std::max<DWORD>(4096, bpb.BytesPerSector ? bpb.BytesPerSector : 512);
    for (size_t s = 0; s < slotCount; ++s)
    {
        slots[s].buf = static_cast<BYTE*>(_aligned_malloc(blockBytes, align));
        if (!slots[s].buf)
        {
            for (size_t k = 0; k < s; ++k) _aligned_free(slots[k].buf);
            return false;
        }
    }

    auto issue = [&](Slot& s, const PlannedRead& r)
    {
        s.pending = false;
        s.failed = false;
        s.zero = r.sparse;
        if (r.sparse) return; // 出队时补零, 不发 IO
        ZeroMemory(&s.ov, sizeof(s.ov));
        s.ov.Offset = static_cast<DWORD>(r.physOffset);
        s.ov.OffsetHigh = static_cast<DWORD>(r.physOffset >> 32);
        // 异步句柄的 ReadFile 字节数出参必须传 NULL(非 NULL 结果不可靠), 完成量统一在
        // waitData 经 GetOverlappedResult 校验: 同步完成时 Internal 已终态, 出队立即返回
        if (!ReadFile(hSeq, s.buf, r.bytes, nullptr, &s.ov))
        {
            if (GetLastError() == ERROR_IO_PENDING) s.pending = true;
            else s.failed = true;
        }
        else
        {
            s.pending = true; // 同步完成也走出队通道, 与异步统一校验
        }
    };

    // 出队一块: 主路径(无缓冲/异步)失败时经缓冲句柄按 extent 索引重试补读——
    // 一次失败不再静默丢掉整块记录(8MB≈8千条), 只有重试也失败才计入 mftReadFailed
    auto waitData = [&](Slot& s, const PlannedRead& r) -> bool // 该块数据是否可用
    {
        if (s.zero)
        {
            ZeroMemory(s.buf, r.bytes);
            return true;
        }
        if (s.pending)
        {
            DWORD got = 0;
            if (GetOverlappedResult(hSeq, &s.ov, &got, TRUE) && got == r.bytes)
            {
                s.pending = false;
                return true;
            }
            s.pending = false; // 失败/短读: 落到下面的重试
        }
        else if (!s.failed)
        {
            return true; // 理论不可达(未发 IO 也未失败): 防御性放行
        }
        s.failed = false;

        if (ReadMftBytesByExtents(hRandExt, bpb, mftExtentIndex, r.vbo, s.buf, r.bytes, false))
            return true;
        if (stats) ++stats->mftReadFailed;
        return false;
    };

    bool stopped = false;
    bool readFailed = false;
    std::vector<bool> issued(total, false);
    for (size_t i = 0; i < total && !stopped; ++i)
    {
        // 预发后续 K-1 块(槽位 = 序号模 K: 第 i 块的槽在上轮已被回收)
        for (size_t k = 0; k < slotCount; ++k)
        {
            const size_t idx = i + k;
            if (idx >= total) break;
            if (!issued[idx])
            {
                issue(slots[idx % slotCount], plan[idx]);
                issued[idx] = true;
            }
        }

        Slot& s = slots[i % slotCount];
        if (waitData(s, plan[i]))
        {
            if (!ParseMftRecordBlock(s.buf, plan[i].vbo / recordSize, plan[i].bytes / recordSize,
                recordCount, hRandAttr, hRandExt, bpb, mftExtentIndex, recordSize,
                userCtx, cb, opt, stats, info))
            {
                stopped = true; // 用户回调要求停止: 回收在飞读取后退出
            }
        }
        else
        {
            readFailed = true; // 读盘失败绝不能静默跳块, 由调用方整体回滚
        }
    }

    for (size_t s = 0; s < slotCount; ++s)
    {
        if (slots[s].pending)
        {
            DWORD got = 0;
            CancelIoEx(hSeq, &slots[s].ov);
            GetOverlappedResult(hSeq, &slots[s].ov, &got, TRUE); // 句柄关闭前必须排空在飞 IO
            slots[s].pending = false;
        }
        _aligned_free(slots[s].buf);
    }
    return !readFailed;
}

// ============================================================================
// 枚举主循环: 构建读取计划(空闲段剔除) + 在飞流水线执行
// ============================================================================
static bool EnumerateFromStreamedMftEx(
    HANDLE hSeq,
    HANDLE hRandAttr,
    HANDLE hRandExt,
    const NTFS_BPB& bpb,
    const std::vector<RunExtent>& mftExtents,
    const RunExtentIndex& mftExtentIndex,
    DWORD recordSize,
    ULONGLONG mftBytes,
    void* userCtx,
    EnumMftCallbackExFn cb,
    std::uint32_t streamBufferBytes,
    const EnumerateOptions& opt,
    EnumerateOptions::EnumerateStats* stats,
    const std::vector<FreeStretch>* skips)
{
    if (recordSize == 0 || !cb) return false;
    if (streamBufferBytes < kDefaultStreamBufferBytes) streamBufferBytes = kDefaultStreamBufferBytes;
    if (streamBufferBytes > kMaxStreamBufferBytes) streamBufferBytes = kMaxStreamBufferBytes;

    const std::uint64_t recordCount = static_cast<std::uint64_t>(mftBytes / recordSize);
    if (recordCount == 0) return true;

    int readsInFlight = opt.readsInFlight;
    if (readsInFlight < 1) readsInFlight = 1;
    if (readsInFlight > 64) readsInFlight = 64;

    // 总缓冲预算 = streamBufferBytes, 均分给各在飞槽位(总内存占用与原先单缓冲一致)
    ULONGLONG blockBytes = static_cast<ULONGLONG>(streamBufferBytes) / readsInFlight;
    if (blockBytes < kMinPlanBlockBytes) blockBytes = kMinPlanBlockBytes;
    if (blockBytes > kMaxPlanBlockBytes) blockBytes = kMaxPlanBlockBytes;
    blockBytes = blockBytes / recordSize * recordSize;
    if (blockBytes == 0) blockBytes = recordSize;

    std::vector<PlannedRead> plan;
    BuildMftReadPlan(mftExtents, bpb, mftBytes, recordCount, recordSize, skips, blockBytes, stats, plan);

    static thread_local MftRecordInfo tl_info;
    return ExecuteMftReadPlan(hSeq, hRandAttr, hRandExt, plan, static_cast<DWORD>(blockBytes),
        recordSize, recordCount, bpb, mftExtentIndex, userCtx, cb, opt, stats, readsInFlight, tl_info);
}

// ============================================================================
// Helper 函数实现
// ============================================================================
static __forceinline FILEID MakeFileId(std::uint64_t recordNumber, std::uint16_t seq)
{
    return static_cast<FILEID>((static_cast<std::uint64_t>(seq) << 48) | (recordNumber & 0x0000FFFFFFFFFFFFULL));
}

static __forceinline std::uint64_t FileRefToRecordNumber(ULONGLONG fileRef)
{
    return static_cast<std::uint64_t>(fileRef & 0x0000FFFFFFFFFFFFULL);
}

static __forceinline bool ParseRunList(const BYTE* runlist, DWORD runlistLen, std::vector<Run>& outRuns)
{
    outRuns.clear();
    ULONGLONG curLcn = 0;
    DWORD i = 0;
    while (i < runlistLen)
    {
        BYTE header = runlist[i++];
        if (header == 0) break;
        BYTE lenBytes = header & 0x0F;
        BYTE offBytes = (header >> 4) & 0x0F;
        if (lenBytes == 0 || lenBytes > 8 || offBytes > 8) return false;
        if (i + lenBytes + offBytes > runlistLen) return false;
        ULONGLONG runLen = 0;
        for (BYTE b = 0; b < lenBytes; ++b)
            runLen |= (static_cast<ULONGLONG>(runlist[i++]) << (8 * b));
        bool sparse = (offBytes == 0);
        LONGLONG runOff = 0;
        if (offBytes > 0)
        {
            ULONGLONG tmp = 0;
            for (BYTE b = 0; b < offBytes; ++b)
                tmp |= (static_cast<ULONGLONG>(runlist[i++]) << (8 * b));
            if (tmp & (1ULL << (offBytes * 8 - 1)))
            {
                ULONGLONG mask = (~0ULL) << (offBytes * 8);
                tmp |= mask;
            }
            runOff = static_cast<LONGLONG>(tmp);
        }
        if (!sparse)
            curLcn = static_cast<ULONGLONG>(static_cast<LONGLONG>(curLcn) + runOff);
        outRuns.push_back(Run{curLcn, runLen, sparse});
    }
    return true;
}

static __forceinline bool ReadAt(HANDLE h, ULONGLONG offset, void* buf, DWORD bytes)
{
    if (bytes == 0) return true;
    
    OVERLAPPED overlapped = {0};
    overlapped.Offset = static_cast<DWORD>(offset);
    overlapped.OffsetHigh = static_cast<DWORD>(offset >> 32);
    
    DWORD got = 0;
    BOOL res = ReadFile(h, buf, bytes, &got, &overlapped);
    
    if (!res)
    {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (!GetOverlappedResult(h, &overlapped, &got, TRUE)) return false;
    }
    return got == bytes;
}

static bool ReadMftBytesByExtents(HANDLE h, const NTFS_BPB& bpb, const RunExtentIndex& extentIndex, ULONGLONG vbo, BYTE* dst, ULONGLONG bytes, bool isSeq)
{
    if (bytes == 0) return true;
    
    ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
    ULONGLONG remaining = bytes;
    BYTE* currentDst = dst;
    ULONGLONG currentVbo = vbo;
    
    DWORD chunkSize;
    if (isSeq) {
        chunkSize = kSeqIoChunkSize;
    } else if (bytes <= kSmallReadThreshold) {
        chunkSize = static_cast<DWORD>(bytes);
    } else if (bytes >= kLargeReadThreshold) {
        chunkSize = kSeqIoChunkSize;
    } else {
        chunkSize = kRandIoChunkSize;
    }

    while (remaining > 0)
    {
        const RunExtent* ex = extentIndex.Find(currentVbo);
        if (!ex) return false;

        ULONGLONG inExOff = currentVbo - ex->vbo;
        ULONGLONG can = ex->lenBytes - inExOff;
        ULONGLONG toDo = (can > remaining) ? remaining : can;

        if (ex->sparse)
        {
            std::memset(currentDst, 0, static_cast<size_t>(toDo));
        }
        else
        {
            ULONGLONG volOff = ex->lcn * clusterSize + inExOff;

            ULONGLONG readOff = 0;
            while (readOff < toDo)
            {
                ULONGLONG left = toDo - readOff;
                DWORD cur = (static_cast<ULONGLONG>(chunkSize) > left) ? static_cast<DWORD>(left) : chunkSize;
                if (!ReadAt(h, volOff + readOff, currentDst + static_cast<size_t>(readOff), cur))
                    return false;
                readOff += cur;
            }
        }
        currentVbo += toDo;
        currentDst += static_cast<size_t>(toDo);
        remaining -= toDo;
    }
    return true;
}

static __forceinline bool ExtractFileNameFull(
    HANDLE hRandAttr, const NTFS_BPB& bpb, const BYTE* attr, DWORD recordSize,
    ULONGLONG& parentFileReference, std::wstring& name, BYTE& nameSpace,
    ULONGLONG& c, ULONGLONG& ch, ULONGLONG& m, ULONGLONG& a,
    ULONGLONG& realSize, ULONGLONG& allocSize, DWORD& fileAttrs)
{
    const ATTR_HEADER_COMMON* header = reinterpret_cast<const ATTR_HEADER_COMMON*>(attr);
    if (header->NonResident == 0)
    {
        const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(attr);
        
        if (rh->ValueOffset >= rh->Common.Length) return false;
        if (static_cast<ULONGLONG>(rh->ValueOffset) + rh->ValueLength > rh->Common.Length) return false;
        
        const BYTE* val = reinterpret_cast<const BYTE*>(attr) + rh->ValueOffset;
        if (rh->ValueLength < sizeof(FILE_NAME_ATTR)) return false;
        const FILE_NAME_ATTR* fn = reinterpret_cast<const FILE_NAME_ATTR*>(val);
        parentFileReference = fn->ParentDirectory;
        c = fn->CreationTime; 
        ch = fn->ChangeTime; 
        m = fn->LastWriteTime; 
        a = fn->LastAccessTime;
        allocSize = fn->AllocatedSize; 
        realSize = fn->RealSize; 
        fileAttrs = fn->FileAttributes; 
        nameSpace = fn->FileNameType;
        const WCHAR* str = fn->FileName;
        std::size_t maxChars = (rh->ValueLength - (reinterpret_cast<const BYTE*>(str) - val)) / sizeof(WCHAR);
        std::size_t chars = std::min<std::size_t>(fn->FileNameLength, maxChars);
        name.assign(str, chars); 
        return true;
    }
    const ATTR_HEADER_NONRESIDENT* nh = reinterpret_cast<const ATTR_HEADER_NONRESIDENT*>(attr);
    if (nh->DataSize > kMaxNonResidentNameSize) return false;
    if (g_NameDataBuffer.capacity() < kMaxNonResidentNameSize)
    {
        g_NameDataBuffer.clear();
        g_NameDataBuffer.reserve(kMaxNonResidentNameSize);
    }
    g_NameDataBuffer.resize(static_cast<size_t>(nh->DataSize));
    if (!ReadNonResidentValue(hRandAttr, bpb, nh, g_NameDataBuffer)) return false;
    const BYTE* val = g_NameDataBuffer.data();
    if (nh->DataSize < sizeof(FILE_NAME_ATTR)) return false;
    const FILE_NAME_ATTR* fn = reinterpret_cast<const FILE_NAME_ATTR*>(val);
    parentFileReference = fn->ParentDirectory;
    c = fn->CreationTime; 
    ch = fn->ChangeTime; 
    m = fn->LastWriteTime; 
    a = fn->LastAccessTime;
    allocSize = fn->AllocatedSize; 
    realSize = fn->RealSize; 
    fileAttrs = fn->FileAttributes; 
    nameSpace = fn->FileNameType;
    const WCHAR* str = fn->FileName;
    std::size_t maxChars = (nh->DataSize - (reinterpret_cast<const BYTE*>(str) - val)) / sizeof(WCHAR);
    std::size_t chars = std::min<std::size_t>(fn->FileNameLength, maxChars);
    name.assign(str, chars); 
    return true;
}

static __forceinline bool ApplyUsaFixup(BYTE* record, DWORD recordSize, DWORD bytesPerSector)
{
    if (recordSize < sizeof(FILE_RECORD_HEADER)) return false;
    FILE_RECORD_HEADER* fr = reinterpret_cast<FILE_RECORD_HEADER*>(record);
    
    if (fr->FixupCount == 0) return true;
    if (fr->FixupOffset >= recordSize) return false;
    if (static_cast<ULONGLONG>(fr->FixupOffset) + static_cast<ULONGLONG>(fr->FixupCount) * sizeof(WORD) > recordSize) return false;
    
    WORD* usa = reinterpret_cast<WORD*>(record + fr->FixupOffset);
    WORD usn = usa[0];
    DWORD sectorSize = bytesPerSector ? bytesPerSector : 512;
    DWORD sectorCount = fr->FixupCount - 1;
    if (sectorCount == 0) return true;
    if (sectorCount * sectorSize > recordSize) sectorCount = recordSize / sectorSize;
    for (DWORD i = 0; i < sectorCount; ++i)
    {
        WORD* lastWord = reinterpret_cast<WORD*>(record + (i + 1) * sectorSize - sizeof(WORD));
        if (*lastWord != usn) return false;
        *lastWord = usa[i + 1];
    }
    return true;
}

static bool ApplyUsaFixupBatch(BYTE* buffer, DWORD totalBytes, DWORD recordSize, DWORD bytesPerSector)
{
    if (totalBytes < recordSize) return false;
    for (DWORD offset = 0; offset + recordSize <= totalBytes; offset += recordSize)
    {
        if (!ApplyUsaFixup(buffer + offset, recordSize, bytesPerSector))
            return false;
    }
    return true;
}

static __forceinline const BYTE* FindAttribute(const BYTE* record, DWORD recordSize, DWORD type)
{
    if (recordSize < sizeof(FILE_RECORD_HEADER)) return nullptr;
    const FILE_RECORD_HEADER* fr = reinterpret_cast<const FILE_RECORD_HEADER*>(record);
    if (fr->FirstAttributeOffset >= recordSize) return nullptr;
    DWORD off = fr->FirstAttributeOffset;
    while (off + sizeof(ATTR_HEADER_COMMON) <= recordSize)
    {
        const ATTR_HEADER_COMMON* ah = reinterpret_cast<const ATTR_HEADER_COMMON*>(record + off);
        if (ah->Type == ATTR_TYPE_END) return nullptr;
        if (ah->Length == 0) return nullptr;
        if (static_cast<ULONGLONG>(off) + ah->Length > recordSize) return nullptr;
        if (ah->Type == type) return reinterpret_cast<const BYTE*>(ah);
        off += ah->Length;
    }
    return nullptr;
}

static __forceinline const BYTE* FindAttributeById(const BYTE* record, DWORD recordSize, DWORD type, WORD attrId)
{
    if (recordSize < sizeof(FILE_RECORD_HEADER)) return nullptr;
    const FILE_RECORD_HEADER* fr = reinterpret_cast<const FILE_RECORD_HEADER*>(record);
    if (fr->FirstAttributeOffset >= recordSize) return nullptr;
    DWORD off = fr->FirstAttributeOffset;
    while (off + sizeof(ATTR_HEADER_COMMON) <= recordSize)
    {
        const ATTR_HEADER_COMMON* ah = reinterpret_cast<const ATTR_HEADER_COMMON*>(record + off);
        if (ah->Type == ATTR_TYPE_END) return nullptr;
        if (ah->Length == 0) return nullptr;
        if (static_cast<ULONGLONG>(off) + ah->Length > recordSize) return nullptr;
        if (ah->Type == type && ah->AttributeId == attrId) return reinterpret_cast<const BYTE*>(ah);
        off += ah->Length;
    }
    return nullptr;
}

static __forceinline bool ExtractDataSize(const BYTE* attr, ULONGLONG& outSize)
{
    const ATTR_HEADER_COMMON* ch = reinterpret_cast<const ATTR_HEADER_COMMON*>(attr);
    if (ch->NonResident == 0)
    {
        const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(attr);
        outSize = rh->ValueLength;
        return true;
    }
    const ATTR_HEADER_NONRESIDENT* nh = reinterpret_cast<const ATTR_HEADER_NONRESIDENT*>(attr);
    outSize = nh->DataSize;
    return true;
}

static __forceinline bool ExtractStandardInfoFull(const BYTE* attr, DWORD recordSize, ULONGLONG& c, ULONGLONG& ch, ULONGLONG& m, ULONGLONG& a, std::uint32_t& fileAttrs)
{
    const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(attr);
    if (rh->Common.NonResident != 0) return false;
    
    if (rh->ValueOffset >= rh->Common.Length) return false;
    if (static_cast<ULONGLONG>(rh->ValueOffset) + rh->ValueLength > rh->Common.Length) return false;
    
    const BYTE* val = reinterpret_cast<const BYTE*>(attr) + rh->ValueOffset;
    if (rh->ValueLength < 48) return false; 
    const STANDARD_INFORMATION_ATTR* si = reinterpret_cast<const STANDARD_INFORMATION_ATTR*>(val);
    c = si->CreationTime; ch = si->ChangeTime; m = si->LastWriteTime; a = si->LastAccessTime; fileAttrs = si->FileAttributes;
    return true;
}

static bool ReadNonResidentValue(HANDLE hRandAttr, const NTFS_BPB& bpb, const ATTR_HEADER_NONRESIDENT* nh, std::vector<BYTE>& out)
{
    ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
    ULONGLONG sectorSize = bpb.BytesPerSector;
    if (sectorSize == 0) sectorSize = 512;
    DWORD runOff = nh->RunListOffset;

    if (runOff >= nh->Common.Length) return false;
    const BYTE* runlist = reinterpret_cast<const BYTE*>(nh) + runOff;
    DWORD runlistLen = nh->Common.Length - runOff;
    std::vector<Run> runs;
    if (!ParseRunList(runlist, runlistLen, runs)) return false;
    ULONGLONG dataSize = nh->DataSize;
    if (dataSize > (256ULL * 1024ULL * 1024ULL)) return false;

    // 原始卷句柄(\\\\.\\X:)的 ReadFile 要求:偏移与读取长度都必须按扇区对齐,
    // 否则返回 ERROR_INVALID_PARAMETER(87)。而 dataSize 是非驻留属性的"逻辑内容长度",
    // 常非扇区对齐(如 800/328/384),必须按扇区向上取整读取,读完后再截取逻辑长度。
    ULONGLONG alignedSize = ((dataSize + sectorSize - 1) / sectorSize) * sectorSize;
    out.clear();
    out.resize(static_cast<size_t>(alignedSize));

    ULONGLONG remaining = alignedSize;
    size_t dstOff = 0;
    for (const Run& r : runs)
    {
        if (remaining == 0) break;
        ULONGLONG toRead = r.lenClusters * clusterSize;  // 簇对齐,必为扇区整数倍
        if (toRead > remaining) toRead = remaining;      // remaining 亦保持扇区对齐
        if (r.sparse)
        {
            std::memset(out.data() + dstOff, 0, static_cast<size_t>(toRead));
            remaining -= toRead; 
            dstOff += static_cast<size_t>(toRead);
            continue;
        }
        ULONGLONG volOff = r.lcn * clusterSize;
        DWORD chunk = kRandIoChunkSize;
        ULONGLONG processedInRun = 0;
        while (processedInRun < toRead)
        {
            ULONGLONG left = toRead - processedInRun;
            DWORD cur = (static_cast<ULONGLONG>(chunk) > left) ? static_cast<DWORD>(left) : chunk;
            if (!ReadAt(hRandAttr, volOff + processedInRun, out.data() + dstOff + static_cast<size_t>(processedInRun), cur))
                return false;
            processedInRun += cur;
        }
        remaining -= toRead; 
        dstOff += static_cast<size_t>(toRead);
    }
    out.resize(static_cast<size_t>(dataSize));  // 截取逻辑内容长度
    return remaining == 0;
}

static bool ReadBootSector(HANDLE hInit, NTFS_BPB& outBpb)
{
    BYTE sector[512];
    if (!ReadAt(hInit, 0, sector, sizeof(sector))) return false;
    std::memcpy(&outBpb, sector, sizeof(NTFS_BPB));
    if (outBpb.BytesPerSector == 0 || outBpb.SectorsPerCluster == 0) return false;
    return true;
}

static DWORD CalcFileRecordSize(const NTFS_BPB& bpb)
{
    if (bpb.ClustersPerFileRecordSegment < 0)
    {
        BYTE shift = static_cast<BYTE>(-bpb.ClustersPerFileRecordSegment);
        if (shift > 31) return 4096;
        return 1u << shift;
    }
    ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
    ULONGLONG recordSize = clusterSize * static_cast<BYTE>(bpb.ClustersPerFileRecordSegment);
    if (recordSize > 0xFFFFFFFFUL) return 4096;
    return static_cast<DWORD>(recordSize);
}

static bool ReadMftRecordByLcn(HANDLE hInit, const NTFS_BPB& bpb, DWORD recordSize, ULONGLONG mftStartLcn, std::uint64_t recordNumber, std::vector<BYTE>& outRecord)
{
    ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
    if (mftStartLcn > 0xFFFFFFFFFFFFFFFFULL / clusterSize) return false;
    ULONGLONG mftOffset = mftStartLcn * clusterSize;
    if (recordNumber > 0xFFFFFFFFFFFFFFFFULL / recordSize) return false;
    ULONGLONG recordOffset = recordNumber * recordSize;
    if (mftOffset > 0xFFFFFFFFFFFFFFFFULL - recordOffset) return false;
    ULONGLONG offset = mftOffset + recordOffset;
    outRecord.resize(recordSize);
    if (!ReadAt(hInit, offset, outRecord.data(), recordSize)) return false;
    if (!ApplyUsaFixup(outRecord.data(), recordSize, bpb.BytesPerSector)) return false;
    return true;
}

static void BuildRunExtents(const std::vector<Run>& runs, ULONGLONG clusterSize, std::vector<RunExtent>& out)
{
    out.clear();
    out.reserve(runs.size());
    ULONGLONG vbo = 0;
    for (const Run& r : runs)
    {
        if (r.lenClusters > 0xFFFFFFFFFFFFFFFFULL / clusterSize) {
            out.clear();
            return;
        }
        ULONGLONG lenBytes = r.lenClusters * clusterSize;
        if (vbo > 0xFFFFFFFFFFFFFFFFULL - lenBytes) {
            out.clear();
            return;
        }
        out.push_back(RunExtent{vbo, lenBytes, r.lcn, r.sparse});
        vbo += lenBytes;
    }
}

static bool GetMftDataRuns(HANDLE hInit, const NTFS_BPB& bpb, DWORD recordSize, std::vector<Run>& outRuns, ULONGLONG& outMftDataBytes)
{
    std::vector<BYTE> rec0;
    if (!ReadMftRecordByLcn(hInit, bpb, recordSize, bpb.MftLcn, 0, rec0)) return false;
    const FILE_RECORD_HEADER* fr = reinterpret_cast<const FILE_RECORD_HEADER*>(rec0.data());
    if (fr->Signature != 'ELIF') return false;
    const BYTE* dataAttr = FindAttribute(rec0.data(), recordSize, ATTR_TYPE_DATA);
    if (!dataAttr) return false;
    const ATTR_HEADER_COMMON* ch = reinterpret_cast<const ATTR_HEADER_COMMON*>(dataAttr);
    if (ch->NonResident == 0)
    {
        const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(dataAttr);
        outRuns.clear(); outMftDataBytes = rh->ValueLength; return true;
    }
    const ATTR_HEADER_NONRESIDENT* nh = reinterpret_cast<const ATTR_HEADER_NONRESIDENT*>(dataAttr);
    DWORD runOff = nh->RunListOffset;
    if (runOff >= nh->Common.Length) return false;
    const BYTE* runlist = reinterpret_cast<const BYTE*>(dataAttr) + runOff;
    DWORD runlistLen = nh->Common.Length - runOff;
    if (!ParseRunList(runlist, runlistLen, outRuns)) return false;
    outMftDataBytes = nh->AllocatedSize;
    return true;
}

// ============================================================================
// MFT 记录位图(可选优化: 空闲的 MFT 记录整段不读)
// ============================================================================

// 读取 $MFT 的记录分配位图: $MFT(记录 0)的 $BITMAP 属性(0xB0), 位 i = 记录 i 是否已分配。
// 【切勿混淆】6 号记录的 $Bitmap 文件是"簇"分配位图, 位含义是卷上的簇, 与 MFT 记录号
// 无关——误用它会把大片空闲簇误判成空闲记录整段跳过, 造成大规模漏文件!
// 位图一般驻在记录 0; 属性溢出到扩展记录时按记录 0 的 $ATTRIBUTE_LIST(0x20) 找 0xB0 条目。
// 只读覆盖全部记录位的前缀 wantBytes 字节; 失败返回 false(调用方回退全量读取)。
// 注意: 原始卷句柄的 ReadFile 要求偏移与长度都按扇区对齐(见 ReadNonResidentValue 注释),
//       非驻留按扇区向上取整读取, 读完再截取逻辑长度。
static bool ReadMftRecordAtVbo(HANDLE h, const NTFS_BPB& bpb, DWORD recordSize,
    const RunExtentIndex& extentIndex, std::uint64_t recordNumber, std::vector<BYTE>& outRecord)
{
    if (recordNumber > 0xFFFFFFFFFFFFFFFFULL / recordSize) return false;
    const ULONGLONG vbo = recordNumber * recordSize;
    outRecord.resize(recordSize);
    if (!ReadMftBytesByExtents(h, bpb, extentIndex, vbo, outRecord.data(), recordSize, false)) return false;
    return ApplyUsaFixup(outRecord.data(), recordSize, bpb.BytesPerSector);
}

static bool ReadMftRecordBitmap(HANDLE hInit, const NTFS_BPB& bpb, DWORD recordSize,
    const RunExtentIndex& extentIndex, ULONGLONG wantBytes, std::vector<BYTE>& out)
{
    out.clear();
    if (wantBytes == 0) return false;

    const ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
    const ULONGLONG sectorSize = bpb.BytesPerSector ? bpb.BytesPerSector : 512;

    // 从一条记录里的 $BITMAP 属性头读出位图前缀(驻留直取; 非驻留解析 run 按前缀读)
    auto extract = [&](const BYTE* attr) -> bool
    {
        const ATTR_HEADER_COMMON* ch = reinterpret_cast<const ATTR_HEADER_COMMON*>(attr);
        if (ch->NonResident == 0)
        {
            const ATTR_HEADER_RESIDENT* rh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(attr);
            if (static_cast<ULONGLONG>(rh->ValueOffset) + rh->ValueLength > static_cast<ULONGLONG>(ch->Length)) return false;
            if (rh->ValueLength == 0) return false;
            // 位图允许只覆盖前缀：尾部未覆盖的记录由 BuildFreeStretches 按"在用"处理，
            // 不能因为位图长度略短就整张丢弃、直接退回全量读取。
            const ULONGLONG copyBytes = (std::min)(static_cast<ULONGLONG>(rh->ValueLength), wantBytes);
            out.assign(attr + rh->ValueOffset, attr + rh->ValueOffset + static_cast<size_t>(copyBytes));
            return true;
        }
        const ATTR_HEADER_NONRESIDENT* nh = reinterpret_cast<const ATTR_HEADER_NONRESIDENT*>(attr);
        if (nh->DataSize == 0) return false;
        DWORD runOff = nh->RunListOffset;
        if (runOff >= nh->Common.Length) return false;
        std::vector<Run> runs;
        if (!ParseRunList(attr + runOff, nh->Common.Length - runOff, runs)) return false;

        const ULONGLONG dataBytes = (std::min)(static_cast<ULONGLONG>(nh->DataSize), wantBytes);
        const ULONGLONG alignedWant = ((dataBytes + sectorSize - 1) / sectorSize) * sectorSize;
        out.resize(static_cast<size_t>(alignedWant));
        ULONGLONG remaining = alignedWant;
        size_t dstOff = 0;
        for (const Run& r : runs)
        {
            if (remaining == 0) break;
            ULONGLONG toRead = r.lenClusters * clusterSize;
            if (toRead > remaining) toRead = remaining;
            if (r.sparse)
            {
                std::memset(out.data() + dstOff, 0, static_cast<size_t>(toRead));
            }
            else
            {
                ULONGLONG volOff = r.lcn * clusterSize;
                ULONGLONG done = 0;
                while (done < toRead)
                {
                    ULONGLONG left = toRead - done;
                    DWORD cur = (static_cast<ULONGLONG>(kRandIoChunkSize) > left) ? static_cast<DWORD>(left) : kRandIoChunkSize;
                    if (!ReadAt(hInit, volOff + done, out.data() + dstOff + done, cur))
                    {
                        out.clear();
                        return false;
                    }
                    done += cur;
                }
            }
            remaining -= toRead;
            dstOff += static_cast<size_t>(toRead);
        }
        if (remaining != 0)
        {
            out.clear();
            return false;
        }
        out.resize(static_cast<size_t>(dataBytes));
        return true;
    };

    std::vector<BYTE> record;
    if (!ReadMftRecordAtVbo(hInit, bpb, recordSize, extentIndex, 0, record)) return false;

    const BYTE* bmp = FindAttribute(record.data(), recordSize, ATTR_TYPE_BITMAP);
    if (bmp && extract(bmp)) return true;

    // 记录 0 没有: 按其 $ATTRIBUTE_LIST 指向的扩展记录找 0xB0 条目
    const BYTE* list = FindAttribute(record.data(), recordSize, ATTR_TYPE_ATTRIBUTE_LIST);
    if (list)
    {
        const ATTR_HEADER_RESIDENT* lh = reinterpret_cast<const ATTR_HEADER_RESIDENT*>(list);
        if (lh->Common.NonResident == 0
            && static_cast<ULONGLONG>(lh->ValueOffset) + lh->ValueLength <= static_cast<ULONGLONG>(lh->Common.Length))
        {
            const BYTE* p = list + lh->ValueOffset;
            size_t left = lh->ValueLength;
            while (left >= sizeof(ATTRIBUTE_LIST_ENTRY))
            {
                const ATTRIBUTE_LIST_ENTRY* e = reinterpret_cast<const ATTRIBUTE_LIST_ENTRY*>(p);
                if (e->RecordLength < sizeof(ATTRIBUTE_LIST_ENTRY) || e->RecordLength > left) break;
                if (e->Type == ATTR_TYPE_BITMAP)
                {
                    const std::uint64_t extRec = FileRefToRecordNumber(e->BaseFileReference);
                    std::vector<BYTE> extRecord;
                    if (extRec != 0 && ReadMftRecordAtVbo(hInit, bpb, recordSize, extentIndex, extRec, extRecord))
                    {
                        const BYTE* extBmp = FindAttributeById(extRecord.data(), recordSize, ATTR_TYPE_BITMAP, e->AttributeId);
                        if (extBmp && extract(extBmp)) return true;
                    }
                }
                p += e->RecordLength;
                left -= e->RecordLength;
            }
        }
    }

    // 兜底: 顺扫前几条记录(正常情况到不了这里)
    for (std::uint32_t rec = 1; rec <= 15; ++rec)
    {
        if (!ReadMftRecordAtVbo(hInit, bpb, recordSize, extentIndex, rec, record)) return false;
        const BYTE* a = FindAttribute(record.data(), recordSize, ATTR_TYPE_BITMAP);
        if (a && extract(a)) return true;
    }
    return false;
}

// 从位图前缀提取连续空闲记录段: 位 i = MFT 记录 i 的分配状态(1=在用, 0=空闲)。
// 只保留长度 >= minRecords 的段(内部下限 8); 位图未覆盖到的记录按"在用"处理(保守不漏)。
static void BuildFreeStretches(const BYTE* bitmap, std::uint64_t bitmapBytes, std::uint64_t recordCount,
    DWORD recordSize, std::uint32_t minRecords, std::vector<FreeStretch>& out)
{
    out.clear();
    if (!bitmap || bitmapBytes == 0 || recordCount == 0 || recordSize == 0) return;
    if (minRecords < 8) minRecords = 8;

    const std::uint64_t bitsValid = std::min<std::uint64_t>(recordCount, bitmapBytes * 8);
    std::uint64_t runStart = 0;
    bool inRun = false;
    auto closeRun = [&](std::uint64_t endBit)
    {
        if (!inRun) return;
        inRun = false;
        if (endBit > runStart && endBit - runStart >= minRecords)
            out.push_back(FreeStretch{ runStart * static_cast<ULONGLONG>(recordSize),
                                       endBit * static_cast<ULONGLONG>(recordSize) });
    };

    std::uint64_t bit = 0;
    while (bit < bitsValid)
    {
        const BYTE b = bitmap[bit >> 3];
        const std::uint64_t byteEnd = std::min<std::uint64_t>(bitsValid, (bit | 7) + 1); // 本字节内有效位的终点
        if (b == 0xFF)
        {
            closeRun(bit); // 8 条全在用
            bit = byteEnd;
        }
        else if (b == 0x00)
        {
            if (!inRun) { runStart = bit; inRun = true; } // 8 条全空闲
            bit = byteEnd;
        }
        else
        {
            for (; bit < byteEnd; ++bit) // 混合字节: 逐位处理(位级起点/终点保持精确)
            {
                if (bitmap[bit >> 3] & (1u << (bit & 7)))
                    closeRun(bit);
                else if (!inRun) { runStart = bit; inRun = true; }
            }
        }
    }
    closeRun(bitsValid); // 收尾: 位图耗尽即视为"在用", 关闭未闭合的空闲段
}

} // namespace (anonymous)

// 最近一次 EnumerateNtfsMftEx 的统计快照(调用方未传 stats 时也留档), 诊断/核验用
static EnumerateOptions::EnumerateStats g_lastEnumerateStats;

std::wstring GetLastEnumerateStatsText()
{
    wchar_t line[128];
    std::wstring s;
    const auto add = [&s, &line](const wchar_t* label, std::uint64_t v)
    {
        swprintf(line, 128, L"%s: %llu\r\n", label, static_cast<unsigned long long>(v));
        s += line;
    };
    add(L"记录总数(recordsTotal)", g_lastEnumerateStats.recordsTotal);
    add(L"记录容量(recordCapacity=回调totalFiles)", g_lastEnumerateStats.recordCapacity);
    add(L"读取失败块(mftReadFailed)", g_lastEnumerateStats.mftReadFailed);
    add(L"USA修复失败(usaFixupFailed)", g_lastEnumerateStats.usaFixupFailed);
    add(L"签名无效(invalidSignature)", g_lastEnumerateStats.invalidSignature);
    add(L"解析失败(parseFailed)", g_lastEnumerateStats.parseFailed);
    add(L"已删除跳过(deletedSkipped)", g_lastEnumerateStats.deletedSkipped);
    add(L"空闲段跳过记录(freeRecordsSkipped)", g_lastEnumerateStats.freeRecordsSkipped);
    add(L"空闲段数量(freeSkipRanges)", g_lastEnumerateStats.freeSkipRanges);
    add(L"位图失败次数(bitmapReadFailed)", g_lastEnumerateStats.bitmapReadFailed);
    add(L"回调中止(callbackStopped)", g_lastEnumerateStats.callbackStopped);
    add(L"属性列表读取失败(attrListReadFailed)", g_lastEnumerateStats.attrListReadFailed);
    add(L"属性列表无效(attrListInvalid)", g_lastEnumerateStats.attrListInvalid);
    add(L"属性列表失败的记录数(recordsWithFailedAttrList)", g_lastEnumerateStats.recordsWithFailedAttrList);
    add(L"扩展记录读取失败(extRecordReadFailed)", g_lastEnumerateStats.extRecordReadFailed);
    add(L"扩展记录修复失败(extRecordFixupFailed)", g_lastEnumerateStats.extRecordFixupFailed);
    add(L"扩展记录签名无效(extRecordInvalidSig)", g_lastEnumerateStats.extRecordInvalidSig);
    add(L"扩展属性未找到(extAttrNotFound)", g_lastEnumerateStats.extAttrNotFound);
    add(L"无效扩展引用(invalidExtRecordRef)", g_lastEnumerateStats.invalidExtRecordRef);
    add(L"分段属性跳过(fragmentedAttrSkipped)", g_lastEnumerateStats.fragmentedAttrSkipped);
    return s;
}

bool EnumerateNtfsMftEx(wchar_t driveLetter, void* userCtx, EnumMftCallbackExFn callback, const EnumerateOptions& opt)
{
    if (!callback) return false;
    // 统计: 调用方给了就用调用方的, 否则记到模块级快照(取最近遍历统计 可查),
    // 供核验"记录总数 + 空闲段跳过 + 读取失败 = 记录容量"的完整性
    EnumerateOptions::EnumerateStats localStats;
    localStats.reset();
    EnumerateOptions::EnumerateStats* stats = opt.stats ? opt.stats : &localStats;
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = driveLetter;
    
    HANDLE hInit = CreateFileW(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);

    HANDLE hRandExt = CreateFileW(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);

    HANDLE hRandAttr = CreateFileW(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);

    HANDLE hSeq = INVALID_HANDLE_VALUE; // 顺序读句柄: 引导扇区确认记录尺寸后再开(决定是否无缓冲)

    if (hInit == INVALID_HANDLE_VALUE || hRandExt == INVALID_HANDLE_VALUE || hRandAttr == INVALID_HANDLE_VALUE) {
        if (hInit != INVALID_HANDLE_VALUE) CloseHandle(hInit);
        if (hRandExt != INVALID_HANDLE_VALUE) CloseHandle(hRandExt);
        if (hRandAttr != INVALID_HANDLE_VALUE) CloseHandle(hRandAttr);
        return false;
    }

    NTFS_BPB bpb;
    bool ok = false;
    DWORD recordSize = 0;
    std::vector<Run> mftRuns;
    std::vector<RunExtent> mftExtents;
    RunExtentIndex mftExtentIndex;
    ULONGLONG mftBytes = 0;

    do
    {
        if (!ReadBootSector(hInit, bpb)) break;
        recordSize = CalcFileRecordSize(bpb);
        if (recordSize == 0 || recordSize > (1024u * 1024u)) break;

        // 顺序读句柄默认无缓冲直读(FILE_FLAG_NO_BUFFERING): 免缓存管理器的一次整块拷贝,
        // 也不把别的进程的热文件挤出系统缓存。无缓冲要求偏移/长度/缓冲地址按扇区对齐:
        // 读取计划按记录边界对齐、缓冲按 4096 对齐分配, 这里只需记录尺寸是扇区的整数倍;
        // 不满足(罕见几何)或打开失败时自动退回缓冲读, 不影响正确性。
        {
            const DWORD sectorSize = bpb.BytesPerSector ? bpb.BytesPerSector : 512;
            const bool wantUnbuffered = opt.unbufferedRead && (recordSize % sectorSize == 0);
            const DWORD seqFlags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN
                | (wantUnbuffered ? FILE_FLAG_NO_BUFFERING : 0);
            hSeq = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, seqFlags, nullptr);
            if (hSeq == INVALID_HANDLE_VALUE && wantUnbuffered)
                hSeq = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (hSeq == INVALID_HANDLE_VALUE) break;
        }

        if (!GetMftDataRuns(hInit, bpb, recordSize, mftRuns, mftBytes)) break;
        stats->recordCapacity = static_cast<std::uint64_t>(mftBytes / recordSize);
        ULONGLONG clusterSize = static_cast<ULONGLONG>(bpb.BytesPerSector) * bpb.SectorsPerCluster;
        BuildRunExtents(mftRuns, clusterSize, mftExtents);
        if (mftExtents.empty() && !mftRuns.empty()) break;
        mftExtentIndex.Build(mftExtents);
        if (mftBytes < recordSize) break;

        // 可选优化: 按 $MFT 的 $BITMAP 属性(记录分配位图)把整段空闲(已删除/未分配)的
        // 记录标出来, 枚举时整段不读。任何一步失败都回退全量读取(freeSkips 保持空),
        // 绝不因优化失败而漏文件。
        std::vector<FreeStretch> freeSkips;
        if (opt.skipFreeRecords)
        {
            const std::uint64_t recordCount = static_cast<std::uint64_t>(mftBytes / recordSize);
            std::vector<BYTE> bitmap;
            if (ReadMftRecordBitmap(hInit, bpb, recordSize, mftExtentIndex, (recordCount + 7) / 8, bitmap))
            {
                BuildFreeStretches(bitmap.data(), bitmap.size(), recordCount, recordSize,
                    opt.skipFreeMinRecords, freeSkips);
                // 抽样自检: 每个待跳段取中点一条记录, 若其头部标着"在用"而位图却说空闲,
                // 说明位图来源有误——宁可整段不跳也绝不漏文件, 全部放弃回退全量读取。
                for (size_t i = 0; i < freeSkips.size(); ++i)
                {
                    const std::uint64_t probeRec = static_cast<std::uint64_t>(
                        (freeSkips[i].startVbo / recordSize + freeSkips[i].endVbo / recordSize) / 2);
                    std::vector<BYTE> probe(recordSize);
                    // 必须按 MFT 的 run 区段换算物理偏移；MFT 碎片化后
                    // mftStartLcn + recordNumber*recordSize 的线性公式会读到别的文件数据，
                    // 自检会把整张正确的位图误判成错误（F 盘 18 段实测）。
                    if (!ReadMftBytesByExtents(hInit, bpb, mftExtentIndex,
                            probeRec * static_cast<std::uint64_t>(recordSize), probe.data(),
                            recordSize, false)
                        || (reinterpret_cast<const FILE_RECORD_HEADER*>(probe.data())->Flags & FILE_RECORD_FLAG_IN_USE))
                    {
                        freeSkips.clear();
                        ++stats->bitmapReadFailed;
                        break;
                    }
                }
                stats->freeSkipRanges = freeSkips.size();
            }
            else
            {
                ++stats->bitmapReadFailed;
            }
        }

        // 传入 mftExtents 用于优化顺序遍历，传入 mftExtentIndex 用于随机访问
        ok = EnumerateFromStreamedMftEx(hSeq, hRandAttr, hRandExt, bpb, mftExtents, mftExtentIndex, recordSize, mftBytes, userCtx, callback, opt.streamBufferBytes, opt, stats,
            freeSkips.empty() ? nullptr : &freeSkips);

        g_NameDataBuffer.clear();
        g_NameDataBuffer.shrink_to_fit();
    } while (false);

    g_lastEnumerateStats = *stats; // 无论成败都留档, 供 取最近遍历统计 核验完整性

    CloseHandle(hInit);
    if (hSeq != INVALID_HANDLE_VALUE) CloseHandle(hSeq);
    CloseHandle(hRandExt);
    CloseHandle(hRandAttr);
    
    return ok;
}

} // namespace mft
