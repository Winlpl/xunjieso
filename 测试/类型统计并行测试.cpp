// 测试/类型统计并行测试.cpp
// xjs_result_GetFileTypeStats 分块并行统计回归：
//   · 20 万行（7 块）多类型计数正确，数据库空洞行被跳过；
//   · 空结果计数为 0；
//   · 搜索线程（TLS=XJS_THREAD_SEARCH）内调用走串行回退、不挂死；
//   · TBB 搜索线程池并行工作线程内调用（门禁命中串行回退）不嵌套派任务；
//   · 多线程并发调用结果稳定一致；粗粒度耗时门槛防退化级回归。
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"
#include "../平台/线程池.h"
#include "../存储/数据库内存.h"
#include "../工具/线程类型.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

// 从统计 JSON 中按类型字节提取 "数量" 值（避免依赖名称/后缀的平台差异）。
bool 提取数量(const std::string& JSON, int 类型, std::size_t& 出) {
    const std::string 键 = "\"类型\":" + std::to_string(类型) + ",";
    std::size_t 位置 = JSON.find(键);
    if (位置 == std::string::npos) {
        return false;
    }
    位置 = JSON.find("\"数量\":", 位置 + 键.size());
    if (位置 == std::string::npos) {
        return false;
    }
    位置 += std::string("\"数量\":").size();
    if (位置 >= JSON.size() || JSON[位置] < '0' || JSON[位置] > '9') {
        return false;
    }
    std::size_t 值 = 0;
    while (位置 < JSON.size() && JSON[位置] >= '0' && JSON[位置] <= '9') {
        值 = 值 * 10 + static_cast<std::size_t>(JSON[位置] - '0');
        ++位置;
    }
    出 = 值;
    return true;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== 类型统计并行测试 ===\n");

    xjs_engine* 引擎 = xjs_Create();
    断言(引擎 != nullptr && 引擎->数据库 != nullptr, "类型统计：引擎创建");
    if (引擎 == nullptr || 引擎->数据库 == nullptr) {
        if (引擎 != nullptr) xjs_Destroy(引擎);
        std::printf("=== 类型统计并行测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
        return g_失败 == 0 ? 0 : 1;
    }
    auto* 库 = 引擎->数据库.get();

    constexpr std::size_t k行数 = 200000;  // 200000 / 32768 = 7 块（跨多块并行）
    // 类型 0 是保留的“全部”槽，同时真实未识别后缀行的类型字节也是 0：
    // 必须只算入结果总数，不能再额外累加到“全部”数量上。
    const std::uint8_t 类型周期[6] = {0, 80, 99, 96, 60, 255};
    std::vector<int> ID列表;
    ID列表.reserve(k行数);
    bool 写入成功 = true;
    for (std::size_t i = 0; i < k行数; ++i) {
        const std::int32_t ID = 库->分配ID();
        if (ID < 0) {
            写入成功 = false;
            break;
        }
        库->置文件名索引(ID, 0);
        库->写字段(ID, "文件类型", static_cast<std::int64_t>(类型周期[i % 6]));
        ID列表.push_back(ID);
    }
    断言(写入成功 && ID列表.size() == k行数, "类型统计：内存库写入 20 万行");
    if (!写入成功 || ID列表.size() != k行数) {
        xjs_Destroy(引擎);
        std::printf("=== 类型统计并行测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
        return 1;
    }

    xjs_result* 结果 = xjs_result_Create(引擎);
    断言(结果 != nullptr, "类型统计：结果对象创建");
    if (结果 == nullptr) {
        xjs_Destroy(引擎);
        return 1;
    }
    const int 装入 = xjs_result_ResetFileId(结果, ID列表.data(), static_cast<int>(ID列表.size()));
    断言(装入 == static_cast<int>(k行数), "类型统计：结果装入 20 万行");

    // 结果装入后再释放若干数据库行制造空洞：统计必须跳过无效行（不读已释放内存）。
    const std::size_t 空洞下标[] = {0, 12345, 32768, 65535, 99999, 199999};
    bool 空洞成功 = true;
    std::vector<char> 是空洞(k行数, 0);
    for (const std::size_t 序 : 空洞下标) {
        if (!库->释放ID(ID列表[序])) 空洞成功 = false;
        是空洞[序] = 1;
    }
    断言(空洞成功, "类型统计：释放 6 行制造数据库空洞");
    std::size_t 期望[256] = {};
    for (std::size_t i = 0; i < k行数; ++i) {
        if (!是空洞[i]) ++期望[类型周期[i % 6]];
    }
    断言(期望[0] > 0, "类型统计：样本包含类型字节为 0 的未识别文件行");

    引擎->搜索线程池.启动(-1, 1);
    断言(引擎->搜索线程池.已启动(), "类型统计：搜索线程池启动");

    const std::string 基线 = xjs_result_GetFileTypeStats(结果);
    断言(!基线.empty() && 基线.front() == '[' && 基线.back() == ']',
         "类型统计：外部线程统计返回 JSON 数组");
    std::size_t 数量 = 0;
    断言(提取数量(基线, 0, 数量) && 数量 == k行数,
         "类型统计：全部 = 结果总数（结果行数口径不变）");
    const int 校验类型[] = {80, 99, 96, 60, 255};
    bool 分类数量全对 = true;
    for (const int 类型 : 校验类型) {
        std::size_t 实际 = 0;
        if (!提取数量(基线, 类型, 实际) || 实际 != 期望[类型]) {
            分类数量全对 = false;
            std::printf("  [类型统计] 类型 %d 期望 %zu 实际 %zu\n", 类型, 期望[类型], 实际);
        }
    }
    断言(分类数量全对, "类型统计：7 块并行汇总后各分类数量与逐行期望一致（含空洞跳过）");

    // 空结果
    {
        xjs_result* 空结果 = xjs_result_Create(引擎);
        断言(空结果 != nullptr, "类型统计：空结果创建");
        if (空结果 != nullptr) {
            const std::string 空JSON = xjs_result_GetFileTypeStats(空结果);
            std::size_t 空全部 = 99;
            std::size_t 空文档 = 99;
            断言(提取数量(空JSON, 0, 空全部) && 空全部 == 0 &&
                     提取数量(空JSON, 80, 空文档) && 空文档 == 0,
                 "类型统计：空结果 全部/文档 均为 0");
            xjs_result_Destroy(空结果);
        }
    }

    // 模拟搜索回调（搜索线程 TLS）：必须走串行回退且结果一致。
    {
        std::string 线程内JSON;
        std::thread 搜索线程([&] {
            迅捷搜::工具::线程类型::作用域 守卫(XJS_THREAD_SEARCH);
            const char* 文本 = xjs_result_GetFileTypeStats(结果);
            if (文本 != nullptr) 线程内JSON = 文本;
        });
        搜索线程.join();
        断言(线程内JSON == 基线, "类型统计：搜索线程 TLS 内调用（串行回退）结果与外部一致");
    }

    // TBB 搜索线程池并行工作线程内调用：TLS 由 并行循环 置为 XJS_THREAD_SEARCH，
    // 统计必须检出“已是搜索线程”而改走分块串行，不能往同一 arena 嵌套派任务。
    {
        迅捷搜::平台::任务组 组;
        std::array<std::string, 8> 池内JSON;
        std::atomic<int> 搜索类型命中{0};
        迅捷搜::平台::并行循环(引擎->搜索线程池, 组, 0, 8, [&](std::size_t 槽) {
            if (xjs_GetCurrentThreadType(引擎) == XJS_THREAD_SEARCH) {
                搜索类型命中.fetch_add(1, std::memory_order_relaxed);
            }
            const char* 文本 = xjs_result_GetFileTypeStats(结果);
            if (文本 != nullptr) 池内JSON[槽] = 文本;
        });
        bool 全部一致 = true;
        for (const std::string& 项 : 池内JSON) {
            if (项 != 基线) 全部一致 = false;
        }
        断言(搜索类型命中.load(std::memory_order_relaxed) == 8,
             "类型统计：并行循环 8 个任务均在 XJS_THREAD_SEARCH 上下文执行");
        断言(全部一致, "类型统计：搜索线程池工作线程内调用不嵌套派任务且结果一致");
    }

    // 多线程并发调用
    {
        std::atomic<int> 失败次数{0};
        std::vector<std::thread> 线程们;
        for (int i = 0; i < 4; ++i) {
            线程们.emplace_back([&] {
                for (int 轮 = 0; 轮 < 10; ++轮) {
                    const char* 文本 = xjs_result_GetFileTypeStats(结果);
                    if (文本 == nullptr || 基线 != 文本) {
                        失败次数.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        for (std::thread& 线程 : 线程们) 线程.join();
        断言(失败次数.load(std::memory_order_relaxed) == 0,
             "类型统计：4 线程 × 10 次并发调用全部返回一致 JSON");
    }

    // 粗粒度耗时门槛：只拦整表退化成 O(N×M) / 丢并行等数量级回归（ASan 下同样宽松）。
    {
        const int 轮数 = 5;
        const auto 起 = std::chrono::steady_clock::now();
        for (int i = 0; i < 轮数; ++i) {
            const char* 文本 = xjs_result_GetFileTypeStats(结果);
            if (文本 == nullptr || *文本 == '\0') 断言(false, "类型统计：计时轮返回非空");
        }
        const auto 止 = std::chrono::steady_clock::now();
        const double 平均毫秒 =
            std::chrono::duration<double, std::milli>(止 - 起).count() / 轮数;
        std::printf("  [类型统计] 20 万行（7 块）外部线程单次统计平均 %.2f ms\n", 平均毫秒);
        断言(平均毫秒 < 2000.0, "类型统计：20 万行单次统计平均 < 2 秒（只拦退化级回归）");
    }

    xjs_result_Destroy(结果);
    xjs_Destroy(引擎);

    std::printf("=== 类型统计并行测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}