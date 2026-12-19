// 测试/盘变化测试.cpp
// 盘变化监视器的不依赖真实设备的单测：纯函数对账 + 注入假信号源/假卷提供器，
// 覆盖到达、移除、500ms 同盘去抖、停止后不再回调、无信号源退回纯轮询。
#include "平台/盘变化内部.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace 平台 = 迅捷搜::平台;

namespace {

int 失败数 = 0;

void 断言(bool 条件, const char* 说明) {
    if (条件) {
        std::printf("  [通过] %s\n", 说明);
    } else {
        std::printf("  [失败] %s\n", 说明);
        ++失败数;
    }
}

constexpr std::uint32_t 位(char 字母) {
    return 1u << (字母 - 'A');
}

平台::卷信息 卷(char 盘符, int 类型, const char* 根) {
    平台::卷信息 信息;
    信息.盘符 = 盘符;
    信息.类型 = 类型;
    信息.根路径 = 根;
    return 信息;
}

class 假信号源 final : public 平台::盘变化信号源 {
public:
    bool 启动(std::function<void()> 唤醒, std::string* 错误) override {
        (void)错误;
        m_唤醒 = std::move(唤醒);
        return true;
    }
    void 停止() override { m_唤醒 = {}; }
    void 触发() {
        if (m_唤醒) {
            m_唤醒();
        }
    }

private:
    std::function<void()> m_唤醒;
};

class 假卷提供器 final : public 平台::卷提供器 {
public:
    std::vector<平台::卷信息> 枚举卷() const override {
        std::lock_guard<std::mutex> 锁(m_锁);
        return m_卷;
    }
    std::uint32_t 取卷位图() const override {
        std::lock_guard<std::mutex> 锁(m_锁);
        return m_位图;
    }
    bool 卷存在(char 盘符) const override {
        std::lock_guard<std::mutex> 锁(m_锁);
        for (const 平台::卷信息& 项 : m_卷) {
            if (项.盘符 == 盘符) {
                return true;
            }
        }
        return false;
    }
    void 设(std::uint32_t 位图, std::vector<平台::卷信息> 卷表) {
        std::lock_guard<std::mutex> 锁(m_锁);
        m_位图 = 位图;
        m_卷 = std::move(卷表);
    }

private:
    mutable std::mutex m_锁;
    std::uint32_t m_位图 = 0;
    std::vector<平台::卷信息> m_卷;
};

}  // namespace

int main() {
    std::printf("盘变化测试\n");

    // ---------------------------------------------------------------- 1. 纯函数对账
    {
        const std::uint32_t 旧 = 位('A') | 位('B');
        const std::uint32_t 新 = 旧 | 位('C');
        const std::vector<平台::卷信息> 卷表{卷('A', 3, "A:"), 卷('B', 3, "B:"),
                                             卷('C', 3, "C:")};

        const std::vector<平台::卷变化事件> 到达 = 平台::计算盘变化(旧, 新, 卷表);
        断言(到达.size() == 1, "仅 C 到达");
        if (到达.size() == 1) {
            断言(到达[0].类型 == 平台::卷变化类型::到达, "类型=到达");
            断言(到达[0].盘符 == 'C', "盘符=C");
            断言(到达[0].类型值 == 3, "类型值来自卷表");
            断言(到达[0].根路径 == "C:", "根路径来自卷表");
        }

        const std::vector<平台::卷变化事件> 移除 = 平台::计算盘变化(新, 旧, 卷表);
        断言(移除.size() == 1, "仅 C 移除");
        if (移除.size() == 1) {
            断言(移除[0].类型 == 平台::卷变化类型::移除, "移除类型");
            断言(移除[0].类型值 == 0 && 移除[0].根路径.empty(), "移除不带卷信息");
        }
        断言(平台::计算盘变化(旧, 旧, 卷表).empty(), "位图不变无事件");
        断言(平台::计算盘变化(0, 0, 卷表).empty(), "空位图无事件");
    }

    // ---------------------------------------------------------------- 2. 监视器行为
    {
        auto 源持有 = std::make_unique<假信号源>();
        假信号源* 源 = 源持有.get();
        auto 卷持有 = std::make_unique<假卷提供器>();
        假卷提供器* 卷源 = 卷持有.get();
        卷源->设(位('A') | 位('B'), {卷('A', 3, "A:"), 卷('B', 3, "B:")});

        std::unique_ptr<平台::盘变化监视器> 监视 =
            平台::创建盘变化监视器_注入(std::move(源持有), std::move(卷持有));
        std::mutex 事件锁;
        std::vector<平台::卷变化事件> 事件;
        std::condition_variable 条件;
        std::string 错误;
        const bool 启动 = 监视->启动(
            [&](const 平台::卷变化事件& 项) {
                {
                    std::lock_guard<std::mutex> 锁(事件锁);
                    事件.push_back(项);
                }
                条件.notify_all();
            },
            &错误);
        断言(启动, "监视器启动成功");
        断言(监视->正在运行(), "启动后正在运行");

        auto 等事件 = [&](std::size_t 数量) {
            std::unique_lock<std::mutex> 锁(事件锁);
            return 条件.wait_for(锁, std::chrono::milliseconds(800),
                                  [&] { return 事件.size() >= 数量; });
        };

        卷源->设(位('A') | 位('B') | 位('C'),
                 {卷('A', 3, "A:"), 卷('B', 3, "B:"), 卷('C', 3, "C:")});
        源->触发();
        断言(等事件(1), "收到到达事件");
        {
            std::lock_guard<std::mutex> 锁(事件锁);
            if (!事件.empty()) {
                断言(事件.back().类型 == 平台::卷变化类型::到达 && 事件.back().盘符 == 'C',
                     "到达事件=C");
            }
        }

        卷源->设(位('A') | 位('B'), {卷('A', 3, "A:"), 卷('B', 3, "B:")});
        源->触发();
        断言(等事件(2), "收到移除事件");
        {
            std::lock_guard<std::mutex> 锁(事件锁);
            if (事件.size() >= 2) {
                断言(事件.back().类型 == 平台::卷变化类型::移除 && 事件.back().盘符 == 'C',
                     "移除事件=C");
            }
        }

        // 同盘到达去抖：跨过 500ms 后再次到达应正常上报
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        卷源->设(位('A') | 位('B') | 位('C'),
                 {卷('A', 3, "A:"), 卷('B', 3, "B:"), 卷('C', 3, "C:")});
        源->触发();
        断言(等事件(3), "600ms 后再到达收到");

        // 刚上报过到达，立刻再到达一次：应被 500ms 去抖吞掉（移除属另一槽，能收到）
        卷源->设(位('A') | 位('B'), {卷('A', 3, "A:"), 卷('B', 3, "B:")});
        源->触发();
        断言(等事件(4), "紧随其后的移除收到");
        卷源->设(位('A') | 位('B') | 位('C'),
                 {卷('A', 3, "A:"), 卷('B', 3, "B:"), 卷('C', 3, "C:")});
        源->触发();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        {
            std::lock_guard<std::mutex> 锁(事件锁);
            断言(事件.size() == 4, "500ms 内同盘到达被去抖");
        }

        监视->停止();
        断言(!监视->正在运行(), "停止后不再运行");
        {
            std::lock_guard<std::mutex> 锁(事件锁);
            事件.clear();
        }
        源->触发();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        {
            std::lock_guard<std::mutex> 锁(事件锁);
            断言(事件.empty(), "停止后触发不再回调");
        }
    }

    // ---------------------------------------------------------------- 3. 无信号源（平台不支持）退回纯轮询
    {
        auto 卷持有 = std::make_unique<假卷提供器>();
        卷持有->设(位('A'), {卷('A', 3, "A:")});
        std::unique_ptr<平台::盘变化监视器> 监视 =
            平台::创建盘变化监视器_注入(nullptr, std::move(卷持有));
        std::string 错误;
        断言(监视->启动([](const 平台::卷变化事件&) {}, &错误),
             "无信号源也能启动（纯轮询）");
        监视->停止();
        断言(!监视->正在运行(), "纯轮询可停止");
    }

    if (失败数 == 0) {
        std::printf("盘变化测试全部通过\n");
        return 0;
    }
    std::printf("盘变化测试失败 %d 项\n", 失败数);
    return 1;
}
