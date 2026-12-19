// 工具/读写锁.h
// 引擎锁：ABI 要求支持"读锁升级为写锁"，且解锁必须与加锁类型配对
// （xjs_Lock(engine, TRUE) -> xjs_Unlock(engine, TRUE)）。
// 语义要点（提示词 7.3 / 第十一节）：
//   - 同线程可重入读锁；
//   - 升级 = 当前线程持读锁时再取写锁：等到自己是唯一读者后转写；
//   - 写者存在时新的读锁等待；本线程已持写锁时再加读锁直接成功（写内含读）。
// 优先进入（对齐原版 蜗牛模块/多线程 读写锁升级类）：
//   - 绑定优先线程（原版 绑定UI线程）：绑定线程的加锁自动按优先排队，传空解绑；
//   - 每次加锁可带 优先进入 参数（原版 开始读 包装默认真、开始写 默认假，同此口径）；
//   - 优先线程排队期间，普通新线程退让（已持锁线程绝对放行，原版 _是否由于优先排队卡住）；
//   - 写者优先门：有写者排队时普通新读者退让，优先线程豁免（原版【修复6】防活锁）。
//   重构版用条件变量休眠替代原版自旋，语义一致。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace 迅捷搜::工具 {

class 读写锁 {
public:
    // 超时毫秒=0 表示无限等待；超时返回 false（调用方据此置 XJS_ERROR_DB_BUSY）。
    // 优先进入：本次调用是否开启特权排队（缺省：读=真、写=假，与原版包装一致）。
    bool 加读锁(std::uint32_t 超时毫秒 = 0, bool 优先进入 = true);
    bool 加写锁(std::uint32_t 超时毫秒 = 0, bool 优先进入 = false);
    bool 升级为写锁(std::uint32_t 超时毫秒 = 0, bool 优先进入 = false);

    void 解读锁();
    void 解写锁();

    bool 当前线程持读锁() const;
    bool 当前线程持写锁() const;

    // 原版 m_文件锁.绑定UI线程(主线程ID)：绑定线程的加锁自动按优先排队；传空解绑。
    void 绑定优先线程(std::thread::id 线程);

private:
    bool 等待谓词(std::unique_lock<std::mutex>& 锁, std::uint32_t 超时毫秒,
                  const std::function<bool()>& 谓词);
    // 优先 = 参数 || 绑定线程==本线程（原版 :152/:337 同式）
    bool 计入优先(std::thread::id 本线程, bool 优先进入) const;
    // 普通新线程在优先线程排队期间退让；已持锁线程与优先线程绝对放行（原版 :81-97）
    bool 应退让(std::thread::id 本线程, bool 优先, bool 已持锁);

    mutable std::mutex m_互斥;
    std::condition_variable m_条件;
    std::vector<std::thread::id> m_读者;   // 每次加读锁记一项（支持同线程重入）
    // 写者 id 走原子副本：当前线程持写锁() 是接口层每个 getter 的门禁（每行一次），
    // 不能每次为它加 m_互斥。m_写者 本身仍在 m_互斥 内读写（唯一权威），这里只是
    // 供无锁查询的镜像 —— 只在 m_互斥 内同步更新，查询侧 acquire 读。
    std::atomic<std::thread::id> m_写者镜像{};
    std::thread::id m_写者{};              // 空 id = 无写者
    std::size_t m_写重入 = 0;              // D-232：同线程重入写锁层数（解写锁递减到 0 才真放锁）
    bool m_来自升级 = false;               // 当前写锁是否由读锁升级而来
    std::thread::id m_优先线程{};          // 绑定的高优先级线程（原版 m_UI线程ID），空=未绑定
    int m_优先排队 = 0;                    // 正在排队等待的优先线程数量（原版 m_优先线程正在排队）
    int m_写等待 = 0;                      // 正在排队等待的写者/升级者数量（原版 m_写等待计数）
    // 正在条件变量上休眠的线程数（等待谓词 内增减）。解读锁/解写锁 只在有人等时才
    // notify_all：读锁释放是全引擎最高频路径，每次惊群唤醒全部等待者是纯浪费。
    std::size_t m_等待者 = 0;
};

}  // namespace 迅捷搜::工具
