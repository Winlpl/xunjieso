// 接口/实现_数据库_内部.cpp
// 数据库导出层跨 TU 内核的唯一定义（原 实现_数据库.cpp 顶部匿名命名空间的公共部分）。
// 拆分背景与职责见 实现_数据库_内部.h。
#include "实现_数据库_内部.h"

#include "../xunjieso.h"
#include "../引擎/引擎对象.h"
#include "../索引/文件路径索引.h"
#include "../存储/数据库镜像.h"
#include "../存储/行编码.h"
#include "../平台/平台.h"
#include "../工具/线程错误码.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace 迅捷搜::接口::数据库内部 {

using 迅捷搜::工具::置错误码;

// D-154：C++20 的 std::filesystem::u8path 已标记 deprecated（MSVC C4996）；
// 用 u8string 构造 path 保持 UTF-8 语义且零额外转码。
std::filesystem::path 路径从UTF8(std::string_view 文本) {
    std::u8string 字节;
    字节.assign(reinterpret_cast<const char8_t*>(文本.data()), 文本.size());
    return std::filesystem::path(字节);
}

std::string 路径转UTF8(const std::filesystem::path& 路径) {
    const auto UTF8 = 路径.u8string();
    return std::string(UTF8.begin(), UTF8.end());
}

// P2-31 / API:1540-1574：相对库路径按“运行目录”合并；空串保持空。
std::string 合并运行目录(std::string_view 文本) {
    if (文本.empty()) return {};
    try {
        auto 路径 = 路径从UTF8(文本);
        if (路径.is_relative()) {
            std::error_code 错误;
            const auto 运行目录 = std::filesystem::current_path(错误);
            if (!错误) 路径 = 运行目录 / 路径;
        }
        return 路径转UTF8(路径.lexically_normal());
    } catch (...) {
        return std::string(文本);
    }
}

// P2-28 / API:934-968：遍历/加载拦截统一口径——LOADING→35，否则 60；
// 当前线程已持写锁（遍历/加载线程自身）不拦截。
bool 拦截遍历中(xjs_engine* 引擎) {
    if (引擎 == nullptr || !引擎->正在遍历.load(std::memory_order_relaxed)) {
        return false;
    }
    if (引擎->锁.当前线程持写锁()) {
        return false;
    }
    置错误码(引擎->数据库状态 == XJS_DB_STATE_LOADING ? XJS_ERROR_DB_BUSY
                                                      : XJS_ERROR_SCANNING);
    return true;
}

bool 开关可写(xjs_engine* 引擎, bool 忽略遍历) {
    if (引擎 == nullptr) {
        return false;
    }
    if (!忽略遍历 && 拦截遍历中(引擎)) {
        return false;
    }
    if (引擎->锁.当前线程持读锁() && !引擎->锁.当前线程持写锁()) {
        // D-475：读锁回调内写库不再静默/30，统一 73（与线程门禁同一口径）。
        置错误码(XJS_ERROR_THREAD_FORBIDDEN);
        return false;
    }
    if (!引擎->锁.加写锁(0)) {
        置错误码(XJS_ERROR_DB_BUSY);
        return false;
    }
    return true;
}

// 旧源 API:3656-3705 / 数据库 目录大小级联口径：
// 开=目录大小为其下所有后代文件大小之和（不含目录自身）；关=只统计直接子文件。
// 调用方必须持引擎写锁；目录行文件大小字段复用为目录大小。
void 重算目录大小(xjs_engine* 引擎, bool 级联) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr) return;
    const std::size_t 槽数 = 引擎->数据库->槽数();
    // 关=只统计直接子文件：两遍 O(n) 即可，不需要为每个父目录建 std::vector 子项表
    // （C 盘 348 万行实测，旧实现的 unordered_map+vector 建表是扫描后处理的主要耗时）。
    if (!级联) {
        for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
            const std::int32_t ID = static_cast<std::int32_t>(序号);
            if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
            if (引擎->数据库->是否目录(ID)) {
                引擎->数据库->置文件大小(ID, 0);
            }
        }
        for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
            const std::int32_t ID = static_cast<std::int32_t>(序号);
            if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
            if (引擎->数据库->是否目录(ID)) continue;
            const std::int32_t 父 = 引擎->数据库->取父索引(ID);
            if (父 < 0 || static_cast<std::size_t>(父) >= 槽数) continue;
            if (!引擎->数据库->是否目录(父)) continue;
            const std::int64_t 大小 = 引擎->数据库->取文件大小(ID);
            引擎->数据库->置文件大小(父, 引擎->数据库->取文件大小(父) + 大小);
        }
        return;
    }
    // D-232：级联路径直接走父目录子链（引擎维护的 目录→子项 结构，遍历自带死行/
    // 错父防御），不再为全库建 unordered_map 子项表——4.7M 行 ≈ 100~200MB 瞬时且全在写锁内。
    // 子链未就绪（索引为空）才退回旧的建表路径。
    迅捷搜::索引::父目录子链索引* 子链 =
        引擎->索引 != nullptr ? &引擎->索引->子链() : nullptr;
    std::vector<std::int32_t> 目录ID列表;
    for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
        const std::int32_t ID = static_cast<std::int32_t>(序号);
        if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
        if (引擎->数据库->是否目录(ID)) {
            目录ID列表.push_back(ID);
        }
    }
    if (子链 != nullptr) {
        std::unordered_map<std::int32_t, std::int64_t> 缓存;
        缓存.reserve(目录ID列表.size());
        std::function<std::int64_t(std::int32_t)> 求和 = [&](std::int32_t 目录ID) -> std::int64_t {
            const auto 已算 = 缓存.find(目录ID);
            if (已算 != 缓存.end()) return 已算->second;
            // 先占位再递归：父链/子链成环时记忆化才生效。
            // 旧版算完才 emplace —— 成环时环上每个节点都会被重复展开，耗时随环长指数增长，
            // 且全程在引擎写锁内（界面冻结）。占位后环上的回边直接读 0，环只算一遍。
            缓存.emplace(目录ID, 0);
            std::int64_t 合计 = 0;
            迅捷搜::索引::遍历目录下所有ID(*引擎->数据库, *子链, 目录ID, false,
                                          [&](std::int32_t 子ID) {
                if (引擎->数据库->是否目录(子ID)) {
                    if (级联) 合计 += 求和(子ID);
                } else {
                    合计 += 引擎->数据库->取文件大小(子ID);
                }
                return 0;
            });
            缓存[目录ID] = 合计;
            return 合计;
        };
        for (const std::int32_t 目录ID : 目录ID列表) {
            const std::int64_t 大小 = 求和(目录ID);
            引擎->数据库->置文件大小(目录ID, 大小);
        }
        return;
    }
    std::unordered_map<std::int32_t, std::vector<std::int32_t>> 子项;
    子项.reserve(槽数 / 4 + 1);
    for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
        const std::int32_t ID = static_cast<std::int32_t>(序号);
        if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
        const std::int32_t 父 = 引擎->数据库->取父索引(ID);
        if (父 >= 0 && 父 != ID) {
            子项[父].push_back(ID);
        }
    }
    std::unordered_map<std::int32_t, std::int64_t> 缓存;
    缓存.reserve(目录ID列表.size());
    std::function<std::int64_t(std::int32_t)> 求和 = [&](std::int32_t 目录ID) -> std::int64_t {
        const auto 已算 = 缓存.find(目录ID);
        if (已算 != 缓存.end()) return 已算->second;
        缓存.emplace(目录ID, 0);  // 先占位：成环时记忆化才生效（见上方级联路径同款说明）
        std::int64_t 合计 = 0;
        const auto 迭代 = 子项.find(目录ID);
        if (迭代 != 子项.end()) {
            for (const std::int32_t 子ID : 迭代->second) {
                if (引擎->数据库->是否目录(子ID)) {
                    if (级联) 合计 += 求和(子ID);
                } else {
                    合计 += 引擎->数据库->取文件大小(子ID);
                }
            }
        }
        缓存[目录ID] = 合计;
        return 合计;
    };
    for (const std::int32_t 目录ID : 目录ID列表) {
        const std::int64_t 大小 = 求和(目录ID);
        引擎->数据库->置文件大小(目录ID, 大小);
    }
}

// 旧源 数据库:3070-3115 数据库_排除目录_规范化路径：
// Windows：去尾部反斜杠；单字符盘符转 "X:"；必须是 "X:" 或 "X:\..."；盘符转大写。
// POSIX：接受以 "/" 开头的绝对路径，去尾部 "/"（根 "/" 自身除外）；拒绝相对路径。
std::string 规范化排除路径(std::string_view 路径) {
    if constexpr (迅捷搜::平台::路径分隔符() == '/') {
        if (路径.empty() || 路径.front() != '/') {
            return {};
        }
        while (路径.size() > 1 && 路径.back() == '/') {
            路径.remove_suffix(1);
        }
        return std::string(路径);
    }
    while (!路径.empty() && 路径.back() == '\\') {
        路径.remove_suffix(1);
    }
    if (路径.empty()) {
        return {};
    }
    if (路径.size() == 1) {
        const char 盘符 = 路径[0];
        if (盘符 >= 'a' && 盘符 <= 'z') {
            return std::string(1, static_cast<char>(盘符 - 'a' + 'A')) + ":";
        }
        if (盘符 >= 'A' && 盘符 <= 'Z') {
            return std::string(1, 盘符) + ":";
        }
        return {};
    }
    if (路径[1] != ':') {
        return {};
    }
    char 盘符 = 路径[0];
    if (盘符 >= 'a' && 盘符 <= 'z') {
        盘符 = static_cast<char>(盘符 - 'a' + 'A');
    } else if (!(盘符 >= 'A' && 盘符 <= 'Z')) {
        return {};
    }
    if (路径.size() > 2 && 路径[2] != '\\') {
        return {};
    }
    std::string 结果;
    结果.push_back(盘符);
    结果.push_back(':');
    if (路径.size() > 2) {
        结果.append(路径.substr(2));
    }
    return 结果;
}

bool 路径相同(std::string_view 甲, std::string_view 乙) {
    if (甲.size() != 乙.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 甲.size(); ++i) {
        char a = 甲[i];
        char b = 乙[i];
        if (a >= 'a' && a <= 'z') a = static_cast<char>(a - 'a' + 'A');
        if (b >= 'a' && b <= 'z') b = static_cast<char>(b - 'a' + 'A');
        if (a != b) {
            return false;
        }
    }
    return true;
}

// D-160：排除目录的“同一路径”按平台语义判等。Windows 大小写不敏感；POSIX 文件系统区分大小写，
// 若继续按 ASCII 忽略大小写，会把 /tmp/A 与 /tmp/a 当成同一目录而误删/误判幂等。
bool 路径同一(std::string_view 甲, std::string_view 乙) {
    static const bool 区分大小写 = [] {
        const auto 语义 = 迅捷搜::平台::创建路径语义();
        return 语义 != nullptr && 语义->大小写敏感();
    }();
    return 区分大小写 ? 甲 == 乙 : 路径相同(甲, 乙);
}

// 旧源 数据库:3260-3278 数据库_排除目录_写入属性表：
// 内存列表 排除目录 是权威，保存/清库/增删后整体镜像到属性表；本工程属性表无文本数组，
// 用自洽的「子表数组[{路径}]」承载（不做旧库兼容，见 D-030）。
void 镜像排除目录(xjs_engine* 引擎) {
    if (引擎 == nullptr) return;
    std::vector<迅捷搜::存储::键值表> 数组;
    数组.reserve(引擎->排除目录.size());
    for (const auto& 目录 : 引擎->排除目录) {
        迅捷搜::存储::键值表 项;
        迅捷搜::存储::值 路径值;
        路径值.种类 = 迅捷搜::存储::值类型::文本;
        路径值.文本值 = 目录;
        项.emplace("路径", std::move(路径值));
        数组.push_back(std::move(项));
    }
    引擎->附加数据.置子表数组("排除目录", std::move(数组));
}

void 从属性表恢复排除目录(xjs_engine* 引擎) {
    if (引擎 == nullptr) return;
    引擎->排除目录.clear();
    const auto* 值项 = 引擎->附加数据.取("排除目录");
    if (值项 == nullptr) return;
    if (值项->种类 == 迅捷搜::存储::值类型::子表数组) {
        for (const auto& 项 : 值项->数组项) {
            auto 迭代 = 项.find("路径");
            if (迭代 == 项.end() || 迭代->second.种类 != 迅捷搜::存储::值类型::文本) continue;
            const std::string 规范化 = 规范化排除路径(迭代->second.文本值);
            if (规范化.empty()) continue;
            bool 已有 = false;
            for (const auto& 目录 : 引擎->排除目录) {
                if (路径同一(目录, 规范化)) { 已有 = true; break; }
            }
            if (!已有) 引擎->排除目录.push_back(规范化);
        }
    } else if (值项->种类 == 迅捷搜::存储::值类型::文本) {
        // 兼容本工程早期未落盘的临时键（单文本换行分隔），同样只做读取，不影响旧库协议。
        std::string_view 文本 = 值项->文本值;
        std::size_t 起 = 0;
        while (起 <= 文本.size()) {
            const std::size_t 止 = 文本.find('\n', 起);
            const std::string_view 行 = 文本.substr(起, 止 == std::string_view::npos ? 文本.size() - 起 : 止 - 起);
            const std::string 规范化 = 规范化排除路径(行);
            if (!规范化.empty()) 引擎->排除目录.push_back(规范化);
            if (止 == std::string_view::npos) break;
            起 = 止 + 1;
        }
    }
}

constexpr std::string_view 必建字段[] = {
    "文件名索引", "父索引", "文件类型", "文件编号",
};
constexpr std::string_view 可选字段[] = {
    "文件大小", "修改时间", "文件评分", "别名", "文件属性", "创建时间", "访问时间",
};

bool 是已知字段(std::string_view 名) {
    for (const auto 候选 : 必建字段) if (名 == 候选) return true;
    for (const auto 候选 : 可选字段) if (名 == 候选) return true;
    return false;
}

bool 字段已开启(xjs_engine* 引擎, std::string_view 名) {
    if (名 == "别名") {
        return 引擎->别名字段开启;
    }
    for (const auto 候选 : 必建字段) {
        if (名 == 候选) return 引擎->数据库字段表.取(名) != nullptr;
    }
    // 可选字段按注册集合判断：AddField 后立即生效，但行宽要到下一次
    // ScanPath/AddField(空库) 才重建；GetEnabledFields 必须与用户注册一致。
    for (const auto& 已注册 : 引擎->可选字段注册) {
        if (名 == 已注册) return true;
    }
    return false;
}

std::span<const std::string_view> 必建字段列表() { return 必建字段; }
std::span<const std::string_view> 可选字段列表() { return 可选字段; }

}  // namespace 迅捷搜::接口::数据库内部

