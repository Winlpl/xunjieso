#include "mft遍历.h"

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

namespace MFT遍历
{

namespace
{
#pragma pack(push, 1)
typedef struct
{
    BYTE 跳转指令[3];
    BYTE 厂商标识[8];
    WORD 每扇区字节;
    BYTE 每簇扇区数;
    WORD 保留扇区数;
    BYTE 保留1[3];
    WORD 保留2;
    BYTE 介质描述;
    WORD 保留3;
    WORD 每磁道扇区数;
    WORD 磁头数;
    DWORD 隐藏扇区数;
    DWORD 未用1;
    DWORD 未用2;
    ULONGLONG 总扇区数;
    ULONGLONG 主文件表起始簇;
    ULONGLONG 主文件表镜像簇;
    CHAR 每记录簇数;
    BYTE 未用3[3];
    CHAR 每索引簇数;
    BYTE 未用4[3];
    ULONGLONG 卷序列号;
    DWORD 校验和;
    BYTE 引导代码[426];
    WORD 扇区结束标记;
} NTFS引导扇区;

typedef struct
{
    DWORD 类型;
    DWORD 长度;
    BYTE 非驻留;
    BYTE 名长度;
    WORD 名偏移;
    WORD 标志;
    WORD 属性标识;
} 属性头公共;

typedef struct
{
    属性头公共 公共头;
    DWORD 值长度;
    WORD 值偏移;
    BYTE 驻留标志;
    BYTE 保留字段;
} 属性头驻留;

typedef struct
{
    属性头公共 公共头;
    ULONGLONG 起始虚拟簇;
    ULONGLONG 结束虚拟簇;
    WORD 运行表偏移;
    WORD 压缩单元;
    DWORD 填充;
    ULONGLONG 分配大小;
    ULONGLONG 数据大小;
    ULONGLONG 已初始化大小;
    ULONGLONG 压缩后大小;
} 属性头非驻留;

typedef struct
{
    DWORD 签名;
    WORD 修复数组偏移;
    WORD 修复数组数量;
    ULONGLONG 日志序列号;
    WORD 序列号;
    WORD 硬链接数;
    WORD 首个属性偏移;
    WORD 标志;
    DWORD 已用大小;
    DWORD 分配大小;
    ULONGLONG 基记录;
    WORD 下个属性标识;
    WORD 对齐字节;
    DWORD 记录号;
} 文件记录头;

// 注意:字段顺序必须严格对齐 NTFS $FILE_NAME (0x30) 磁盘布局,否则 实际大小/文件属性 会读到错位数据
// (例如把 文件属性=0x20(存档) 误当 实际大小,导致 1GB 文件显示 32 字节)。
typedef struct
{
    ULONGLONG 父目录引用;   // 0x00 父目录文件引用
    ULONGLONG 创建时间;      // 0x08 创建时间
    ULONGLONG 写入时间;     // 0x10 内容最后修改时间(资源管理器"修改日期")
    ULONGLONG 记录修改时间;        // 0x18 MFT 记录修改时间
    ULONGLONG 访问时间;    // 0x20 最后访问时间
    ULONGLONG 分配大小;     // 0x28 分配大小
    ULONGLONG 实际大小;          // 0x30 实际(逻辑)大小
    DWORD 文件属性;        // 0x38 文件属性
    DWORD 重解析或扩展属性;           // 0x3C 重解析点/EAs 联合(忽略)
    BYTE 文件名长度;         // 0x40 文件名长度(字符)
    BYTE 命名空间;           // 0x41 命名空间
    WCHAR 文件名[1];           // 0x42 文件名(UTF-16)
} 文件名属性;

typedef struct
{
    ULONGLONG 创建时间;
    ULONGLONG 写入时间;
    ULONGLONG 记录修改时间;
    ULONGLONG 访问时间;
    DWORD 文件属性;
    DWORD 最大版本;
    DWORD 版本号;
    DWORD 类标识;
    DWORD 保留1[4];
} 标准信息属性;

typedef struct
{
    DWORD 类型;
    WORD 记录长度;
    BYTE 名长度;
    BYTE 名偏移;
    ULONGLONG 起始虚拟簇;
    ULONGLONG 基文件引用;
    WORD 属性标识;
} 属性列表项;
#pragma pack(pop)

static const DWORD 属性类型_标准信息 = 0x10;
static const DWORD 属性类型_属性列表 = 0x20;
static const DWORD 属性类型_文件名 = 0x30;
static const DWORD 属性类型_数据 = 0x80;
static const DWORD 属性类型_位图 = 0xB0; // $BITMAP: MFT 记录分配位图($MFT 记录 0 内, 不是 6 号 $Bitmap 簇位图)
static const DWORD 属性类型_结束 = 0xFFFFFFFF;

static const WORD 记录标志_在用 = 0x0001;
static const WORD 记录标志_目录 = 0x0002;

// I/O 优化常量
static const DWORD 顺序读块字节 = 64 * 1024 * 1024;
static const DWORD 随机读块字节 = 1024 * 1024;
static const DWORD 默认流缓冲字节 = 32 * 1024 * 1024;
static const DWORD 最大流缓冲字节 = 512 * 1024 * 1024;
static const DWORD 非驻留名上限 = 64 * 1024;
static const DWORD 小读阈值 = 64 * 1024;
static const DWORD 大读阈值 = 1024 * 1024;

static thread_local std::vector<BYTE> 全局名称数据缓冲;

struct 运行段
{
    ULONGLONG 虚拟偏移;
    ULONGLONG 字节数;
    ULONGLONG 起始簇;
    bool 稀疏;
};

struct 运行段索引
{
    std::vector<ULONGLONG> 虚拟偏移表;
    const std::vector<运行段>* 运行段表 = nullptr;

    void 构建(const std::vector<运行段>& 运行段集合)
    {
        运行段表 = &运行段集合;
        虚拟偏移表.clear();
        虚拟偏移表.reserve(运行段集合.size());
        for (const auto& 段 : 运行段集合)
            虚拟偏移表.push_back(段.虚拟偏移);
    }

    __forceinline const 运行段* 查找(ULONGLONG 偏移) const
    {
        if (!运行段表 || 虚拟偏移表.empty()) return nullptr;
        auto 迭代器 = std::upper_bound(虚拟偏移表.begin(), 虚拟偏移表.end(), 偏移);
        if (迭代器 == 虚拟偏移表.begin()) return nullptr;
        --迭代器;
        size_t 序号 = std::distance(虚拟偏移表.begin(), 迭代器);
        const 运行段& 当前段 = (*运行段表)[序号];
        if (偏移 < 当前段.虚拟偏移 + 当前段.字节数)
            return &当前段;
        return nullptr;
    }
};

// $Bitmap 位图标记出的连续空闲 MFT 记录段(按 $MFT 内 VBO 寻址, 记录对齐)
struct 空闲段
{
    ULONGLONG 起始偏移;
    ULONGLONG 结束偏移; // 开区间
};

// ============================================================================
// 辅助函数声明
// ============================================================================
static __forceinline bool 读取卷(HANDLE 卷句柄, ULONGLONG 偏移, void* 缓冲, DWORD 字节数);
static __forceinline bool 应用修复(BYTE* 记录, DWORD 记录大小, DWORD 每扇区字节);
static bool 批量应用修复(BYTE* 缓冲, DWORD 总字节, DWORD 记录大小, DWORD 每扇区字节);
static __forceinline 文件标识 生成文件编号(std::uint64_t 记录号, std::uint16_t 序列号);
static __forceinline const BYTE* 查找属性(const BYTE* 记录, DWORD 记录大小, DWORD 类型);
static __forceinline const BYTE* 按标识查找属性(const BYTE* 记录, DWORD 记录大小, DWORD 类型, WORD 属性标识);
static __forceinline bool 取数据大小(const BYTE* 属性, ULONGLONG& 输出大小);
static __forceinline bool 取标准信息(const BYTE* 属性, DWORD 记录大小, ULONGLONG& 创建时间, ULONGLONG& 记录修改时间, ULONGLONG& 写入时间, ULONGLONG& 访问时间, std::uint32_t& 文件属性);
static __forceinline bool 取文件名信息(HANDLE 随机句柄, const NTFS引导扇区& 引导扇区, const BYTE* 属性, DWORD 记录大小, ULONGLONG& 父目录引用, std::wstring& 名称, BYTE& 命名空间, ULONGLONG& 创建时间, ULONGLONG& 记录修改时间, ULONGLONG& 写入时间, ULONGLONG& 访问时间, ULONGLONG& 实际大小, ULONGLONG& 分配大小, DWORD& 文件属性);
static bool 读非驻留值(HANDLE 随机句柄, const NTFS引导扇区& 引导扇区, const 属性头非驻留* 非驻留头, std::vector<BYTE>& 输出);
static bool 按运行段读记录(HANDLE 卷句柄, const NTFS引导扇区& 引导扇区, const 运行段索引& 运行段索引, ULONGLONG 虚拟偏移, BYTE* 目标, ULONGLONG 字节数, bool 顺序读);
static void 构建运行段(const std::vector<数据运行>& 运行表, ULONGLONG 簇字节, std::vector<运行段>& 输出);
static __forceinline std::uint64_t 引用转记录号(ULONGLONG 文件引用);
static __forceinline bool 解析运行表(const BYTE* 运行表, DWORD 运行表长, std::vector<数据运行>& 输出运行表);

// ============================================================================
// 批量预读取函数
// ============================================================================
static std::unordered_map<std::uint64_t, std::vector<BYTE>> 批量加载扩展记录(
    HANDLE 扩展句柄,
    const NTFS引导扇区& 引导扇区,
    const 运行段索引& 主文件表段索引,
    DWORD 记录大小,
    const std::vector<std::uint64_t>& 记录号表,
    std::uint64_t 记录总数上限,
    枚举选项::枚举统计* 统计)
{
    std::unordered_map<std::uint64_t, std::vector<BYTE>> 本地映射;

    if (记录号表.empty()) return 本地映射;

    // 排序以减少磁头运动
    std::vector<std::uint64_t> 记录号排序表 = 记录号表;
    std::sort(记录号排序表.begin(), 记录号排序表.end());

    // 去重
    记录号排序表.erase(std::unique(记录号排序表.begin(), 记录号排序表.end()), 记录号排序表.end());

    // 过滤无效记录号
    记录号排序表.erase(
        std::remove_if(记录号排序表.begin(), 记录号排序表.end(),
            [记录总数上限](std::uint64_t 记录号) {
                return 记录号 == 0 || 记录号 >= 记录总数上限;
            }),
        记录号排序表.end());

    if (记录号排序表.empty()) return 本地映射;

    std::unordered_set<std::uint64_t> 需要记录号集(记录号排序表.begin(), 记录号排序表.end());

    auto 插入映射 = [&本地映射, 记录大小](std::uint64_t 记录号, const BYTE* 数据) {
        auto& 目标向量 = 本地映射[记录号];
        目标向量.assign(数据, 数据 + 记录大小);
    };

    auto 处理区间 = [&](std::uint64_t 区间起点, std::uint64_t 区间终点) {
        std::uint64_t 当前起点 = 区间起点;
        std::vector<BYTE> 批缓冲;  // 复用缓冲区,避免循环内每次重新分配并清零
        while (当前起点 <= 区间终点)
        {
            std::uint64_t 记录个数 = 区间终点 - 当前起点 + 1;
            ULONGLONG 待读字节 = 记录个数 * 记录大小;
            
            const ULONGLONG 预取上限字节 = 16 * 1024 * 1024; 
            if (待读字节 > 预取上限字节) 待读字节 = 预取上限字节;
            
            std::uint64_t 读记录数 = 待读字节 / 记录大小;
            if (读记录数 == 0) 读记录数 = 1;
            
            待读字节 = 读记录数 * 记录大小;

            ULONGLONG 起始偏移 = 当前起点 * 记录大小;
            批缓冲.resize(static_cast<size_t>(待读字节));
            
            if (按运行段读记录(扩展句柄, 引导扇区, 主文件表段索引, 起始偏移, 批缓冲.data(), 待读字节, false))
            {
                for (std::uint64_t 记录号 = 当前起点; 记录号 < 当前起点 + 读记录数; ++记录号)
                {
                    if (!需要记录号集.count(记录号)) continue;
                    size_t 偏移 = static_cast<size_t>((记录号 - 当前起点) * 记录大小);
                    if (应用修复(批缓冲.data() + 偏移, 记录大小, 引导扇区.每扇区字节))
                    {
                        const 文件记录头* 扩展记录头 =
                            reinterpret_cast<const 文件记录头*>(批缓冲.data() + 偏移);
                        if (扩展记录头->签名 != 'ELIF' ||
                            (扩展记录头->标志 & 记录标志_在用) == 0)
                        {
                            if (统计) ++统计->扩展签名无效;
                            continue;
                        }
                        插入映射(记录号, 批缓冲.data() + 偏移);
                    }
                    else
                    {
                        if (统计) ++统计->扩展修复失败;
                    }
                }
            }
            else
            {
                if (统计) {
                    for (std::uint64_t 记录号 = 当前起点; 记录号 < 当前起点 + 读记录数; ++记录号)
                        if (需要记录号集.count(记录号)) ++统计->扩展读取失败;
                }
            }
            当前起点 += 读记录数;
        }
    };

    std::uint64_t 区间起 = 记录号排序表[0];
    std::uint64_t 区间止 = 记录号排序表[0];

    for (size_t 序号 = 1; 序号 < 记录号排序表.size(); ++序号)
    {
        std::uint64_t 当前记录号 = 记录号排序表[序号];
        
        if (当前记录号 != 区间止 + 1)
        {
            处理区间(区间起, 区间止);
            区间起 = 当前记录号;
            区间止 = 当前记录号;
        }
        else
        {
            区间止 = 当前记录号;
        }
    }

    处理区间(区间起, 区间止);

    return 本地映射;
}

// ============================================================================
// 核心函数：构建MFT记录信息
// ============================================================================
static bool 快速构建记录信息(
    HANDLE 属性句柄,
    HANDLE 扩展句柄,
    const NTFS引导扇区& 引导扇区,
    const 运行段索引& 主文件表段索引,
    DWORD 记录大小,
    std::uint64_t 记录号,
    std::uint64_t 记录总数上限,
    const BYTE* 记录,
    const 枚举选项& 选项,
    记录信息& 输出)
{
    const 文件记录头* 记录头 = reinterpret_cast<const 文件记录头*>(记录);
    if (记录头->签名 != 'ELIF') return false;

    // 初始化输出结构
    输出.文件名列表.clear();
    输出.属性列表.clear(); 
    输出.原始记录字节.clear(); 
    if (选项.捕获原始记录) {
        输出.原始记录字节.assign(记录, 记录 + 记录大小);
    } 

    输出.记录号 = 记录号;
    输出.序列号 = 记录头->序列号;
    输出.文件编号 = 生成文件编号(记录号, 记录头->序列号);
    输出.基记录 = 记录头->基记录;
    输出.是扩展记录 = (记录头->基记录 != 0);
    输出.签名 = 记录头->签名;
    输出.修复数组偏移 = 记录头->修复数组偏移;
    输出.修复数组数量 = 记录头->修复数组数量;
    输出.日志序列号 = 记录头->日志序列号;
    输出.首个属性偏移 = 记录头->首个属性偏移;
    输出.标志 = 记录头->标志;
    输出.已用大小 = 记录头->已用大小;
    输出.分配大小 = 记录头->分配大小;
    输出.下个属性标识 = 记录头->下个属性标识;
    输出.头内记录号 = 记录头->记录号;
    输出.在用 = (记录头->标志 & 记录标志_在用) != 0;
    输出.是目录 = (记录头->标志 & 记录标志_目录) != 0;
    输出.有效记录 = !输出.是扩展记录;
    输出.硬链接数 = 记录头->硬链接数;
    
    输出.有标准信息 = false;
    输出.有匿名数据 = false;
    输出.匿名数据大小 = 0;
    输出.标准文件属性 = 0;
    输出.标准创建时间 = 0; 
    输出.标准写入时间 = 0; 
    输出.标准访问时间 = 0;

    输出.文件名列表.reserve(8); 

    DWORD 偏移 = 记录头->首个属性偏移;
    // 严格边界检查
    if (偏移 >= 记录大小 || 偏移 >= 记录头->已用大小) return true;

    bool 已取标准信息 = false;
    bool 已取数据 = false;
    
    const BYTE* 属性列表指针 = nullptr;
    size_t 属性列表长度 = 0;
    std::vector<BYTE> 属性列表字节; 
    std::vector<std::uint64_t> 待取扩展引用;
    
    bool 属性列表失败 = false;
    bool 有属性列表 = false;
    bool 目录有可用基名 = false;
    const bool 需要扩展记录 = 选项.合并扩展文件名 ||
                               选项.合并扩展目录名 ||
                               选项.合并扩展数据大小;

    // 第一遍：处理主记录中的属性
    while (偏移 + sizeof(属性头公共) <= 记录大小 && 偏移 < 记录头->已用大小)
    {
        const 属性头公共* 属性头 = reinterpret_cast<const 属性头公共*>(记录 + 偏移);
        if (属性头->类型 == 属性类型_结束) break;
        
        if (属性头->长度 == 0) break;
        if (static_cast<ULONGLONG>(偏移) + 属性头->长度 > 记录大小) break;
        if (static_cast<ULONGLONG>(偏移) + 属性头->长度 > 记录头->已用大小) break;

        const BYTE* 属性 = 记录 + 偏移;
        
        if (属性头->类型 != 属性类型_标准信息 && 
            属性头->类型 != 属性类型_文件名 && 
            属性头->类型 != 属性类型_数据 && 
            属性头->类型 != 属性类型_属性列表)
        {
            偏移 += 属性头->长度;
            continue;
        }

        if (属性头->类型 == 属性类型_数据)
        {
            if (属性头->名长度 == 0 && !已取数据)
            {
                if (!属性头->非驻留)
                {
                    const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(属性);
                    输出.有匿名数据 = true;
                    输出.匿名数据大小 = 驻留头->值长度;
                    已取数据 = true;
                }
                else
                {
                    const 属性头非驻留* 非驻留头 = reinterpret_cast<const 属性头非驻留*>(属性);
                    输出.有匿名数据 = true;
                    输出.匿名数据大小 = 非驻留头->数据大小;
                    已取数据 = true;
                }
            }
        }
        else if (属性头->类型 == 属性类型_标准信息 && !已取标准信息)
        {
            ULONGLONG 记录修改时间 = 0;
            if (取标准信息(属性, 记录大小, 输出.标准创建时间, 记录修改时间, 输出.标准写入时间, 输出.标准访问时间, 输出.标准文件属性))
            {
                输出.有标准信息 = true;
                已取标准信息 = true;
            }
        }
        else if (属性头->类型 == 属性类型_文件名)
        {
            ULONGLONG 父引用 = 0;
            std::wstring 名称; 
            BYTE 命名空间 = 0;
            ULONGLONG 创建时间 = 0, 记录修改时间 = 0, 写入时间 = 0, 访问时间 = 0, 实际大小 = 0, 分配大小 = 0;
            DWORD 文件属性 = 0;
            if (取文件名信息(属性句柄, 引导扇区, 属性, 记录大小, 父引用, 名称, 命名空间, 创建时间, 记录修改时间, 写入时间, 访问时间, 实际大小, 分配大小, 文件属性))
            {
                文件名信息 文件名条目;
                文件名条目.父目录引用 = 父引用;
                文件名条目.命名空间 = 命名空间;
                文件名条目.文件属性 = 文件属性;
                文件名条目.实际大小 = 实际大小;
                文件名条目.分配大小 = 分配大小;
                文件名条目.创建时间 = 创建时间;
                文件名条目.记录修改时间 = 记录修改时间;
                文件名条目.写入时间 = 写入时间;
                文件名条目.访问时间 = 访问时间;
                文件名条目.名称 = std::move(名称); 
                输出.文件名列表.push_back(std::move(文件名条目));
            }
        }
        else if (属性头->类型 == 属性类型_属性列表 && 属性列表指针 == nullptr &&
                 需要扩展记录)
        {
            有属性列表 = true;
            
            if (属性头->非驻留 == 0)
            {
                const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(属性);
                
                if (驻留头->值偏移 >= 驻留头->公共头.长度) {
                    if (选项.统计) ++选项.统计->属性列表无效;
                    属性列表失败 = true;
                }
                else if (static_cast<ULONGLONG>(驻留头->值偏移) + 驻留头->值长度 > 驻留头->公共头.长度) {
                    if (选项.统计) ++选项.统计->属性列表无效;
                    属性列表失败 = true;
                }
                else {
                    属性列表指针 = 属性 + 驻留头->值偏移;
                    属性列表长度 = 驻留头->值长度;
                }
            }
            else
            {
                const 属性头非驻留* 非驻留头 = reinterpret_cast<const 属性头非驻留*>(属性);
                if (!读非驻留值(属性句柄, 引导扇区, 非驻留头, 属性列表字节))
                {
                    属性列表失败 = true;
                    if (选项.统计) ++选项.统计->属性列表读取失败;
                }
                else
                {
                    属性列表指针 = 属性列表字节.data();
                    属性列表长度 = 属性列表字节.size();
                }
            }
        }
        偏移 += 属性头->长度;
    }

    if (有属性列表 && 属性列表失败)
    {
        if (选项.统计) ++选项.统计->属性列表失败记录数;
    }
    
    // 第二遍：处理属性列表（扩展记录）
    if (输出.是目录) {
        for (const auto& 名项 : 输出.文件名列表) {
            if (名项.命名空间 != 2) {  // 2 = DOS 8.3 短名，索引层本来就不入库
                目录有可用基名 = true;
                break;
            }
        }
    }
    const bool 允许目录扩展名 =
        输出.是目录 && 选项.合并扩展目录名 && !目录有可用基名;
    if (属性列表指针 != nullptr && 属性列表长度 >= sizeof(属性列表项))
    {
        const BYTE* 游标 = 属性列表指针;
        size_t 剩余 = 属性列表长度;
        
        // 第二遍之一：收集扩展记录号
        while (剩余 >= sizeof(属性列表项))
        {
            const 属性列表项* 列表项 = reinterpret_cast<const 属性列表项*>(游标);
            
            if (列表项->记录长度 == 0) break;
            if (列表项->记录长度 < sizeof(属性列表项)) break;
            if (列表项->记录长度 > 剩余) break;

            bool 需要处理 = false;
            
            if (列表项->起始虚拟簇 != 0) {
                if (列表项->类型 == 属性类型_文件名 || 
                    (列表项->类型 == 属性类型_数据 && 列表项->名长度 == 0)) {
                    if (选项.统计) ++选项.统计->分段属性跳过;
                }
            }
            else {
                if (列表项->类型 == 属性类型_数据 && 列表项->名长度 == 0 && !已取数据 &&
                    选项.合并扩展数据大小) {
                    需要处理 = true;
                }
                else if (列表项->类型 == 属性类型_文件名 &&
                         (选项.合并扩展文件名 || 允许目录扩展名)) {
                    需要处理 = true;
                }
            }

            if (需要处理)
            {
                std::uint64_t 扩展记录号 = 引用转记录号(列表项->基文件引用);
                
                if (扩展记录号 == 0 || 扩展记录号 >= 记录总数上限) {
                    if (选项.统计) ++选项.统计->无效扩展引用;
                }
                else {
                    待取扩展引用.push_back(扩展记录号);
                }
            }
            
            游标 += 列表项->记录长度;
            剩余 -= 列表项->记录长度;
        }

        bool 启用预取 = (待取扩展引用.size() >= 2);
        std::unordered_map<std::uint64_t, std::vector<BYTE>> 本地缓存;

        if (启用预取)
        {
            本地缓存 = 批量加载扩展记录(扩展句柄, 引导扇区, 主文件表段索引, 记录大小, 
                待取扩展引用, 记录总数上限, 选项.统计);
        }

        // 第二遍之二：处理属性列表条目
        游标 = 属性列表指针;
        剩余 = 属性列表长度;
        
        while (剩余 >= sizeof(属性列表项))
        {
            const 属性列表项* 列表项 = reinterpret_cast<const 属性列表项*>(游标);
            
            if (列表项->记录长度 == 0) break;
            if (列表项->记录长度 < sizeof(属性列表项)) break;
            if (列表项->记录长度 > 剩余) break;

            if (列表项->类型 != 属性类型_数据 && 列表项->类型 != 属性类型_文件名)
            {
                游标 += 列表项->记录长度;
                剩余 -= 列表项->记录长度;
                continue;
            }

            if (列表项->起始虚拟簇 != 0) {
                游标 += 列表项->记录长度;
                剩余 -= 列表项->记录长度;
                continue;
            }

            // 2.1 只为需要处理的条目收集了扩展记录号；这里同步跳过不需要的条目，
            // 否则即使不合并文件名，仍会逐条回读 $FILE_NAME 扩展记录，反而更慢。
            if (列表项->类型 == 属性类型_文件名 &&
                !(选项.合并扩展文件名 || 允许目录扩展名)) {
                游标 += 列表项->记录长度;
                剩余 -= 列表项->记录长度;
                continue;
            }
            if (列表项->类型 == 属性类型_数据 &&
                (!选项.合并扩展数据大小 || 已取数据)) {
                游标 += 列表项->记录长度;
                剩余 -= 列表项->记录长度;
                continue;
            }

            std::uint64_t 扩展记录号 = 引用转记录号(列表项->基文件引用);
            
            if (扩展记录号 == 0 || 扩展记录号 >= 记录总数上限) {
                游标 += 列表项->记录长度;
                剩余 -= 列表项->记录长度;
                continue;
            }

            const BYTE* 扩展记录 = nullptr;
            std::vector<BYTE> 临时缓冲;

            if (启用预取)
            {
                auto 迭代器 = 本地缓存.find(扩展记录号);
                if (迭代器 != 本地缓存.end()) {
                    扩展记录 = 迭代器->second.data();
                }
            }

            if (!扩展记录)
            {
                临时缓冲.resize(记录大小);
                ULONGLONG 虚拟偏移 = 扩展记录号 * 记录大小;
                
                if (!按运行段读记录(扩展句柄, 引导扇区, 主文件表段索引, 虚拟偏移, 临时缓冲.data(), 记录大小, false))
                {
                    if (选项.统计) ++选项.统计->扩展读取失败;
                }
                else if (!应用修复(临时缓冲.data(), 记录大小, 引导扇区.每扇区字节))
                {
                    if (选项.统计) ++选项.统计->扩展修复失败;
                }
                else
                {
                    const 文件记录头* 扩展记录头 = reinterpret_cast<const 文件记录头*>(临时缓冲.data());
                    if (扩展记录头->签名 != 'ELIF')
                    {
                        if (选项.统计) ++选项.统计->扩展签名无效;
                    }
                    else
                    {
                        扩展记录 = 临时缓冲.data();
                    }
                }
            }

            if (扩展记录)
            {
                const 文件记录头* 扩展记录头 =
                    reinterpret_cast<const 文件记录头*>(扩展记录);
                const std::uint64_t 期望基记录 =
                    输出.是扩展记录 ? 引用转记录号(输出.基记录) : 记录号;
                const bool 基记录自身 = (扩展记录号 == 期望基记录);
                if (扩展记录头->签名 != 'ELIF' ||
                    (扩展记录头->标志 & 记录标志_在用) == 0 ||
                    (!基记录自身 && 引用转记录号(扩展记录头->基记录) != 期望基记录))
                {
                    if (选项.统计) ++选项.统计->扩展签名无效;
                    扩展记录 = nullptr;
                }
            }

            if (扩展记录)
            {
                const BYTE* 扩展属性 = 按标识查找属性(扩展记录, 记录大小, 列表项->类型, 列表项->属性标识);
                if (扩展属性)
                {
                    if (列表项->类型 == 属性类型_数据 && 列表项->名长度 == 0 && !已取数据)
                    {
                        ULONGLONG 数据大小 = 0;
                        if (取数据大小(扩展属性, 数据大小))
                        {
                            输出.有匿名数据 = true;
                            输出.匿名数据大小 = 数据大小;
                            已取数据 = true;
                        }
                    }
                    else if (列表项->类型 == 属性类型_文件名 &&
                             (选项.合并扩展文件名 || 允许目录扩展名))
                    {
                        ULONGLONG 父引用 = 0;
                        std::wstring 名称; 
                        BYTE 命名空间 = 0;
                        ULONGLONG 创建时间 = 0, 记录修改时间 = 0, 写入时间 = 0, 访问时间 = 0, 实际大小 = 0, 分配大小 = 0;
                        DWORD 文件属性 = 0;
                        if (取文件名信息(属性句柄, 引导扇区, 扩展属性, 记录大小, 父引用, 名称, 命名空间, 创建时间, 记录修改时间, 写入时间, 访问时间, 实际大小, 分配大小, 文件属性))
                        {
                            bool 已存在 = false;
                            for (const auto& 文件名项 : 输出.文件名列表)
                            {
                                if (文件名项.命名空间 == 命名空间 && 文件名项.父目录引用 == 父引用 && 文件名项.名称 == 名称)
                                {
                                    已存在 = true;
                                    break;
                                }
                            }
                            
                            if (!已存在)
                            {
                                文件名信息 文件名条目;
                                文件名条目.父目录引用 = 父引用;
                                文件名条目.命名空间 = 命名空间;
                                文件名条目.文件属性 = 文件属性;
                                文件名条目.实际大小 = 实际大小;
                                文件名条目.分配大小 = 分配大小;
                                文件名条目.创建时间 = 创建时间;
                                文件名条目.记录修改时间 = 记录修改时间;
                                文件名条目.写入时间 = 写入时间;
                                文件名条目.访问时间 = 访问时间;
                                文件名条目.名称 = std::move(名称); 
                                输出.文件名列表.push_back(std::move(文件名条目));
                            }
                        }
                    }
                }
                else
                {
                    if (选项.统计) ++选项.统计->扩展属性缺失;
                }
            }
            
            游标 += 列表项->记录长度;
            剩余 -= 列表项->记录长度;
        }
    }

    return true;
}

// ============================================================================
// 读取计划: 把 $MFT 按记录边界切成一段段顺序块, 空闲段在此整段剔除
// ============================================================================
static const ULONGLONG 计划最小块字节 = 1ull * 1024 * 1024;
static const ULONGLONG 计划最大块字节 = 32ull * 1024 * 1024;

// 一段连续的 $MFT 读取块(记录对齐): 执行时可同步读、异步在飞或稀疏补零
struct 计划读块
{
    ULONGLONG 虚拟偏移;        // $MFT 内逻辑偏移(记录对齐, 记录号 = 虚拟偏移 / 记录大小)
    ULONGLONG 物理偏移; // 卷内物理偏移(稀疏 时无效)
    DWORD 字节数;          // 块长(记录对齐)
    bool 稀疏;          // 稀疏块: 不发 IO, 出队时补零
};

static void 构建读取计划(const std::vector<运行段>& 主文件表运行段表, const NTFS引导扇区& 引导扇区,
    ULONGLONG 主文件表字节, std::uint64_t 记录总数, DWORD 记录大小,
    const std::vector<空闲段>* 空闲段表, ULONGLONG 块字节,
    枚举选项::枚举统计* 统计, std::vector<计划读块>& 输出)
{
    输出.clear();
    const ULONGLONG 主文件表上限偏移 = std::min<ULONGLONG>(主文件表字节, 记录总数 * 记录大小);
    if (主文件表上限偏移 == 0) return;

    const ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
    size_t 空闲段序号 = 0;

    for (const auto& 运行段 : 主文件表运行段表)
    {
        // 运行段 可用区间对齐到记录边界: $MFT 在 VBO 上全局连续编址, 首尾不足一条
        // 完整记录的残段本就解析不出, 对齐后记录号与物理偏移才严格对应(记录尺寸不是
        // 簇整数倍的罕见几何下也对得上)
        ULONGLONG 当前偏移 = (运行段.虚拟偏移 + 记录大小 - 1) / 记录大小 * 记录大小;
        ULONGLONG 运行段止 = std::min<ULONGLONG>(运行段.虚拟偏移 + 运行段.字节数, 主文件表上限偏移);
        运行段止 = 运行段止 / 记录大小 * 记录大小;

        while (当前偏移 < 运行段止)
        {
            // 消费已完全落在 当前偏移 之前的空闲段
            while (空闲段表 && 空闲段序号 < 空闲段表->size() && (*空闲段表)[空闲段序号].结束偏移 <= 当前偏移)
                ++空闲段序号;

            if (空闲段表 && 空闲段序号 < 空闲段表->size() && (*空闲段表)[空闲段序号].起始偏移 <= 当前偏移)
            {
                // 当前偏移 处于空闲段内: 整段剔除(不进读取计划), 至多推进到本 运行段 末尾
                const ULONGLONG 区间止 = std::min<ULONGLONG>((*空闲段表)[空闲段序号].结束偏移, 运行段止);
                if (统计) 统计->空闲记录跳过 += (区间止 - 当前偏移) / 记录大小;
                当前偏移 = 区间止;
                continue;
            }

            ULONGLONG 块尾 = std::min<ULONGLONG>(当前偏移 + 块字节, 运行段止);
            if (空闲段表 && 空闲段序号 < 空闲段表->size() && (*空闲段表)[空闲段序号].起始偏移 < 块尾)
                块尾 = (*空闲段表)[空闲段序号].起始偏移; // 空闲段起点截短本块(两端均记录对齐)

            计划读块 块;
            块.虚拟偏移 = 当前偏移;
            块.字节数 = static_cast<DWORD>(块尾 - 当前偏移);
            块.稀疏 = 运行段.稀疏;
            块.物理偏移 = 运行段.稀疏 ? 0 : 运行段.起始簇 * 簇字节 + (当前偏移 - 运行段.虚拟偏移);
            输出.push_back(块);
            当前偏移 = 块尾;
        }
    }
}

// 解析一块已读入的记录缓冲并逐条回调; 返回 false = 用户回调要求停止
static bool 解析记录块(const BYTE* 缓冲, std::uint64_t 首记录号, std::uint64_t 缓冲记录数,
    std::uint64_t 记录总数, HANDLE 属性句柄, HANDLE 扩展句柄, const NTFS引导扇区& 引导扇区,
    const 运行段索引& 主文件表段索引, DWORD 记录大小, void* 用户上下文, 枚举回调 回调,
    const 枚举选项& 选项, 枚举选项::枚举统计* 统计, 记录信息& 信息)
{
    for (std::uint64_t 块内序号 = 0; 块内序号 < 缓冲记录数; ++块内序号)
    {
        const std::uint64_t 当前记录号 = 首记录号 + 块内序号;
        if (当前记录号 >= 记录总数) break;
        if (统计) ++统计->记录总数;

        BYTE* 记录指针 = const_cast<BYTE*>(缓冲) + static_cast<size_t>(块内序号 * 记录大小);

        if (!应用修复(记录指针, 记录大小, 引导扇区.每扇区字节))
        {
            if (统计) ++统计->修复失败数;
            continue;
        }

        const 文件记录头* 记录头 = reinterpret_cast<const 文件记录头*>(记录指针);
        if (记录头->签名 != 'ELIF')
        {
            if (统计) ++统计->签名无效数;
            continue;
        }
        if (选项.跳过已删除 && (记录头->标志 & 记录标志_在用) == 0)
        {
            if (统计) ++统计->已删除跳过;
            continue;
        }

        if (!快速构建记录信息(属性句柄, 扩展句柄, 引导扇区, 主文件表段索引, 记录大小,
            当前记录号, 记录总数, 记录指针, 选项, 信息))
        {
            if (统计) ++统计->解析失败数;
            continue;
        }

        if (!回调(用户上下文, 信息, static_cast<int>(当前记录号), static_cast<int>(记录总数)))
        {
            if (统计) ++统计->回调中止数;
            return false;
        }
    }
    return true;
}

// 执行读取计划: 在飞读取数 路读在飞, 解析当前块时磁盘已在读后面 K-1 块,
// 总耗时趋近 max(读盘, 解析) 而不是二者之和(同步读则严格等于二者之和)
static bool 执行读取计划(HANDLE 顺序句柄, HANDLE 属性句柄, HANDLE 扩展句柄,
    const std::vector<计划读块>& 读取计划, DWORD 块字节, DWORD 记录大小,
    std::uint64_t 记录总数, const NTFS引导扇区& 引导扇区, const 运行段索引& 主文件表段索引,
    void* 用户上下文, 枚举回调 回调, const 枚举选项& 选项,
    枚举选项::枚举统计* 统计, int 在飞读取数, 记录信息& 信息)
{
    if (读取计划.empty()) return true;
    if (在飞读取数 < 1) 在飞读取数 = 1;
    if (在飞读取数 > 64) 在飞读取数 = 64;
    const size_t 槽位数 = static_cast<size_t>(在飞读取数);
    const size_t 块总数 = 读取计划.size();

    struct 读槽位
    {
        BYTE* 缓冲 = nullptr;
        OVERLAPPED 重叠体 {};
        bool 在飞 = false; // ERROR_IO_PENDING 中, 出队时 GetOverlappedResult
        bool 失败 = false;  // 提交即失败, 出队时计数
        bool 补零 = false;    // 稀疏块: 不发 IO, 出队时补零
    };
    std::vector<读槽位> 读槽表(槽位数);

    // 无缓冲读要求缓冲地址按扇区对齐; 缓冲读下对齐同样无害
    const DWORD 对齐字节 = std::max<DWORD>(4096, 引导扇区.每扇区字节 ? 引导扇区.每扇区字节 : 512);
    for (size_t 槽位 = 0; 槽位 < 槽位数; ++槽位)
    {
        读槽表[槽位].缓冲 = static_cast<BYTE*>(_aligned_malloc(块字节, 对齐字节));
        if (!读槽表[槽位].缓冲)
        {
            for (size_t 预发序号 = 0; 预发序号 < 槽位; ++预发序号) _aligned_free(读槽表[预发序号].缓冲);
            return false;
        }
    }

    auto 提交 = [&](读槽位& 槽位, const 计划读块& 读取块)
    {
        槽位.在飞 = false;
        槽位.失败 = false;
        槽位.补零 = 读取块.稀疏;
        if (读取块.稀疏) return; // 出队时补零, 不发 IO
        ZeroMemory(&槽位.重叠体, sizeof(槽位.重叠体));
        槽位.重叠体.Offset = static_cast<DWORD>(读取块.物理偏移);
        槽位.重叠体.OffsetHigh = static_cast<DWORD>(读取块.物理偏移 >> 32);
        // 异步句柄的 ReadFile 字节数出参必须传 NULL(非 NULL 结果不可靠), 完成量统一在
        // 等待数据经 GetOverlappedResult 校验：同步完成时内部状态已终态，出队立即返回
        if (!ReadFile(顺序句柄, 槽位.缓冲, 读取块.字节数, nullptr, &槽位.重叠体))
        {
            if (GetLastError() == ERROR_IO_PENDING) 槽位.在飞 = true;
            else 槽位.失败 = true;
        }
        else
        {
            槽位.在飞 = true; // 同步完成也走出队通道, 与异步统一校验
        }
    };

    // 出队一块: 主路径(无缓冲/异步)失败时经缓冲句柄按 运行段 索引重试补读——
    // 一次失败不再静默丢掉整块记录(8MB≈8千条), 只有重试也失败才计入 读取失败块
    auto 等待数据 = [&](读槽位& 槽位, const 计划读块& 读取块) -> bool // 该块数据是否可用
    {
        if (槽位.补零)
        {
            ZeroMemory(槽位.缓冲, 读取块.字节数);
            return true;
        }
        if (槽位.在飞)
        {
            DWORD 完成量 = 0;
            if (GetOverlappedResult(顺序句柄, &槽位.重叠体, &完成量, TRUE) && 完成量 == 读取块.字节数)
            {
                槽位.在飞 = false;
                return true;
            }
            槽位.在飞 = false; // 失败/短读: 落到下面的重试
        }
        else if (!槽位.失败)
        {
            return true; // 理论不可达(未发 IO 也未失败): 防御性放行
        }
        槽位.失败 = false;

        if (按运行段读记录(扩展句柄, 引导扇区, 主文件表段索引, 读取块.虚拟偏移, 槽位.缓冲, 读取块.字节数, false))
            return true;
        if (统计) ++统计->读取失败块;
        return false;
    };

    bool 已停止 = false;
    bool 读取失败 = false;
    std::vector<bool> 已提交(块总数, false);
    for (size_t 块序号 = 0; 块序号 < 块总数 && !已停止; ++块序号)
    {
        // 预发后续 K-1 块(槽位 = 序号模 K: 当前块的槽位在上轮已被回收)
        for (size_t 预发序号 = 0; 预发序号 < 槽位数; ++预发序号)
        {
            const size_t 序号 = 块序号 + 预发序号;
            if (序号 >= 块总数) break;
            if (!已提交[序号])
            {
                提交(读槽表[序号 % 槽位数], 读取计划[序号]);
                已提交[序号] = true;
            }
        }

        读槽位& 槽位 = 读槽表[块序号 % 槽位数];
        if (等待数据(槽位, 读取计划[块序号]))
        {
            if (!解析记录块(槽位.缓冲, 读取计划[块序号].虚拟偏移 / 记录大小, 读取计划[块序号].字节数 / 记录大小,
                记录总数, 属性句柄, 扩展句柄, 引导扇区, 主文件表段索引, 记录大小,
                用户上下文, 回调, 选项, 统计, 信息))
            {
                已停止 = true; // 用户回调要求停止: 回收在飞读取后退出
            }
        }
        else
        {
            读取失败 = true; // 读盘失败绝不能静默跳块, 由调用方整体回滚
        }
    }

    for (size_t 槽位 = 0; 槽位 < 槽位数; ++槽位)
    {
        if (读槽表[槽位].在飞)
        {
            DWORD 完成量 = 0;
            CancelIoEx(顺序句柄, &读槽表[槽位].重叠体);
            GetOverlappedResult(顺序句柄, &读槽表[槽位].重叠体, &完成量, TRUE); // 句柄关闭前必须排空在飞 IO
            读槽表[槽位].在飞 = false;
        }
        _aligned_free(读槽表[槽位].缓冲);
    }
    return !读取失败;
}

// ============================================================================
// 枚举主循环: 构建读取计划(空闲段剔除) + 在飞流水线执行
// ============================================================================
static bool 从流式记录枚举(
    HANDLE 顺序句柄,
    HANDLE 属性句柄,
    HANDLE 扩展句柄,
    const NTFS引导扇区& 引导扇区,
    const std::vector<运行段>& 主文件表运行段表,
    const 运行段索引& 主文件表段索引,
    DWORD 记录大小,
    ULONGLONG 主文件表字节,
    void* 用户上下文,
    枚举回调 回调,
    std::uint32_t 流缓冲字节,
    const 枚举选项& 选项,
    枚举选项::枚举统计* 统计,
    const std::vector<空闲段>* 空闲段表)
{
    if (记录大小 == 0 || !回调) return false;
    if (流缓冲字节 < 默认流缓冲字节) 流缓冲字节 = 默认流缓冲字节;
    if (流缓冲字节 > 最大流缓冲字节) 流缓冲字节 = 最大流缓冲字节;

    const std::uint64_t 记录总数 = static_cast<std::uint64_t>(主文件表字节 / 记录大小);
    if (记录总数 == 0) return true;

    int 在飞读取数 = 选项.在飞读取数;
    if (在飞读取数 < 1) 在飞读取数 = 1;
    if (在飞读取数 > 64) 在飞读取数 = 64;

    // 总缓冲预算 = 流缓冲字节, 均分给各在飞槽位(总内存占用与原先单缓冲一致)
    ULONGLONG 块字节 = static_cast<ULONGLONG>(流缓冲字节) / 在飞读取数;
    if (块字节 < 计划最小块字节) 块字节 = 计划最小块字节;
    if (块字节 > 计划最大块字节) 块字节 = 计划最大块字节;
    块字节 = 块字节 / 记录大小 * 记录大小;
    if (块字节 == 0) 块字节 = 记录大小;

    std::vector<计划读块> 读取计划;
    构建读取计划(主文件表运行段表, 引导扇区, 主文件表字节, 记录总数, 记录大小, 空闲段表, 块字节, 统计, 读取计划);

    static thread_local 记录信息 线程局部记录信息;
    return 执行读取计划(顺序句柄, 属性句柄, 扩展句柄, 读取计划, static_cast<DWORD>(块字节),
        记录大小, 记录总数, 引导扇区, 主文件表段索引, 用户上下文, 回调, 选项, 统计, 在飞读取数, 线程局部记录信息);
}

// ============================================================================
// 辅助函数实现
// ============================================================================
static __forceinline 文件标识 生成文件编号(std::uint64_t 记录号, std::uint16_t 序列号)
{
    return static_cast<文件标识>((static_cast<std::uint64_t>(序列号) << 48) | (记录号 & 0x0000FFFFFFFFFFFFULL));
}

static __forceinline std::uint64_t 引用转记录号(ULONGLONG 文件引用)
{
    return static_cast<std::uint64_t>(文件引用 & 0x0000FFFFFFFFFFFFULL);
}

static __forceinline bool 解析运行表(const BYTE* 运行表, DWORD 运行表长, std::vector<数据运行>& 输出运行表)
{
    输出运行表.clear();
    ULONGLONG 当前簇号 = 0;
    DWORD 位置 = 0;
    while (位置 < 运行表长)
    {
        BYTE 头 = 运行表[位置++];
        if (头 == 0) break;
        BYTE 字节数 = 头 & 0x0F;
        BYTE 偏移字节数 = (头 >> 4) & 0x0F;
        if (字节数 == 0 || 字节数 > 8 || 偏移字节数 > 8) return false;
        if (位置 + 字节数 + 偏移字节数 > 运行表长) return false;
        ULONGLONG 运行簇数 = 0;
        for (BYTE 字节序号 = 0; 字节序号 < 字节数; ++字节序号)
            运行簇数 |= (static_cast<ULONGLONG>(运行表[位置++]) << (8 * 字节序号));
        bool 稀疏 = (偏移字节数 == 0);
        LONGLONG 运行偏移 = 0;
        if (偏移字节数 > 0)
        {
            ULONGLONG 临时值 = 0;
            for (BYTE 字节序号 = 0; 字节序号 < 偏移字节数; ++字节序号)
                临时值 |= (static_cast<ULONGLONG>(运行表[位置++]) << (8 * 字节序号));
            if (临时值 & (1ULL << (偏移字节数 * 8 - 1)))
            {
                ULONGLONG 掩码 = (~0ULL) << (偏移字节数 * 8);
                临时值 |= 掩码;
            }
            运行偏移 = static_cast<LONGLONG>(临时值);
        }
        if (!稀疏)
            当前簇号 = static_cast<ULONGLONG>(static_cast<LONGLONG>(当前簇号) + 运行偏移);
        输出运行表.push_back(数据运行{当前簇号, 运行簇数, 稀疏});
    }
    return true;
}

static __forceinline bool 读取卷(HANDLE 卷句柄, ULONGLONG 偏移, void* 缓冲, DWORD 字节数)
{
    if (字节数 == 0) return true;
    
    OVERLAPPED 重叠体 = {0};
    重叠体.Offset = static_cast<DWORD>(偏移);
    重叠体.OffsetHigh = static_cast<DWORD>(偏移 >> 32);
    
    DWORD 完成量 = 0;
    BOOL 结果 = ReadFile(卷句柄, 缓冲, 字节数, &完成量, &重叠体);
    
    if (!结果)
    {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (!GetOverlappedResult(卷句柄, &重叠体, &完成量, TRUE)) return false;
    }
    return 完成量 == 字节数;
}

static bool 按运行段读记录(HANDLE 卷句柄, const NTFS引导扇区& 引导扇区, const 运行段索引& 运行段索引, ULONGLONG 虚拟偏移, BYTE* 目标, ULONGLONG 字节数, bool 顺序读)
{
    if (字节数 == 0) return true;
    
    ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
    ULONGLONG 剩余 = 字节数;
    BYTE* 当前目标 = 目标;
    ULONGLONG 当前偏移 = 虚拟偏移;
    
    DWORD 块字节;
    if (顺序读) {
        块字节 = 顺序读块字节;
    } else if (字节数 <= 小读阈值) {
        块字节 = static_cast<DWORD>(字节数);
    } else if (字节数 >= 大读阈值) {
        块字节 = 顺序读块字节;
    } else {
        块字节 = 随机读块字节;
    }

    while (剩余 > 0)
    {
        const 运行段* 当前段 = 运行段索引.查找(当前偏移);
        if (!当前段) return false;

        ULONGLONG 段内偏移 = 当前偏移 - 当前段->虚拟偏移;
        ULONGLONG 段内可读 = 当前段->字节数 - 段内偏移;
        ULONGLONG 本次读取 = (段内可读 > 剩余) ? 剩余 : 段内可读;

        if (当前段->稀疏)
        {
            std::memset(当前目标, 0, static_cast<size_t>(本次读取));
        }
        else
        {
            ULONGLONG 卷偏移 = 当前段->起始簇 * 簇字节 + 段内偏移;

            ULONGLONG 读取偏移 = 0;
            while (读取偏移 < 本次读取)
            {
                ULONGLONG 块剩余 = 本次读取 - 读取偏移;
                DWORD 本次块 = (static_cast<ULONGLONG>(块字节) > 块剩余) ? static_cast<DWORD>(块剩余) : 块字节;
                if (!读取卷(卷句柄, 卷偏移 + 读取偏移, 当前目标 + static_cast<size_t>(读取偏移), 本次块))
                    return false;
                读取偏移 += 本次块;
            }
        }
        当前偏移 += 本次读取;
        当前目标 += static_cast<size_t>(本次读取);
        剩余 -= 本次读取;
    }
    return true;
}

static __forceinline bool 取文件名信息(
    HANDLE 属性句柄, const NTFS引导扇区& 引导扇区, const BYTE* 属性, DWORD 记录大小,
    ULONGLONG& 父目录引用, std::wstring& 名称, BYTE& 命名空间,
    ULONGLONG& 创建时间, ULONGLONG& 记录修改时间, ULONGLONG& 写入时间, ULONGLONG& 访问时间,
    ULONGLONG& 实际大小, ULONGLONG& 分配大小, DWORD& 文件属性)
{
    const 属性头公共* 头 = reinterpret_cast<const 属性头公共*>(属性);
    if (头->非驻留 == 0)
    {
        const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(属性);
        
        if (驻留头->值偏移 >= 驻留头->公共头.长度) return false;
        if (static_cast<ULONGLONG>(驻留头->值偏移) + 驻留头->值长度 > 驻留头->公共头.长度) return false;
        
        const BYTE* 值指针 = reinterpret_cast<const BYTE*>(属性) + 驻留头->值偏移;
        if (驻留头->值长度 < sizeof(文件名属性)) return false;
        const 文件名属性* 文件名项 = reinterpret_cast<const 文件名属性*>(值指针);
        父目录引用 = 文件名项->父目录引用;
        创建时间 = 文件名项->创建时间; 
        记录修改时间 = 文件名项->记录修改时间; 
        写入时间 = 文件名项->写入时间; 
        访问时间 = 文件名项->访问时间;
        分配大小 = 文件名项->分配大小; 
        实际大小 = 文件名项->实际大小; 
        文件属性 = 文件名项->文件属性; 
        命名空间 = 文件名项->命名空间;
        const WCHAR* 字符串 = 文件名项->文件名;
        std::size_t 最大字符数 = (驻留头->值长度 - (reinterpret_cast<const BYTE*>(字符串) - 值指针)) / sizeof(WCHAR);
        std::size_t 字符数 = std::min<std::size_t>(文件名项->文件名长度, 最大字符数);
        名称.assign(字符串, 字符数); 
        return true;
    }
    const 属性头非驻留* 非驻留头 = reinterpret_cast<const 属性头非驻留*>(属性);
    if (非驻留头->数据大小 > 非驻留名上限) return false;
    if (全局名称数据缓冲.capacity() < 非驻留名上限)
    {
        全局名称数据缓冲.clear();
        全局名称数据缓冲.reserve(非驻留名上限);
    }
    全局名称数据缓冲.resize(static_cast<size_t>(非驻留头->数据大小));
    if (!读非驻留值(属性句柄, 引导扇区, 非驻留头, 全局名称数据缓冲)) return false;
    const BYTE* 值指针 = 全局名称数据缓冲.data();
    if (非驻留头->数据大小 < sizeof(文件名属性)) return false;
    const 文件名属性* 文件名项 = reinterpret_cast<const 文件名属性*>(值指针);
    父目录引用 = 文件名项->父目录引用;
    创建时间 = 文件名项->创建时间; 
    记录修改时间 = 文件名项->记录修改时间; 
    写入时间 = 文件名项->写入时间; 
    访问时间 = 文件名项->访问时间;
    分配大小 = 文件名项->分配大小; 
    实际大小 = 文件名项->实际大小; 
    文件属性 = 文件名项->文件属性; 
    命名空间 = 文件名项->命名空间;
    const WCHAR* 字符串 = 文件名项->文件名;
    std::size_t 最大字符数 = (非驻留头->数据大小 - (reinterpret_cast<const BYTE*>(字符串) - 值指针)) / sizeof(WCHAR);
    std::size_t 字符数 = std::min<std::size_t>(文件名项->文件名长度, 最大字符数);
    名称.assign(字符串, 字符数); 
    return true;
}

static __forceinline bool 应用修复(BYTE* 记录, DWORD 记录大小, DWORD 每扇区字节)
{
    if (记录大小 < sizeof(文件记录头)) return false;
    文件记录头* 记录头 = reinterpret_cast<文件记录头*>(记录);
    
    if (记录头->修复数组数量 == 0) return true;
    if (记录头->修复数组偏移 >= 记录大小) return false;
    if (static_cast<ULONGLONG>(记录头->修复数组偏移) + static_cast<ULONGLONG>(记录头->修复数组数量) * sizeof(WORD) > 记录大小) return false;
    
    WORD* 修复数组 = reinterpret_cast<WORD*>(记录 + 记录头->修复数组偏移);
    WORD 修复序列号 = 修复数组[0];
    DWORD 扇区字节 = 每扇区字节 ? 每扇区字节 : 512;
    DWORD 扇区数 = 记录头->修复数组数量 - 1;
    if (扇区数 == 0) return true;
    if (扇区数 * 扇区字节 > 记录大小) 扇区数 = 记录大小 / 扇区字节;
    for (DWORD 扇区序号 = 0; 扇区序号 < 扇区数; ++扇区序号)
    {
        WORD* 扇尾字 = reinterpret_cast<WORD*>(记录 + (扇区序号 + 1) * 扇区字节 - sizeof(WORD));
        if (*扇尾字 != 修复序列号) return false;
        *扇尾字 = 修复数组[扇区序号 + 1];
    }
    return true;
}

static bool 批量应用修复(BYTE* 缓冲, DWORD 总字节, DWORD 记录大小, DWORD 每扇区字节)
{
    if (总字节 < 记录大小) return false;
    for (DWORD 偏移 = 0; 偏移 + 记录大小 <= 总字节; 偏移 += 记录大小)
    {
        if (!应用修复(缓冲 + 偏移, 记录大小, 每扇区字节))
            return false;
    }
    return true;
}

static __forceinline const BYTE* 查找属性(const BYTE* 记录, DWORD 记录大小, DWORD 类型)
{
    if (记录大小 < sizeof(文件记录头)) return nullptr;
    const 文件记录头* 记录头 = reinterpret_cast<const 文件记录头*>(记录);
    if (记录头->首个属性偏移 >= 记录大小) return nullptr;
    DWORD 偏移 = 记录头->首个属性偏移;
    while (偏移 + sizeof(属性头公共) <= 记录大小)
    {
        const 属性头公共* 属性头 = reinterpret_cast<const 属性头公共*>(记录 + 偏移);
        if (属性头->类型 == 属性类型_结束) return nullptr;
        if (属性头->长度 == 0) return nullptr;
        if (static_cast<ULONGLONG>(偏移) + 属性头->长度 > 记录大小) return nullptr;
        if (属性头->类型 == 类型) return reinterpret_cast<const BYTE*>(属性头);
        偏移 += 属性头->长度;
    }
    return nullptr;
}

static __forceinline const BYTE* 按标识查找属性(const BYTE* 记录, DWORD 记录大小, DWORD 类型, WORD 属性标识)
{
    if (记录大小 < sizeof(文件记录头)) return nullptr;
    const 文件记录头* 记录头 = reinterpret_cast<const 文件记录头*>(记录);
    if (记录头->首个属性偏移 >= 记录大小) return nullptr;
    DWORD 偏移 = 记录头->首个属性偏移;
    while (偏移 + sizeof(属性头公共) <= 记录大小)
    {
        const 属性头公共* 属性头 = reinterpret_cast<const 属性头公共*>(记录 + 偏移);
        if (属性头->类型 == 属性类型_结束) return nullptr;
        if (属性头->长度 == 0) return nullptr;
        if (static_cast<ULONGLONG>(偏移) + 属性头->长度 > 记录大小) return nullptr;
        if (属性头->类型 == 类型 && 属性头->属性标识 == 属性标识) return reinterpret_cast<const BYTE*>(属性头);
        偏移 += 属性头->长度;
    }
    return nullptr;
}

static __forceinline bool 取数据大小(const BYTE* 属性, ULONGLONG& 输出大小)
{
    const 属性头公共* 记录修改时间 = reinterpret_cast<const 属性头公共*>(属性);
    if (记录修改时间->非驻留 == 0)
    {
        const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(属性);
        输出大小 = 驻留头->值长度;
        return true;
    }
    const 属性头非驻留* 非驻留头 = reinterpret_cast<const 属性头非驻留*>(属性);
    输出大小 = 非驻留头->数据大小;
    return true;
}

static __forceinline bool 取标准信息(const BYTE* 属性, DWORD 记录大小, ULONGLONG& 创建时间, ULONGLONG& 记录修改时间, ULONGLONG& 写入时间, ULONGLONG& 访问时间, std::uint32_t& 文件属性)
{
    const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(属性);
    if (驻留头->公共头.非驻留 != 0) return false;
    
    if (驻留头->值偏移 >= 驻留头->公共头.长度) return false;
    if (static_cast<ULONGLONG>(驻留头->值偏移) + 驻留头->值长度 > 驻留头->公共头.长度) return false;
    
    const BYTE* 值指针 = reinterpret_cast<const BYTE*>(属性) + 驻留头->值偏移;
    if (驻留头->值长度 < 48) return false; 
    const 标准信息属性* 标准信息 = reinterpret_cast<const 标准信息属性*>(值指针);
    创建时间 = 标准信息->创建时间; 记录修改时间 = 标准信息->记录修改时间; 写入时间 = 标准信息->写入时间; 访问时间 = 标准信息->访问时间; 文件属性 = 标准信息->文件属性;
    return true;
}

static bool 读非驻留值(HANDLE 属性句柄, const NTFS引导扇区& 引导扇区, const 属性头非驻留* 非驻留头, std::vector<BYTE>& 输出)
{
    ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
    ULONGLONG 扇区字节 = 引导扇区.每扇区字节;
    if (扇区字节 == 0) 扇区字节 = 512;
    DWORD 运行偏移 = 非驻留头->运行表偏移;

    if (运行偏移 >= 非驻留头->公共头.长度) return false;
    const BYTE* 运行表 = reinterpret_cast<const BYTE*>(非驻留头) + 运行偏移;
    DWORD 运行表长 = 非驻留头->公共头.长度 - 运行偏移;
    std::vector<数据运行> 运行列表;
    if (!解析运行表(运行表, 运行表长, 运行列表)) return false;
    ULONGLONG 数据大小 = 非驻留头->数据大小;
    if (数据大小 > (256ULL * 1024ULL * 1024ULL)) return false;

    // 原始卷句柄(\\\\.\\X:)的 ReadFile 要求:偏移与读取长度都必须按扇区对齐,
    // 否则返回 ERROR_INVALID_PARAMETER(87)。而 数据大小 是非驻留属性的"逻辑内容长度",
    // 常非扇区对齐(如 800/328/384),必须按扇区向上取整读取,读完后再截取逻辑长度。
    ULONGLONG 对齐大小 = ((数据大小 + 扇区字节 - 1) / 扇区字节) * 扇区字节;
    输出.clear();
    输出.resize(static_cast<size_t>(对齐大小));

    ULONGLONG 剩余 = 对齐大小;
    size_t 目标偏移 = 0;
    for (const 数据运行& 运行 : 运行列表)
    {
        if (剩余 == 0) break;
        ULONGLONG 待读字节 = 运行.簇数 * 簇字节;  // 簇对齐,必为扇区整数倍
        if (待读字节 > 剩余) 待读字节 = 剩余;      // 剩余 亦保持扇区对齐
        if (运行.稀疏)
        {
            std::memset(输出.data() + 目标偏移, 0, static_cast<size_t>(待读字节));
            剩余 -= 待读字节; 
            目标偏移 += static_cast<size_t>(待读字节);
            continue;
        }
        ULONGLONG 卷偏移 = 运行.逻辑簇号 * 簇字节;
        DWORD 块字节 = 随机读块字节;
        ULONGLONG 段内已处理 = 0;
        while (段内已处理 < 待读字节)
        {
            ULONGLONG 块剩余 = 待读字节 - 段内已处理;
            DWORD 本次块 = (static_cast<ULONGLONG>(块字节) > 块剩余) ? static_cast<DWORD>(块剩余) : 块字节;
            if (!读取卷(属性句柄, 卷偏移 + 段内已处理, 输出.data() + 目标偏移 + static_cast<size_t>(段内已处理), 本次块))
                return false;
            段内已处理 += 本次块;
        }
        剩余 -= 待读字节; 
        目标偏移 += static_cast<size_t>(待读字节);
    }
    输出.resize(static_cast<size_t>(数据大小));  // 截取逻辑内容长度
    return 剩余 == 0;
}

static bool 读引导扇区(HANDLE 初始句柄, NTFS引导扇区& 输出引导扇区)
{
    BYTE 扇区[512];
    if (!读取卷(初始句柄, 0, 扇区, sizeof(扇区))) return false;
    std::memcpy(&输出引导扇区, 扇区, sizeof(NTFS引导扇区));
    if (输出引导扇区.每扇区字节 == 0 || 输出引导扇区.每簇扇区数 == 0) return false;
    return true;
}

static DWORD 计算记录大小(const NTFS引导扇区& 引导扇区)
{
    if (引导扇区.每记录簇数 < 0)
    {
        BYTE 位移 = static_cast<BYTE>(-引导扇区.每记录簇数);
        if (位移 > 31) return 4096;
        return 1u << 位移;
    }
    ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
    ULONGLONG 记录大小 = 簇字节 * static_cast<BYTE>(引导扇区.每记录簇数);
    if (记录大小 > 0xFFFFFFFFUL) return 4096;
    return static_cast<DWORD>(记录大小);
}

static bool 按簇读记录(HANDLE 初始句柄, const NTFS引导扇区& 引导扇区, DWORD 记录大小, ULONGLONG 主文件表起始簇, std::uint64_t 记录号, std::vector<BYTE>& 输出记录)
{
    ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
    if (主文件表起始簇 > 0xFFFFFFFFFFFFFFFFULL / 簇字节) return false;
    ULONGLONG 主文件表偏移 = 主文件表起始簇 * 簇字节;
    if (记录号 > 0xFFFFFFFFFFFFFFFFULL / 记录大小) return false;
    ULONGLONG 记录偏移 = 记录号 * 记录大小;
    if (主文件表偏移 > 0xFFFFFFFFFFFFFFFFULL - 记录偏移) return false;
    ULONGLONG 偏移 = 主文件表偏移 + 记录偏移;
    输出记录.resize(记录大小);
    if (!读取卷(初始句柄, 偏移, 输出记录.data(), 记录大小)) return false;
    if (!应用修复(输出记录.data(), 记录大小, 引导扇区.每扇区字节)) return false;
    return true;
}

static void 构建运行段(const std::vector<数据运行>& 运行表, ULONGLONG 簇字节, std::vector<运行段>& 输出)
{
    输出.clear();
    输出.reserve(运行表.size());
    ULONGLONG 虚拟偏移 = 0;
    for (const 数据运行& 运行 : 运行表)
    {
        if (运行.簇数 > 0xFFFFFFFFFFFFFFFFULL / 簇字节) {
            输出.clear();
            return;
        }
        ULONGLONG 字节数 = 运行.簇数 * 簇字节;
        if (虚拟偏移 > 0xFFFFFFFFFFFFFFFFULL - 字节数) {
            输出.clear();
            return;
        }
        输出.push_back(运行段{虚拟偏移, 字节数, 运行.逻辑簇号, 运行.稀疏});
        虚拟偏移 += 字节数;
    }
}

static bool 取记录数据运行(HANDLE 初始句柄, const NTFS引导扇区& 引导扇区, DWORD 记录大小, std::vector<数据运行>& 输出运行表, ULONGLONG& 输出主文件表字节)
{
    std::vector<BYTE> 零号记录;
    if (!按簇读记录(初始句柄, 引导扇区, 记录大小, 引导扇区.主文件表起始簇, 0, 零号记录)) return false;
    const 文件记录头* 记录头 = reinterpret_cast<const 文件记录头*>(零号记录.data());
    if (记录头->签名 != 'ELIF') return false;
    const BYTE* 数据属性 = 查找属性(零号记录.data(), 记录大小, 属性类型_数据);
    if (!数据属性) return false;
    const 属性头公共* 公共属性头 = reinterpret_cast<const 属性头公共*>(数据属性);
    if (公共属性头->非驻留 == 0)
    {
        const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(数据属性);
        输出运行表.clear(); 输出主文件表字节 = 驻留头->值长度; return true;
    }
    const 属性头非驻留* 非驻留头 = reinterpret_cast<const 属性头非驻留*>(数据属性);
    DWORD 运行偏移 = 非驻留头->运行表偏移;
    if (运行偏移 >= 非驻留头->公共头.长度) return false;
    const BYTE* 运行表 = reinterpret_cast<const BYTE*>(数据属性) + 运行偏移;
    DWORD 运行表长 = 非驻留头->公共头.长度 - 运行偏移;
    if (!解析运行表(运行表, 运行表长, 输出运行表)) return false;
    输出主文件表字节 = 非驻留头->分配大小;
    return true;
}

// ============================================================================
// MFT 记录位图(可选优化: 空闲的 MFT 记录整段不读)
// ============================================================================

// 读取 $MFT 的记录分配位图: $MFT(记录 0)的 $BITMAP 属性(0xB0), 位 i = 记录 i 是否已分配。
// 【切勿混淆】6 号记录的 $Bitmap 文件是"簇"分配位图, 位含义是卷上的簇, 与 MFT 记录号
// 无关——误用它会把大片空闲簇误判成空闲记录整段跳过, 造成大规模漏文件!
// 位图一般驻在记录 0; 属性溢出到扩展记录时按记录 0 的 $ATTRIBUTE_LIST(0x20) 找 0xB0 条目。
// 只读覆盖全部记录位所需的位图前缀字节; 失败返回 false(调用方回退全量读取)。
// 注意: 原始卷句柄的 ReadFile 要求偏移与长度都按扇区对齐(见 读非驻留值 注释),
//       非驻留按扇区向上取整读取, 读完再截取逻辑长度。
static bool 按偏移读记录(HANDLE 卷句柄, const NTFS引导扇区& 引导扇区, DWORD 记录大小,
    const 运行段索引& 运行段索引, std::uint64_t 记录号, std::vector<BYTE>& 输出记录)
{
    if (记录号 > 0xFFFFFFFFFFFFFFFFULL / 记录大小) return false;
    const ULONGLONG 虚拟偏移 = 记录号 * 记录大小;
    输出记录.resize(记录大小);
    if (!按运行段读记录(卷句柄, 引导扇区, 运行段索引, 虚拟偏移, 输出记录.data(), 记录大小, false)) return false;
    return 应用修复(输出记录.data(), 记录大小, 引导扇区.每扇区字节);
}

static bool 读记录位图(HANDLE 初始句柄, const NTFS引导扇区& 引导扇区, DWORD 记录大小,
    const 运行段索引& 运行段索引, ULONGLONG 目标字节, std::vector<BYTE>& 输出)
{
    输出.clear();
    if (目标字节 == 0) return false;

    const ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
    const ULONGLONG 扇区字节 = 引导扇区.每扇区字节 ? 引导扇区.每扇区字节 : 512;

    // 从一条记录里的 $BITMAP 属性头读出位图前缀（驻留直取；非驻留解析运行段按前缀读）
    auto 提取 = [&](const BYTE* 属性) -> bool
    {
        const 属性头公共* 公共属性头 = reinterpret_cast<const 属性头公共*>(属性);
        if (公共属性头->非驻留 == 0)
        {
            const 属性头驻留* 驻留头 = reinterpret_cast<const 属性头驻留*>(属性);
            if (static_cast<ULONGLONG>(驻留头->值偏移) + 驻留头->值长度 > static_cast<ULONGLONG>(公共属性头->长度)) return false;
            if (驻留头->值长度 == 0) return false;
            // 位图允许只覆盖前缀：尾部未覆盖的记录由 构建空闲段 按"在用"处理，
            // 不能因为位图长度略短就整张丢弃、直接退回全量读取。
            const ULONGLONG 复制字节 = (std::min)(static_cast<ULONGLONG>(驻留头->值长度), 目标字节);
            输出.assign(属性 + 驻留头->值偏移, 属性 + 驻留头->值偏移 + static_cast<size_t>(复制字节));
            return true;
        }
        const 属性头非驻留* 非驻留头 = reinterpret_cast<const 属性头非驻留*>(属性);
        if (非驻留头->数据大小 == 0) return false;
        DWORD 运行偏移 = 非驻留头->运行表偏移;
        if (运行偏移 >= 非驻留头->公共头.长度) return false;
        std::vector<数据运行> 运行列表;
        if (!解析运行表(属性 + 运行偏移, 非驻留头->公共头.长度 - 运行偏移, 运行列表)) return false;

        const ULONGLONG 数据字节 = (std::min)(static_cast<ULONGLONG>(非驻留头->数据大小), 目标字节);
        const ULONGLONG 对齐目标 = ((数据字节 + 扇区字节 - 1) / 扇区字节) * 扇区字节;
        输出.resize(static_cast<size_t>(对齐目标));
        ULONGLONG 剩余 = 对齐目标;
        size_t 目标偏移 = 0;
        for (const 数据运行& 运行 : 运行列表)
        {
            if (剩余 == 0) break;
            ULONGLONG 待读字节 = 运行.簇数 * 簇字节;
            if (待读字节 > 剩余) 待读字节 = 剩余;
            if (运行.稀疏)
            {
                std::memset(输出.data() + 目标偏移, 0, static_cast<size_t>(待读字节));
            }
            else
            {
                ULONGLONG 卷偏移 = 运行.逻辑簇号 * 簇字节;
                ULONGLONG 已处理数 = 0;
                while (已处理数 < 待读字节)
                {
                    ULONGLONG 块剩余 = 待读字节 - 已处理数;
                    DWORD 本次块 = (static_cast<ULONGLONG>(随机读块字节) > 块剩余) ? static_cast<DWORD>(块剩余) : 随机读块字节;
                    if (!读取卷(初始句柄, 卷偏移 + 已处理数, 输出.data() + 目标偏移 + 已处理数, 本次块))
                    {
                        输出.clear();
                        return false;
                    }
                    已处理数 += 本次块;
                }
            }
            剩余 -= 待读字节;
            目标偏移 += static_cast<size_t>(待读字节);
        }
        if (剩余 != 0)
        {
            输出.clear();
            return false;
        }
        输出.resize(static_cast<size_t>(数据字节));
        return true;
    };

    std::vector<BYTE> 记录;
    if (!按偏移读记录(初始句柄, 引导扇区, 记录大小, 运行段索引, 0, 记录)) return false;

    const BYTE* 位图属性 = 查找属性(记录.data(), 记录大小, 属性类型_位图);
    if (位图属性 && 提取(位图属性)) return true;

    // 记录 0 没有: 按其 $ATTRIBUTE_LIST 指向的扩展记录找 0xB0 条目
    const BYTE* 属性列表 = 查找属性(记录.data(), 记录大小, 属性类型_属性列表);
    if (属性列表)
    {
        const 属性头驻留* 属性列表头 = reinterpret_cast<const 属性头驻留*>(属性列表);
        if (属性列表头->公共头.非驻留 == 0
            && static_cast<ULONGLONG>(属性列表头->值偏移) + 属性列表头->值长度 <= static_cast<ULONGLONG>(属性列表头->公共头.长度))
        {
            const BYTE* 游标 = 属性列表 + 属性列表头->值偏移;
            size_t 剩余 = 属性列表头->值长度;
            while (剩余 >= sizeof(属性列表项))
            {
                const 属性列表项* 列表项 = reinterpret_cast<const 属性列表项*>(游标);
                if (列表项->记录长度 < sizeof(属性列表项) || 列表项->记录长度 > 剩余) break;
                if (列表项->类型 == 属性类型_位图)
                {
                    const std::uint64_t 扩展记录号 = 引用转记录号(列表项->基文件引用);
                    std::vector<BYTE> 扩展记录;
                    if (扩展记录号 != 0 && 按偏移读记录(初始句柄, 引导扇区, 记录大小, 运行段索引, 扩展记录号, 扩展记录))
                    {
                        const BYTE* 扩展位图 = 按标识查找属性(扩展记录.data(), 记录大小, 属性类型_位图, 列表项->属性标识);
                        if (扩展位图 && 提取(扩展位图)) return true;
                    }
                }
                游标 += 列表项->记录长度;
                剩余 -= 列表项->记录长度;
            }
        }
    }

    // 兜底: 顺扫前几条记录(正常情况到不了这里)
    for (std::uint32_t 记录号 = 1; 记录号 <= 15; ++记录号)
    {
        if (!按偏移读记录(初始句柄, 引导扇区, 记录大小, 运行段索引, 记录号, 记录)) return false;
        const BYTE* 候选位图属性 = 查找属性(记录.data(), 记录大小, 属性类型_位图);
        if (候选位图属性 && 提取(候选位图属性)) return true;
    }
    return false;
}

// 从位图前缀提取连续空闲记录段: 位 i = MFT 记录 i 的分配状态(1=在用, 0=空闲)。
// 只保留长度 >= 最小记录数 的段(内部下限 8); 位图未覆盖到的记录按"在用"处理(保守不漏)。
static void 构建空闲段(const BYTE* 位图, std::uint64_t 位图字节, std::uint64_t 记录总数,
    DWORD 记录大小, std::uint32_t 最小记录数, std::vector<空闲段>& 输出)
{
    输出.clear();
    if (!位图 || 位图字节 == 0 || 记录总数 == 0 || 记录大小 == 0) return;
    if (最小记录数 < 8) 最小记录数 = 8;

    const std::uint64_t 有效位数 = std::min<std::uint64_t>(记录总数, 位图字节 * 8);
    std::uint64_t 空闲起点 = 0;
    bool 处于空闲段 = false;
    auto 收尾空闲段 = [&](std::uint64_t 结束位)
    {
        if (!处于空闲段) return;
        处于空闲段 = false;
        if (结束位 > 空闲起点 && 结束位 - 空闲起点 >= 最小记录数)
            输出.push_back(空闲段{ 空闲起点 * static_cast<ULONGLONG>(记录大小),
                                       结束位 * static_cast<ULONGLONG>(记录大小) });
    };

    std::uint64_t 当前位 = 0;
    while (当前位 < 有效位数)
    {
        const BYTE 当前字节 = 位图[当前位 >> 3];
        const std::uint64_t 字节终点 = std::min<std::uint64_t>(有效位数, (当前位 | 7) + 1); // 本字节内有效位的终点
        if (当前字节 == 0xFF)
        {
            收尾空闲段(当前位); // 8 条全在用
            当前位 = 字节终点;
        }
        else if (当前字节 == 0x00)
        {
            if (!处于空闲段) { 空闲起点 = 当前位; 处于空闲段 = true; } // 8 条全空闲
            当前位 = 字节终点;
        }
        else
        {
            for (; 当前位 < 字节终点; ++当前位) // 混合字节: 逐位处理(位级起点/终点保持精确)
            {
                if (位图[当前位 >> 3] & (1u << (当前位 & 7)))
                    收尾空闲段(当前位);
                else if (!处于空闲段) { 空闲起点 = 当前位; 处于空闲段 = true; }
            }
        }
    }
    收尾空闲段(有效位数); // 收尾: 位图耗尽即视为"在用", 关闭未闭合的空闲段
}

} // 匿名命名空间

// 最近一次 枚举NTFS的MFT 的统计快照(调用方未传 统计 时也留档), 诊断/核验用
static 枚举选项::枚举统计 全局最近枚举统计;

std::wstring 取最近枚举统计文本()
{
    wchar_t 行[128];
    std::wstring 文本;
    const auto 追加 = [&文本, &行](const wchar_t* 标签, std::uint64_t 值)
    {
        swprintf(行, 128, L"%s: %llu\r\n", 标签, static_cast<unsigned long long>(值));
        文本 += 行;
    };
    追加(L"记录总数", 全局最近枚举统计.记录总数);
    追加(L"记录容量", 全局最近枚举统计.记录容量);
    追加(L"读取失败块", 全局最近枚举统计.读取失败块);
    追加(L"修复失败数", 全局最近枚举统计.修复失败数);
    追加(L"签名无效数", 全局最近枚举统计.签名无效数);
    追加(L"解析失败数", 全局最近枚举统计.解析失败数);
    追加(L"已删除跳过", 全局最近枚举统计.已删除跳过);
    追加(L"空闲记录跳过", 全局最近枚举统计.空闲记录跳过);
    追加(L"空闲段数量", 全局最近枚举统计.空闲段数量);
    追加(L"位图读取失败", 全局最近枚举统计.位图读取失败);
    追加(L"回调中止数", 全局最近枚举统计.回调中止数);
    追加(L"属性列表读取失败", 全局最近枚举统计.属性列表读取失败);
    追加(L"属性列表无效", 全局最近枚举统计.属性列表无效);
    追加(L"属性列表失败记录数", 全局最近枚举统计.属性列表失败记录数);
    追加(L"扩展读取失败", 全局最近枚举统计.扩展读取失败);
    追加(L"扩展修复失败", 全局最近枚举统计.扩展修复失败);
    追加(L"扩展签名无效", 全局最近枚举统计.扩展签名无效);
    追加(L"扩展属性缺失", 全局最近枚举统计.扩展属性缺失);
    追加(L"无效扩展引用", 全局最近枚举统计.无效扩展引用);
    追加(L"分段属性跳过", 全局最近枚举统计.分段属性跳过);
    return 文本;
}

bool 枚举NTFS的MFT(wchar_t 盘符字母, void* 用户上下文, 枚举回调 回调, const 枚举选项& 选项)
{
    if (!回调) return false;
    // 统计: 调用方给了就用调用方的, 否则记到模块级快照(取最近遍历统计 可查),
    // 供核验"记录总数 + 空闲段跳过 + 读取失败 = 记录容量"的完整性
    枚举选项::枚举统计 本地统计;
    本地统计.重置();
    枚举选项::枚举统计* 统计 = 选项.统计 ? 选项.统计 : &本地统计;
    wchar_t 路径[] = L"\\\\.\\X:";
    路径[4] = 盘符字母;
    
    HANDLE 初始句柄 = CreateFileW(路径, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);

    HANDLE 扩展句柄 = CreateFileW(路径, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);

    HANDLE 属性句柄 = CreateFileW(路径, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);

    HANDLE 顺序句柄 = INVALID_HANDLE_VALUE; // 顺序读句柄: 引导扇区确认记录尺寸后再开(决定是否无缓冲)

    if (初始句柄 == INVALID_HANDLE_VALUE || 扩展句柄 == INVALID_HANDLE_VALUE || 属性句柄 == INVALID_HANDLE_VALUE) {
        if (初始句柄 != INVALID_HANDLE_VALUE) CloseHandle(初始句柄);
        if (扩展句柄 != INVALID_HANDLE_VALUE) CloseHandle(扩展句柄);
        if (属性句柄 != INVALID_HANDLE_VALUE) CloseHandle(属性句柄);
        return false;
    }

    NTFS引导扇区 引导扇区;
    bool 成功 = false;
    DWORD 记录大小 = 0;
    std::vector<数据运行> 主文件表运行表;
    std::vector<运行段> 主文件表运行段表;
    运行段索引 主文件表段索引;
    ULONGLONG 主文件表字节 = 0;

    do
    {
        if (!读引导扇区(初始句柄, 引导扇区)) break;
        记录大小 = 计算记录大小(引导扇区);
        if (记录大小 == 0 || 记录大小 > (1024u * 1024u)) break;

        // 顺序读句柄默认无缓冲直读(FILE_FLAG_NO_BUFFERING): 免缓存管理器的一次整块拷贝,
        // 也不把别的进程的热文件挤出系统缓存。无缓冲要求偏移/长度/缓冲地址按扇区对齐:
        // 读取计划按记录边界对齐、缓冲按 4096 对齐分配, 这里只需记录尺寸是扇区的整数倍;
        // 不满足(罕见几何)或打开失败时自动退回缓冲读, 不影响正确性。
        {
            const DWORD 扇区字节 = 引导扇区.每扇区字节 ? 引导扇区.每扇区字节 : 512;
            const bool 需要无缓冲 = 选项.无缓冲读 && (记录大小 % 扇区字节 == 0);
            const DWORD 顺序句柄标志 = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN
                | (需要无缓冲 ? FILE_FLAG_NO_BUFFERING : 0);
            顺序句柄 = CreateFileW(路径, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, 顺序句柄标志, nullptr);
            if (顺序句柄 == INVALID_HANDLE_VALUE && 需要无缓冲)
                顺序句柄 = CreateFileW(路径, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (顺序句柄 == INVALID_HANDLE_VALUE) break;
        }

        if (!取记录数据运行(初始句柄, 引导扇区, 记录大小, 主文件表运行表, 主文件表字节)) break;
        统计->记录容量 = static_cast<std::uint64_t>(主文件表字节 / 记录大小);
        ULONGLONG 簇字节 = static_cast<ULONGLONG>(引导扇区.每扇区字节) * 引导扇区.每簇扇区数;
        构建运行段(主文件表运行表, 簇字节, 主文件表运行段表);
        if (主文件表运行段表.empty() && !主文件表运行表.empty()) break;
        主文件表段索引.构建(主文件表运行段表);
        if (主文件表字节 < 记录大小) break;

        // 可选优化: 按 $MFT 的 $BITMAP 属性(记录分配位图)把整段空闲(已删除/未分配)的
        // 记录标出来, 枚举时整段不读。任何一步失败都回退全量读取(空闲段表 保持空),
        // 绝不因优化失败而漏文件。
        std::vector<空闲段> 空闲段表;
        if (选项.跳过空闲段)
        {
            const std::uint64_t 记录总数 = static_cast<std::uint64_t>(主文件表字节 / 记录大小);
            std::vector<BYTE> 位图;
            if (读记录位图(初始句柄, 引导扇区, 记录大小, 主文件表段索引, (记录总数 + 7) / 8, 位图))
            {
                构建空闲段(位图.data(), 位图.size(), 记录总数, 记录大小,
                    选项.空闲段下限, 空闲段表);
                // 抽样自检: 每个待跳段取中点一条记录, 若其头部标着"在用"而位图却说空闲,
                // 说明位图来源有误——宁可整段不跳也绝不漏文件, 全部放弃回退全量读取。
                for (size_t 空闲段序号 = 0; 空闲段序号 < 空闲段表.size(); ++空闲段序号)
                {
                    const std::uint64_t 抽检记录号 = static_cast<std::uint64_t>(
                        (空闲段表[空闲段序号].起始偏移 / 记录大小 + 空闲段表[空闲段序号].结束偏移 / 记录大小) / 2);
                    std::vector<BYTE> 抽检缓冲(记录大小);
                    // 必须按 MFT 的运行段换算物理偏移；MFT 碎片化后
                    // 主文件表起始簇 + 记录号*记录大小 的线性公式会读到别的文件数据，
                    // 自检会把整张正确的位图误判成错误（F 盘 18 段实测）。
                    if (!按运行段读记录(初始句柄, 引导扇区, 主文件表段索引,
                            抽检记录号 * static_cast<std::uint64_t>(记录大小), 抽检缓冲.data(),
                            记录大小, false)
                        || (reinterpret_cast<const 文件记录头*>(抽检缓冲.data())->标志 & 记录标志_在用))
                    {
                        空闲段表.clear();
                        ++统计->位图读取失败;
                        break;
                    }
                }
                统计->空闲段数量 = 空闲段表.size();
            }
            else
            {
                ++统计->位图读取失败;
            }
        }

        // 传入 主文件表运行段表 用于优化顺序遍历，传入 主文件表段索引 用于随机访问
        成功 = 从流式记录枚举(顺序句柄, 属性句柄, 扩展句柄, 引导扇区, 主文件表运行段表, 主文件表段索引, 记录大小, 主文件表字节, 用户上下文, 回调, 选项.流缓冲字节, 选项, 统计,
            空闲段表.empty() ? nullptr : &空闲段表);

        全局名称数据缓冲.clear();
        全局名称数据缓冲.shrink_to_fit();
    } while (false);

    全局最近枚举统计 = *统计; // 无论成败都留档, 供 取最近遍历统计 核验完整性

    CloseHandle(初始句柄);
    if (顺序句柄 != INVALID_HANDLE_VALUE) CloseHandle(顺序句柄);
    CloseHandle(扩展句柄);
    CloseHandle(属性句柄);
    
    return 成功;
}

} // namespace MFT遍历