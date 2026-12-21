// 同步/重扫对账.cpp
// D-411：监听丢事件后的根子树对账（见 重扫对账.h 的边界说明）。
#include "重扫对账.h"

#include "重扫根路径.h"
#include "排除目录匹配.h"
#include "同步更新器.h"
#include "../存储/文件属性压缩.h"
#include "../平台/平台.h"
#include "../工具/读写锁.h"
#include "../工具/线程类型.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace 迅捷搜::同步 {
namespace {

constexpr std::int64_t 百纳秒到秒 = 10000000;
constexpr std::uint32_t 属性_重解析点 = 0x400;
constexpr std::int32_t 文件类型_目录 = 255;
constexpr std::int32_t 文件类型_未知 = 1;
constexpr std::size_t 批内应用上限 = 16384;

// C++20：u8path 已 deprecated（MSVC C4996）；用 u8string 直接构造，零转码保持 UTF-8。
std::filesystem::path 路径从UTF8(std::string_view 文本) {
    const char8_t* 起 = reinterpret_cast<const char8_t*>(文本.data());
    return std::filesystem::path(std::u8string(起, 起 + 文本.size()));
}

// 后缀口径与 文件筛选器::取后缀类型 一致：最后一个点之后；隐藏文件".foo"不算后缀。
std::string_view 取后缀(std::string_view 名称) {
    const std::size_t 点 = 名称.find_last_of('.');
    if (点 == std::string_view::npos || 点 == 0 || 点 + 1 >= 名称.size()) {
        return {};
    }
    return 名称.substr(点 + 1);
}

// error_code 与 errc 比较必须走 error_condition（system_category 的 ERROR_FILE_NOT_FOUND /
// ERROR_PATH_NOT_FOUND 自动映射到 no_such_file_or_directory）；直接和 make_error_code
// 比两边的 category 不同会判不等，导致 Windows 上“路径不存在”被误当成无法判定的 IO 错误。
bool 是路径不存在错误(const std::error_code& 错误) {
    return 错误 == std::errc::no_such_file_or_directory ||
           错误 == std::errc::not_a_directory;
}

}  // namespace

重扫对账器::重扫对账器(配置 参数) : m_配置(std::move(参数)) {
    m_级联大小 = m_配置.同步上级目录大小 != nullptr &&
                 m_配置.同步上级目录大小->load(std::memory_order_acquire);
}

重扫对账器::~重扫对账器() {
    停止();
}

void 重扫对账器::请求(std::string_view 根路径) {
    const std::string 根 = 规范重扫根路径(根路径);
    if (根.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> 锁(m_待办锁);
        if (!m_待办集合.insert(根).second) {
            return;  // 同根已在排队：合并
        }
        m_待办队列.push_back(根);
    }
    m_待办条件.notify_one();
}

std::size_t 重扫对账器::待办数() const {
    std::lock_guard<std::mutex> 锁(m_待办锁);
    return m_待办队列.size();
}

void 重扫对账器::启动() {
    if (m_运行.load(std::memory_order_acquire)) {
        return;
    }
    m_线程停止.store(false, std::memory_order_release);
    m_运行.store(true, std::memory_order_release);
    m_线程 = std::thread([this] {
        迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_RECHECK);
        线程主循环();
    });
}

void 重扫对账器::停止() {
    m_线程停止.store(true, std::memory_order_release);
    m_待办条件.notify_all();
    if (m_线程.joinable()) {
        if (m_线程.get_id() == std::this_thread::get_id()) {
            // 宿主在结果变化回调里同步销毁引擎时会走到这里：不能 join 自己。
            // 工作线程看到停止标志后会在下一个检查点退出；本对象若随即被销毁属于
            // 宿主重入契约问题（与同步消费线程同款既有边界），这里只保证不自杀等待。
            m_线程.detach();
        } else {
            m_线程.join();
        }
    }
    m_运行.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> 锁(m_待办锁);
        m_待办队列.clear();
        m_待办集合.clear();
    }
}

bool 重扫对账器::运行中() const {
    return m_运行.load(std::memory_order_acquire);
}

重扫统计 重扫对账器::最近统计() const {
    std::lock_guard<std::mutex> 锁(m_统计锁);
    return m_最近统计;
}

void 重扫对账器::线程主循环() {
    for (;;) {
        std::string 根;
        {
            std::unique_lock<std::mutex> 锁(m_待办锁);
            m_待办条件.wait(锁, [this] {
                return m_线程停止.load(std::memory_order_acquire) || !m_待办队列.empty();
            });
            if (m_线程停止.load(std::memory_order_acquire)) {
                break;
            }
            根 = std::move(m_待办队列.front());
            m_待办队列.pop_front();
            m_待办集合.erase(根);  // 处理期间同根再次溢出 → 允许重新排队（那一轮事件又丢了）
        }
        if (!等待可继续()) {
            break;
        }
        重扫统计 统计 = 对账一次(根);
        {
            std::lock_guard<std::mutex> 锁(m_统计锁);
            m_最近统计 = 统计;
        }
        m_完成次数.fetch_add(1, std::memory_order_relaxed);
    }
}

bool 重扫对账器::等待可继续() {
    for (;;) {
        if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
            return false;
        }
        if (m_配置.暂停 == nullptr || !m_配置.暂停->load(std::memory_order_acquire)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

bool 重扫对账器::取写锁(bool& 已持锁) {
    已持锁 = false;
    if (m_配置.引擎锁 == nullptr) {
        return true;
    }
    for (;;) {
        if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
            return false;
        }
        if (m_配置.引擎锁->加写锁(100)) {
            已持锁 = true;
            return true;
        }
    }
}

void 重扫对账器::标记已见(std::int32_t ID) {
    if (ID < 0) {
        return;
    }
    const std::size_t 位 = static_cast<std::size_t>(ID) / 64;
    if (位 >= m_已见位图.size()) {
        m_已见位图.resize(位 + 1, 0);
    }
    m_已见位图[位] |= static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u);
}

bool 重扫对账器::已见(std::int32_t ID) const {
    if (ID < 0) {
        return false;
    }
    const std::size_t 位 = static_cast<std::size_t>(ID) / 64;
    if (位 >= m_已见位图.size()) {
        return false;
    }
    return (m_已见位图[位] & (static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u))) != 0;
}

void 重扫对账器::标记起始存在(std::int32_t ID) {
    if (ID < 0) {
        return;
    }
    const std::size_t 位 = static_cast<std::size_t>(ID) / 64;
    if (位 >= m_起始存在位图.size()) {
        m_起始存在位图.resize(位 + 1, 0);
    }
    m_起始存在位图[位] |=
        static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u);
}

bool 重扫对账器::起始存在(std::int32_t ID) const {
    if (ID < 0) {
        return false;
    }
    const std::size_t 位 = static_cast<std::size_t>(ID) / 64;
    if (位 >= m_起始存在位图.size()) {
        return false;
    }
    return (m_起始存在位图[位] &
            (static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u))) != 0;
}

重扫统计 重扫对账器::对账一次(std::string_view 根路径) {
    重扫统计 统计;
    if (m_配置.更新器 == nullptr) {
        return 统计;
    }
    const std::string 根 = 规范重扫根路径(根路径);
    if (根.empty()) {
        return 统计;
    }
    if (m_配置.根仍登记 && !m_配置.根仍登记(根)) {
        统计.中止 = true;  // 已 RemovePathEx：不再对账（尤其禁止把它当“磁盘删除”清库）
        return 统计;
    }
    m_级联大小 = m_配置.同步上级目录大小 != nullptr &&
                 m_配置.同步上级目录大小->load(std::memory_order_acquire);
    if (!m_遍历器) {
        m_遍历器 = 迅捷搜::平台::创建目录遍历器();
    }
    if (!m_遍历器) {
        return 统计;
    }
    m_已见位图.clear();
    m_起始存在位图.clear();
    m_排除目录.clear();
    if (m_配置.排除目录快照) {
        m_排除目录 = m_配置.排除目录快照();  // 一次快照，遍历期间不再逐条加锁
    }

    // 根在磁盘上的状态：必须区分“不存在”与“无权限/IO 错误”。后者绝不能当成删除清库。
    // libstdc++ 的 status(path, ec) 在 ENOENT 时也会置 ec，必须单独放行“不存在”。
    std::error_code 状态错误;
    const auto 根状态 = std::filesystem::status(路径从UTF8(根), 状态错误);
    const bool 根不存在 = 是路径不存在错误(状态错误);
    if (状态错误 && !根不存在) {
        统计.中止 = true;  // 无法判定：本轮放弃，保留库内数据，等下一次重扫
        return 统计;
    }
    const bool 根在盘上 =
        !根不存在 && std::filesystem::exists(根状态) &&
        std::filesystem::is_directory(根状态);

    // 根行（库内）：只读解析。根路径未入库 = 没有可挂载的父行，本轮无事可做。
    std::int32_t 根ID = -1;
    {
        bool 持读 = false;
        if (m_配置.引擎锁 != nullptr) {
            for (;;) {
                if (m_配置.停止 != nullptr &&
                    m_配置.停止->load(std::memory_order_acquire)) {
                    统计.中止 = true;
                    return 统计;
                }
                if (m_配置.引擎锁->加读锁(100)) {
                    持读 = true;
                    break;
                }
            }
        }
        m_配置.更新器->失效批内缓存();
        根ID = m_配置.更新器->按路径找ID(根);
        m_配置.更新器->批结束();
        if (持读) {
            m_配置.引擎锁->解读锁();
        }
    }
    if (根ID < 0) {
        统计.成功 = true;  // 未入库路径：不扫描、不猜测父链、更不回退整机
        return 统计;
    }

    if (!根在盘上) {
        // 卷根（如 /Volumes/XJSProbe）消失是卸载，不是普通目录被删：FSEvents 会把卸载
        // 折算成根缺失重扫，这里若直接清子树，宿主“拔出后移除该盘索引=关”就永远留不住
        // 索引。保留库内行，是否清由盘变化 17 事件按宿主设置调用 RemovePathEx。
        if (m_配置.根是卷根 && m_配置.根是卷根(根)) {
            统计.中止 = true;
            return 统计;
        }
        // 根目录已被删除/改名/卸载：库内该根整棵子树都是陈旧行。
        统计.根缺失 = true;
        {
            // 删除段只删"扫描开始前就存在"的行（起始存在位图）——根缺失分支不做目录遍历，
            // 必须先把当前子树快照记入起始存在位图，否则整棵子树一行都删不掉。
            // 快照之后同步线程并发新建/移入的行不在位图里，仍会被保留。
            bool 已持锁 = false;
            if (!取写锁(已持锁)) {
                统计.中止 = true;
                return 统计;
            }
            m_配置.更新器->失效批内缓存();
            std::vector<std::int32_t> 起始行;
            m_配置.更新器->枚举子树ID(根ID, 起始行);
            for (const std::int32_t 起始ID : 起始行) {
                标记起始存在(起始ID);
            }
            m_配置.更新器->批结束();
            if (已持锁) {
                m_配置.引擎锁->解写锁();
            }
        }
        if (!删除段(根ID, 统计)) {
            统计.中止 = true;
            return 统计;
        }
        统计.成功 = true;
    } else {
        {
            bool 已持锁 = false;
            if (!取写锁(已持锁)) {
                统计.中止 = true;
                return 统计;
            }
            // 删除段只清“扫描开始前就存在”的行：扫描期间同步线程新建/移入的行
            // 不在本快照里，绝不能因遍历没见到就被当陈旧行删掉。
            m_配置.更新器->失效批内缓存();
            std::vector<std::int32_t> 起始行;
            m_配置.更新器->枚举子树ID(根ID, 起始行);
            for (const std::int32_t 起始ID : 起始行) {
                标记起始存在(起始ID);
            }
            m_配置.更新器->批结束();
            if (已持锁) {
                m_配置.引擎锁->解写锁();
            }
        }
        标记已见(根ID);
        std::vector<std::pair<std::string, std::int32_t>> 子目录栈;
        子目录栈.emplace_back(根, 根ID);
        std::size_t 已应用 = 0;
        bool 完整 = true;
        while (!子目录栈.empty()) {
            if (!等待可继续()) {
                统计.中止 = true;
                完整 = false;
                break;
            }
            auto 当前 = std::move(子目录栈.back());
            子目录栈.pop_back();
            if (!对账目录(当前.first, 当前.second, 统计, 子目录栈, 已应用)) {
                统计.中止 = true;
                完整 = false;
                break;
            }
        }
        // 遍历不完整（中止/不可判定）时禁止进删除段：没见到的行不等于磁盘上不存在。
        if (!完整) {
            return 统计;
        }
        if (!等待可继续()) {
            统计.中止 = true;
            return 统计;
        }
        if (m_配置.根仍登记 && !m_配置.根仍登记(根)) {
            统计.中止 = true;  // 遍历期间被移除监听：放弃删除段，绝不按“磁盘已没有”清库
            return 统计;
        }
        if (!删除段(根ID, 统计)) {
            统计.中止 = true;
            return 统计;
        }
        统计.成功 = true;
    }

    if ((统计.新增 != 0 || 统计.更新 != 0 || 统计.删除 != 0) && m_配置.结果变化回调) {
        m_配置.结果变化回调();
    }
    return 统计;
}

bool 重扫对账器::对账目录(
    const std::string& 目录路径, std::int32_t 目录ID, 重扫统计& 统计,
    std::vector<std::pair<std::string, std::int32_t>>& 子目录栈,
    std::size_t& 已应用条数) {
    // 1) 磁盘枚举：不持引擎锁；排除目录的判定放到锁内应用段（需要按库内行保留子树）。
    std::vector<迅捷搜::平台::目录项> 项表;
    项表.reserve(64);
    const bool 枚举成功 = m_遍历器->枚举(
        目录路径, [&项表](const 迅捷搜::平台::目录项& 项) {
            if (项.名称.empty()) {
                return true;
            }
            项表.push_back(项);  // 目录项按值拷贝（名称已在结构体里）
            return true;
        });
    ++统计.遍历目录;

    // 2) 应用：写锁按目录短段持有；期间可被 停止 打断（返回前必解锁）。
    // 对已存在行/新建行的写回不直接用枚举快照：收集进待刷新，解锁后按磁盘当前值重读、
    // 再取写锁按基线校验写回（防止把实时同步已写入的新值/大小覆盖回旧快照）。
    std::vector<待刷新项> 待刷新;
    bool 已持锁 = false;
    if (!取写锁(已持锁)) {
        统计.中止 = true;
        return false;
    }
    m_配置.更新器->失效批内缓存();  // 目录之间释放锁，防跨线程改库留下的陈旧批内缓存

    if (!m_配置.更新器->行有效(目录ID) || !m_配置.更新器->是否目录(目录ID)) {
        // 目录行已被回滚/同步改名/删除：跳过该栈项，不碰失效槽（防槽复用后误读别人子树）。
        m_配置.更新器->批结束();
        if (已持锁) {
            m_配置.引擎锁->解写锁();
        }
        return true;
    }

    if (!枚举成功) {
        // 打不开（权限/IO）：保留该目录的库内子树，删除段不得把它们判成“磁盘已没有”。
        ++统计.不可读目录;
        std::vector<std::int32_t> 子树;
        m_配置.更新器->枚举子树ID(目录ID, 子树);
        for (const std::int32_t 子ID : 子树) {
            标记已见(子ID);
        }
        m_配置.更新器->批结束();
        if (已持锁) {
            m_配置.引擎锁->解写锁();
        }
        return true;
    }

    bool 中断 = false;
    for (const 迅捷搜::平台::目录项& 项 : 项表) {
        if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
            中断 = true;
            break;
        }
        const std::string 子路径 = 迅捷搜::平台::拼接路径(目录路径, 项.名称);
        // 排除目录：不入库、不递归，但库内已存在的该子树必须整体保留——
        // 删除段按“本轮没见到”判删，这里不标记就会把用户排除的旧数据误清。
        if (!m_排除目录.empty() && 排除目录路径命中(m_排除目录, 子路径)) {
            const std::int32_t 排除ID = m_配置.更新器->按路径找ID(子路径);
            if (排除ID >= 0) {
                标记已见(排除ID);
                if (m_配置.更新器->是否目录(排除ID)) {
                    std::vector<std::int32_t> 子树;
                    m_配置.更新器->枚举子树ID(排除ID, 子树);
                    for (const std::int32_t 子ID : 子树) {
                        标记已见(子ID);
                    }
                }
            }
            continue;
        }
        std::int32_t ID = m_配置.更新器->按路径找ID(子路径);

        if (ID >= 0 && m_配置.更新器->是否目录(ID) != 项.是目录) {
            // 同名原地类型翻转（文件↔目录）：旧行/旧子树整段摘除，再按新类型添加。
            std::vector<std::int32_t> 旧行;
            if (m_配置.更新器->是否目录(ID)) {
                m_配置.更新器->枚举子树ID(ID, 旧行);
            } else {
                旧行.push_back(ID);
            }
            for (const std::int32_t 旧ID : 旧行) {
                if (!m_配置.更新器->行有效(旧ID) || m_配置.更新器->是否目录(旧ID)) {
                    continue;
                }
                const std::int32_t 父 = m_配置.更新器->取父索引(旧ID);
                if (父 >= 0) {
                    m_配置.更新器->增量更新目录大小(父, -m_配置.更新器->取文件大小(旧ID),
                                                m_级联大小);
                }
            }
            std::vector<std::int32_t> 已删;
            m_配置.更新器->删除多行(旧行, 已删);
            通知删除(已删);  // 必须在重新 添加 之前：新行可能复用刚释放的槽
            统计.删除 += 已删.size();
            ID = -1;
        }

        if (ID < 0) {
            迅捷搜::同步::新增参数 参;
            // D-460：路径对账新增行走路径托管号；已有行保持原编号不变，目录改名不重算。
            // 父行由已知父ID 权威给出，父目录编号传 0：避免逐子项触发目录映射修复
            // （目录索引待添加缓冲未压实时会线性扫缓冲）；新目录自身映射由 添加 登记。
            参.文件编号 = 0;
            参.使用路径托管号 = true;
            参.父目录编号 = 0;
            参.盘符 = 0;
            参.文件名 = 项.名称;
            参.目录 = 项.是目录;
            参.文件大小 = 项.是目录 ? 0 : static_cast<std::int64_t>(项.大小);
            参.创建时间 = 项.创建时间 / 百纳秒到秒;
            参.修改时间 = 项.修改时间 / 百纳秒到秒;
            参.访问时间 = 项.访问时间 / 百纳秒到秒;
            参.文件属性 = static_cast<std::int32_t>(项.属性);
            参.文件类型 = 项.是目录
                              ? 文件类型_目录
                              : (m_配置.取后缀类型
                                     ? m_配置.取后缀类型(取后缀(项.名称))
                                     : 文件类型_未知);
            ID = m_配置.更新器->添加(参, 目录ID);
            if (ID >= 0) {
                ++统计.新增;
                标记已见(ID);
                // 新行同样进待刷新：枚举快照可能早于实时修改事件（事件先处理时行还不在，
                // 被跳过；随后用旧快照建行会把新值写旧），锁外重读当前值再按基线校验刷新。
                待刷新.push_back(待刷新项{
                    .路径 = 子路径,
                    .ID = ID,
                    .目录ID = 目录ID,
                    .是目录 = 参.目录,
                    .创建时间 = 参.创建时间,
                    .修改时间 = 参.修改时间,
                    .访问时间 = 参.访问时间,
                    .存储属性 = static_cast<std::int32_t>(
                        存储::压缩文件属性(static_cast<std::uint32_t>(参.文件属性))),
                    .大小 = 参.文件大小,
                    .本轮新增 = true,
                });
                if (m_配置.行别名刷新) {
                    m_配置.行别名刷新(ID);
                }
                if (!项.是目录 && 项.大小 > 0) {
                    m_配置.更新器->增量更新目录大小(目录ID,
                                                static_cast<std::int64_t>(项.大小),
                                                m_级联大小);
                }
                if (项.是目录 && (项.属性 & 属性_重解析点) == 0) {
                    // 挂载点/包目录只入库不递归（与已有行分支同口径）
                    子目录栈.emplace_back(子路径, ID);
                }
            } else if (ID == -2) {
                // 同父同名已在：批内路径缓存刚被别的事件改过，直接按同父同名定位也算已见。
                ID = m_配置.更新器->查同父同名(目录ID, 项.名称);
                if (ID >= 0) {
                    标记已见(ID);
                    // 并发新增的行可能带着旧快照值：按当前行值作基线进待刷新，锁外核对磁盘值。
                    待刷新.push_back(待刷新项{
                        .路径 = 子路径,
                        .ID = ID,
                        .目录ID = 目录ID,
                        .是目录 = 项.是目录,
                        .创建时间 = m_配置.更新器->取行创建时间(ID),
                        .修改时间 = m_配置.更新器->取行修改时间(ID),
                        .访问时间 = m_配置.更新器->取行访问时间(ID),
                        .存储属性 = m_配置.更新器->取行文件属性(ID),
                        .大小 = 项.是目录 ? 0 : m_配置.更新器->取文件大小(ID),
                    });
                    // 并发新增的目录仍要递归：否则其库内子树会被删除段误判为“磁盘已没有”。
                    if (项.是目录 && m_配置.更新器->是否目录(ID) &&
                        (项.属性 & 属性_重解析点) == 0) {
                        子目录栈.emplace_back(子路径, ID);
                    }
                } else {
                    ++统计.失败;
                }
            } else {
                ++统计.失败;
            }
        } else {
            标记已见(ID);
            const std::int64_t 创建时间 = 项.创建时间 / 百纳秒到秒;
            const std::int64_t 修改时间 = 项.修改时间 / 百纳秒到秒;
            const std::int64_t 访问时间 = 项.访问时间 / 百纳秒到秒;
            const std::int32_t 属性 = static_cast<std::int32_t>(项.属性);
            const std::int64_t 新大小 =
                项.是目录 ? 0 : static_cast<std::int64_t>(项.大小);
            bool 需改 = m_配置.更新器->取行创建时间(ID) != 创建时间 ||
                        m_配置.更新器->取行修改时间(ID) != 修改时间 ||
                        m_配置.更新器->取行访问时间(ID) != 访问时间 ||
                        m_配置.更新器->取行文件属性(ID) !=
                            存储::压缩文件属性(static_cast<std::uint32_t>(属性));
            if (!项.是目录) {
                需改 = 需改 || m_配置.更新器->取文件大小(ID) != 新大小;
            }
            if (需改) {
                // 不直接写枚举快照值：锁外按磁盘当前值重读后再校验基线写回（见 刷新待刷新项）。
                待刷新.push_back(待刷新项{
                    .路径 = 子路径,
                    .ID = ID,
                    .目录ID = 目录ID,
                    .是目录 = 项.是目录,
                    .创建时间 = m_配置.更新器->取行创建时间(ID),
                    .修改时间 = m_配置.更新器->取行修改时间(ID),
                    .访问时间 = m_配置.更新器->取行访问时间(ID),
                    .存储属性 = m_配置.更新器->取行文件属性(ID),
                    .大小 = 项.是目录 ? 0 : m_配置.更新器->取文件大小(ID),
                });
            }
            if (项.是目录) {
                if ((项.属性 & 属性_重解析点) != 0) {
                    // 挂载点/包目录：本根遍历不进入另一个卷/包内部；
                    // 库里已有的该子树保留（标记已见，删除段跳过）。
                    std::vector<std::int32_t> 子树;
                    m_配置.更新器->枚举子树ID(ID, 子树);
                    for (const std::int32_t 子ID : 子树) {
                        标记已见(子ID);
                    }
                } else {
                    子目录栈.emplace_back(子路径, ID);
                }
            }
        }

        if (!项.是目录) {
            ++统计.遍历文件;
        }
        ++已应用条数;
        if (已应用条数 >= 批内应用上限) {
            m_配置.更新器->批结束();  // 释放批内临时缓存，避免大根遍历把内存顶高
            已应用条数 = 0;
        }
    }

    m_配置.更新器->批结束();
    if (已持锁) {
        m_配置.引擎锁->解写锁();
    }
    if (中断) {
        return false;
    }
    // 3) 锁外核对/写回待刷新项；返回假 = 停止/中止，本轮不得进删除段。
    return 刷新待刷新项(待刷新, 统计);
}

bool 重扫对账器::刷新待刷新项(std::vector<待刷新项>& 待刷新, 重扫统计& 统计) {
    if (待刷新.empty()) {
        return true;
    }
    // 1) 锁外按磁盘当前值重读（stat）：对账枚举到写锁之间的实时变更不能被旧快照盖回去，
    //    已删除/已改类型的路径跳过（交给删除段或后续事件），这里绝不用旧快照写回。
    //    行在枚举后被同步线程改名时，旧快照路径已不存在、但行仍有效且现路径在磁盘上：
    //    按“行当前完整路径”重读当前值刷新（否则改名后的行会永久留在旧快照的 0 大小）。
    struct 实时项 {
        std::size_t 序号 = 0;
        迅捷搜::平台::基础文件信息 信息{};
        std::string 实际路径;  // 本次 stat 实际使用的路径（校验行现路径用）
    };
    std::vector<实时项> 已变;
    已变.reserve(待刷新.size());
    std::vector<std::size_t> 待回滚;  // 本轮新增但路径已不存在/类型翻转的过期行
    const auto 取行当前路径 = [this](std::int32_t ID) -> std::string {
        if (m_配置.引擎锁 == nullptr) {
            return m_配置.更新器->行完整路径按ID(ID);
        }
        for (;;) {
            if (m_配置.停止 != nullptr &&
                m_配置.停止->load(std::memory_order_acquire)) {
                return {};
            }
            if (m_配置.引擎锁->加读锁(100)) {
                std::string 路径 = m_配置.更新器->行完整路径按ID(ID);
                m_配置.引擎锁->解读锁();
                return 路径;
            }
        }
    };
    for (std::size_t i = 0; i < 待刷新.size(); ++i) {
        if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
            统计.中止 = true;
            return false;
        }
        const 待刷新项& 基 = 待刷新[i];
        迅捷搜::平台::基础文件信息 实时{};
        std::string 实际路径 = 基.路径;
        bool 读取成功 = 迅捷搜::平台::读取基础文件信息(实际路径, 实时);
        if (!读取成功) {
            const std::string 当前路径 = 取行当前路径(基.ID);
            if (!当前路径.empty() && 当前路径 != 基.路径 &&
                迅捷搜::平台::读取基础文件信息(当前路径, 实时)) {
                实际路径 = 当前路径;
                读取成功 = true;
            }
        }
        if (!读取成功 || 实时.是目录 != 基.是目录) {
            if (基.本轮新增) {
                待回滚.push_back(i);
            }
            continue;
        }
        const std::int64_t 创建 = 实时.创建时间 / 百纳秒到秒;
        const std::int64_t 修改 = 实时.修改时间 / 百纳秒到秒;
        const std::int64_t 访问 = 实时.访问时间 / 百纳秒到秒;
        const std::int32_t 属性 = static_cast<std::int32_t>(实时.属性);
        const std::int64_t 大小 = 基.是目录 ? 0 : static_cast<std::int64_t>(实时.大小);
        const bool 有变化 =
            创建 != 基.创建时间 || 修改 != 基.修改时间 || 访问 != 基.访问时间 ||
            存储::压缩文件属性(static_cast<std::uint32_t>(属性)) != 基.存储属性 ||
            (!基.是目录 && 大小 != 基.大小);
        if (!有变化) {
            continue;  // 快照值就是磁盘当前值：无需写库
        }
        已变.push_back(实时项{i, 实时, std::move(实际路径)});
    }
    if (已变.empty() && 待回滚.empty()) {
        return true;
    }
    // 2) 取写锁按基线校验后写回：行已失效/换父/类型变了/值已被同步线程改过（实时值权威）
    //    一律跳过；只有行值与快照基线完全一致时才用刚读到的磁盘当前值刷新。
    bool 已持锁 = false;
    if (!取写锁(已持锁)) {
        统计.中止 = true;
        return false;
    }
    m_配置.更新器->失效批内缓存();
    const auto 基线仍一致 = [this](const 待刷新项& 基) {
        if (!m_配置.更新器->行有效(基.ID) ||
            m_配置.更新器->是否目录(基.ID) != 基.是目录 ||
            m_配置.更新器->取父索引(基.ID) != 基.目录ID) {
            return false;
        }
        if (m_配置.更新器->取行创建时间(基.ID) != 基.创建时间 ||
            m_配置.更新器->取行修改时间(基.ID) != 基.修改时间 ||
            m_配置.更新器->取行访问时间(基.ID) != 基.访问时间 ||
            m_配置.更新器->取行文件属性(基.ID) != 基.存储属性) {
            return false;
        }
        const std::int64_t 当前大小 = 基.是目录 ? 0 : m_配置.更新器->取文件大小(基.ID);
        return 基.是目录 || 当前大小 == 基.大小;
    };
    bool 完整 = true;
    std::vector<std::int32_t> 回滚已删;
    for (const std::size_t 序号 : 待回滚) {
        if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
            完整 = false;
            统计.中止 = true;
            break;
        }
        const 待刷新项& 基 = 待刷新[序号];
        if (!基线仍一致(基)) {
            continue;  // 行已被同步线程改过/移走：实时值权威
        }
        if (m_配置.更新器->行完整路径按ID(基.ID) != 基.路径) {
            continue;  // 行的现路径已变化：不能按旧快照判死
        }
        if (基.是目录) {
            std::vector<std::int32_t> 子树;
            m_配置.更新器->枚举子树ID(基.ID, 子树);
            std::int64_t 级联扣减 = 0;
            std::int64_t 直接扣减 = 0;
            for (const std::int32_t 子ID : 子树) {
                if (子ID == 基.ID || !m_配置.更新器->行有效(子ID) ||
                    m_配置.更新器->是否目录(子ID)) {
                    continue;
                }
                const std::int64_t 子大小 = m_配置.更新器->取文件大小(子ID);
                级联扣减 += 子大小;
                if (m_配置.更新器->取父索引(子ID) == 基.ID) {
                    直接扣减 += 子大小;
                }
            }
            std::vector<std::int32_t> 被删;
            if (m_配置.更新器->删除子树(基.ID, 被删) && !被删.empty()) {
                if (基.目录ID >= 0) {
                    const std::int64_t 扣减 = m_级联大小 ? 级联扣减 : 直接扣减;
                    if (扣减 > 0) {
                        m_配置.更新器->增量更新目录大小(基.目录ID, -扣减, m_级联大小);
                    }
                }
                for (const std::int32_t 删ID : 被删) {
                    回滚已删.push_back(删ID);
                }
                ++统计.删除;
            }
        } else {
            if (m_配置.更新器->删除(基.ID)) {
                if (基.目录ID >= 0 && 基.大小 > 0) {
                    m_配置.更新器->增量更新目录大小(基.目录ID, -基.大小, m_级联大小);
                }
                回滚已删.push_back(基.ID);
                ++统计.删除;
            }
        }
    }
    if (!回滚已删.empty()) {
        通知删除(回滚已删);
    }
    if (!已变.empty() || !回滚已删.empty()) {
        if (m_配置.更新器->默认序有待提交()) {
            m_配置.更新器->提交默认序();
        }
        m_配置.更新器->压实待删除();
    }
    for (const 实时项& 变化 : 已变) {
        if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
            完整 = false;
            统计.中止 = true;
            break;
        }
        const 待刷新项& 基 = 待刷新[变化.序号];
        if (!基线仍一致(基)) {
            continue;
        }
        if (m_配置.更新器->行完整路径按ID(基.ID) != 变化.实际路径) {
            continue;  // stat 后行又被改名/移动/换文件：本次不写，交给后续事件
        }
        const std::int64_t 当前大小 = 基.是目录 ? 0 : m_配置.更新器->取文件大小(基.ID);
        const 迅捷搜::平台::基础文件信息& 实时 = 变化.信息;
        const std::int64_t 创建 = 实时.创建时间 / 百纳秒到秒;
        const std::int64_t 修改 = 实时.修改时间 / 百纳秒到秒;
        const std::int64_t 访问 = 实时.访问时间 / 百纳秒到秒;
        const std::int32_t 属性 = static_cast<std::int32_t>(实时.属性);
        const std::int64_t 新大小 = 基.是目录 ? -1 : static_cast<std::int64_t>(实时.大小);
        if (m_配置.更新器->修改(基.ID, 创建, 修改, 访问, 新大小, 属性, 基.是目录)) {
            ++统计.更新;
            if (!基.是目录 && 新大小 != 当前大小 && 基.目录ID >= 0) {
                m_配置.更新器->增量更新目录大小(基.目录ID, 新大小 - 当前大小, m_级联大小);
            }
        }
    }
    m_配置.更新器->批结束();
    if (已持锁) {
        m_配置.引擎锁->解写锁();
    }
    return 完整;
}

bool 重扫对账器::删除段(std::int32_t 根ID, 重扫统计& 统计) {
    bool 已持锁 = false;
    if (!取写锁(已持锁)) {
        统计.中止 = true;
        return false;
    }
    if (m_配置.停止 != nullptr && m_配置.停止->load(std::memory_order_acquire)) {
        if (已持锁) {
            m_配置.引擎锁->解写锁();
        }
        统计.中止 = true;
        return false;
    }
    m_配置.更新器->失效批内缓存();

    std::vector<std::int32_t> 候选;
    m_配置.更新器->枚举子树ID(根ID, 候选);
    // 删除候选 = 扫描开始前已存在、本轮遍历没见到、且其“当前行的路径”此刻在磁盘上
    // 确实不存在。三道闸缺一不可：
    //   · 起始存在过滤扫描期间同步线程新建/移入的行（它们不在本次枚举快照里，但磁盘上有）；
    //   · 已见过滤本轮遍历确认过的行；
    //   · 路径存在检查兜住扫描期间被实时改名/移动的行（行内路径已变且盘上还在），
    //     不能在同步事件消费前删掉旧行，否则改名会退化成删旧+建新（ID 变化）甚至丢行。
    std::vector<std::int32_t> 待删;
    待删.reserve(候选.size());
    for (const std::int32_t ID : 候选) {
        if (!m_配置.更新器->行有效(ID) || 已见(ID) || !起始存在(ID)) {
            continue;
        }
        const std::string 路径 = m_配置.更新器->行完整路径按ID(ID);
        if (!路径.empty()) {
            std::error_code 状态错误;
            const auto 状态 = std::filesystem::symlink_status(路径从UTF8(路径), 状态错误);
            if (状态错误) {
                if (!是路径不存在错误(状态错误)) {
                    continue;  // 无法判定（权限/IO）：保留行，宁可留稍后事件修也不误删
                }
                // 路径不存在 → 可删
            } else if (std::filesystem::exists(状态)) {
                continue;  // 磁盘上仍在（枚举后才创建/移入/改名）：保留
            }
        } else {
            continue;  // 取不到路径：无法核实，保留
        }
        待删.push_back(ID);
    }
    // 大小账先减（父链此刻仍完整）：每条确实要删的文件从其父目录扣掉自身大小。
    for (const std::int32_t ID : 待删) {
        if (!m_配置.更新器->行有效(ID) || m_配置.更新器->是否目录(ID)) {
            continue;
        }
        const std::int32_t 父 = m_配置.更新器->取父索引(ID);
        if (父 >= 0) {
            m_配置.更新器->增量更新目录大小(父, -m_配置.更新器->取文件大小(ID),
                                          m_级联大小);
        }
    }
    std::vector<std::int32_t> 已删;
    m_配置.更新器->删除多行(待删, 已删);
    通知删除(已删);  // 仍在写锁内：行槽尚未被下一次 添加 复用，ID 位图语义可靠
    m_配置.更新器->压实待删除();
    if (m_配置.更新器->默认序有待提交()) {
        m_配置.更新器->提交默认序();
    }
    m_配置.更新器->批结束();
    if (已持锁) {
        m_配置.引擎锁->解写锁();
    }
    统计.删除 += 已删.size();
    return true;
}

void 重扫对账器::通知删除(const std::vector<std::int32_t>& 已删除ID) {
    if (已删除ID.empty() || !m_配置.批量删除通知) {
        return;
    }
    const std::size_t 槽数 = m_配置.更新器->行槽总数();
    std::vector<std::uint64_t> 位图((槽数 + 63) / 64, 0);
    for (const std::int32_t ID : 已删除ID) {
        if (ID >= 0 && static_cast<std::size_t>(ID) < 槽数) {
            位图[static_cast<std::size_t>(ID) / 64] |=
                static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u);
        }
    }
    m_配置.批量删除通知(已删除ID, 位图.data(), 位图.size() * sizeof(std::uint64_t));
}

}  // namespace 迅捷搜::同步
