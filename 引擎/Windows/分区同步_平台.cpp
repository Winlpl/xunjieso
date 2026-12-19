// 引擎/Windows/分区同步_平台.cpp
// Windows 监听后端：USN 读数线程 + 目录级 API 监听线程（2026-12-17 自 引擎对象_分区同步.cpp 拆出）。
#include "../分区同步后端.h"
#include "../分区同步内部.h"
#include "../同步监听槽位.h"

#include "../../xunjieso.h"
#include "../../工具/线程错误码.h"
#include "../../平台/平台.h"
#include "../../平台/Windows/API监听_Windows.h"
#include "../../平台/Windows/USN读数线程_Windows.h"
#include "../../平台/Windows/平台_Windows_监听路径.h"

#include <cctype>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::引擎 {

struct 同步监听槽位实现 {
    // 每盘一个 USN 读数线程；盘符字母 → 线程。仅 Windows 有（POSIX 无 USN 语义）。
    std::unordered_map<char, std::unique_ptr<迅捷搜::平台::Windows::USN读数线程>> 同步读数组;
    // D-413：显式文件夹根的目录级监听（ReadDirectoryChangesW，非 USN）；键是规范化绝对路径。
    // 与 同步读数组 分工：卷根走 USN，文件夹根走本表；两者都按 同步监控盘 的键启停。
    std::map<std::string, std::unique_ptr<迅捷搜::平台::Windows::API监听线程>> 同步目录监听数组;
};

同步监听槽位::同步监听槽位() : 实现(std::make_unique<同步监听槽位实现>()) {}
同步监听槽位::~同步监听槽位() = default;

bool 添加指定盘监听_平台(xjs_engine* 引擎, const std::string& 盘符) {
    // D-413：文件夹根走目录级 API 监听，不能再按盘符整卷 USN 处理。扫描期自动登记、
    // 重启恢复、xjs_sync_AddPathEx 三条入口都经过这里，因此判定只放在这一处。
    if (迅捷搜::平台::Windows::监听路径是目录(盘符)) {
        迅捷搜::平台::基础文件信息 信息{};
        if (!迅捷搜::平台::读取基础文件信息(盘符, 信息) || !信息.是目录) {
            return false;
        }
        const std::wstring 宽路径 = 迅捷搜::平台::Windows::UTF8转宽路径(盘符);
        if (宽路径.empty()) return false;
        std::unique_ptr<迅捷搜::平台::Windows::API监听线程> 待替换;
        {
            std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
            // 同盘只能一种监听方式：该盘已有卷根监听（USN 或卷根回退目录监听）时拒绝目录监听。
            if (盘符.size() >= 2 && 盘符[1] == ':' &&
                std::isalpha(static_cast<unsigned char>(盘符[0]))) {
                const char 字母 = static_cast<char>(
                    std::toupper(static_cast<unsigned char>(盘符[0])));
                if (引擎->同步监听.实现->同步读数组.find(字母) !=
                    引擎->同步监听.实现->同步读数组.end()) {
                    return false;
                }
            }
            auto& 线程槽 = 引擎->同步监听.实现->同步目录监听数组[盘符];
            if (线程槽 && 线程槽->运行中()) return true;
            if (线程槽) {
                待替换 = std::move(线程槽);  // 已退出的残壳：join 后替换
            }
        }
        if (待替换) 待替换->停止();
        // D-417：文件夹根监听才需要溢出对账；在构造监听前把重扫对象备好，
        // 回调只做入队，绝不在监听线程里递归扫盘。
        确保重扫对账对象(引擎);
        auto 监听 = std::make_unique<迅捷搜::平台::Windows::API监听线程>(
            宽路径, 引擎->同步事件队列,
            [引擎](const std::string& 根) {
                引擎->重扫对账对象->请求(根);
            });
        监听->启动();
        // API监听线程在后台线程里打开目录；等到它给出明确结果再登记，避免“登记成功但从未监听”。
        for (int 等 = 0; 等 < 500 && 监听->取打开状态() == 0; ++等) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (监听->取打开状态() != 1) {
            监听->停止();
            return false;
        }
        {
            std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
            引擎->同步监听.实现->同步目录监听数组[盘符] = std::move(监听);
        }
        return true;
    }
    const char 字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符.front())));
    // DOM-9 旧源 文件同步更新:590-592 / vpkg_文件同步更新.cpp:524-527：
    // 是否为硬盘==假 → 返回「成功」静默不监视（可移动盘/光驱/网络盘等无 USN 监视，
    // 可移动盘的内容变更靠重新遍历刷新）；仅固定盘才建 USN 监听。
    if (迅捷搜::平台::取盘符卷类型(字母) !=
        static_cast<int>(迅捷搜::平台::卷类型::固定)) {
        return true;
    }
    std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
    // 同盘只能一种监听方式：该盘已有目录监听时拒绝卷根监听（USN 与目录监听文件编号不兼容）。
    std::string 卷键(1, 字母);
    卷键.push_back(':');
    for (const auto& 项 : 引擎->同步监听.实现->同步目录监听数组) {
        if (迅捷搜::平台::监听键模式冲突(项.first, 卷键)) {
            return false;
        }
    }
    auto& 线程槽 = 引擎->同步监听.实现->同步读数组[字母];
    if (线程槽 && 线程槽->运行中()) return true;
    if (线程槽) {
        // 已退出的残壳线程（DOM-3 同步恢复失败/全局停止后遗留）：join 后替换，
        // 否则该盘在下次 启动同步线程 时永远无法重建监视。
        auto 残壳 = std::move(线程槽);
        残壳->停止();  // 线程函数已退出，join 立即返回
    }
    const bool 补录 = 引擎->同步补录.load(std::memory_order_acquire);
    const std::int64_t 补录起始 = 引擎->同步补录起始.load(std::memory_order_acquire);
    // P1-8：同步探测该盘能否建 USN 监听：卷可打开（设备级访问，不要求提权）
    // 且文件系统为 NTFS（USN 前提）；失败由 API 层置 61。
    if (!迅捷搜::平台::卷支持USN(字母)) {
        return false;
    }
    盘符状态_确保(引擎, 字母, 0, 0);
    // 旧源 文件属性查询类.添加分区：为该盘缓存卷句柄，供消费线程按 FRN 直查属性。
    // 打开失败(非NTFS/无权限)不阻断监听，消费线程会回退到原 USN 自带值。
    引擎->同步属性查询.添加盘(字母);
    std::int64_t 会话编号 = 0;
    std::int64_t 起点编号 = 0;
    盘符状态_取(引擎, 字母, 会话编号, 起点编号);
    xjs_engine* 引擎指针 = 引擎;
    线程槽 = std::make_unique<迅捷搜::平台::Windows::USN读数线程>(
        字母, 引擎->同步事件队列, 200, 会话编号, 起点编号,
        [引擎指针, 字母](std::int64_t 会话, std::int64_t 编号) {
            盘符状态_更新(引擎指针, 字母, 会话, 编号);
        },
        补录, 补录起始,
        // 背压豁免（旧源 :1759）：暂停同步/扫描建库期间队列无人消费，
        // 此时继续等待会让该盘监视线程停摆，journal 被写满回绕后静默丢更新。
        [引擎指针] {
            return 引擎指针->同步暂停.load(std::memory_order_acquire) ||
                   引擎指针->数据库状态 == XJS_DB_STATE_SCANNING;
        },
        // P2-13 / 旧源 vpkg_文件同步更新.cpp:1920-1936（USN文件监视类_紧急事件_USN出错）：
        // 库加载/保存/扫描中或同步已停 → 读线程退出；盘消失 → 清该盘队列后退出；
        // DOM-3 旧源 文件搜索:1838-1846：journal 重建/覆盖（1178/1179/-100）→ 引擎级
        // 「同步恢复失败」处置（清库+错误码+通知宿主），读线程随后退出；
        // DOM-2 旧源 :1947-1950（w_程序_是否拥有管理员权限 → 数据库_重新遍历目录(盘符,TRUE)）：
        // 其余读错误在管理员权限下触发「指定盘增量重扫」自愈，非管理员维持返回 1 停线程。
        [引擎指针, 字母](int 错误码) -> int {
            if (!引擎指针->同步运行.load(std::memory_order_acquire)) return 1;
            const int 状态 = 引擎指针->数据库状态;
            if (状态 == XJS_DB_STATE_LOADING || 状态 == XJS_DB_STATE_SAVING ||
                状态 == XJS_DB_STATE_SCANNING) {
                return 1;
            }
            const std::uint32_t 掩码 = 迅捷搜::平台::取卷存在位图();
            const int 序号 = (字母 >= 'a' && 字母 <= 'z') ? (字母 - 'a') : (字母 - 'A');
            if (序号 >= 0 && 序号 < 26 && (掩码 & (1u << 序号)) == 0) {
                std::string 盘符文本(1, 字母);
                盘符文本 += ":";
                引擎指针->同步事件队列.删除指定盘(盘符文本);
                return 1;
            }
            if (错误码 == 1178 || 错误码 == 1179 || 错误码 == -100) {
                // DOM-3：journal 被重建/覆盖——按原版加载路径语义整库清空、置错误码并通知宿主
                同步恢复失败处置(引擎指针);
                return 1;
            }
            // DOM-2：管理员 → 指定盘增量重扫自愈（旧源 数据库_重新遍历目录：清该盘队列 →
            // 删该盘旧行 → 异步重枚举；此处经接口层注册的“指定盘重扫”指针走增量 ScanPath）。
            // 异步扫描线程随后会 停止同步线程（join 本线程——本函数返回 1 后读线程即退出，可安全 join）。
            if (迅捷搜::平台::进程是管理员()) {
                std::string 盘符文本(1, 字母);
                盘符文本 += ":";
                引擎指针->同步事件队列.删除指定盘(盘符文本);
                std::string 重扫根 = 盘符文本 + "\\";
                if (引擎指针->指定盘重扫 == nullptr) {
                    // 生产路径由 xjs_Create 注入；纯业务单测未注入时不能静默当成功。
                    迅捷搜::工具::置错误码(XJS_ERROR_SYNC_ADD_FAILED);
                } else {
                    (void)引擎指针->指定盘重扫(引擎指针->指定盘重扫上下文,
                                                重扫根.c_str(), true);
                }
            }
            return 1;
        },
        &引擎->同步停止);
    if (!线程槽) return false;
    线程槽->启动();
    return true;
}

void 停止同步盘线程_平台(xjs_engine* 引擎, const std::string& 盘符) {
    if (迅捷搜::平台::Windows::监听路径是目录(盘符)) {
        std::unique_ptr<迅捷搜::平台::Windows::API监听线程> 待停;
        {
            std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
            const auto 迭代 = 引擎->同步监听.实现->同步目录监听数组.find(盘符);
            if (迭代 != 引擎->同步监听.实现->同步目录监听数组.end()) {
                待停 = std::move(迭代->second);
                引擎->同步监听.实现->同步目录监听数组.erase(迭代);
            }
        }
        if (待停) 待停->停止();
        return;
    }
    std::unique_ptr<迅捷搜::平台::Windows::USN读数线程> 待停;
    {
        std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
        const char 字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符.front())));
        const auto 迭代 = 引擎->同步监听.实现->同步读数组.find(字母);
        if (迭代 != 引擎->同步监听.实现->同步读数组.end()) {
            待停 = std::move(迭代->second);
            引擎->同步监听.实现->同步读数组.erase(迭代);
        }
    }
    if (待停 && 待停->运行中()) 待停->停止();
}

void 停止全部同步监听_平台(xjs_engine* 引擎) {
    std::vector<std::unique_ptr<迅捷搜::平台::Windows::USN读数线程>> 待停;
    std::vector<std::unique_ptr<迅捷搜::平台::Windows::API监听线程>> 待停目录;
    {
        std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
        for (auto& 项 : 引擎->同步监听.实现->同步读数组) {
            待停.push_back(std::move(项.second));
        }
        引擎->同步监听.实现->同步读数组.clear();
        for (auto& 项 : 引擎->同步监听.实现->同步目录监听数组) {
            待停目录.push_back(std::move(项.second));
        }
        引擎->同步监听.实现->同步目录监听数组.clear();
    }
    for (auto& 线程 : 待停) {
        if (线程 && 线程->运行中()) 线程->停止();
    }
    for (auto& 线程 : 待停目录) {
        if (线程) 线程->停止();
    }
}

void 槽位_查询监听状态(xjs_engine* 引擎, const std::string& 键, bool 目录, int 盘类型,
                       同步监听查询结果& 结果) {
    if (目录) {
        结果.监听 = 2;
        auto 项 = 引擎->同步监听.实现->同步目录监听数组.find(键);
        if (项 != 引擎->同步监听.实现->同步目录监听数组.end() && 项->second) {
            结果.运行 = 项->second->运行中();
        }
    } else if (盘类型 == 3) {
        结果.监听 = 1;
        if (!键.empty() && std::isalpha(static_cast<unsigned char>(键[0]))) {
            const char 字母 = static_cast<char>(
                std::toupper(static_cast<unsigned char>(键[0])));
            auto 项 = 引擎->同步监听.实现->同步读数组.find(字母);
            if (项 != 引擎->同步监听.实现->同步读数组.end() && 项->second) {
                结果.运行 = 项->second->运行中();
                // 模式 2 = USN 打开失败后回退目录监听；模式 0 = 尚未定。
                if (项->second->取累计().模式 == 2) {
                    结果.监听 = 3;
                }
            }
        }
    }
}

bool 同步监听_卷运行中_平台(xjs_engine* 引擎, char 盘符字母) {
    const auto 迭代 = 引擎->同步监听.实现->同步读数组.find(盘符字母);
    return 迭代 != 引擎->同步监听.实现->同步读数组.end() && 迭代->second && 迭代->second->运行中();
}

bool 同步监听_取USN诊断_平台(xjs_engine* 引擎, const std::string& 键, bool& 待补齐, bool 运行,
                             int 断点, int& 退出原因, int& 退出错误码) {
    const char 字母 = static_cast<char>(std::toupper(static_cast<unsigned char>(键[0])));
    std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
    auto 项 = 引擎->同步监听.实现->同步读数组.find(字母);
    if (项 == 引擎->同步监听.实现->同步读数组.end() || !项->second) {
        return false;
    }
    const auto 累计 = 项->second->取累计();
    退出原因 = 累计.退出原因;
    退出错误码 = 累计.退出错误码;
    // 「待补齐」是关闭自动同步时打的时间窗标记，补录追平后必须自愈清除。
    // 判定：线程在跑 + 断点有效（journal 没回绕）+ 没有待补录区或已追平。
    // 不清的话用户重开开关后永远看到"关闭期间的变化尚未补齐"，误以为数据没补。
    const bool 补录已追平 =
        (累计.补录终点 == 0) || (累计.补录游标 >= 累计.补录终点);
    if (待补齐 && 运行 && 断点 != 2 && 断点 != 3 && 补录已追平) {
        (void)盘符待补齐_设置(引擎, 键, false);
        待补齐 = false;
    }
    return true;
}

bool 同步盘权限不足判定_平台(const std::string& 键, bool 目录, int 盘类型, int 监听, bool 活动,
                             bool 运行, bool 当前管理员, bool 索引管理员) {
    if (键.empty() || 目录 || 盘类型 != 3 || 当前管理员) {
        return false;
    }
    if (监听 == 3 || (活动 && !运行) || (索引管理员 && (!活动 || 监听 != 1))) {
        return true;
    }
    if (!活动) {
        // 没起线程时不能只看库标记：直接探一下卷句柄，标准权限通常打不开。
        return !迅捷搜::平台::可打开卷句柄(键[0]);
    }
    return false;
}

void 追加同步监听性能文本_平台(xjs_engine* 引擎, std::string& 文本, bool& 全部追平) {
    if (引擎 == nullptr) return;
    // 读线程累计（诊断用）：记录数/已压入/未压入/超额丢弃。启动卡顿要看这个——
    // 补录回放或 API 回退监听的事件量都从这里暴露，不必再靠外部采样。
    std::lock_guard<std::mutex> 锁(引擎->同步状态锁);
    文本 += "\r\n同步运行=" + std::to_string(引擎->同步运行.load(std::memory_order_acquire) ? 1 : 0) +
            " 补录=" + std::to_string(引擎->同步补录.load(std::memory_order_acquire) ? 1 : 0) +
            " 库状态=" + std::to_string(static_cast<int>(引擎->数据库状态));
    for (const auto& 项 : 引擎->同步监听.实现->同步读数组) {
        if (!项.second) continue;
        const auto 累计 = 项.second->取累计();
        std::int64_t 存会话 = 0;
        std::int64_t 存起点 = 0;
        盘符状态_取(引擎, 项.first, 存会话, 存起点);
        // 补录剩余 = 补终 - 补录游标，≤0 即追平。游标是"实际读到哪了"；起点是断点
        // 安全水位（待配对旧名会把它压住一个旧名超时窗口），拿它判断追平会误报。
        // 补终=0 = 本盘走"只实时、不补录"（运行期重新打开自动同步的盘），此时没有
        // 补录区间，直接减会得到 0-游标=几十亿的负数，验收时会误判成欠几十亿字节。
        const std::int64_t 补录剩余 =
            累计.补录终点 > 0 ? (累计.补录终点 - 累计.补录游标) : 0;
        if (补录剩余 > 0) 全部追平 = false;
        文本 += "\r\nUSN" + std::string(1, 项.first) + ": 批=" + std::to_string(累计.批数) +
                " 记录=" + std::to_string(累计.记录数) +
                " 压入=" + std::to_string(累计.已压入) +
                " 未压入=" + std::to_string(累计.未压入) +
                " 丢弃=" + std::to_string(累计.超额丢弃) +
                " 起点=" + std::to_string(累计.起点编号) +
                " 补录游标=" + std::to_string(累计.补录游标) +
                " 补录剩余=" + std::to_string(补录剩余) +
                " 打开=" + std::to_string(项.second->取打开状态()) +
                " 运行=" + std::to_string(项.second->运行中() ? 1 : 0) +
                " 读错=" + std::to_string(累计.读错误) +
                " 重建=" + std::to_string(累计.日志重建) +
                " 停止超时=" + std::to_string(累计.停止超时) +
                // 读线程内部耗时分解（微秒，累计）：读批=两次内核往返；
                // 解析=逐条 USN 记录→事件；回调=进度写回。用它和进程 CPU 增量对账，
                // 就能看出"CPU 到底花在同步链路的哪一段、还是根本不在同步上"。
                " 读批微秒=" + std::to_string(累计.读批纳秒 / 1000) +
                " 解析微秒=" + std::to_string(累计.解析纳秒 / 1000) +
                " 回调微秒=" + std::to_string(累计.回调纳秒 / 1000) +
                " 读记录失败=" + std::to_string(引擎->同步属性查询.读记录失败数(项.first)) +
                " 结构异常回退=" + std::to_string(引擎->同步属性查询.结构异常回退数(项.first)) +
                " 模式=" + std::to_string(累计.模式) +
                " 退出=" + std::to_string(累计.退出原因) +
                " 退出码=" + std::to_string(累计.退出错误码) +
                " 需重建=" + std::to_string(累计.需要重建 ? 1 : 0) +
                " 启会话=" + std::to_string(累计.启动会话) +
                " 启起点=" + std::to_string(累计.启动起点) +
                " 补终=" + std::to_string(累计.补录终点) +
                " 实终=" + std::to_string(累计.实时起点) +
                " 存会话=" + std::to_string(存会话) +
                " 存起点=" + std::to_string(存起点);
    }
}

}  // namespace 迅捷搜::引擎