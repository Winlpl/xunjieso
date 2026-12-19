// 测试/默认序一致性测试.cpp
// 默认查询顺序一致性：随机增删/归并/压实 + 定点回归（重复添加 + 无关删除、幽灵 ID 压实）。
//
// 参考模型严格镜像 D-224/D-225 的三段状态：
//   在数组（m_ID 当前可见内容） / 待插（延迟插入缓冲） / 待删（延迟删除缓冲）
// 度量口径：每次操作后 取数组() 必须等于「在数组」按默认键排序的结果；
// 提交后必须补齐全部存活行、剔除已删行；压实后不得残留已删行。
#include "断言.h"

#include "../存储/默认查询顺序.h"
#include "../存储/名字池.h"
#include "../工具/变长整数.h"
#include "../工具/读写锁.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using 迅捷搜::存储::默认查询顺序;
using 迅捷搜::存储::默认排序行源;

struct 假行 {
    std::int32_t 评分 = 0;
    bool 目录 = false;
    std::string 名;
};

struct 假源 : 默认排序行源 {
    std::vector<假行> 行;
    std::vector<std::int64_t> 名次;  // 名字池口径：降序名次（0 = 最大）
    bool 评分字段 = true;

    // 必须与真实行源一致：文件名排序序号 == 名字池文本降序名次，否则 刷新（用序号）
    // 与 排在前（用文本）两套键不一致，测试模型会失真。
    void 建名次() {
        名次.assign(行.size(), 0);
        for (std::size_t i = 0; i < 行.size(); ++i) {
            std::int64_t 名次值 = 0;
            for (std::size_t j = 0; j < 行.size(); ++j) {
                if (迅捷搜::存储::名字池::文件名排在前(行[i].名, 行[j].名)) ++名次值;
            }
            名次[i] = 名次值;
        }
    }

    std::size_t 槽数() const override { return 行.size(); }
    bool 行有效(std::int32_t ID) const override {
        return ID >= 0 && static_cast<std::size_t>(ID) < 行.size();
    }
    bool 有评分字段() const override { return 评分字段; }
    std::int32_t 取评分(std::int32_t ID) const override {
        return 行[static_cast<std::size_t>(ID)].评分;
    }
    bool 是目录(std::int32_t ID) const override {
        return 行[static_cast<std::size_t>(ID)].目录;
    }
    std::int64_t 文件名排序序号(std::int32_t ID) const override {
        return 名次[static_cast<std::size_t>(ID)];
    }
    std::string_view 取文件名文本(std::int32_t ID) const override {
        return 行[static_cast<std::size_t>(ID)].名;
    }
};

bool 参考在前(const 假行& 甲, const 假行& 乙, bool 评分模式, bool 升序) {
    if (评分模式) {
        if (甲.评分 != 乙.评分) return 升序 ? 甲.评分 < 乙.评分 : 甲.评分 > 乙.评分;
    }
    if (甲.目录 != 乙.目录) return 升序 ? 甲.目录 < 乙.目录 : 甲.目录 > 乙.目录;
    // 名字方向跟随 从小到大：升序 → 名字大者前（Z→A）；降序 → 名字小者前（A→Z）
    return 升序 ? 迅捷搜::存储::名字池::文件名排在前(乙.名, 甲.名)
                : 迅捷搜::存储::名字池::文件名排在前(甲.名, 乙.名);
}

std::vector<std::int32_t> 期望数组(const 假源& 源, const std::vector<bool>& 在数组,
                                  bool 评分模式, bool 升序) {
    std::vector<std::int32_t> 结果;
    for (std::size_t i = 0; i < 在数组.size(); ++i) {
        if (在数组[i]) 结果.push_back(static_cast<std::int32_t>(i));
    }
    std::stable_sort(结果.begin(), 结果.end(), [&](std::int32_t 甲, std::int32_t 乙) {
        return 参考在前(源.行[甲], 源.行[乙], 评分模式, 升序);
    });
    return 结果;
}

void 校验数组(默认查询顺序& 序, const 假源& 源, const std::vector<bool>& 在数组,
              bool 评分模式, bool 升序, const char* 阶段) {
    // 2026-12-14 分段有序容器：写路径只改段，扁平视图由读入口（搜索/切排序）在写锁内物化。
    // 测试在这里扮演同一个角色 —— 物化之后再按"读者视角"校验。
    序.同步视图();
    const auto &实际 = 序.取数组();
    const auto 期望 = 期望数组(源, 在数组, 评分模式, 升序);
    static int 打印数 = 0;
    if (实际.size() != 期望.size() && 打印数 < 5) {
        ++打印数;
        std::printf("[默认序明细] 阶段=%s 实际(%zu)=[", 阶段, 实际.size());
        for (auto ID : 实际) std::printf("%d ", ID);
        std::printf("] 期望(%zu)=[", 期望.size());
        for (auto ID : 期望) std::printf("%d ", ID);
        std::printf("]\n");
    }
    ::迅捷搜测试::记录(实际.size() == 期望.size(), 阶段, __FILE__, __LINE__);
    std::vector<std::int32_t> 实集(实际);
    std::vector<std::int32_t> 期集(期望);
    std::sort(实集.begin(), 实集.end());
    std::sort(期集.begin(), 期集.end());
    ::迅捷搜测试::记录(实集 == 期集, "默认序集合一致", __FILE__, __LINE__);
    ::迅捷搜测试::记录(std::adjacent_find(实集.begin(), 实集.end()) == 实集.end(),
                        "默认序无重复 ID", __FILE__, __LINE__);
    bool 有序 = true;
    for (std::size_t i = 1; i < 实际.size(); ++i) {
        if (参考在前(源.行[实际[i]], 源.行[实际[i - 1]], 评分模式, 升序)) {
            有序 = false;
            break;
        }
    }
    ::迅捷搜测试::记录(有序, "默认序按参考键有序", __FILE__, __LINE__);
}

}  // namespace

int main() {
    // 定点：重复添加 + 无关删除，走通用归并（有删除集）路径，必须仍不产生重复 ID
    {
        假源 源;
        源.行 = {{10, false, "a"}, {5, false, "dup"}, {5, false, "b"},
                 {5, false, "dup"}, {1, false, "c"}, {0, false, "d"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        ::迅捷搜测试::记录(序.取数组().size() == 6, "刷新 6 行", __FILE__, __LINE__);
        序.添加ID(1);                 // 重复添加已存在行（生产注释：重复添加不重复插）
        序.删除ID(4);                 // 无关删除，强制走通用归并路径
        序.提交插入();
        std::vector<bool> 在数组(6, true);
        在数组[4] = false;
        校验数组(序, 源, 在数组, true, false, "重复添加+无关删除");
        ::迅捷搜测试::记录(序.取数组().size() == 5, "重复添加后仅剩 5 行", __FILE__, __LINE__);
    }

    // 定点：无删除集（走稀疏快速归并）+ 同键邻居（同分同类型同名）+ 重复添加的不是二分落点行。
    // 回归：稀疏路径原只查二分落点 m_ID[左]==新增，同键组里旧实例不在落点上就重复追加
    //（生产可达：xjs_db_RemovePathEx(syncQueryOrder=假) 留下残留 ID，ID 复用后再同步新增）。
    {
        假源 源;
        源.行 = {{5, false, "dup"}, {5, false, "dup"}, {5, false, "dup"},
                 {5, false, "dup"}, {1, false, "z"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        ::迅捷搜测试::记录(序.取数组().size() == 5, "同键组刷新 5 行", __FILE__, __LINE__);
        序.添加ID(2);  // 已在数组且前面有同键邻居：稀疏归并必须保留原位置，不得重复追加
        序.提交插入();
        std::vector<bool> 在数组(5, true);
        校验数组(序, 源, 在数组, true, false, "稀疏归并同键重复添加");
        ::迅捷搜测试::记录(序.取数组().size() == 5, "同键重复添加后仍 5 行", __FILE__, __LINE__);
    }

    // 定点：准备归并后缓冲被另一写者改动（同步消费者升级写锁超时窗口）——
    // 确认归并必须判失效返回假，不得沿用陈旧删除集把新待删 ID 的旧副本留在段里。
    // 回归实锤：真实库 172 个重复 ID = 复用槽位 ID 同时在旧键段与新键段各留一份。
    {
        假源 源;
        源.行 = {{-4, false, "old_x"}, {-4, false, "old_y"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        // X：删除旧行后槽位复用（旧键待删缓冲 + 新键待插缓冲）。
        序.删除ID(0);
        源.行[0] = {-91, false, "new_x"};
        源.建名次();
        序.添加ID(0);
        序.准备归并();
        // 另一个写者（重扫对账/兜底写锁）在确认前动缓冲：Y 同样删除后复用。
        序.删除ID(1);
        源.行[1] = {-24, false, "new_y"};
        源.建名次();
        序.添加ID(1);
        const bool 成 = 序.确认归并();
        ::迅捷搜测试::记录(!成, "准备后缓冲变动，确认归并须判失效", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.待提交数() == 4, "陈旧确认不得清空待插/待删缓冲", __FILE__, __LINE__);
        序.提交插入();  // 失效后按当前缓冲重新准备并确认
        ::迅捷搜测试::记录(序.待提交数() == 0, "重归并后延迟缓冲清空", __FILE__, __LINE__);
        std::vector<bool> 在数组(2, true);
        校验数组(序, 源, 在数组, true, false, "陈旧确认失效后重归并");
        ::迅捷搜测试::记录(序.取数组().size() == 2, "陈旧确认不得残留旧键副本", __FILE__, __LINE__);
    }

    // 定点：准备归并后另一写者先压实待删缓冲（清空删除集并自增版本）——
    // 陈旧确认同样必须失效，待插缓冲保留，重归并后不丢行。
    {
        假源 源;
        源.行 = {{-4, false, "old_x"}, {-4, false, "old_y"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        序.删除ID(1);
        源.行[1] = {-91, false, "new_y"};
        源.建名次();
        序.添加ID(1);
        序.准备归并();
        序.压实待删除();  // 另一写者清掉待删缓冲
        const bool 成 = 序.确认归并();
        ::迅捷搜测试::记录(!成, "准备后压实清缓冲，确认归并须判失效", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.待提交数() == 1, "陈旧确认不得清掉压实后剩余的待插缓冲",
                             __FILE__, __LINE__);
        序.提交插入();
        std::vector<bool> 在数组(2, true);
        校验数组(序, 源, 在数组, true, false, "陈旧确认遇压实失效后重归并");
        ::迅捷搜测试::记录(序.取数组().size() == 2, "压实后重归并不丢新行", __FILE__, __LINE__);
    }

    // 定点：默认序被删空（分段全移除）后重新插入首行——空分段起第一段必须建立
    // ID→段号索引，否则随后删除该行时按索引查不到，旧行永久残留。
    {
        假源 源;
        源.行 = {{-4, false, "old_x"}, {-4, false, "old_y"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        序.删除ID(0);
        序.删除ID(1);
        序.压实待删除();
        ::迅捷搜测试::记录(序.条目总数() == 0, "删空后分段为空", __FILE__, __LINE__);
        序.添加ID(0);
        序.提交插入();
        ::迅捷搜测试::记录(序.取数组().size() == 1 && 序.取数组()[0] == 0,
                             "删空后重新插入首行可见", __FILE__, __LINE__);
        序.删除ID(0);
        序.提交插入();
        ::迅捷搜测试::记录(序.条目总数() == 0 && 序.取数组().empty(),
                             "删空重插后的首行可按索引正确删除", __FILE__, __LINE__);
    }

    // 并发交替压力：真实读写锁下，同步消费者「读锁内准备归并 → 放读锁 →
// 写者改缓冲 → 写锁内确认」与另一写者交替 1000 轮；每轮覆盖普通删除/复用
// 与压实清空删除缓冲两种失效路径，断言陈旧确认必为假、重归并后唯一有序。
    {
        假源 源;
        constexpr std::int32_t N = 8;
        for (std::int32_t i = 0; i < N; ++i) {
            源.行.push_back(假行{i * 10 - 30, false, "n" + std::to_string(i)});
        }
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        迅捷搜::工具::读写锁 锁;
        constexpr int 轮数 = 1000;
        std::atomic<int> 阶段{0};  // 1=待准备 2=已准备 3=写者已改缓冲 4=本轮完成
        std::atomic<int> 失配{0};
        std::atomic<int> 陈旧误判{0};
        std::thread 消费者([&]() {
            for (int r = 0; r < 轮数; ++r) {
                while (阶段.load(std::memory_order_acquire) != 1) std::this_thread::yield();
                锁.加读锁();
                序.准备归并();
                锁.解读锁();
                阶段.store(2, std::memory_order_release);
                while (阶段.load(std::memory_order_acquire) != 3) std::this_thread::yield();
                锁.加写锁();
                if (序.确认归并()) ++陈旧误判;  // 缓冲版本已变：陈旧确认必须返回假
                序.准备归并();                   // 写锁内重准备 + 确认
                if (!序.确认归并()) ++失配;
                校验数组(序, 源, std::vector<bool>(N, true), true, false, "并发交替归并压力");
                if (序.条目总数() != static_cast<std::size_t>(N)) ++失配;
                锁.解写锁();
                阶段.store(4, std::memory_order_release);
            }
        });
        for (int r = 0; r < 轮数; ++r) {
            const std::int32_t 甲 = static_cast<std::int32_t>(r % N);
            const std::int32_t 乙 = static_cast<std::int32_t>((r * 3 + 1) % N);
            锁.加写锁();
            序.删除ID(甲);
            源.行[static_cast<std::size_t>(甲)].评分 =
                ((r * 17 + 甲 * 7) % 23) - 11;
            源.建名次();
            序.添加ID(甲);
            锁.解写锁();
            阶段.store(1, std::memory_order_release);
            while (阶段.load(std::memory_order_acquire) != 2) std::this_thread::yield();
            锁.加写锁();
            序.删除ID(乙);
            源.行[static_cast<std::size_t>(乙)].评分 =
                ((r * 13 + 乙 * 11) % 29) - 14;
            源.建名次();
            序.添加ID(乙);
            if ((r & 1) != 0) {
                序.压实待删除();  // 另一失效路径：清空待删缓冲并自增版本
            }
            锁.解写锁();
            阶段.store(3, std::memory_order_release);
            while (阶段.load(std::memory_order_acquire) != 4) std::this_thread::yield();
        }
        消费者.join();
        ::迅捷搜测试::记录(陈旧误判.load() == 0, "并发交替压力：陈旧确认 0 次被接受", __FILE__,
                            __LINE__);
        ::迅捷搜测试::记录(失配.load() == 0, "并发交替压力：1000 轮归并零失配重复", __FILE__,
                            __LINE__);
    }

    // 定点：删除不存在的 ID（远大于数组长度的批量）→ 压实不能因 待删数 > 数组长度 而抛异常
    {
        假源 源;
        源.行 = {{3, false, "a"}, {2, false, "b"}, {1, false, "c"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        std::vector<std::int32_t> 幽灵;
        for (std::int32_t i = 0; i < 200; ++i) 幽灵.push_back(1000 + i);
        bool 抛异常 = false;
        try {
            序.移除ID数组(幽灵);
            序.压实待删除();
        } catch (...) {
            抛异常 = true;
        }
        ::迅捷搜测试::记录(!抛异常, "删除幽灵 ID 的批量压实不得抛异常", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.取数组().size() == 3, "幽灵 ID 不影响现有数组", __FILE__, __LINE__);
    }

    // 定点：未构建时直接序列化 -> 保存路径自动补建 [7]；关闭落盘仍只写标记 0
    {
        假源 源;
        源.行 = {{10, false, "a"}, {5, false, "b"}, {5, true, "c"}};
        源.建名次();
        默认查询顺序 序(&源);
        ::迅捷搜测试::记录(!序.已构建(), "新对象初始未构建", __FILE__, __LINE__);
        序.置落盘(true);
        std::vector<std::uint8_t> 输出;
        序.序列化(输出);
        ::迅捷搜测试::记录(序.已构建(), "序列化未构建时自动补建", __FILE__, __LINE__);
        ::迅捷搜测试::记录(输出.size() >= 18 && 输出[0] == 1, "自动补建 [7] 段长度含 8B 负载长", __FILE__, __LINE__);
        const auto 读4 = [&输出](std::size_t 偏移) {
            return static_cast<std::uint32_t>(输出[偏移]) |
                   (static_cast<std::uint32_t>(输出[偏移 + 1]) << 8) |
                   (static_cast<std::uint32_t>(输出[偏移 + 2]) << 16) |
                   (static_cast<std::uint32_t>(输出[偏移 + 3]) << 24);
        };
        const auto 读8 = [&输出](std::size_t 偏移) {
            std::uint64_t 值 = 0;
            for (std::uint32_t i = 0; i < 8; ++i) {
                值 |= static_cast<std::uint64_t>(输出[偏移 + i]) << (i * 8);
            }
            return 值;
        };
        const std::uint64_t 负载长 = 读8(10);
        ::迅捷搜测试::记录(读4(6) == 3, "自动补建 ID 数量", __FILE__, __LINE__);
        ::迅捷搜测试::记录(18 + 负载长 == 输出.size(), "自动补建负载长 = 段总长", __FILE__, __LINE__);
        const auto 期望 = 期望数组(源, std::vector<bool>(3, true), true, 序.取默认排序方式());
        bool 顺序一致 = (期望.size() == 3);
        std::int64_t 前一ID = 0;
        std::size_t 负载已用 = 0;
        for (std::size_t i = 0; 顺序一致 && i < 期望.size(); ++i) {
            std::int64_t ID = 0;
            std::size_t 消费 = 0;
            顺序一致 = 迅捷搜::工具::读取差分变长整数(
                输出.data() + 18 + 负载已用, static_cast<std::size_t>(负载长) - 负载已用,
                前一ID, ID, 消费);
            if (顺序一致) {
                顺序一致 = (ID == 期望[i]);
                前一ID = ID;
                负载已用 += 消费;
            }
        }
        ::迅捷搜测试::记录(顺序一致 && 负载已用 == 负载长,
                            "自动补建 ID 按默认序写出（差分变长可解码）", __FILE__, __LINE__);
    }
    {
        假源 源;
        源.行 = {{0, false, "a"}, {0, false, "b"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.置落盘(false);
        std::vector<std::uint8_t> 输出;
        序.序列化(输出);
        ::迅捷搜测试::记录(!序.已构建(), "关闭落盘不触发补建", __FILE__, __LINE__);
        ::迅捷搜测试::记录(输出.size() == 1 && 输出[0] == 0, "关闭落盘只写标记 0", __FILE__, __LINE__);
    }

    // 定点：旧库 [7] 段含重复 ID（旧分段版丢失失效校验留下的陈旧副本）——
    // 加载端必须识别并按当前行源刷新重建，内存默认序恢复唯一有序。
    {
        假源 源;
        源.行 = {{10, false, "a"}, {5, false, "b"}, {1, false, "c"}};
        源.建名次();
        std::vector<std::int32_t> 带重复 = {0, 1, 0, 2};
        std::vector<std::uint8_t> 负载;
        std::int64_t 前一ID = 0;
        for (const std::int32_t ID : 带重复) {
            迅捷搜::工具::追加差分变长整数(负载, static_cast<std::int64_t>(ID) - 前一ID);
            前一ID = ID;
        }
        std::vector<std::uint8_t> 段(18, 0);
        段[0] = 1;  // 已落盘
        段[1] = 0;  // 排序字段 = 评分
        段[5] = 0;  // 评分默认降序
        段[6] = static_cast<std::uint8_t>(带重复.size());
        for (std::uint32_t i = 0; i < 8; ++i) {
            段[10 + i] =
                static_cast<std::uint8_t>((static_cast<std::uint64_t>(负载.size()) >> (i * 8)) & 0xFFu);
        }
        段.insert(段.end(), 负载.begin(), 负载.end());
        默认查询顺序 载(&源);
        const std::int64_t 消费 = 载.反序列化(段.data(), 段.size());
        const auto 期望 = 期望数组(源, std::vector<bool>(3, true), true, 载.取默认排序方式());
        ::迅捷搜测试::记录(消费 == static_cast<std::int64_t>(段.size()),
                            "含重复 ID 的 [7] 段全段消费", __FILE__, __LINE__);
        ::迅捷搜测试::记录(载.取数组() == 期望 && 载.条目总数() == 3,
                            "含重复 ID 的 [7] 段加载自愈为唯一有序", __FILE__, __LINE__);
    }

    // 随机：添加（含已存在 ID）/删除/归并/压实，与三段状态模型逐个对照
    std::mt19937 随机(20261124);
    for (int 轮 = 0; 轮 < 8; ++轮) {
        假源 源;
        const bool 评分模式 = (轮 % 2 == 0);
        源.评分字段 = 评分模式;
        const std::int32_t 行数 = 60;
        for (std::int32_t i = 0; i < 行数; ++i) {
            源.行.push_back(假行{static_cast<std::int32_t>(随机() % 7),
                                 (随机() % 5) == 0,
                                 "n" + std::to_string(i)});
        }
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        std::vector<bool> 在数组(行数, true);
        std::vector<bool> 待插(行数, false);
        std::vector<bool> 待删(行数, false);
        const bool 升序 = 序.取默认排序方式();
        for (int 步 = 0; 步 < 600; ++步) {
            const int 动作 = static_cast<int>(随机() % 100);
            if (动作 < 45) {
                const std::int32_t ID = static_cast<std::int32_t>(随机() % (行数 + 10));  // 含越界 ID
                序.添加ID(ID);
                if (ID >= 0 && ID < 行数) 待插[ID] = true;
            } else if (动作 < 75) {
                const std::int32_t ID = static_cast<std::int32_t>(随机() % (行数 + 10));
                序.删除ID(ID);
                if (ID >= 0 && ID < 行数) {
                    if (待插[ID]) {
                        待插[ID] = false;
                        if (在数组[ID]) 待删[ID] = true;
                    } else {
                        待删[ID] = true;
                    }
                }
            } else if (动作 < 90) {
                序.提交插入();
                for (std::int32_t i = 0; i < 行数; ++i) {
                    在数组[i] = (在数组[i] && !待删[i]) || 待插[i];
                    待插[i] = 待删[i] = false;
                }
                校验数组(序, 源, 在数组, 评分模式, 升序, "随机归并后");
            } else {
                序.压实待删除();
                for (std::int32_t i = 0; i < 行数; ++i) {
                    if (待删[i]) 在数组[i] = false;
                    待删[i] = false;
                }
                校验数组(序, 源, 在数组, 评分模式, 升序, "随机压实后");
            }
        }
        序.提交插入();
        for (std::int32_t i = 0; i < 行数; ++i) {
            在数组[i] = (在数组[i] && !待删[i]) || 待插[i];
            待插[i] = 待删[i] = false;
        }
        校验数组(序, 源, 在数组, 评分模式, 升序, "轮末");
    }

    // 动态扩宽：ID 超过 24 位时，差分 varint 自动变 4/5 字节；固定 3 字节会截断。
    {
        std::vector<std::uint8_t> 负载;
        std::int64_t 前一ID = 0;
        const std::vector<std::int32_t> 大ID = {16'777'216, 2'147'483'647};
        for (const std::int32_t ID : 大ID) {
            迅捷搜::工具::追加差分变长整数(负载, static_cast<std::int64_t>(ID) - 前一ID);
            前一ID = ID;
        }
        std::vector<std::uint8_t> 大段(18, 0);
        大段[0] = 1;           // 已落盘
        大段[1] = 1;           // 排序字段 = 文件名
        大段[5] = 0;           // 无评分源时默认方式为降序（与取默认排序方式一致，避免刷新清空）
        大段[6] = 2;           // 数量
        for (std::uint32_t i = 0; i < 8; ++i) {
            大段[10 + i] = static_cast<std::uint8_t>((static_cast<std::uint64_t>(负载.size()) >> (i * 8)) & 0xFFu);
        }
        大段.insert(大段.end(), 负载.begin(), 负载.end());
        默认查询顺序 大(nullptr);
        const std::int64_t 消费 = 大.反序列化(大段.data(), 大段.size());
        const auto& 数组 = 大.取数组();
        ::迅捷搜测试::记录(消费 == static_cast<std::int64_t>(大段.size()),
                            "大 ID 默认序段全段消费", __FILE__, __LINE__);
        ::迅捷搜测试::记录(数组.size() == 2 && 数组[0] == 大ID[0] && 数组[1] == 大ID[1],
                            "大 ID 默认序按差分 varint 无损还原", __FILE__, __LINE__);
        ::迅捷搜测试::记录(负载.size() > 6,
                            "大 ID 负载超过两个固定 3B 槽位（证明动态扩宽）", __FILE__, __LINE__);
    }

    // 定点：扁平视图可空闲释放（-22MB 常驻），释放后三种读法都必须仍然完整：
    //  ① 成员数() 走分段（不读视图）  ② 同步视图() 按需重建  ③ 按序拾取/按行号取 不依赖视图
    {
        假源 源;
        源.行 = {{9, false, "b"}, {3, false, "a"}, {7, false, "c"}, {1, false, "d"}};
        源.建名次();
        默认查询顺序 序(&源);
        序.刷新();
        const std::vector<std::int32_t> 期望 = 序.取数组();
        ::迅捷搜测试::记录(期望.size() == 4, "释放前视图 4 行", __FILE__, __LINE__);

        ::迅捷搜测试::记录(序.视图可释放(0), "空闲毫秒 0 时视图可释放", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.空闲释放视图(0), "空闲释放视图真的释放了", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.视图容量字节() == 0, "释放后视图容量归零", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.视图待同步(), "释放后段标脏（下次读入口会重建）", __FILE__, __LINE__);
        // 释放后 取数组() 会按段惰性重建（2026-12-14 起的口径），不是返回空数组。
        ::迅捷搜测试::记录(序.取数组() == 期望, "释放后取数组惰性重建", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.成员数() == 4, "成员数走分段，释放后仍 4 行", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.条目总数() == 4, "条目总数走分段，释放后仍 4 行", __FILE__, __LINE__);

        // 按行号连续遍历（宿主虚拟列表/Lua 走的就是这条）
        std::vector<std::int32_t> 逐行;
        for (std::size_t i = 0; i < 序.条目总数(); ++i) 逐行.push_back(序.按行号取(i));
        ::迅捷搜测试::记录(逐行 == 期望, "释放后按行号取与释放前视图完全一致", __FILE__, __LINE__);
        std::vector<std::int32_t> 批量(8, -1);
        const std::size_t 复制数 = 序.复制范围(0, 批量.data(), 批量.size());
        ::迅捷搜测试::记录(复制数 == 4 && std::equal(期望.begin(), 期望.end(), 批量.begin()),
                            "释放后复制范围与释放前视图完全一致", __FILE__, __LINE__);

        // 搜索入口的读者视角：取数组() 已惰性重建，同步视图() 不得再把内容打乱
        ::迅捷搜测试::记录(!序.视图待同步(), "取数组重建后段不脏", __FILE__, __LINE__);
        序.同步视图();
        ::迅捷搜测试::记录(序.取数组() == 期望, "同步视图按需重建，内容与释放前一致", __FILE__, __LINE__);
        ::迅捷搜测试::记录(!序.视图待同步(), "重建后段不脏", __FILE__, __LINE__);

        // 按序拾取 只读分段，视图再次释放后仍要按默认序返回
        ::迅捷搜测试::记录(序.空闲释放视图(0), "二次释放视图", __FILE__, __LINE__);
        std::vector<std::int32_t> 打乱 = {期望[3], 期望[0], 期望[2], 期望[1]};
        序.按序拾取(打乱);
        ::迅捷搜测试::记录(打乱 == 期望, "释放后按序拾取按默认序重排", __FILE__, __LINE__);

        // 判闲：先重新启用并物化视图，刚物化过的视图不得被释放（写锁内二次判闲就是靠这个）
        序.取数组();  // 释放后视图是禁用的，取数组 会重新启用并物化
        序.同步视图();
        ::迅捷搜测试::记录(!序.空闲释放视图(60000), "刚物化过的视图按 60 秒判闲不释放",
                            __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.视图容量字节() > 0, "未释放时视图仍在", __FILE__, __LINE__);
    }

    // 定点：空闲收缩分段（2026-12-14）——段插入/分裂留下的 capacity 冗余只能靠这里还。
    // 做法：装载 12 万行后删到 4000 行，让段容量出现大块冗余；收缩后要求容量下降、
    // 内容与顺序一字不动，并能把删掉的行再插回去。
    {
        假源 源;
        源.评分字段 = false;  // 文件名升序（文本越大越前）
        const std::int32_t 总量 = 120000;
        源.行.clear();
        源.名次.assign(static_cast<std::size_t>(总量), 0);
        for (std::int32_t i = 0; i < 总量; ++i) {
            char 名[16] = {};
            std::snprintf(名, sizeof(名), "n%05d", i);
            源.行.push_back({0, false, 名});
            // 名字越大序号越小（升序时序号小者在前 = Z→A），与 排在前 的文本口径自洽
            源.名次[static_cast<std::size_t>(i)] = 总量 - 1 - i;
        }
        默认查询顺序 序(&源);
        序.刷新();
        const std::size_t 装载条目 = 序.条目总数();
        const std::vector<std::int32_t> 装载顺序 = 序.取数组();

        // 删到 4000 行：容量不会自己归还，正好检验 空闲收缩分段。
        for (std::int32_t i = 4000; i < 总量; ++i) {
            序.移除ID(i);
        }
        序.压实待删除();
        const std::size_t 删后容量 = 序.分段容量字节();
        ::迅捷搜测试::记录(序.条目总数() == 4000, "删后条目数 4000", __FILE__, __LINE__);
        ::迅捷搜测试::记录(删后容量 > 0, "删后容量仍驻留", __FILE__, __LINE__);

        const bool 收缩了 = 序.空闲收缩分段();
        ::迅捷搜测试::记录(收缩了, "空闲收缩分段真的释放了容量", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.分段容量字节() < 删后容量, "收缩后容量变小", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.条目总数() == 4000, "收缩后条目数不变", __FILE__, __LINE__);
        const std::vector<std::int32_t> 删后顺序 = 序.取数组();
        std::vector<std::int32_t> 保留顺序;
        for (const std::int32_t ID : 装载顺序) {
            if (ID < 4000) 保留顺序.push_back(ID);
        }
        ::迅捷搜测试::记录(删后顺序 == 保留顺序, "收缩后顺序一字不动", __FILE__, __LINE__);

        // 再把删掉的行整批插回：收缩留的余量要够用，顺序必须恢复原样。
        for (std::int32_t i = 4000; i < 总量; ++i) {
            序.添加ID(i);
        }
        序.提交插入();
        ::迅捷搜测试::记录(序.条目总数() == 装载条目, "插回后条目数恢复", __FILE__, __LINE__);
        ::迅捷搜测试::记录(序.取数组() == 装载顺序, "插回后顺序恢复", __FILE__, __LINE__);
    }

    return ::迅捷搜测试::汇总("默认序一致性");
}
