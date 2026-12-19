// 工具/读写锁.cpp
#include "读写锁.h"

#include <algorithm>
#include <chrono>
#include <functional>

namespace 迅捷搜::工具 {

bool 读写锁::等待谓词(std::unique_lock<std::mutex>& 锁, std::uint32_t 超时毫秒,
                      const std::function<bool()>& 谓词) {
    // 登记等待者（m_互斥 内增减）：解读锁/解写锁 据此决定要不要 notify_all。
    // 调用方返回时仍持 锁，递减也在锁内完成，无竞争。
    struct 等待登记 {
        std::size_t* 计数;
        explicit 等待登记(std::size_t* c) : 计数(c) { ++*计数; }
        ~等待登记() { --*计数; }
        等待登记(const 等待登记&) = delete;
        等待登记& operator=(const 等待登记&) = delete;
    } 登记{&m_等待者};
    if (超时毫秒 == 0) {
        m_条件.wait(锁, 谓词);
        return true;
    }
    return m_条件.wait_until(锁, std::chrono::steady_clock::now() + std::chrono::milliseconds(超时毫秒), 谓词);
}

bool 读写锁::计入优先(std::thread::id 本线程, bool 优先进入) const {
    // 原版 :152：优先 = 优先进入 || m_UI线程ID == 当前线程ID（补 空id 保护）
    return 优先进入 || (m_优先线程 != std::thread::id{} && m_优先线程 == 本线程);
}

bool 读写锁::应退让(std::thread::id 本线程, bool 优先, bool 已持锁) {
    // 原版 _是否由于优先排队卡住：普通新线程在优先线程排队期间退让；
    // 优先线程/未绑定/绑定者自身/已持锁线程（重入）绝对放行。
    if (优先 || m_优先线程 == std::thread::id{} || m_优先线程 == 本线程 || 已持锁) {
        return false;
    }
    return m_优先排队 > 0;
}

bool 读写锁::加读锁(std::uint32_t 超时毫秒, bool 优先进入) {
    std::unique_lock<std::mutex> 锁(m_互斥);
    const std::thread::id 本线程 = std::this_thread::get_id();
    // 原版【重入绝对放行通道】：已持读或写，直接返回（写内含读）
    if (m_写者 == 本线程) {
        // 升级窗口内的嵌套读锁不记账：解读锁 在此期间早退（基础读层由解写锁统一收尾），
        // 若这里 push 而那边不 pop，读者表会永久残留 → 加写锁谓词 m_读者.empty() 恒假
        // → 全引擎写锁饿死。纯写锁（非升级）的嵌套读仍记账，与 解读锁 的正常 pop 配对。
        if (!m_来自升级) {
            m_读者.push_back(本线程);
        }
        return true;
    }
    if (std::find(m_读者.begin(), m_读者.end(), 本线程) != m_读者.end()) {
        m_读者.push_back(本线程);
        return true;
    }
    const bool 优先 = 计入优先(本线程, 优先进入);
    if (优先) {
        ++m_优先排队;
    }
    const bool 成功 = 等待谓词(锁, 超时毫秒, [this, 本线程, 优先] {
        // 原版【修复6】写者优先门：有写者/升级者排队时普通新读者退让（优先线程豁免防活锁）
        if (!优先 && m_写等待 > 0) {
            return false;
        }
        if (应退让(本线程, 优先, false)) {
            return false;
        }
        return m_写者 == std::thread::id{} || m_写者 == 本线程;
    });
    if (优先) {
        --m_优先排队;
        m_条件.notify_all();  // 优先排队计数变化：让退让中的普通线程重新判定
    }
    if (!成功) {
        return false;
    }
    m_读者.push_back(本线程);
    return true;
}

bool 读写锁::加写锁(std::uint32_t 超时毫秒, bool 优先进入) {
    std::unique_lock<std::mutex> 锁(m_互斥);
    const std::thread::id 本线程 = std::this_thread::get_id();
    if (m_写者 == 本线程) {
        // D-232：重入必须计数——此前只记线程 id 不记层数，嵌套 加写锁 后一次 解写锁
        // 就把锁整个放掉，外层调用者仍以为持写锁（并发写者可进入 = 数据竞争）。
        ++m_写重入;
        return true;  // 写锁重入
    }
    // 非升级路径要求没有任何读者；持读锁的线程应走 升级为写锁
    const bool 优先 = 计入优先(本线程, 优先进入);
    if (优先) {
        ++m_优先排队;
    }
    // 原版【修复6】：登记为排队写者，令普通新读者退让；成败都配对递减
    ++m_写等待;
    const bool 成功 = 等待谓词(锁, 超时毫秒, [this, 本线程, 优先] {
        if (应退让(本线程, 优先, false)) {
            return false;
        }
        return m_写者 == std::thread::id{} && m_读者.empty();
    });
    --m_写等待;
    if (优先) {
        --m_优先排队;
    }
    if (!成功) {
        m_条件.notify_all();  // 排队计数变化：让退让中的线程重新判定
        return false;
    }
    m_写者 = 本线程;
    m_写者镜像.store(本线程, std::memory_order_release);
    m_来自升级 = false;
    return true;
}

bool 读写锁::升级为写锁(std::uint32_t 超时毫秒, bool 优先进入) {
    std::unique_lock<std::mutex> 锁(m_互斥);
    const std::thread::id 本线程 = std::this_thread::get_id();
    if (m_写者 == 本线程) {
        ++m_写重入;  // D-232：已是写者的重入同样计数，配对 解写锁 递减
        return true;  // 已是写者
    }
    if (std::find(m_读者.begin(), m_读者.end(), 本线程) == m_读者.end()) {
        return false;  // 升级前提：当前线程必须持读锁
    }
    // 等到自己成为唯一读者且无其他写者
    // 注意：读者表按"加锁次数"记项，本线程重入两次读锁时 size()==2，
    // 旧判据 size()==1 会让重入读升级永久等待。判据应为"没有别的读者"。
    const bool 优先 = 计入优先(本线程, 优先进入);
    if (优先) {
        ++m_优先排队;
    }
    ++m_写等待;  // 原版：升级者本质也是在等待成为写者，令普通新读者退让
    const bool 成功 = 等待谓词(锁, 超时毫秒, [this, 本线程, 优先] {
        if (应退让(本线程, 优先, true)) {  // 已持读锁：重入放行，绝不被优先门拦死
            return false;
        }
        return m_写者 == std::thread::id{} &&
               std::all_of(m_读者.begin(), m_读者.end(),
                           [本线程](const std::thread::id& 编号) { return 编号 == 本线程; });
    });
    --m_写等待;
    if (优先) {
        --m_优先排队;
    }
    if (!成功) {
        m_条件.notify_all();
        return false;
    }
    m_写者 = 本线程;
    m_写者镜像.store(本线程, std::memory_order_release);
    m_来自升级 = true;
    return true;
}

void 读写锁::解读锁() {
    bool 需唤醒 = false;
    {
        std::unique_lock<std::mutex> 锁(m_互斥);
        const std::thread::id 本线程 = std::this_thread::get_id();
        // 升级期间读锁由 解写锁 统一收尾，此处不改读者表
        if (m_写者 == 本线程 && m_来自升级) {
            return;
        }
        auto 项 = std::find(m_读者.rbegin(), m_读者.rend(), 本线程);
        if (项 != m_读者.rend()) {
            m_读者.erase(std::next(项).base());
        }
        // 只在有人等时才唤醒：读锁释放是全引擎最高频路径（宿主滚动 4.7M 行会调
        // 4.7M 次），无条件的 notify_all 是纯惊群浪费。
        需唤醒 = m_等待者 != 0;
    }
    if (需唤醒) {
        m_条件.notify_all();  // 锁外唤醒：避免"刚唤醒又抢不到锁"的空转
    }
}

void 读写锁::解写锁() {
    bool 需唤醒 = false;
    {
        std::unique_lock<std::mutex> 锁(m_互斥);
        const std::thread::id 本线程 = std::this_thread::get_id();
        if (m_写者 != 本线程) {
            return;
        }
        // D-232：重入层数递减，到 0 才真正放锁——否则嵌套写锁一次解锁就全部放掉
        if (m_写重入 > 0) {
            --m_写重入;
            return;
        }
        m_写者 = std::thread::id{};
        m_写者镜像.store(std::thread::id{}, std::memory_order_release);
        if (m_来自升级) {
            // 升级前持有的那一层读锁仍然有效，m_读者 保持（调用方随后 Unlock(TRUE) 收尾）
            m_来自升级 = false;
        }
        需唤醒 = m_等待者 != 0;
    }
    if (需唤醒) {
        m_条件.notify_all();
    }
}

bool 读写锁::当前线程持读锁() const {
    std::unique_lock<std::mutex> 锁(m_互斥);
    const std::thread::id 本线程 = std::this_thread::get_id();
    return std::find(m_读者.begin(), m_读者.end(), 本线程) != m_读者.end();
}

bool 读写锁::当前线程持写锁() const {
    // 无锁读原子镜像：接口层每个 getter 的门禁都会走到这里（每行一次），
    // 为它加 m_互斥 会让每个 getter 白付一次 mutex。镜像只在 m_互斥 内更新。
    return m_写者镜像.load(std::memory_order_acquire) == std::this_thread::get_id();
}

void 读写锁::绑定优先线程(std::thread::id 线程) {
    std::unique_lock<std::mutex> 锁(m_互斥);
    if (m_优先线程 != 线程) {
        m_优先线程 = 线程;
        m_条件.notify_all();
    }
}

}  // namespace 迅捷搜::工具
