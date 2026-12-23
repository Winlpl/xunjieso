// 别名/路径别名匹配器.cpp
// 旧源 别名：路径按分隔符拆段，首段字面量做锚点哈希；匹配从文件自身向父目录
// 逐段推进，? 只吃一个字符，* 在本段内吃任意字符（不跨目录）。
#include "路径别名匹配器.h"

#include "../存储/名字池.h"
#include "../存储/数据库内存.h"
#include "../匹配/匹配掩码.h"
#include "../匹配/通配内核.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <utility>

namespace 迅捷搜::别名 {
namespace {

constexpr std::uint32_t 路径别名掩码 =
    迅捷搜::匹配::掩码_问号 | 迅捷搜::匹配::掩码_星号;

bool 是路径分隔符(char c) noexcept { return c == '\\' || c == '/'; }

bool 段含通配(std::string_view 段) noexcept {
    for (char c : 段) {
        if (c == '*' || c == '?') return true;
    }
    return false;
}

std::uint64_t 段哈希(std::string_view 段) noexcept {
    // FNV-1a；只折 ASCII 大小写，与 通配内核 的路径口径一致。
    std::uint64_t 值 = 1469598103934665603ULL;
    for (char c : 段) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        const std::uint8_t 字节 = static_cast<std::uint8_t>(c);
        值 ^= 字节;
        值 *= 1099511628211ULL;
    }
    return 值;
}

std::uint64_t 锚点键(std::string_view 段, int 深度) noexcept {
    return (段哈希(段) << 8) | static_cast<std::uint64_t>(深度 & 0xFF);
}

std::uint64_t 长度位(std::size_t 长度) noexcept {
    return 1ULL << (长度 & 63U);
}

}  // namespace

void 路径别名匹配器::清空() {
    m_条目.clear();
    m_锚点表.clear();
    m_兜底条目.clear();
    m_层0长度位图 = 0;
    m_深层长度位图 = 0;
    m_最大锚深度 = 0;
}

void 路径别名匹配器::重建(const std::map<std::string, std::string>& 配置) {
    清空();
    if (配置.empty()) return;

    m_条目.reserve(配置.size());
    for (const auto& [模式, 别名] : 配置) {
        if (模式.empty() || 别名.empty()) continue;

        条目 项;
        项.模式 = 模式;
        项.别名 = 别名;
        项.段表.reserve(模式.size() / 4 + 2);

        std::size_t 起点 = 0;
        for (std::size_t i = 0; i <= 模式.size(); ++i) {
            if (i == 模式.size() || 是路径分隔符(模式[i])) {
                if (i > 起点) {
                    路径段 段;
                    段.起点 = 起点;
                    段.长度 = i - 起点;
                    段.通配 = 段含通配(模式.substr(起点, 段.长度));
                    项.含通配 = 项.含通配 || 段.通配;
                    if (!段.通配) ++项.字面段数;
                    项.段表.push_back(段);
                }
                起点 = i + 1;
            }
        }
        if (项.段表.empty()) continue;
        m_条目.push_back(std::move(项));
    }

    // 精确路径优先，其次字面段更多、模式更长：同一条路径被多条规则命中时，
    // 不让一条泛通配规则盖掉用户写的完整路径。
    std::stable_sort(m_条目.begin(), m_条目.end(), [](const 条目& 甲, const 条目& 乙) {
        if (甲.含通配 != 乙.含通配) return !甲.含通配;
        if (甲.字面段数 != 乙.字面段数) return 甲.字面段数 > 乙.字面段数;
        return 甲.模式.size() > 乙.模式.size();
    });

    建索引();
}

void 路径别名匹配器::建索引() {
    m_锚点表.clear();
    m_兜底条目.clear();
    m_层0长度位图 = 0;
    m_深层长度位图 = 0;
    m_最大锚深度 = 0;
    if (m_条目.empty()) return;

    m_锚点表.reserve(m_条目.size() * 2);
    m_兜底条目.reserve(m_条目.size());

    // 同键链：头保持最先插入的高优先级条目，后续低优先级条目追加到链尾。
    // 用尾游标 map 记录每个键的尾节点，建索引复杂度从 O(n²) 降为 O(n)。
    std::unordered_map<std::uint64_t, std::int32_t> 同键尾;
    同键尾.reserve(m_锚点表.bucket_count());
    for (std::size_t i = 0; i < m_条目.size(); ++i) {
        条目& 项 = m_条目[i];
        const std::size_t 段数 = 项.段表.size();
        项.锚深度 = -1;
        项.下一同键 = -1;

        // 从文件自身（段表尾）向父目录寻找第一个纯字面段。
        for (std::size_t 倒 = 0; 倒 < 段数; ++倒) {
            const 路径段& 段 = 项.段表[段数 - 1 - 倒];
            if (段.通配) continue;
            项.锚深度 = static_cast<int>(倒);
            break;
        }

        if (项.锚深度 < 0 || 项.锚深度 > 255) {
            项.锚深度 = -1;
            m_兜底条目.push_back(static_cast<std::int32_t>(i));
            continue;
        }

        const 路径段& 锚段 = 项.段表[段数 - 1 - static_cast<std::size_t>(项.锚深度)];
        const std::uint64_t 键 = 锚点键(项.模式.substr(锚段.起点, 锚段.长度), 项.锚深度);
        auto 插入 = m_锚点表.emplace(键, static_cast<std::int32_t>(i));
        if (插入.second) {
            同键尾.emplace(键, static_cast<std::int32_t>(i));
        } else {
            // m_条目 已按优先级从高到低排序：同键链头保持最先插入的高优先级条目，
            // 后续低优先级条目追加到链尾，探测才按优先级从高到低尝试。
            // 同键尾 与 锚点表 同步插入：命中重复键时尾节点必然已存在。
            const std::int32_t 尾 = 同键尾.at(键);
            m_条目[static_cast<std::size_t>(尾)].下一同键 = static_cast<std::int32_t>(i);
            同键尾[键] = static_cast<std::int32_t>(i);
        }

        if (项.锚深度 == 0) {
            m_层0长度位图 |= 长度位(锚段.长度);
        } else {
            m_深层长度位图 |= 长度位(锚段.长度);
            if (项.锚深度 > m_最大锚深度) m_最大锚深度 = 项.锚深度;
        }
    }
}

bool 路径别名匹配器::路径是否匹配(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                                    std::int32_t 文件ID, const 条目& 项) const {
    if (文件ID < 0) return false;

    std::int32_t 当前 = 文件ID;
    for (std::size_t 倒 = 项.段表.size(); 倒-- > 0;) {
        const 路径段& 段 = 项.段表[倒];
        const std::int32_t 名槽 = 数据库.取文件名索引(当前);
        if (名槽 < 0) return false;
        const std::string_view 名称 =
            文件名池.取文本(static_cast<std::size_t>(名槽));
        const std::string_view 模式段 = 项.模式.substr(段.起点, 段.长度);

        if (段.通配) {
            if (!迅捷搜::匹配::通配是否匹配(名称, 模式段, 路径别名掩码)) return false;
        } else {
            if (名称.size() != 段.长度) return false;
            if (!迅捷搜::匹配::通配内核_整串相同忽略大小写(名称, 模式段)) return false;
        }

        if (倒 == 0) return true;
        const std::int32_t 父 = 数据库.取父索引(当前);
        if (父 < 0 || 父 == 当前) return false;  // 根哨兵 / 损坏自指
        当前 = 父;
    }
    return false;
}

const 路径别名匹配器::条目* 路径别名匹配器::找条目(const 存储::数据库内存& 数据库,
                                                       const 存储::名字池& 文件名池,
                                                       std::int32_t 文件ID) const {
    if (m_条目.empty() || 文件ID < 0) {
        return nullptr;
    }
    if (数据库.取有效行地址(文件ID) == nullptr) return nullptr;

    const std::int32_t 名槽 = 数据库.取文件名索引(文件ID);
    if (名槽 < 0) return nullptr;
    const std::string_view 名称 =
        文件名池.取文本(static_cast<std::size_t>(名槽));

    auto 探测 = [&](std::string_view 锚名, int 深度) -> const 条目* {
        const std::uint64_t 键 = 锚点键(锚名, 深度);
        const auto 命中 = m_锚点表.find(键);
        if (命中 == m_锚点表.end()) return nullptr;
        for (std::int32_t i = 命中->second; i >= 0;
             i = m_条目[static_cast<std::size_t>(i)].下一同键) {
            const 条目& 项 = m_条目[static_cast<std::size_t>(i)];
            if (路径是否匹配(数据库, 文件名池, 文件ID, 项)) return &项;
        }
        return nullptr;
    };

    // 零层锚点：绝大多数规则锚在文件名自身，一次哈希即可。
    if ((m_层0长度位图 & 长度位(名称.size())) != 0) {
        if (const 条目* 项 = 探测(名称, 0); 项 != nullptr) return 项;
    }

    // 深层锚点：文件自身全是通配符时，向父目录找第一个字面段。
    std::int32_t 当前 = 文件ID;
    for (int 深度 = 1; 深度 <= m_最大锚深度; ++深度) {
        const std::int32_t 父 = 数据库.取父索引(当前);
        if (父 < 0 || 父 == 当前) break;
        当前 = 父;
        const std::int32_t 名槽2 = 数据库.取文件名索引(当前);
        if (名槽2 < 0) break;
        const std::string_view 锚名 =
            文件名池.取文本(static_cast<std::size_t>(名槽2));
        if ((m_深层长度位图 & 长度位(锚名.size())) == 0) continue;
        if (const 条目* 项 = 探测(锚名, 深度); 项 != nullptr) return 项;
    }

    for (std::int32_t i : m_兜底条目) {
        const 条目& 项 = m_条目[static_cast<std::size_t>(i)];
        if (路径是否匹配(数据库, 文件名池, 文件ID, 项)) return &项;
    }
    return nullptr;
}

bool 路径别名匹配器::取别名(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                             std::int32_t 文件ID, std::string_view& 别名) const {
    const 条目* 项 = 找条目(数据库, 文件名池, 文件ID);
    if (项 == nullptr) return false;
    别名 = 项->别名;
    return !别名.empty();
}

bool 路径别名匹配器::是否命中(const 存储::数据库内存& 数据库, const 存储::名字池& 文件名池,
                               std::int32_t 文件ID) const {
    std::string_view 别名;
    return 取别名(数据库, 文件名池, 文件ID, 别名);
}

}  // namespace 迅捷搜::别名
