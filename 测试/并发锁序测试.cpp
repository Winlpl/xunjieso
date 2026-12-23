// 测试/并发锁序测试.cpp
// 回归 D-223：结果集 m_互斥锁 与 引擎读写锁 的锁序必须单向（引擎锁 → 结果集锁）。
// 旧码 选中_复制ID / 选中_全选 在 m_互斥锁 内调用 直读默认回调（回调内部 加读锁(0)
// 无限等待），而同步消费线程是「引擎写锁内 → 批量移除文件ID → 取结果集锁」，
// 两条路径互等即 ABBA 死锁：宿主在"同步文件 + 复制选中"组合下整个窗口无响应。
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include "../工具/读写锁.h"
#include "../结果/搜索结果集.h"

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char *说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

constexpr std::int32_t 库行数 = 8;  // 假库默认查询序 = ID 1..8

// 直读默认夹具：回调模拟引擎侧 加读锁 → 读默认序 → 解读锁
struct 夹具 {
    迅捷搜::结果::搜索结果集 集;
    迅捷搜::工具::读写锁 锁;

    夹具() {
        集.结果直读默认 = true;
        集.是否有效.store(true);
        集.同步文件变化.store(true);
        集.用户输入类型 = 迅捷搜::查询::搜索类型::通配符;
        集.直读默认数量 = [this]() -> std::size_t {
            锁.加读锁(0);
            const std::size_t 数量 = static_cast<std::size_t>(库行数);
            锁.解读锁();
            return 数量;
        };
        集.直读默认复制ID = [this](std::int32_t *缓冲, std::size_t 容量) -> std::size_t {
            锁.加读锁(0);
            const std::size_t 数量 = (static_cast<std::size_t>(库行数) < 容量)
                                         ? static_cast<std::size_t>(库行数)
                                         : 容量;
            for (std::size_t i = 0; i < 数量; ++i) {
                缓冲[i] = static_cast<std::int32_t>(i) + 1;
            }
            锁.解读锁();
            return 数量;
        };
    }
};

// 同步侧（对齐 同步消费者::处理一条 → 引擎::通知结果批量删除 → 批量移除文件ID）：
// 先持引擎写锁，再进结果集（取 m_互斥锁）
void 跑同步侧(夹具 *f, std::atomic<bool> *已持写锁, std::atomic<bool> *完成) {
    f->锁.加写锁(0);
    已持写锁->store(true, std::memory_order_release);
    // 给宿主侧时间先进入结果集临界区（复现现场时序）
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::uint64_t 位图[1] = {0x6};  // 行 1、2 命中（word 下标 ID/64，位 ID&63）
    f->集.批量移除文件ID({1, 2}, 位图, 8);
    f->锁.解写锁();
    完成->store(true, std::memory_order_release);
}

// 宿主侧（对齐 xjs_result_CopySelectedFileId / xjs_result_SelectAll）
void 跑宿主侧(夹具 *f, std::atomic<bool> *已持写锁, bool 全选, std::atomic<bool> *完成) {
    while (!已持写锁->load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (全选) {
        f->集.选中_全选();
    } else {
        int 缓冲[库行数] = {};
        f->集.选中_复制ID(缓冲, 库行数);
    }
    完成->store(true, std::memory_order_release);
}

void 跑场景(const char *名称, bool 全选) {
    夹具 f;
    f.集.选中_添加(1);

    std::atomic<bool> 已持写锁{false};
    std::atomic<bool> 同步完成{false};
    std::atomic<bool> 宿主完成{false};

    std::thread 同步线程(跑同步侧, &f, &已持写锁, &同步完成);
    std::thread 宿主线程(跑宿主侧, &f, &已持写锁, 全选, &宿主完成);

    const auto 截止 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!(同步完成.load(std::memory_order_acquire) && 宿主完成.load(std::memory_order_acquire)) &&
           std::chrono::steady_clock::now() < 截止) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!(同步完成.load() && 宿主完成.load())) {
        // 死锁无法 join，直接以失败码退出（ctest 记为失败），避免测试进程挂住
        std::printf("  [失败] %s：ABBA 死锁（5s 未完成）\n", 名称);
        std::fflush(stdout);
        std::_Exit(1);
    }
    同步线程.join();
    宿主线程.join();
    断言(true, 名称);

    // 语义核对：同步侧删掉行 1、2 → 复制选中（原选中 {1}）被清空 → 0；
    // 全选在写锁释放后取库默认序快照（假库恒为 1..8）→ 8
    int 缓冲[库行数] = {};
    const int 复制 = f.集.选中_复制ID(缓冲, 库行数);
    if (!全选) {
        断言(复制 == 0, "同步删除清掉选中位后 复制为 0");
    } else {
        断言(复制 == 库行数, "全选 = 整个库默认序");
    }
}

// 类型统计并行回调依赖：外层持有引擎读锁时，工作线程再次以默认 优先进入=true
// 调用 加读锁()，即使已有写者在排队也必须能进入，否则写者等待外层读锁、
// 外层等待工作线程完成会互相等待。这里直接验证读写锁的优先读者豁免语义。
void 跑等待写者时优先读者进入场景() {
    迅捷搜::工具::读写锁 锁;
    断言(锁.加读锁(0), "优先读者场景：主线程取得外层读锁");

    std::atomic<bool> 写者尝试{false};
    std::atomic<bool> 写者进入{false};
    std::atomic<bool> 读者完成{false};
    std::thread 写者([&] {
        写者尝试.store(true, std::memory_order_release);
        if (锁.加写锁(0)) {
            写者进入.store(true, std::memory_order_release);
            锁.解写锁();
        }
    });
    const auto 等待者截止 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!写者尝试.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < 等待者截止) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // 给写者足够时间真正阻塞在写锁等待队列上。
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    断言(!写者进入.load(std::memory_order_acquire),
         "优先读者场景：主线程持读锁时写者应处于等待状态");

    std::thread 读者([&] {
        if (锁.加读锁(0)) {  // 默认 优先进入=true
            读者完成.store(true, std::memory_order_release);
            锁.解读锁();
        }
    });
    const auto 读者截止 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!读者完成.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < 读者截止) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!读者完成.load(std::memory_order_acquire)) {
        std::printf("  [失败] 等待写者时默认优先读者被阻塞（3s 未进入）\n");
        std::fflush(stdout);
        std::_Exit(1);
    }
    断言(true, "等待写者时默认优先读者可直接进入（写者等待门豁免）");
    锁.解读锁();

    写者.join();
    读者.join();
    断言(写者进入.load(std::memory_order_acquire),
         "优先读者释放后等待写者最终进入");
}

}  // namespace

int main() {
    std::printf("并发锁序测试（D-223 结果集/引擎锁序）\n");
    跑场景("选中_复制ID × 批量移除文件ID", false);
    跑场景("选中_全选 × 批量移除文件ID", true);
    跑等待写者时优先读者进入场景();
    std::printf("断言 %d 项，失败 %d 项\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}
