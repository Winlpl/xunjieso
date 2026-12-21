// 同步/同步消费者内部.h
// 同步消费者各实现文件共用的路径/锁/预读/计时小工具。
#pragma once

#include "同步消费者.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../工具/读写锁.h"
#include "../工具/性能统计.h"
#include "../平台/平台.h"

namespace 迅捷搜::同步::同步消费者内部 {

// 把完整路径拆成父目录 + 文件名；只按本平台分隔符，根路径补平台分隔符。
inline bool 拆分路径(std::string_view 路径, std::string& 父目录, std::string& 文件名) {
    while (路径.size() > 1 && 迅捷搜::平台::是路径分隔符(路径.back())) {
        路径.remove_suffix(1);
    }
    if (路径.empty()) {
        return false;
    }
    const std::size_t 斜杠 = 迅捷搜::平台::最后一个路径分隔符(路径);
    if (斜杠 == std::string_view::npos) {
        父目录.clear();
        文件名.assign(路径);
        return !文件名.empty();
    }
    文件名.assign(路径.substr(斜杠 + 1));
    if (文件名.empty()) {
        return false;
    }
    父目录.assign(路径.substr(0, 斜杠));
    if (父目录.empty()) {
        父目录.assign(1, 迅捷搜::平台::路径分隔符());
    }
    return true;
}

inline std::int64_t 当前数据库秒() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
               .count() +
           11644473600LL;
}

inline bool 是DesktopIni(std::string_view 名) {
    constexpr std::string_view 目标 = "desktop.ini";
    if (名.size() != 目标.size()) return false;
    for (std::size_t i = 0; i < 目标.size(); ++i) {
        char c = 名[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != 目标[i]) return false;
    }
    return true;
}

// 同步后 JSON 热路径：整数直接写进目标串（std::to_string 对 64 位值会分配堆串），
// 路径转义直接 append（旧实现每条事件另建一个转义临时串）。
inline void 追加整数(std::string& 输出, std::int64_t 值) {
    char 缓冲[24];
    const auto 写 = std::to_chars(缓冲, 缓冲 + sizeof(缓冲), 值);
    输出.append(缓冲, 写.ptr);
}

inline void 追加JSON字符串(std::string& 输出, std::string_view 文本) {
    输出.push_back('"');
    for (const char 字符 : 文本) {
        if (字符 == '"' || 字符 == '\\') 输出.push_back('\\');
        输出.push_back(字符);
    }
    输出.push_back('"');
}

// 只读定位阶段的引擎读锁 RAII（旧源 文件同步更新:1269 阶段1）。
// 读锁可与搜索并发，避免定位期间把整个 GUI 搜索挡在写锁外。
// 超时毫秒：默认 100（定位阶段可短暂等待）；传 0 = 拿不到就跳过（宿主回调类通知用）。
struct 读锁守卫 {
    explicit 读锁守卫(迅捷搜::工具::读写锁* 锁, int 超时毫秒 = 100) : 目标(锁) {
        if (目标 != nullptr) 已加锁 = 目标->加读锁(超时毫秒);
    }
    ~读锁守卫() {
        if (目标 != nullptr && 已加锁) 目标->解读锁();
    }
    迅捷搜::工具::读写锁* 目标 = nullptr;
    bool 已加锁 = false;
};

// 落库阶段的引擎写锁 RAII（旧源 文件同步更新:1452 阶段3，纯写锁落库）。
struct 锁守卫 {
    explicit 锁守卫(迅捷搜::工具::读写锁* 锁) : 目标(锁) {
        if (目标 != nullptr) 已加锁 = 目标->加写锁(100);
    }
    ~锁守卫() {
        if (目标 != nullptr && 已加锁) 目标->解写锁();
    }
    迅捷搜::工具::读写锁* 目标 = nullptr;
    bool 已加锁 = false;
};

// 阶段2（无锁）预读的基础文件信息，供阶段3落库使用。
// 磁盘 I/O 必须在写锁外完成：旧源 文件同步更新:1363-1366 阶段2 属性 I/O 锁外，
// 否则 GetFileAttributesExW 在网络盘/冷盘上的耗时被算进写锁持有时间，直接卡住搜索。
struct 预读信息 {
    bool 有效 = false;
    迅捷搜::平台::基础文件信息 属性{};
    // 同源硬链接完整路径（修改事件且硬链接数 > 1 时由阶段2 锁外枚举；其余为空）。
    // USN 轨靠它同步共享文件编号的兄弟行；API 轨靠它同步同源路径行。
    std::vector<std::string> 硬链接路径;
};

// 事件时间口径：100ns（1601 起）→ 整秒（数据库字段口径）。
inline std::int64_t 秒化(std::int64_t filetime100ns) {
    return filetime100ns > 0 ? filetime100ns / 10000000 : 0;
}

// 子阶段计时是 处理一条/四个 USN 分支共用的统计入口；表为空或索引无效时零开销。
inline std::optional<迅捷搜::工具::性能统计::计时> 子阶段计时(
    迅捷搜::工具::性能统计* 表, int 索引, bool 开关) {
    if (表 == nullptr || 索引 < 0) return std::nullopt;
    return std::optional<迅捷搜::工具::性能统计::计时>(
        std::in_place, *表, 索引, 开关);
}

// 阶段2（无锁）属性预读：API 按完整路径，USN 按 FRN + 盘符。
// 已尝试过则不再重试（重命名补建失败也不允许一次事件两次磁盘 I/O）。
inline bool 读取事件属性(
    const 同步事件& 事件, 预读信息& 预读, bool& 已尝试属性预读, bool 有属性源,
    迅捷搜::平台::文件属性查询* 查询,
    const std::function<bool(char, std::uint64_t, 迅捷搜::平台::基础文件信息&)>& 查询桩,
    迅捷搜::工具::性能统计* 统计表, int 统计索引, bool 计时开关) {
    if (已尝试属性预读) return 预读.有效;
    已尝试属性预读 = true;
    std::optional<迅捷搜::工具::性能统计::计时> 查询计时;
    if (统计表 != nullptr) 查询计时.emplace(*统计表, 统计索引, 计时开关);
    bool 成功 = false;
    if (事件.监听类型 == 分区监听类型::API && !事件.新文件路径.empty()) {
        成功 = 迅捷搜::平台::读取基础文件信息(事件.新文件路径, 预读.属性);
    } else if (事件.监听类型 == 分区监听类型::USN && 有属性源 &&
               !事件.当前盘符.empty() && 事件.文件编号 != 0) {
        if (查询桩) {
            成功 = 查询桩(事件.当前盘符.front(),
                          static_cast<std::uint64_t>(事件.文件编号), 预读.属性);
        } else {
            成功 = 查询->查询(事件.当前盘符.front(),
                               static_cast<std::uint64_t>(事件.文件编号), 预读.属性);
        }
    }
    查询计时.reset();
    if (成功 && 事件.变化类型 == 文件变化类型::修改 && !预读.属性.是目录) {
        if (事件.监听类型 == 分区监听类型::API && !事件.新文件路径.empty()) {
            // API/路径轨的行文件编号是路径托管号、硬链接间不共享，只能按路径向系统枚举
            // 同源硬链接；函数内部先看链接数，单链接直接返回（列表为空，零枚举开销）。
            (void)迅捷搜::平台::枚举文件硬链接路径(事件.新文件路径, 预读.硬链接路径);
        } else if (事件.监听类型 == 分区监听类型::USN && 有属性源 &&
                   预读.属性.硬链接数 > 1 && 查询 != nullptr && !查询桩 &&
                   !事件.当前盘符.empty() && 事件.文件编号 != 0) {
            // USN 轨硬链接行共享文件编号：仅硬链接数 > 1 才枚举兄弟路径（单链接零额外 I/O）。
            查询->枚举硬链接路径(事件.当前盘符.front(),
                               static_cast<std::uint64_t>(事件.文件编号), 预读.硬链接路径);
        }
    }
    return 成功;
}

// 事件所属卷（USN/API 事件都带盘符文本；取首字母，未知返回 0）
inline char 事件盘符(const 迅捷搜::同步::同步事件& 事件) {
    if (事件.当前盘符.empty()) {
        return 0;
    }
    const char 首 = 事件.当前盘符.front();
    return (首 >= 'a' && 首 <= 'z') ? static_cast<char>(首 - 'a' + 'A') : 首;
}

}  // namespace 迅捷搜::同步::同步消费者内部
