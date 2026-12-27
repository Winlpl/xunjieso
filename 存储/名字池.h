#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../工具/内存池.h"

namespace 迅捷搜::存储 {

// 条目布局（原版 文件名数组类 / 文件名合集:7-16）：
// [3B 引用计次][2B 文本长度头][内联 UTF-8][1B '\0']
// 分配时向块池申请 5 + 文本长度 + 1 字节；块池扩容回调按 2B 向上取偶。
inline constexpr std::size_t 名字偏移_引用计次 = 0;
inline constexpr std::size_t 名字偏移_文本长度 = 3;
inline constexpr std::size_t 名字偏移_文本 = 5;
inline constexpr std::size_t 名字尺寸_引用计次 = 3;
inline constexpr std::size_t 名字尺寸_文本长度 = 2;
inline constexpr std::size_t 名字最大文本长度 = 32767;
inline constexpr std::uint32_t 名字最大引用计次 = 16777215u;
// 锁定语义（2026-12-10 用户拍板）：引用计次达到 名字最大引用计次 即视为**永久锁名**。
// 之后新建同名/引用加/删除引用都不再改变该值；不额外存锁位，重载时按 max 自动重建锁定。
// 锁名会一直占用名字记录并保持“有效”，直到 全部清空 或整库重建。
// 'XJSR'（小端 0x52534A58）：引用计数落盘段魔数（v1.8，文件名合集:15）
inline constexpr std::uint32_t 名字引用计数魔数 = 1381190232u;
// v2.4 引用计数落盘段：[4B 魔数][4B 成员数][8B 负载字节数][逐成员 zigzag LEB128]
inline constexpr std::size_t 名字引用头字节 = 16;
// v2.2 文件名段头新增 255×4B 长度直方图：数组[len] = 该长度的有效名字数；
// len >= 254 的名字统一计入数组[254]（它们记录 >128B，走 malloc，不参与块池预分配）。
inline constexpr std::size_t 名字长度直方图容量 = 255;
inline constexpr std::size_t 名字长度直方图字节 = 名字长度直方图容量 * sizeof(std::uint32_t);

// 文件名池：原版 文件名合集类 的内存结构。
//
// 槽表 = 8B 绝对地址指针（原版 rg_WenJianMingShuZuLei.MemoryAddress / INT64）；
// 每个名字单独向 多规格内存池 申请 [3B 引用][2B 长度][UTF-8][NUL]，
// 池块按申请尺寸向上取偶、按原版回调分档预分配；删除引用归零时只 O(1) 记入待回收缓冲，
// 批末阈值或空闲收缩时一次压实（释放记录、槽号入空闲队列）。名字记录地址终身稳定，
// 取文本返回的视图不会因新增/删除/整理失效；死槽文本保留到压实时才失效。
// 特征 8B / 排序 4B 与原版并行数组同口径。
class 名字池 {
public:
    名字池();
    ~名字池();
    // 数据库镜像保存需要独立副本（保存前的 整理 不能动引擎活池）。
    // 块池不可共享，副本逐条重建记录、复制指针表/特征/排序。
    名字池(const 名字池& 源);
    名字池& operator=(const 名字池& 源);
    名字池(名字池&&) noexcept = default;
    名字池& operator=(名字池&&) noexcept;

    std::size_t 成员数() const noexcept;
    std::size_t 有效数() const noexcept;
    std::size_t 空闲数() const noexcept;

    // 按文本查重：已存在则引用计次 +1 返回原槽位，否则新建；失败返回 -1
    // 已达 名字最大引用计次 的名字为永久锁名：新建同名仍返回原槽位，允许继续引用，计数不增。
    std::int32_t 新建(std::string_view 名);
    // 只查不建：命中返回槽位，未命中 -1（枚举查重路径用，不改引用计次）。
    std::int32_t 查找文本(std::string_view 名) const;
    // 不查重直接占槽（加载/遍历路径，旧 文件名_直接添加）
    std::int32_t 新建_唯一(std::string_view 名);
    // 锁定名前任何非零增减都返回 false；非锁定名按原有上限保护执行。
    bool 引用加(std::size_t 槽, std::int32_t 增量);
    // 引用计次 -1；降到 0 时只把槽记入待回收缓冲（O(1)），文本暂留以维持排序表
    // 二分的单调性；批末/空闲阈值压实才真正摘排序、还记录、入空闲队列。返回 0。
    // 锁定名不递减、不入待回收，返回值恒为 名字最大引用计次。
    // 无效槽位返回 -1。D-335：删除风暴下不再逐条 O(N) memmove。
    std::int32_t 删除引用(std::size_t 槽);
    // 批末：待回收槽达到阈值才付一次 O(N) 压实；未达阈值保持 O(1)。
    void 批末清理回收槽();
    // 强制压实（保存整理/空闲收缩/测试用），不受阈值限制。
    void 压实回收槽();
    bool 有待回收槽() const noexcept {
        return m_待回收槽.size() >= 回收阈值();
    }
    bool 是否有效(std::size_t 槽) const noexcept;
    std::uint32_t 取引用计次(std::size_t 槽) const noexcept;
    // 永久锁名：引用计次 == 名字最大引用计次。锁定后新建/引用加/删除引用都不再改值。
    bool 是否锁定(std::size_t 槽) const noexcept {
        return 取引用计次(槽) == 名字最大引用计次;
    }
    // 文本视图：零拷贝；记录由块池承载，地址稳定，新增/删除/整理不会失效。
    // 仅当该槽被删除引用归零并回收后失效。
    std::string_view 取文本(std::size_t 槽) const noexcept;
    // 文本特征64（旧源 文本操作:4070）：建槽时算一次，搜索时做集合包含预筛。
    // 纯内存派生值，不落盘 —— 加载时随 新建_唯一 重算，不改变文件格式。
    [[nodiscard]] std::uint64_t 取特征(std::size_t 槽) const noexcept {
        const std::uint8_t* 记录 = 取记录(槽);
        return (记录 != nullptr && 读引用(记录) > 0) ? m_特征[槽] : 0;
    }
    // 并行特征数组的原始值（不随机读记录验有效）。仅供名字池级位图预筛热路径：
    // 死槽若残留特征命中只会多判一次死槽，后续行扫描不会引用它，结果语义不变；
    // 绝不能拿它替代 取特征 做“这个槽是否有效/能否命中”的语义判定。
    [[nodiscard]] std::uint64_t 取特征快筛(std::size_t 槽) const noexcept {
        return 槽 < m_特征.size() ? m_特征[槽] : 0;
    }
    // 名字文本末 4 字节的小端打包（不足 4 字节高位补 0）。
    // 后缀通配 `*<ASCII后缀>` 的名字位图预筛用：按记录长度直接读末 4 字节，纯计算不占常驻数组。
    // 无效/空洞槽返回 0；死槽残留文本仍可读，最多多判一次，结果语义不变。
    [[nodiscard]] std::uint32_t 取尾4快筛(std::size_t 槽) const noexcept {
        const std::uint8_t* 记录 = 取记录(槽);
        if (记录 == nullptr) {
            return 0;
        }
        const std::size_t 长 = 读长度(记录);
        const std::uint8_t* 文本 = 记录 + 名字偏移_文本;
        const std::size_t 数 = 长 < 4 ? 长 : 4;
        std::uint32_t 值 = 0;
        for (std::size_t i = 0; i < 数; ++i) {
            值 |= static_cast<std::uint32_t>(文本[长 - 1 - i]) << (8 * i);
        }
        return 值;
    }
    void 全部清空() noexcept;

    // 文件名 blob（v2.2）：[4B 总长（含 8B 头 + 1020B 直方图）][4B 成员数]
    // [255×4B 长度直方图] + 每项(空洞=2B 0；有名=2B 头 bit15=1&低15位后缀长 + 1B 前缀长 + 后缀)
    bool 导出(std::vector<std::uint8_t>& 输出) const;
    // 引用计数落盘段（v2.4，紧随 blob）：[4B 魔数][4B 成员数][8B 负载长][逐成员 zigzag LEB128]
    bool 导出引用计数(std::vector<std::uint8_t>& 输出) const;
    // 返回消费字节数（含落盘段）或 -1；要求池为空；段缺失/魔数/成员数/直方图总数不符即拒载。
    std::int64_t 导入(const std::uint8_t* 数据, std::size_t 数据总长度);

    // 收缩去空洞 + 按文本排序重排槽位；映射[旧槽位] = 新槽位，空洞为 -1。
    // 原版只搬 8B 指针与特征，不搬名字文本；被删除槽指向的记录已经还池。
    void 整理(std::vector<std::int32_t>& 映射);
    // 批量建库收尾：一次性排序并释放查重哈希峰值内存；搜索名次直接可用。
    void 结束批量建库();
    // 批量建库/扫描开始：启用临时查重哈希，避免 新建 在未排序尾部线性扫描
    // （6M 唯一名会退化成 O(N²)）。结束批量建库 会释放该哈希。
    void 开始批量建库();
    // D-162：按文本升序的槽位序列。槽位上限 4G，用 32 位存序列省一半常驻内存。
    // D-232 不变量：m_排序 的归并只发生在引擎写锁内；本读接口不触发归并。
    const std::vector<std::uint32_t>& 排序序列() const;
    // D-232：把"槽 → 文本序名次"填进调用方表（只覆盖出现的槽，不重置其它项）。
    void 构建名次表(std::vector<std::int32_t>& 名次) const;
    // D-227：某个槽在名字文本序里的名次（0 基）。
    std::int64_t 取名次(std::size_t 槽) const;
    // 写锁内批末调用——尾部积到阈值才付一次 O(N) 归并（摊销）。
    void 批末归并排序();
    // 写锁内强制归并（扫描收尾/测试用）。
    void 全量归并排序() const;
    // 批末挂点免锁预检：有未归并尾部才需要进写锁。
    bool 批末有待处理() const noexcept {
        return std::min(m_排序有序数, m_排序.size()) < m_排序.size();
    }
    // 常驻内存：对象自身 + 8B 槽指针/8B 特征/4B 排序/4B 空闲 + 块池整块申请字节。
    std::size_t 内存占用字节() const noexcept;
    // 内存明细子项（D-238）：槽表/特征/排序表 各自容量字节，供明细拆分显示。
    std::size_t 槽表字节() const noexcept { return m_槽指针.capacity() * sizeof(std::uint64_t); }
    std::size_t 特征字节() const noexcept { return m_特征.capacity() * sizeof(std::uint64_t); }
    std::size_t 排序表字节() const noexcept { return m_排序.capacity() * sizeof(std::uint32_t); }
    // 加载收口：槽表/特征/排序容量明显大于实际槽数时归还多余容量。
    // 旧库名字段带空洞或导入失败回退重建时，vector 会残留 2 倍容量（实测 3.49M 容量 / 1.74M 槽，
    // 白占 28MB）；只收缩内存布局，不改磁盘格式、不动记录池。
    void 加载后收缩容量();
    // 空闲收缩：槽表/特征/排序表只留“成员数 + 1/32 余量”，并摘除记录池里全空的尺寸池。
    // 调用方须持引擎写锁；返回是否真的释放了容量。
    bool 空闲收缩容量();
    // 当前尺寸档块池数量（原版 多规格内存池 动态挂载的 rg_NeiCunKuaiDuiXiangLei 个数）。
    std::size_t 块池数量() const noexcept {
        return m_记录池 != nullptr ? m_记录池->池数量() : 0;
    }
    // 容量口径明细：槽数/槽容量/块池整块字节/特征/排序/空闲/哈希。
    void 诊断容量(std::size_t& 槽数, std::size_t& 槽容量, std::size_t& 文本容量,
                  std::size_t& 特征容量, std::size_t& 排序容量, std::size_t& 空闲容量,
                  std::size_t& 哈希容量) const noexcept;

    // 两段 UTF-8 的公共前缀字节数，上限 255（前缀长字段 1 字节，文件名合集:96）
    static std::size_t 公共前缀长(std::string_view A, std::string_view B) noexcept;
    // 文件名智能比较（原版 rg_w_WenBenZhiZhen_WenJianMingBiJiaoA 忠实移植，vpgp_文本操作.cpp:3090）：
    // 数字串剥前导零按数值比（长度优先→memcmp→前导零总长决胜），其余字节直比（区分大小写）。
    // 排序表必须用它——普通字节比较会把 file10 排在 file2 前，评分平局的文件名序随之错位。
    static bool 文件名排在前(std::string_view 甲, std::string_view 乙) noexcept;

private:
    // 槽指针存记录绝对地址；0 = 空洞。
    // 以下记录头读写与槽定位是查重/取文本的最内层热点；定义留在头内，
    // 避免拆分实现文件后跨 TU 调用失去内联。
    const std::uint8_t* 取记录(std::size_t 槽) const noexcept {
        if (槽 >= m_槽指针.size() || m_槽指针[槽] == 0) return nullptr;
        return reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(m_槽指针[槽]));
    }
    std::uint8_t* 取记录(std::size_t 槽) noexcept {
        if (槽 >= m_槽指针.size() || m_槽指针[槽] == 0) return nullptr;
        return reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(m_槽指针[槽]));
    }
    bool 追加记录(std::size_t 槽, std::string_view 名, std::uint32_t 引用计次,
                  bool 计算特征 = true);
    void 释放记录(void* 记录) noexcept;
    bool 确保槽容量(std::size_t 需要);
    // 排序表内按文本/槽号定位；未找到返回 npos。
    std::size_t 查找排序位置(std::size_t 槽) const noexcept;
    void 摘除排序槽(std::size_t 槽);
    // 待回收槽压实阈值：4096 或排序表的 1/64（约 1.56%），与 D-237 同口径。
    std::size_t 回收阈值() const noexcept {
        return std::max<std::size_t>(4096, m_排序.size() / 64);
    }
    static std::uint32_t 读引用(const std::uint8_t* 记录) noexcept {
        return static_cast<std::uint32_t>(记录[0]) |
               (static_cast<std::uint32_t>(记录[1]) << 8) |
               (static_cast<std::uint32_t>(记录[2]) << 16);
    }
    static void 写引用(std::uint8_t* 记录, std::uint32_t 值) noexcept {
        记录[0] = static_cast<std::uint8_t>(值 & 0xFFu);
        记录[1] = static_cast<std::uint8_t>((值 >> 8) & 0xFFu);
        记录[2] = static_cast<std::uint8_t>((值 >> 16) & 0xFFu);
    }
    static std::uint16_t 读长度(const std::uint8_t* 记录) noexcept {
        return static_cast<std::uint16_t>(记录[名字偏移_文本长度]) |
               static_cast<std::uint16_t>(记录[名字偏移_文本长度 + 1] << 8);
    }

    // D-162：按 32 位 FNV 哈希查重（开放寻址，槽号+1 存表；0=空）。命中返回槽号，未命中 -1。
    std::int32_t 查找槽(std::string_view 名) const;
    static std::uint32_t 哈希文本(std::string_view 名) noexcept {
        std::uint32_t 哈希 = 2166136261u;
        for (const char 字符 : 名) {
            哈希 ^= static_cast<std::uint32_t>(static_cast<unsigned char>(字符));
            哈希 *= 16777619u;
        }
        return 哈希;
    }
    // 哈希表按需构建/扩容；m_排序 脏时按需排序。
    void 确保哈希() const;
    void 确保排序() const;
    void 重建哈希(std::size_t 容量) const;
    // D-334：只为“未归并排序尾部”建的小哈希。同步新增在批末归并前会积几千~几万个名字，
    // 旧实现对每个新名字线性扫尾部（O(尾部长度)），批量新增退化成 O(n²)（实测 6.9ms/次）。
    // 尾部哈希只占 尾数×2×4B（1000 个名字约 8KB），归并/删除时整体作废，不影响全量哈希。
    // 纪律：尾哈希**只在写路径**（尾哈希插入/重建，均在引擎写锁内）维护。const 读路径
    // （查找槽）只读不建 —— 在读锁下 swap m_尾哈希 是数据竞争。
    void 尾哈希清空() const;
    void 尾哈希重建() const;
    void 尾哈希插入(std::size_t 槽) const;

    // 原版名字合集：8B 绝对指针槽表 + 并行特征/排序。
    std::vector<std::uint64_t> m_槽指针;
    std::vector<std::uint64_t> m_特征;
    mutable std::vector<std::uint32_t> m_排序;
    mutable bool m_排序已排序 = true;
    mutable std::size_t m_排序有序数 = 0;
    mutable std::vector<std::uint32_t> m_哈希槽;
    mutable std::size_t m_哈希占用 = 0;
    mutable std::vector<std::uint32_t> m_尾哈希;
    mutable std::size_t m_尾哈希占用 = 0;
    std::vector<std::uint32_t> m_空闲;
    // D-335：引用归零但尚未摘排序/还记录的槽；文本暂留保证排序表二分单调。
    std::vector<std::uint32_t> m_待回收槽;
    std::size_t m_有效数 = 0;  // 引用计次 > 0 的槽数（不含待回收/空洞）
    // >128B 的名字记录走系统 malloc，不在块池内；单独记账，避免自报漏算。
    std::size_t m_堆记录字节 = 0;
    // 记录块池（原版 rg_m_WenJianMingNeiCunDuiXiang）；独立堆对象保证 名字池 可移动。
    std::unique_ptr<工具::多规格内存池> m_记录池;
};

}  // namespace 迅捷搜::存储
