// 索引/父目录子链.h
// 旧源：文件编号哈希:476-997（父目录子链索引：目录位图 + 分块紧凑槽池 + 兄弟链 + XJSL 段）
//
// 结构：父目录 ID → 子 ID 侵入式单链表。头槽放在"目录位图(1bit/ID) + 每 512 ID 一块的紧凑槽数组"，
//      块内槽号 = 该块内 ID 之前已置位的个数（前缀 popcount）；兄弟链用 m_下一个[子ID]。
// 语义：头插 O(1)；**删除时摘链**（逐行 `摘除按值`、批量走 `摘除` 带前驱 O(1)）——遍历期
//       （只持读锁）遇到死行/已改挂的僵尸只跳过不摘，靠父索引校验兜底；位图只增不减。
// 内存（对齐原版）：m_下一个 为 4B/ID 大页数组（原版 大页数组_整数，补 -1；内存不压缩）；
//      块表三数组用 大页数组；块槽数组走 多规格内存池（尺寸组 2 的幂×4B ∈ {16..2048}
//      共 8 组，最佳适配、池内复用、零碎片，原版 m_槽内存池 同口径）——杜绝逐块走通用堆的
//      反复申请/释放与堆驻留。
// 落盘（v2.4，段标记 'XJSL'）：[4B 魔数 1280526936][4B 位图有效字节][位图][4B 块数]
//   [块数 × 无符号 LEB128 各块槽长 0..512][槽数据：每槽 0=-1 墓碑，其余=子 ID+1 的 LEB128]
//   [4B next 数][8B next 负载长][next：0=-1，其余 zigzag(next-i)+1 的 LEB128 负载]
//      [逐块槽数据][4B 下一长][8B 下一负载字节数][下一负载：逐项差分 zigzag+LEB128]
//      负载 0 = -1；其余 = zigzag(next-i)+1，按数值自动扩宽，不固定 4B。
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "../平台/平台.h"
#include "../工具/大页数组.h"
#include "../工具/内存池.h"

namespace 迅捷搜::索引 {

inline constexpr std::uint32_t 子链落盘魔数 = 1280526936;  // 'XJSL'
inline constexpr std::uint32_t 块内ID数 = 512;             // 每块覆盖 512 个 ID，位图 64 字节
// 前驱表建立阈值：`摘除按值` 走链超过该步数才按当前链全量建表（一次 O(链长)），
// 之后同一父目录的摘除按值 O(1)。小目录（< 阈值）永不建表：零成本、零常驻。
// 取值依据：4096 步 ≈ 2.5us；10 万子项目录建表 ≈ 57us，约 23 次删除回本。
inline constexpr std::size_t 前驱表最小子项数 = 4096;
// 前驱表累计触发阈值：同一父目录「走链超 4096 步仍未命中」累计达到该次数才建表。
// 避免「删零星几个文件」时白付一次全链建表成本（30 万子项 ≈ 5ms）；删除风暴下
// 前 16 次走链（≈2.7ms）后建表，此后每次 O(1)。
inline constexpr std::uint16_t 前驱表累计走链次数 = 16;
// 前驱表最大可建表子项数：链长超过该值不建表（继续走链），给内存设硬上限。
// 400 万项 ≈ 43-64MB（按负载因子 0.75）；现实单目录极少达到，防极端目录把表撑爆。
inline constexpr std::size_t 前驱表最大子项数 = 4000000;

class 父目录子链索引 {
public:
    父目录子链索引();
    ~父目录子链索引();
    父目录子链索引(const 父目录子链索引&) = delete;
    父目录子链索引& operator=(const 父目录子链索引&) = delete;

    // 补齐到能容纳 [0, ID容量) 的 ID，新槽填 -1（只增不减）
    void 确保_容量(std::int32_t ID容量);
    // 首次作为父目录时分配头槽（位图置位 + 块内紧凑插入）；已置位直接返回
    void 置位目录(std::int32_t ID);
    std::size_t 取块内槽号(std::int32_t ID) const;

    void 添加子ID(std::int32_t 父目录ID, std::int32_t 子ID);
    void 摘除(std::int32_t 父目录ID, std::int32_t 前一个ID, std::int32_t 子ID);
    void 摘除按值(std::int32_t 父目录ID, std::int32_t 子ID, bool 建前驱表 = true);
    // 整棵子树删除专用：该父目录的所有直接子项都会在同批被删除，只需把头槽置 -1，
    // 不为每个子项逐个改链（O(1)，不申请内存）。调用方必须保证子树枚举完整。
    void 清空目录子链(std::int32_t 父目录ID);
    std::int32_t 取首子ID(std::int32_t 父目录ID) const;
    std::int32_t 取下一兄弟(std::int32_t 子ID) const;

    void 清空();

    bool 导出子链(std::vector<std::uint8_t>& 输出) const;
    // 返回消费字节；-1 = 段缺失/魔数不匹配/长度不可信（偏移不可前移）；
    // 负数 = 段已对齐但逐块校验失败（绝对值 = 应前移的消费字节数，调用方兜底重建）
    std::ptrdiff_t 导入子链(const std::uint8_t* 数据, std::size_t 可用长度);

    std::size_t 块数() const noexcept { return m_块槽长.成员数(); }
    std::size_t 位图有效长() const noexcept { return m_位图有效长; }
    std::size_t 槽总数() const noexcept;
    std::size_t 内存占用大小() const noexcept;
    // 前驱表常驻（诊断/基准用；不计入 内存占用大小：那块是可变诊断接口，
    // 读它不持锁，而前驱表只在写路径增删，避免数据竞争）。
    std::size_t 前驱表内存占用() const noexcept;
    // 空闲收缩：归还全空槽池、把 1.25 倍扩容留下的块表/兄弟链尾部换成“成员数 + 1/64 余量”。
    // 调用方须持引擎写锁（会搬移 m_下一个 与块表数组）；返回是否真的释放了容量。
    bool 空闲收缩容量();

    // 兄弟链按 4B/ID 存储：直接存 ID，-1 = 链尾。原版 m_XiaYiGe 为
    // 大页数组_整数（4B/项、不足补 -1），这里同口径；不得用 3B 压缩，
    // 否则 ID > 0x00FFFFFE 会溢出（1600 万文件级库即越界）。
    // 子链遍历硬上限：正常链长必小于已补齐的子 ID 数，走满即判定成环（损坏库）。
    // 全库遍历子链的地方共用这一口径，不要在各调用点再写 +1。
    std::size_t 走链上限() const noexcept { return m_下一个数量 + 1; }
    std::size_t 下一个数量() const noexcept { return m_下一个数量; }
    bool 下一个加入(std::int32_t ID);
    void 下一个置(std::size_t 下标, std::int32_t ID) noexcept {
        if (下标 < m_下一个数量) m_下一个[下标] = ID;
    }
    std::int32_t 下一个取(std::size_t 下标) const noexcept {
        return 下标 < m_下一个数量 ? m_下一个[下标] : -1;
    }

private:
    bool 位测试(std::size_t ID) const noexcept;
    // 块表三数组同步扩到 [0, 块号]（新块 指针=0/长=0/容量=0）
    bool 确保块表(std::size_t 块号);
    // 兄弟链按 1.25 倍扩容量；新槽补 -1（原版 大页数组扩容 + 补 -1 同语义）
    bool 确保下一个容量(std::size_t 目标);
    // 从槽池分配一块容量≥槽号的槽数组（容量 2 的幂×4B ∈ [16,2048]）
    std::int32_t* 分配块槽(std::size_t 容量槽数, std::size_t 原槽数, const std::int32_t* 原数据);

    // 大目录前驱表：父ID → {桶(子ID), 前驱ID}，桶开放寻址、线性探测、删除回填。
    // 只由写路径（添加子ID/摘除/摘除按值/清空/导入）维护；读路径（取首子ID/取下一兄弟）不碰。
    // 表不存在 = 该父目录仍走链（小目录零成本）；删到空表即 erase，内存随删除归还。
    struct 目录前驱表 {
        std::vector<std::int32_t> 桶;    // 子 ID；-1 = 空槽
        std::vector<std::int32_t> 前驱;  // 平行：该子 ID 在链上的前驱；-1 = 链头
        std::size_t 成员 = 0;
    };
    void 前驱表插入(std::int32_t 父目录ID, std::int32_t 子ID, std::int32_t 前一个ID);
    void 前驱表更新前驱(std::int32_t 父目录ID, std::int32_t 子ID, std::int32_t 新前一个ID);
    void 前驱表删除(std::int32_t 父目录ID, std::int32_t 子ID);
    // 返回是否命中；命中时 前一个ID 为该子 ID 在链上的前驱（-1 = 链头）。
    bool 前驱表查找(const 目录前驱表& 表, std::int32_t 子ID, std::int32_t& 前一个ID) const noexcept;
    // 按当前链全量建表（一次 O(链长)）；已存在则不动。
    void 前驱表建立(std::int32_t 父目录ID);

    std::unique_ptr<平台::大页分配器> m_分配器;
    工具::多规格内存池 m_槽池;                 // 原版 m_槽内存池：块槽专用尺寸组池
    std::vector<std::uint8_t> m_位图;          // 1bit/ID（原版 比特数组类）
    std::size_t m_位图有效长 = 0;              // 最大置位 ID + 1
    工具::大页数组<std::int64_t> m_块槽指针;   // [块号] = 块槽首地址（0=块内无目录），原版 大页数组_变整数
    工具::大页数组<std::int32_t> m_块槽长;     // [块号] = 块内有效槽数(≤512)
    工具::大页数组<std::int32_t> m_块槽容量;   // [块号] = 块内分配容量(槽数, 2 的幂, ≤512)
    std::int32_t* m_下一个 = nullptr;          // [子ID] = 下一个兄弟 ID（-1 → 链尾）
    std::size_t m_下一个数量 = 0;              // 已补齐的子 ID 数
    std::size_t m_下一个容量 = 0;              // 已申请槽数
    std::unordered_map<std::int32_t, 目录前驱表> m_前驱表;  // 仅大目录（见 前驱表最小子项数）
    // 大目录「走链超阈值仍未命中」的累计次数（父ID → 次数）。删除零星文件不建表，
    // 累计到 前驱表累计走链次数 才建（删除风暴回本）。随清空/导入/空闲收缩一并清。
    std::unordered_map<std::int32_t, std::uint16_t> m_前驱表触发计数;
};

}  // namespace 迅捷搜::索引
