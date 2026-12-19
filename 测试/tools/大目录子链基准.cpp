// 测试/tools/大目录子链基准.cpp
// 目的：父目录子链在「单目录大量子项」下的摘链删除成本事实采集（A/B 用）。
//   ① 建链：N 个子项全部挂到同一父目录（头插）；
//   ② 摘链：随机顺序 摘除按值 K 次（平均每次走 N/2 个兄弟，暴露 O(子项数) 成本）；
//   ③ 内存：子链 内存占用大小() 的前后差值。
// 不依赖数据库/名字池，隔离「摘链」这一段；端到端由 同步层测试 覆盖正确性。
// 输出全部为事实数字，不做取舍；A/B 由同一二进制在两版代码上各跑一次。
//
// 用法：xjs_child_chain_bench [子项数=100000] [删除次数=1000]
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unordered_set>
#include <vector>

#include "../../索引/父目录子链.h"

#include "../字段表夹具.h"
#include "../../索引/索引集合.h"
#include "../../存储/数据库内存.h"
#include "../../存储/名字池.h"
#include "../../同步/同步更新器.h"

namespace {

using 时钟 = std::chrono::steady_clock;

double 毫秒(时钟::time_point 起, 时钟::time_point 止) {
    return std::chrono::duration<double, std::milli>(止 - 起).count();
}

// 端到端：同步更新器在单目录 N 个子项下 添加 N 个文件 + 随机 单条删除 K 个。
// 删除路径 = 定位（调用方已给 ID）+ 摘父链 + 释放行/名字引用/目录索引，其中摘父链就是
// 子链 摘除按值——旧版 O(兄弟数)、新版大目录 O(1)。A/B 同一二进制两版代码各跑一次。
int 端到端(int 子项数, int 删除次数) {
    using namespace 迅捷搜::存储;
    using namespace 迅捷搜::索引;
    std::printf("--- 端到端：单目录 %d 子项 添加 %d 次 + 随机单条删除 %d 次 ---\n", 子项数,
                子项数, 删除次数);
    字段表 表 = 迅捷搜::测试::建完整字段表();
    数据库内存 内存(表);
    内存.预建区块(static_cast<std::size_t>(子项数) + 100);
    名字池 名字;
    索引集合 索引(内存);
    迅捷搜::同步::同步更新器 更新器(内存, 名字, 索引);

    const std::int64_t 根编号 = 0x0000000500000005LL;
    const std::int32_t 根名 = 名字.新建("D:");
    const std::int32_t 根ID = 内存.分配ID(false);
    内存.置文件名索引(根ID, 根名);
    内存.写字段(根ID, "父索引", -1);
    内存.写字段(根ID, "文件编号", 根编号);
    内存.写字段(根ID, "文件类型", 文件类型_目录);
    索引.根表().加入(根ID);
    索引.目录索引().添加映射(根编号, 根ID);

    std::vector<std::int32_t> ID列表;
    ID列表.reserve(static_cast<std::size_t>(子项数));
    const auto 建起 = 时钟::now();
    for (int i = 0; i < 子项数; ++i) {
        迅捷搜::同步::新增参数 a;
        a.文件编号 = 1000 + i;
        a.父目录编号 = 根编号;
        a.盘符 = 'D';
        a.文件名 = "file_" + std::to_string(i) + ".dat";
        a.文件大小 = 100 + i;
        a.文件类型 = 1;
        ID列表.push_back(更新器.添加(a));
    }
    const auto 建止 = 时钟::now();
    int 添加失败 = 0;
    for (const std::int32_t id : ID列表) {
        if (id < 0) {
            ++添加失败;
        }
    }
    更新器.批结束();  // 与生产批末同口径：释放批内子项缓存

    std::mt19937 随机(20261210);
    std::shuffle(ID列表.begin(), ID列表.end(), 随机);
    const int 实际删除 = std::min(删除次数, 子项数);
    const auto 删起 = 时钟::now();
    int 删除成功 = 0;
    for (int i = 0; i < 实际删除; ++i) {
        if (更新器.删除(ID列表[static_cast<std::size_t>(i)])) {
            ++删除成功;
        }
    }
    const auto 删止 = 时钟::now();
    const double 建毫秒 = 毫秒(建起, 建止);
    const double 删毫秒 = 毫秒(删起, 删止);
    std::printf("[端到端] 添加 %d 次 %.1f ms（%.2f us/次，失败 %d） 删除 %d 次 %.2f ms"
                "（%.3f us/次，成功 %d）\n",
                子项数, 建毫秒, 建毫秒 * 1000.0 / 子项数, 添加失败, 实际删除, 删毫秒,
                删毫秒 * 1000.0 / 实际删除, 删除成功);
    return (添加失败 == 0 && 删除成功 == 实际删除) ? 0 : 1;
}

// 批量摘链：表已建后，一次走链、带前驱 摘除 掉一批（对齐 同步更新器 删除多行 的批量摘链：
// 每个父目录只走一遍链，摘掉待删孩子）。验证 摘除 的 前驱表 同步分支（表存在时）。
int 批量摘链(int 子项数) {
    std::printf("--- 批量摘链：表已建后一次走链摘掉一半（带前驱 摘除）---\n");
    迅捷搜::索引::父目录子链索引 子链;
    const std::int32_t 父 = 1;
    const std::int32_t 首子 = 2;
    子链.确保_容量(子项数 + 首子 + 8);
    子链.置位目录(父);
    std::vector<std::int32_t> 全部;
    全部.reserve(static_cast<std::size_t>(子项数));
    for (int i = 0; i < 子项数; ++i) {
        子链.添加子ID(父, 首子 + i);
        全部.push_back(首子 + i);
    }
    // 先摘链尾 20 项触发建表（前 16 次各走 4096 步累计）。
    for (int i = 0; i < 20; ++i) {
        子链.摘除按值(父, 首子 + i);
    }
    if (子链.前驱表内存占用() == 0) {
        std::printf("[批量摘链] 前驱表未建立（子项数不足阈值？），跳过\n");
        return 子项数 > 8192 ? 1 : 0;
    }
    // 待删集：剩余项里编号为偶数的（约一半）。
    std::unordered_set<std::int32_t> 待删集;
    for (const std::int32_t 子 : 全部) {
        if (子 >= 首子 + 20 && (子 - 首子) % 2 == 0) {
            待删集.insert(子);
        }
    }
    std::int32_t 前ID = -1;
    std::int32_t 子 = 子链.取首子ID(父);
    std::size_t 摘掉 = 0;
    while (子 >= 0) {
        const std::int32_t 下一 = 子链.取下一兄弟(子);
        if (待删集.contains(子)) {
            子链.摘除(父, 前ID, 子);
            ++摘掉;
        } else {
            前ID = 子;
        }
        子 = 下一;
    }
    // 校验：剩余 = 子项数 - 20 - 摘掉；集合一致；表内存仍在；随后全摘空表归零。
    std::size_t 剩余 = 0;
    bool 集合一致 = true;
    for (std::int32_t 遍历 = 子链.取首子ID(父);
         遍历 >= 0 && 剩余 <= static_cast<std::size_t>(子项数); 遍历 = 子链.取下一兄弟(遍历)) {
        ++剩余;
        if (待删集.contains(遍历) || 遍历 < 首子 + 20) {
            集合一致 = false;
        }
    }
    const std::size_t 期望剩余 = static_cast<std::size_t>(子项数) - 20 - 摘掉;
    std::printf("[批量摘链] 摘掉 %zu 剩余 %zu（期望 %zu） 集合一致=%s 表 %zu B\n", 摘掉,
                剩余, 期望剩余, 集合一致 ? "是" : "否", 子链.前驱表内存占用());
    // 全摘空：表随成员归零释放。
    while (true) {
        const std::int32_t 头 = 子链.取首子ID(父);
        if (头 < 0) {
            break;
        }
        子链.摘除(父, -1, 头);
    }
    const std::size_t 空后表 = 子链.前驱表内存占用();
    std::printf("[批量摘链] 全摘空 表 %zu B（期望 0） 首子=%d\n", 空后表, 子链.取首子ID(父));
    return (摘掉 > 0 && 剩余 == 期望剩余 && 集合一致 && 空后表 == 0 && 子链.取首子ID(父) == -1)
               ? 0
               : 1;
}

}  // namespace

int main(int argc, char** argv) {
    int 子项数 = 100000;
    int 删除次数 = 1000;
    if (argc > 1) {
        子项数 = std::max(1, std::atoi(argv[1]));
    }
    if (argc > 2) {
        删除次数 = std::max(1, std::atoi(argv[2]));
    }
    std::printf("=== 大目录子链基准：子项数=%d 删除次数=%d ===\n", 子项数, 删除次数);

    迅捷搜::索引::父目录子链索引 子链;
    const std::int32_t 父 = 1;
    const std::int32_t 首子 = 2;
    子链.确保_容量(static_cast<std::int32_t>(子项数) + 首子 + 8);
    子链.置位目录(父);
    const std::size_t 内存建前 = 子链.内存占用大小();

    const auto 建链起 = 时钟::now();
    for (int i = 0; i < 子项数; ++i) {
        子链.添加子ID(父, 首子 + i);
    }
    const auto 建链止 = 时钟::now();
    const std::size_t 内存建后 = 子链.内存占用大小();
    std::printf("[建链] %d 项 %.2f ms（%.1f ns/项） 子链内存 %zu -> %zu B（+%.2f B/项）\n",
                子项数, 毫秒(建链起, 建链止),
                毫秒(建链起, 建链止) * 1e6 / 子项数,
                内存建前, 内存建后,
                static_cast<double>(内存建后 - 内存建前) / 子项数);

    // 走链核对：链长应等于子项数（建链正确性）。
    std::size_t 链长 = 0;
    for (std::int32_t 子 = 子链.取首子ID(父); 子 >= 0 && 链长 <= static_cast<std::size_t>(子项数) + 1;
         子 = 子链.取下一兄弟(子)) {
        ++链长;
    }
    std::printf("[链长] %zu（期望 %d）\n", 链长, 子项数);

    std::vector<std::int32_t> 顺序(static_cast<std::size_t>(子项数));
    for (int i = 0; i < 子项数; ++i) {
        顺序[static_cast<std::size_t>(i)] = 首子 + i;
    }
    std::mt19937 随机(12345);
    std::shuffle(顺序.begin(), 顺序.end(), 随机);
    const int 实际删除 = std::min(删除次数, 子项数);

    const std::size_t 内存删前 = 子链.内存占用大小();
    double 首删毫秒 = 0.0;
    const auto 摘链起 = 时钟::now();
    for (int i = 0; i < 实际删除; ++i) {
        const auto 单起 = 时钟::now();
        子链.摘除按值(父, 顺序[static_cast<std::size_t>(i)]);
        if (i == 0) {
            首删毫秒 = 毫秒(单起, 时钟::now());
        }
    }
    const auto 摘链止 = 时钟::now();
    const std::size_t 内存删后 = 子链.内存占用大小();
    const std::size_t 前驱表内存 = 子链.前驱表内存占用();
    const double 总毫秒 = 毫秒(摘链起, 摘链止);
    std::printf("[摘链] %d 次 %.2f ms（平均 %.3f us/次） 首删(含建表) %.3f ms 后续 %.3f us/次"
                " 子链内存 %zu -> %zu B 前驱表 %zu B\n",
                实际删除, 总毫秒, 总毫秒 * 1000.0 / 实际删除, 首删毫秒,
                实际删除 > 1 ? (总毫秒 - 首删毫秒) * 1000.0 / (实际删除 - 1) : 0.0,
                内存删前, 内存删后, 前驱表内存);

    // 摘链后核对：剩余链长 = 子项数 - 实际删除，且不含已摘 ID。
    std::size_t 剩余链长 = 0;
    std::vector<char> 已摘(static_cast<std::size_t>(子项数) + 首子 + 8, 0);
    for (int i = 0; i < 实际删除; ++i) {
        已摘[static_cast<std::size_t>(顺序[static_cast<std::size_t>(i)])] = 1;
    }
    bool 含已摘 = false;
    for (std::int32_t 子 = 子链.取首子ID(父);
         子 >= 0 && 剩余链长 <= static_cast<std::size_t>(子项数) + 1;
         子 = 子链.取下一兄弟(子)) {
        ++剩余链长;
        if (已摘[static_cast<std::size_t>(子)] != 0) {
            含已摘 = true;
        }
    }
    std::printf("[核对] 剩余链长 %zu（期望 %d） 含已摘=%s\n", 剩余链长,
                子项数 - 实际删除, 含已摘 ? "是" : "否");
    // 空闲收缩：前驱表应整表归还（空闲零常驻）。
    const bool 收缩有变化 = 子链.空闲收缩容量();
    const std::size_t 收缩后表内存 = 子链.前驱表内存占用();
    std::printf("[收缩] 空闲收缩变化=%s 前驱表 %zu B（期望 0）\n", 收缩有变化 ? "是" : "否",
                收缩后表内存);
    std::printf("[结论] 摘链平均 %.3f us/次，建链 %.1f ns/项，子链额外内存 %.2f B/项，前驱表 %.2f B/项\n",
                总毫秒 * 1000.0 / 实际删除, 毫秒(建链起, 建链止) * 1e6 / 子项数,
                static_cast<double>(内存删后 - 内存建前) / 子项数,
                static_cast<double>(前驱表内存) / 子项数);
    const int 子链结果 = (链长 == static_cast<std::size_t>(子项数) &&
                          剩余链长 == static_cast<std::size_t>(子项数 - 实际删除) && !含已摘 &&
                          收缩后表内存 == 0)
                             ? 0
                             : 1;
    const int 端到端结果 = 端到端(子项数, 删除次数);
    const int 批量摘链结果 = 批量摘链(子项数);
    return (子链结果 == 0 && 端到端结果 == 0 && 批量摘链结果 == 0) ? 0 : 1;
}
