// 平台/Unix/平台_POSIX_监听_Linux.cpp
// Linux inotify 变更监听；Apple FSEvents 实现见 平台_POSIX_监听_macOS.cpp。
#if defined(__linux__)
#include <poll.h>
#include <sys/inotify.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"
#include "../../工具/线程类型.h"

namespace 迅捷搜::平台 {

class POSIX变更监听器 final : public 变更监听器 {
public:
    ~POSIX变更监听器() override { 停止(); }

    bool 启动(char 盘符, const 变更断点& 起始,
              const std::function<bool(const 变更事件&)>& 回调, std::string* 错误) override {
        if (盘符 != '/') {
            if (错误 != nullptr) {
                *错误 = "POSIX 变更监听只接受根路径 /（目录级监听请用 启动路径）";
            }
            return false;
        }
        return 启动路径("/", 起始, 回调, 错误);
    }

    bool 启动路径(std::string_view 根路径, const 变更断点& 起始,
                 const std::function<bool(const 变更事件&)>& 回调, std::string* 错误) override {
        (void)起始;
        停止();
        if (根路径.empty() || 根路径.front() != '/') {
            if (错误 != nullptr) {
                *错误 = "变更监听根路径必须是绝对路径";
            }
            return false;
        }
        const std::string 根(根路径);
        struct stat 根信息 {};
        if (::stat(根.c_str(), &根信息) != 0 || !S_ISDIR(根信息.st_mode)) {
            if (错误 != nullptr) {
                *错误 = "变更监听根路径不存在或不是目录";
            }
            return false;
        }
        m_句柄 = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (m_句柄 < 0) {
            if (错误 != nullptr) {
                *错误 = "inotify 初始化失败";
            }
            return false;
        }
        if (::pipe(m_唤醒) != 0) {
            ::close(m_句柄);
            m_句柄 = -1;
            if (错误 != nullptr) {
                *错误 = "变更监听唤醒管道创建失败";
            }
            return false;
        }
        for (int i = 0; i < 2; ++i) {
            ::fcntl(m_唤醒[i], F_SETFL, ::fcntl(m_唤醒[i], F_GETFL, 0) | O_NONBLOCK);
            ::fcntl(m_唤醒[i], F_SETFD, FD_CLOEXEC);
        }
        m_回调 = 回调;
        m_根 = 根;
        m_运行.store(true, std::memory_order_release);
        // D-161：根 "/" 也递归建立初始监视（此前根 "/" 深度 0 只监视根目录本身，
        // 启动时已存在的 /home、/etc 等整棵子树都收不到事件；新目录由 IN_CREATE 懒加载补监视）。
        // X1（2026-12-07）：去掉写死的 64 层上限——第 65 层及更深的目录此前静默收不到事件
        // （实测 70 层目录内新建文件 0 事件）。现在按真实目录树递归到底，watch 数量由
        // fs.inotify.max_user_watches 约束，失败由 X6 的计数暴露而不是静默漏事件。
        // X6（2026-12-07）：部分监视仍然启动（部分监视比不监视好），但把「已监视 N 个 /
        // 失败 M 个（首个原因）」写进错误串供上层提示；一个都没加上才判失败。
        m_成功监视数 = 0;
        m_失败监视数 = 0;
        m_首个失败原因.clear();
        (void)加监视目录(根);
        if (m_成功监视数 == 0) {
            if (错误 != nullptr) {
                *错误 = "inotify 添加监视失败";
                if (!m_首个失败原因.empty()) {
                    *错误 += "（" + m_首个失败原因 + "）";
                }
            }
            停止();
            return false;
        }
        if (m_失败监视数 > 0 && 错误 != nullptr) {
            *错误 = "部分监视：已监视 " + std::to_string(m_成功监视数) + " 个目录，失败 " +
                    std::to_string(m_失败监视数) + " 个（首个原因：" + m_首个失败原因 +
                    "）；失败子树的变化不会被实时同步";
        }
        m_线程 = std::thread([this] {
            迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_DIR_WATCH);
            运行();
        });
        return true;
    }

    void 停止() override {
        if (!m_运行.exchange(false, std::memory_order_acq_rel)) {
            // 未运行：仍清掉残留句柄（启动失败路径）
        }
        if (m_唤醒[1] >= 0) {
            const char 唤醒 = 'x';
            const ssize_t 写入字节 = ::write(m_唤醒[1], &唤醒, 1);
            (void)写入字节;
        }
        if (m_线程.joinable() && m_线程.get_id() != std::this_thread::get_id()) {
            m_线程.join();
        }
        if (m_句柄 >= 0) {
            ::close(m_句柄);
            m_句柄 = -1;
        }
        for (int i = 0; i < 2; ++i) {
            if (m_唤醒[i] >= 0) {
                ::close(m_唤醒[i]);
                m_唤醒[i] = -1;
            }
        }
        m_目录.clear();
        m_待移动.clear();
    }

    bool 正在运行() const override { return m_运行.load(std::memory_order_acquire); }
    变更断点 当前位置() const override { return {}; }

private:
    struct 移动待配 {
        std::string 路径;
        bool 目录 = false;
        std::uint64_t 文件编号 = 0;
        std::chrono::steady_clock::time_point 时刻;
    };

    static constexpr std::uint32_t 监视掩码 =
        IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO |
        IN_DELETE_SELF | IN_MOVE_SELF;

    // X1/X6（2026-12-07）：不设人为深度上限，按真实目录树递归到底；成功/失败逐个计数，
    // 失败不再被 (void) 静默吞掉（首个失败原因留给 启动路径 写进错误串）。
    // 返回值 = 本目录自身是否成功加上监视（子目录成败各自记账）。
    bool 加监视目录(const std::string& 路径) {
        const int 监视 = ::inotify_add_watch(m_句柄, 路径.c_str(), 监视掩码);
        if (监视 < 0) {
            ++m_失败监视数;
            if (m_首个失败原因.empty()) {
                m_首个失败原因 = std::string(路径) + "：" + std::strerror(errno);
            }
            return false;
        }
        ++m_成功监视数;
        m_目录[监视] = 路径;
        DIR* 目录 = ::opendir(路径.c_str());
        if (目录 == nullptr) {
            return true;  // 无权限/竞态删除：已加上本目录监视即可
        }
        while (dirent* 项 = ::readdir(目录)) {
            if (!是目录项(项->d_name)) {
                continue;
            }
            const std::string 子 = 路径 == "/" ? "/" + std::string(项->d_name)
                                               : 路径 + "/" + std::string(项->d_name);
            // 用 lstat：符号链接不是本目录的子树（不递归进去，避免跨卷/成环）。
            // 根 "/" 下的伪文件系统/系统挂载（/proc /sys /dev /run 等）与目录枚举共用跳过表：
            // 不跳过会给它们整棵树挂 watch，撞 max_user_watches 后导致真实目录监视失败漏事件。
            struct stat 信息 {};
            if (::lstat(子.c_str(), &信息) == 0 && S_ISDIR(信息.st_mode) &&
                !根下应跳过整棵子树(子)) {
                (void)加监视目录(子);
            }
        }
        ::closedir(目录);
        return true;
    }

    void 重建监视() {
        // D-161：IN_Q_OVERFLOW 后旧 wd 表可能已失效；全部移除后从根重建，恢复后续事件。
        for (const auto& 项 : m_目录) {
            (void)::inotify_rm_watch(m_句柄, 项.first);
        }
        m_目录.clear();
        m_待移动.clear();
        m_成功监视数 = 0;
        m_失败监视数 = 0;
        m_首个失败原因.clear();
        (void)加监视目录(m_根);
    }

    std::string 拼路径(int 监视, const char* 名) const {
        const auto 迭代 = m_目录.find(监视);
        if (迭代 == m_目录.end()) {
            return {};
        }
        if (名 == nullptr || *名 == '\0') {
            return 迭代->second;
        }
        return 迭代->second == "/" ? "/" + std::string(名)
                                    : 迭代->second + "/" + std::string(名);
    }

    bool 发事件(变更类型 类型, const std::string& 新路径, const std::string& 旧路径,
                bool 目录, std::uint64_t 文件编号) {
        if (!m_回调) {
            return true;
        }
        变更事件 事件;
        事件.类型 = 类型;
        事件.盘符 = '/';
        事件.文件编号 = 文件编号;
        事件.名称 = 新路径;
        事件.旧名称 = 旧路径;
        事件.属性 = 目录 ? 0x10u : 0u;
        return m_回调(事件);
    }

    void 移除前缀监视(const std::string& 前缀) {
        for (auto 迭代 = m_目录.begin(); 迭代 != m_目录.end();) {
            const std::string& 路径 = 迭代->second;
            if (路径 == 前缀 || (路径.size() > 前缀.size() &&
                                 路径.compare(0, 前缀.size(), 前缀) == 0 &&
                                 路径[前缀.size()] == '/')) {
                (void)::inotify_rm_watch(m_句柄, 迭代->first);
                迭代 = m_目录.erase(迭代);
            } else {
                ++迭代;
            }
        }
    }

    void 冲刷待移动() {
        const auto 现在 = std::chrono::steady_clock::now();
        for (auto 迭代 = m_待移动.begin(); 迭代 != m_待移动.end();) {
            if (现在 - 迭代->second.时刻 >= std::chrono::milliseconds(200)) {
                (void)发事件(变更类型::删除, 迭代->second.路径, {}, 迭代->second.目录,
                            迭代->second.文件编号);
                迭代 = m_待移动.erase(迭代);
            } else {
                ++迭代;
            }
        }
    }

    void 处理事件(const struct inotify_event& 事件) {
        if ((事件.mask & IN_Q_OVERFLOW) != 0) {
            // D-411：队列溢出表示事件已丢。重建全部监视只能止损后续事件；丢失区间里的
            // 新建/删除/重命名必须由调用方按根子树**重新对账**补回。这里发显式的
            // “需要重扫”信号（不是普通“修改”——那只会改一行，补不回整段丢失）。
            重建监视();
            (void)发事件(变更类型::需要重扫, m_根, {}, true, 0);
            return;
        }
        const std::string 路径 = 拼路径(事件.wd, 事件.name);
        if (路径.empty()) {
            return;
        }
        std::uint64_t 编号 = 0;
        struct stat 信息 {};
        if (::lstat(路径.c_str(), &信息) == 0) {
            编号 = static_cast<std::uint64_t>(信息.st_ino);
        }
        if ((事件.mask & IN_IGNORED) != 0) {
            m_目录.erase(事件.wd);
            return;
        }
        if ((事件.mask & IN_MOVE_SELF) != 0) {
            // X8（2026-12-07）：被监视目录自身被移走——旧路径已不可信，且 wd 仍指向那个
            // inode、映射不到新路径（inotify 不给新名）。此前无分支：既不发事件也不摘监视，
            // 旧路径下的子树会一直"活着"却收不到任何变化。按 IN_Q_OVERFLOW 同口径要求重扫。
            移除前缀监视(路径);
            (void)发事件(变更类型::需要重扫, 路径, {}, true, 0);
            return;
        }
        if ((事件.mask & IN_MOVED_FROM) != 0) {
            m_待移动[事件.cookie] = 移动待配{路径, (事件.mask & IN_ISDIR) != 0, 编号,
                                            std::chrono::steady_clock::now()};
            return;
        }
        if ((事件.mask & IN_MOVED_TO) != 0) {
            const auto 迭代 = m_待移动.find(事件.cookie);
            if (迭代 != m_待移动.end()) {
                const 移动待配 旧 = 迭代->second;
                m_待移动.erase(迭代);
                if ((事件.mask & IN_ISDIR) != 0) {
                    (void)加监视目录(路径);
                }
                (void)发事件(变更类型::重命名, 路径, 旧.路径,
                             (事件.mask & IN_ISDIR) != 0, 编号);
                return;
            }
            if ((事件.mask & IN_ISDIR) != 0) {
                (void)加监视目录(路径);
            }
            (void)发事件(变更类型::新建, 路径, {}, (事件.mask & IN_ISDIR) != 0, 编号);
            return;
        }
        if ((事件.mask & IN_CREATE) != 0) {
            if ((事件.mask & IN_ISDIR) != 0) {
                (void)加监视目录(路径);
            }
            (void)发事件(变更类型::新建, 路径, {}, (事件.mask & IN_ISDIR) != 0, 编号);
            return;
        }
        if ((事件.mask & (IN_DELETE | IN_DELETE_SELF)) != 0) {
            (void)发事件(变更类型::删除, 路径, {}, (事件.mask & IN_ISDIR) != 0, 编号);
            if ((事件.mask & IN_ISDIR) != 0) {
                移除前缀监视(路径);
            }
            return;
        }
        if ((事件.mask & (IN_MODIFY | IN_ATTRIB)) != 0) {
            (void)发事件(变更类型::修改, 路径, {}, (事件.mask & IN_ISDIR) != 0, 编号);
        }
    }

    void 运行() {
        alignas(struct inotify_event) char 缓冲[64 * 1024];
        while (m_运行.load(std::memory_order_acquire)) {
            struct pollfd 描述[2] = {{m_句柄, POLLIN, 0}, {m_唤醒[0], POLLIN, 0}};
            const int 就绪 = ::poll(描述, 2, 200);
            if (就绪 < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            冲刷待移动();
            if (就绪 == 0) {
                continue;
            }
            if ((描述[1].revents & POLLIN) != 0) {
                break;
            }
            if ((描述[0].revents & POLLIN) == 0) {
                continue;
            }
            const ssize_t 读 = ::read(m_句柄, 缓冲, sizeof(缓冲));
            if (读 <= 0) {
                continue;
            }
            const char* 游标 = 缓冲;
            const char* 结束 = 缓冲 + 读;
            while (游标 + sizeof(struct inotify_event) <= 结束) {
                const auto* 事件 = reinterpret_cast<const struct inotify_event*>(游标);
                const std::size_t 步长 = sizeof(struct inotify_event) + 事件->len;
                if (游标 + 步长 > 结束) {
                    break;
                }
                处理事件(*事件);
                游标 += 步长;
            }
        }
    }

    int m_句柄 = -1;
    int m_唤醒[2] = {-1, -1};
    std::atomic<bool> m_运行{false};
    std::thread m_线程;
    std::function<bool(const 变更事件&)> m_回调;
    std::string m_根;
    std::map<int, std::string> m_目录;
    std::map<std::uint32_t, 移动待配> m_待移动;
    // X6：加监视的成败记账（启动期与运行期补监视共用；重建监视时清零重算）。
    std::size_t m_成功监视数 = 0;
    std::size_t m_失败监视数 = 0;
    std::string m_首个失败原因;
};

std::unique_ptr<变更监听器> 创建变更监听器() { return std::make_unique<POSIX变更监听器>(); }

}  // namespace 迅捷搜::平台

#endif

