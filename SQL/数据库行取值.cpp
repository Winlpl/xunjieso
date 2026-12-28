// SQL/数据库行取值.cpp
#include "数据库行取值.h"

#include "常量数值.h"
#include "../工具/时间戳.h"
#include "../平台/平台.h"
#include "../算法/文本特征.h"
#include "../匹配/通配内核.h"
#include "../筛选器/文件筛选器.h"
#include "../索引/父目录子链.h"
#include "../存储/文件内容读取.h"
#include "../存储/文件读取限制.h"
#include "../存储/别名表.h"
#include "../存储/自定义字段.h"

#include <chrono>

namespace 迅捷搜::SQL {

namespace {

// 库内时间口径：1601 起秒（字段 5 字节，见 存储/字段表.cpp:23-25）
constexpr std::int64_t 秒数_1601到1970 = 11644473600LL;

constexpr std::int32_t 文件类型_目录 = 255;

}  // namespace

std::int32_t 数据库行取值::取父(std::int32_t ID) const noexcept {
    if (ID < 0) {
        return -1;
    }
    const std::int32_t 父 = m_库.取父索引(ID);
    // 父满足自引用即到顶（旧源盘符根/逻辑根均写自身；ID 0 是合法记录，不能按 <=0 判顶）
    if (父 < 0 || 父 == ID) {
        return -1;
    }
    return 父;
}

std::int32_t 数据库行取值::根ID() const noexcept {
    std::int32_t 当前 = m_ID;
    // 与 取父 同口径：自引用/负父即到顶；限制 512 层防坏行环。
    for (int 层 = 0; 层 < 512 && 当前 >= 0; ++层) {
        const std::int32_t 父 = m_库.取父索引(当前);
        if (父 < 0 || 父 == 当前) {
            return 当前;
        }
        当前 = 父;
    }
    return -1;
}

std::int64_t 数据库行取值::取整数分组键(列类型 列) const {
    switch (列) {
        case 列类型::父路径:
        case 列类型::父名称:
            // 旧源 rg_QiuZhi_QuZhengShuFenZuJian(4/6) = 原始父索引（vpkg_SQL字段.cpp:234-252）。
            // 父链到顶的 -1 键不在这里丢：聚合阶段允许父键为负（组文本按空串），
            // 否则盘符根行会从 GROUP BY ParentName/ParentPath 的结果里整行消失。
            return m_ID >= 0 ? m_库.取父索引(m_ID) : -1;
        case 列类型::文件名:
            return m_库.取文件名索引(m_ID);
        case 列类型::根目录:
            return 根ID();
        default:
            return 是否文本列(列) ? -1 : 取整数(列);
    }
}

const char* 数据库行取值::取整数分组键文本指针(std::int64_t 键, 列类型 列, bool 叶名) const {
    if (键 < 0 || 列 != 列类型::父路径 || !叶名) return nullptr;
    const std::int32_t ID = static_cast<std::int32_t>(键);
    if (m_库.取父索引(ID) < 0) return nullptr;   /* 盘根没有父索引，仍走完整路径字符串 */
    const std::int32_t 槽 = m_库.取文件名索引(ID);
    if (槽 < 0 || static_cast<std::size_t>(槽) >= m_名字池.成员数() ||
        !m_名字池.是否有效(static_cast<std::size_t>(槽))) {
        return nullptr;
    }
    return m_名字池.取文本(static_cast<std::size_t>(槽)).data();
}

std::string 数据库行取值::取整数分组键文本(std::int64_t 键, 列类型 列, bool 叶名) const {
    if (列 == 列类型::文件类型) {
        if (键 < 0 || 键 > 255 || m_筛选器 == nullptr) return {};
        return m_筛选器->取类型名称(static_cast<std::uint8_t>(键));
    }
    if (键 < 0) {
        // 文本列（文件名/父名称/父路径等）的负键是“无槽/父链到顶”，只能回空串。
        // 数值列（尤其 评分 可为负数）必须照常给十进制文本；否则宿主只能拿到空键，
        // 再退投影行又会把成员行当成组键（评分负分组显示成 28 那类错名）。
        if (SQL::是否文本列(列)) return {};
        return std::to_string(键);
    }
    const std::int32_t ID = static_cast<std::int32_t>(键);
    switch (列) {
        case 列类型::父路径: {
            /* 路径树只需要“父目录名”做节点标题；ParentPath 组键整数就是父目录行号。
               直接查名字池的槽，省掉 58 万组各走一遍父链拼完整路径（既慢又占内存）。
               根目录没有父索引，仍走完整路径，保证盘根/UNC 根部显示不丢前缀。 */
            if (叶名 && m_库.取父索引(ID) >= 0) {
                const std::int32_t 槽 = m_库.取文件名索引(ID);
                if (槽 < 0 || static_cast<std::size_t>(槽) >= m_名字池.成员数() ||
                    !m_名字池.是否有效(static_cast<std::size_t>(槽))) {
                    return {};
                }
                return std::string(m_名字池.取文本(static_cast<std::size_t>(槽)));
            }
            数据库行取值 父行(m_库, m_名字池, m_读取限制);
            父行.置ID(ID);
            return std::string(父行.文件路径());
        }
        case 列类型::父名称: {
            数据库行取值 父行(m_库, m_名字池, m_读取限制);
            父行.置ID(ID);
            return std::string(父行.取文本(列类型::文件名));
        }
        case 列类型::文件名: {
            // 文件名分组的键就是名字池槽号（取整数分组键 → 取文件名索引），这里不能再拿它当
            // 行 ID 查一次：双重间接会取到“槽号恰好等于该行 ID 的另一行”的名字，组名与组统计
            // 整列错位（GROUP BY FName / @分组:重名 的 63,879 项组显示成字符串资源 XML 名）。
            const std::size_t 槽 = static_cast<std::size_t>(键);
            if (槽 >= m_名字池.成员数() || !m_名字池.是否有效(槽)) {
                return {};
            }
            return std::string(m_名字池.取文本(槽));
        }
        case 列类型::根目录: {
            // 根目录键是根行 ID（不是名字池槽），仍按行 ID 查文件名。
            const std::int32_t 槽 = m_库.取文件名索引(ID);
            if (槽 < 0 || static_cast<std::size_t>(槽) >= m_名字池.成员数() ||
                !m_名字池.是否有效(static_cast<std::size_t>(槽))) {
                return {};
            }
            return std::string(m_名字池.取文本(static_cast<std::size_t>(槽)));
        }
        default:
            return std::to_string(键);
    }
}

std::string_view 数据库行取值::自身名() const {
    const std::int32_t 槽 = m_库.取文件名索引(m_ID);
    if (槽 < 0 || static_cast<std::size_t>(槽) >= m_名字池.成员数() ||
        !m_名字池.是否有效(static_cast<std::size_t>(槽))) {
        return std::string_view{};
    }
    return m_名字池.取文本(static_cast<std::size_t>(槽));
}

std::string_view 数据库行取值::扩展名() const {
    // 目录没有扩展名的说法（xunjieso.h：目录 Ext 恒为空）；带点的目录名
    // 例如 `t.A.T.u. - The Best_18808207` 不能切出 ` - The Best_18808207` 这种假后缀。
    if (取布尔(列类型::是否为目录)) {
        return {};
    }
    const std::string_view 名 = 自身名();
    const std::size_t 点 = 名.find_last_of('.');
    // 点在第 0 位（.gitignore 这类点开头的文件名）没有扩展名，与 xjs_db_GetFileExt 同口径。
    if (点 == std::string::npos || 点 == 0 || 点 + 1 >= 名.size()) {
        return {};
    }
    return std::string_view(名).substr(点 + 1);
}

std::string_view 数据库行取值::主文件名() const {
    const std::string_view 名 = 自身名();
    // 目录不切扩展名（点属于目录名）；文件才按最后一个 '.' 取主名。
    if (取布尔(列类型::是否为目录)) {
        return 名;
    }
    const std::size_t 点 = 名.find_last_of('.');
    if (点 == std::string::npos) {
        return 名;
    }
    return std::string_view(名).substr(0, 点);
}

void 数据库行取值::建立缓存() const {
    if (m_有缓存 && m_缓存ID == m_ID) {
        return;
    }
    const std::int32_t 父 = 取父(m_ID);
    bool 复用路径 = false;
    if (父 >= 0 && 父 == m_缓存父ID && !m_父路径.empty()) {
        // 同一父目录的兄弟行：m_父路径/m_父名称/m_根名称/m_层数 还是上一行留下的父侧值。
        复用路径 = true;
    } else if (父 >= 0 && 父 == m_缓存上一行ID && m_缓存上一行是目录 &&
               !m_缓存上一行路径.empty()) {
        // 上一行就是当前项的父目录：直接拿它已拼好的整路径，省掉整条父链回溯。
        m_父路径.assign(m_缓存上一行路径);
        m_父名称.assign(m_缓存上一行名);
        m_根名称.assign(m_缓存上一行根名称);
        m_层数 = m_缓存上一行层数 + 1;
        复用路径 = true;
    }
    if (!复用路径) {
        m_父路径.clear();
        m_父名称.clear();
        m_根名称.clear();
        m_层数 = 0;

        // 自底向上收集父链（近 → 远），再倒序拼路径。
        // 链只存名字池里的 string_view（名字池在整趟搜索期稳定），不逐层构造 std::string：
        // 4.7M 行 × 最多 512 层的临时 string 构造/析构是 Path LIKE 全表扫描的最大开销。
        std::int32_t 当前 = m_ID;
        std::string_view 链[512];
        int 深 = 0;
        while (深 < 512) {
            const std::int32_t 父项 = 取父(当前);
            if (父项 < 0) {
                break;
            }
            const std::int32_t 槽 = m_库.取文件名索引(父项);
            if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
                m_名字池.是否有效(static_cast<std::size_t>(槽))) {
                链[深] = m_名字池.取文本(static_cast<std::size_t>(槽));
            }
            if (深 == 0) {
                m_父名称.assign(链[0]);
            }
            ++深;
            当前 = 父项;
        }
        m_层数 = 深;
        if (深 > 0 && !链[深 - 1].empty()) {
            m_根名称.assign(链[深 - 1]);
        } else {
            m_根名称.assign(自身名());
        }
        // 倒序拼接：根\...\一级父
        for (int i = 深 - 1; i >= 0; --i) {
            if (链[i].empty()) {
                continue;
            }
            if (!m_父路径.empty() &&
                !迅捷搜::平台::是路径分隔符(std::string_view(m_父路径), m_父路径.back())) {
                m_父路径.push_back(迅捷搜::平台::路径分隔符());
            }
            m_父路径.append(链[i]);
        }
    }
    m_文件路径.assign(m_父路径);
    if (!m_文件路径.empty() &&
        !迅捷搜::平台::是路径分隔符(std::string_view(m_文件路径), m_文件路径.back())) {
        m_文件路径.push_back(迅捷搜::平台::路径分隔符());
    }
    m_文件路径.append(自身名());

    // 下一行可能复用：兄弟行复用 m_父路径，目录行缓存整路径给直接子项。
    m_缓存父ID = 父;
    m_缓存上一行ID = m_ID;
    m_缓存上一行是目录 = m_库.是否目录(m_ID);
    m_缓存上一行层数 = m_层数;
    m_缓存上一行名 = 自身名();
    if (m_缓存上一行是目录) {
        m_缓存上一行根名称.assign(m_根名称);
        m_缓存上一行路径.assign(m_文件路径);
    }

    m_缓存ID = m_ID;
    m_有缓存 = true;
}

const std::string &数据库行取值::父路径() const {
    建立缓存();
    return m_父路径;
}

const std::string &数据库行取值::文件路径() const {
    建立缓存();
    return m_文件路径;
}

const std::string &数据库行取值::父名称() const {
    if (m_有缓存 && m_缓存ID == m_ID) {
        return m_父名称;  // 已随整行缓存建好
    }
    // 只读直接父行名，不拼路径；与 建立缓存 的 链[0] 口径一致（无父/父槽无效为空）。
    const std::int32_t 父 = 取父(m_ID);
    std::string_view 名;
    if (父 >= 0) {
        const std::int32_t 槽 = m_库.取文件名索引(父);
        if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
            m_名字池.是否有效(static_cast<std::size_t>(槽))) {
            名 = m_名字池.取文本(static_cast<std::size_t>(槽));
        }
    }
    m_父名称.assign(名);
    return m_父名称;
}

const std::string &数据库行取值::根名称() const {
    if (m_有缓存 && m_缓存ID == m_ID) {
        return m_根名称;  // 上一列已经把整行缓存建好（读多列时零额外成本）
    }
    const std::int32_t 父 = 取父(m_ID);
    if (父 >= 0 && m_轻根名父ID == 父) {
        return m_轻根名;
    }
    // 只沿父链取最高祖先名（与 建立缓存 的 链[深-1] 口径逐行对齐）：
    // 不填 m_父路径/m_文件路径，也不碰 层数/相邻行目录缓存这些无关状态。
    std::string_view 最后名;
    std::int32_t 当前 = m_ID;
    int 深 = 0;
    while (深 < 512) {
        const std::int32_t 父项 = 取父(当前);
        if (父项 < 0) break;
        const std::int32_t 槽 = m_库.取文件名索引(父项);
        最后名 = {};
        if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
            m_名字池.是否有效(static_cast<std::size_t>(槽))) {
            最后名 = m_名字池.取文本(static_cast<std::size_t>(槽));
        }
        ++深;
        当前 = 父项;
    }
    const bool 有祖先名 = (深 > 0 && !最后名.empty());
    m_轻根名.assign(有祖先名 ? 最后名 : 自身名());
    // 仅「有非空祖先名」的结果只依赖父行、可跨兄弟行复用；根行/空名回落不缓存。
    m_轻根名父ID = (父 >= 0 && 有祖先名) ? 父 : -2;
    return m_轻根名;
}

std::int64_t 数据库行取值::层数() const {
    if (m_有缓存 && m_缓存ID == m_ID) {
        return m_层数;
    }
    const std::int32_t 父 = 取父(m_ID);
    if (父 < 0) {
        m_轻层数父ID = -2;
        m_轻层数 = 0;
        return 0;
    }
    if (m_轻层数父ID == 父) {
        return m_轻层数;
    }
    // 与 建立缓存 的 链[512] 上界一致，只数父链深度（不取名字、不拼串）。
    std::int32_t 当前 = m_ID;
    int 深 = 0;
    while (深 < 512) {
        const std::int32_t 父项 = 取父(当前);
        if (父项 < 0) break;
        ++深;
        当前 = 父项;
    }
    m_轻层数 = 深;
    m_轻层数父ID = 父;
    return 深;
}

void 数据库行取值::建立路径段缓存() const {
    if (m_路径段ID == m_ID && !m_路径段.empty()) {
        return;
    }
    m_路径段.clear();
    // 旧源 数据库_取路径数组 :5885：先自身，再逐级父目录；顺序是反的（由近到远）。
    std::int32_t 当前 = m_ID;
    int 层 = 0;
    while (当前 >= 0 && 层 < 512) {
        if (m_库.取有效行地址(当前) == nullptr) {
            break;
        }
        const std::int32_t 槽 = m_库.取文件名索引(当前);
        if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
            m_名字池.是否有效(static_cast<std::size_t>(槽))) {
            m_路径段.push_back(m_名字池.取文本(static_cast<std::size_t>(槽)));
        }
        const std::int32_t 父 = m_库.取父索引(当前);
        if (父 < 0 || 父 == 当前) {
            break;
        }
        当前 = 父;
        ++层;
    }
    m_路径段ID = m_ID;
}

void 数据库行取值::遍历文本(列类型 列,
                             const std::function<void(std::string_view)> &回调) const {
    if (列 == 列类型::任何父名称) {
        建立路径段缓存();
        for (const std::string_view 段 : m_路径段) {
            回调(段);
        }
        return;
    }
    回调(取文本(列));
}

const 存储::自定义字段集::字段 *数据库行取值::取自定义字段(列类型 列) const noexcept {
    if (!是自定义列(列) || m_自定义字段 == nullptr) return nullptr;
    const 存储::自定义字段集::字段 *字段 = m_自定义字段->按代号找(自定义列代号(列));
    if (字段 == nullptr) return nullptr;
    return 字段;
}

bool 数据库行取值::取布尔(列类型 列) const {
    if (是自定义列(列)) {
        const auto *字段 = 取自定义字段(列);
        if (字段 == nullptr) return false;
        bool 值 = false;
        if (字段->类型 == 存储::字段类型_布尔) {
            return 字段->取布尔值(m_ID, 值) ? 值 : false;
        }
        if (!字段->有值(m_ID)) return false;
        if (字段->类型 == 存储::字段类型_整数 || 字段->类型 == 存储::字段类型_日期 ||
            字段->类型 == 存储::字段类型_时间) {
            std::int32_t 整数 = 0;
            return 字段->取整数值(m_ID, 整数) && 整数 != 0;
        }
        if (字段->类型 == 存储::字段类型_长整数 || 字段->类型 == 存储::字段类型_日期时间) {
            std::int64_t 长整数 = 0;
            return 字段->取长整数值(m_ID, 长整数) && 长整数 != 0;
        }
        if (字段->类型 == 存储::字段类型_单精度) {
            float 浮 = 0.0f;
            return 字段->取单精度值(m_ID, 浮) && 浮 != 0.0f;
        }
        if (字段->类型 == 存储::字段类型_双精度) {
            double 浮 = 0.0;
            return 字段->取双精度值(m_ID, 浮) && 浮 != 0.0;
        }
        return false;
    }
    switch (列) {
        case 列类型::是否为目录:
            return m_库.是否目录(m_ID);
        default:
            return false;
    }
}

bool 数据库行取值::是空值(列类型 列) const {
    if (!是自定义列(列)) return false;
    const auto *字段 = 取自定义字段(列);
    return 字段 == nullptr || !字段->有值(m_ID);
}

double 数据库行取值::取浮点(列类型 列) const {
    if (是自定义列(列)) {
        const auto *字段 = 取自定义字段(列);
        if (字段 == nullptr || !字段->有值(m_ID)) return 0.0;
        if (字段->类型 == 存储::字段类型_单精度) {
            float 值 = 0.0f;
            return 字段->取单精度值(m_ID, 值) ? static_cast<double>(值) : 0.0;
        }
        if (字段->类型 == 存储::字段类型_双精度) {
            double 值 = 0.0;
            return 字段->取双精度值(m_ID, 值) ? 值 : 0.0;
        }
    }
    return static_cast<double>(取整数(列));
}

std::int64_t 数据库行取值::取整数(列类型 列) const {
    if (是自定义列(列)) {
        const auto *字段 = 取自定义字段(列);
        if (字段 == nullptr || !字段->有值(m_ID)) return 0;
        switch (字段->类型) {
            case 存储::字段类型_布尔: {
                bool 值 = false;
                return 字段->取布尔值(m_ID, 值) ? (值 ? 1 : 0) : 0;
            }
            case 存储::字段类型_整数:
            case 存储::字段类型_日期:
            case 存储::字段类型_时间: {
                std::int32_t 值 = 0;
                return 字段->取整数值(m_ID, 值) ? 值 : 0;
            }
            case 存储::字段类型_长整数:
            case 存储::字段类型_日期时间: {
                std::int64_t 值 = 0;
                return 字段->取长整数值(m_ID, 值) ? 值 : 0;
            }
            case 存储::字段类型_单精度: {
                float 值 = 0.0f;
                return 字段->取单精度值(m_ID, 值) ? 双精度饱和转整数(static_cast<double>(值)) : 0;
            }
            case 存储::字段类型_双精度: {
                double 值 = 0.0;
                return 字段->取双精度值(m_ID, 值) ? 双精度饱和转整数(值) : 0;
            }
            default:
                return 0;
        }
    }
    switch (列) {
        case 列类型::是否为目录:
            return m_库.是否目录(m_ID) ? 1 : 0;
        case 列类型::文件类型:
            return m_库.取文件类型(m_ID);
        case 列类型::文件大小:
            return m_库.取文件大小(m_ID);   // 缓存偏移直读，避免每行 读字段(名) 字符串哈希查表
        case 列类型::文件评分:
            return m_库.取文件评分(m_ID);
        case 列类型::文件属性:
            return m_库.取文件属性(m_ID);
        case 列类型::ID:
            return m_ID;
        case 列类型::父目录ID:
            return m_库.取父索引(m_ID);
        case 列类型::文件编号:
            return m_库.取文件编号(m_ID);
        case 列类型::层数:
            return 层数();
        case 列类型::修改时间:
        case 列类型::创建时间:
        case 列类型::访问时间:
            // 旧源 rg_QiuZhi_QuShuZiLieZhi(8/9/10) = 库内原始 1601 秒（vpkg_SQL字段.cpp:536-546），
            // 不做 1970 换算——SUM/AVG/GROUP BY 键/DISTINCT 键/排序键全部按原始值。
            return 取时间原始秒(列);
        case 列类型::子树文件数:
        case 列类型::子树目录数:
        case 列类型::子树条目数:
        case 列类型::直接子文件数:
        case 列类型::直接子目录数:
            return 统计子项(列);
        default:
            return 0;
    }
}

std::int64_t 数据库行取值::统计子项(列类型 列) const {
    // 旧源 数据库:6799-6893 `数据库_统计子项数量`：0=子树文件,
    // 1=子树目录, 2=子树条目, 3=直接文件, 4=直接目录；非目录/无子链返回 0。
    if (m_子链 == nullptr || !m_库.是否目录(m_ID)) {
        return 0;
    }
    int 模式 = 0;
    switch (列) {
        case 列类型::子树文件数: 模式 = 0; break;
        case 列类型::子树目录数: 模式 = 1; break;
        case 列类型::子树条目数: 模式 = 2; break;
        case 列类型::直接子文件数: 模式 = 3; break;
        case 列类型::直接子目录数: 模式 = 4; break;
        default: return 0;
    }
    return 统计子项_遍历(m_ID, 模式, 0);
}

std::int64_t 数据库行取值::统计子项_遍历(std::int32_t 目录ID, int 统计模式,
                                           int 递归深度) const {
    if (递归深度 > 500) {
        return 0;  // 与旧源 :6835 同口径：坏链/成环封顶
    }
    std::int64_t 计数 = 0;
    std::size_t 走链步数 = 0;
    const std::size_t 走链上限 = m_库.槽数() + 1;  // 旧源 :6841
    std::int32_t 子ID = m_子链->取首子ID(目录ID);
    while (子ID != -1 && 走链步数 < 走链上限) {
        ++走链步数;
        // 僵尸链：行已释放/父索引不再是本目录时只跳过（读锁下不可摘链，旧源 :6855）
        if (m_库.取有效行地址(子ID) == nullptr || m_库.取父索引(子ID) != 目录ID) {
            子ID = m_子链->取下一兄弟(子ID);
            continue;
        }
        const bool 是目录 = m_库.是否目录(子ID);
        if (是目录) {
            // 统计模式 1/2/4 计目录，0/3 不计（旧源注释 :6869）
            if (统计模式 == 1 || 统计模式 == 2 || 统计模式 == 4) {
                计数 += 1;
            }
            if (统计模式 <= 2) {
                计数 += 统计子项_遍历(子ID, 统计模式, 递归深度 + 1);
            }
        } else if (统计模式 != 1 && 统计模式 != 4) {
            计数 += 1;
        }
        子ID = m_子链->取下一兄弟(子ID);
    }
    return 计数;
}

std::int64_t 数据库行取值::取时间毫秒(列类型 列) const {
    if (是自定义列(列)) {
        const auto *字段 = 取自定义字段(列);
        if (字段 == nullptr || !字段->有值(m_ID)) return 0;
        const std::int32_t 类型 = 自定义列类型值(列);
        if (类型 == 存储::字段类型_时间) {
            std::int32_t 值 = 0;
            return 字段->取整数值(m_ID, 值) ? 值 : 0;
        }
        if (类型 == 存储::字段类型_日期) {
            std::int32_t 值 = 0;
            return 字段->取整数值(m_ID, 值)
                       ? static_cast<std::int64_t>(值) * 86400000LL
                       : 0;
        }
        std::int64_t 值 = 0;
        return 字段->取长整数值(m_ID, 值) ? 值 : 0;
    }
    // P0-17：旧源 数据转换:34 / SQL查询后处理:519 数据库时间戳到毫秒 —— 13 位 Unix 毫秒。
    // 0 保持 0（无时间），与旧实现一致。缓存偏移直读，避免每行 读字段(名) 字符串哈希查表。
    const std::int64_t 值 = 取时间原始秒(列);
    if (值 <= 0) {
        return 0;
    }
    return 工具::数据库时间戳到毫秒(值);
}

std::int64_t 数据库行取值::取时间原始秒(列类型 列) const {
    if (是自定义列(列)) {
        const std::int64_t 秒 = 取时间秒(列);
        const bool 空 = 是空值(列);
        return 空 ? 0 : 秒 + 秒数_1601到1970;
    }
    // 缓存偏移直读（同 取整数 口径）：旧实现走 读字段(名) 每行做字符串哈希查表，
    // 是 SQL 逐行扫描（如 ModTime 范围每行两次）的主要常数开销。返回值与 读字段 逐列一致。
    switch (列) {
        case 列类型::创建时间:
            return m_库.取创建时间(m_ID);
        case 列类型::访问时间:
            return m_库.取访问时间(m_ID);
        default:
            return m_库.取修改时间(m_ID);
    }
}

std::int64_t 数据库行取值::取时间秒(列类型 列) const {
    if (是自定义列(列)) {
        const auto *字段 = 取自定义字段(列);
        if (字段 == nullptr || !字段->有值(m_ID)) return 0;
        const std::int32_t 类型 = 自定义列类型值(列);
        if (类型 == 存储::字段类型_日期) {
            std::int32_t 值 = 0;
            return 字段->取整数值(m_ID, 值) ? static_cast<std::int64_t>(值) * 86400LL : 0;
        }
        if (类型 == 存储::字段类型_时间) {
            std::int32_t 值 = 0;
            return 字段->取整数值(m_ID, 值) ? static_cast<std::int64_t>(值) / 1000LL : 0;
        }
        std::int64_t 值 = 0;
        if (!字段->取长整数值(m_ID, 值)) return 0;
        // 负毫秒必须向下取整到秒：-500ms 属于 1969-12-31 23:59:59，截断到 0 会错一秒。
        return 值 / 1000LL - ((值 % 1000LL) < 0 ? 1 : 0);
    }
    const std::int64_t 值 = 取时间原始秒(列);
    // 0 = 未填时间；减偏移会变负数，按 0 返回更稳（旧源 0 表示无时间）
    if (值 <= 0) {
        return 0;
    }
    return 值 - 秒数_1601到1970;
}

bool 数据库行取值::路径组件是否匹配(列类型 列, std::string_view 模式,
                                  std::uint32_t 掩码) const {
    // AnyParent 是「自身名 + 父链名」的多值列，旧源 :833-891 逐段比较；
    // 这里逐段跑同一个通配模式，不再只看父侧。
    if (列 == 列类型::任何父名称) {
        建立路径段缓存();
        for (const std::string_view 段 : m_路径段) {
            if (迅捷搜::匹配::通配是否匹配(段, 模式, 掩码)) {
                return true;
            }
        }
        return false;
    }
    const std::int32_t 父 = 取父(m_ID);
    bool 父段命中 = false;
    if (父 >= 0) {
        if (m_有组件缓存 && m_缓存组件父ID == 父 && m_缓存组件模式 == 模式 &&
            m_缓存组件掩码 == 掩码) {
            父段命中 = m_缓存组件父命中;
        } else {
            std::int32_t 当前 = 父;
            int 层 = 0;
            while (当前 >= 0 && 层 < 512) {
                const std::int32_t 槽 = m_库.取文件名索引(当前);
                if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
                    m_名字池.是否有效(static_cast<std::size_t>(槽))) {
                    if (迅捷搜::匹配::通配是否匹配(
                            m_名字池.取文本(static_cast<std::size_t>(槽)), 模式, 掩码)) {
                        父段命中 = true;
                        break;
                    }
                }
                当前 = 取父(当前);
                ++层;
            }
            m_缓存组件父ID = 父;
            m_缓存组件模式.assign(模式);
            m_缓存组件掩码 = 掩码;
            m_缓存组件父命中 = 父段命中;
            m_有组件缓存 = true;
        }
    }
    if (列 != 列类型::文件路径) {
        return 父段命中;  // ParentPath / AnyParent：只看父侧段
    }
    if (父段命中) {
        return true;
    }
    const std::int32_t 槽 = m_库.取文件名索引(m_ID);
    if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
        m_名字池.是否有效(static_cast<std::size_t>(槽))) {
        return 迅捷搜::匹配::通配是否匹配(m_名字池.取文本(static_cast<std::size_t>(槽)),
                                         模式, 掩码);
    }
    return false;
}

std::uint64_t 数据库行取值::取文本特征(列类型 列, bool 不区分大小写) const {
    (void)不区分大小写;  // 名字池的文本特征64 字母位大小写合一
    if (列 == 列类型::文件类型) {
        const std::string_view 名称 = 取文本(列);
        return 名称.empty() ? 0 : 算法::从文本创建(名称);
    }
    if (列 == 列类型::文件名) {
        // FName LIKE 预筛：直接取名字池槽建槽时算好的特征，免逐字节通配匹配。
        const std::int32_t 槽 = m_库.取文件名索引(m_ID);
        if (槽 < 0) return 0;
        return m_名字池.取特征(static_cast<std::size_t>(槽));
    }
    if (列 == 列类型::任何父名称) {
        建立路径段缓存();
        std::uint64_t 特征 = 0;
        for (const std::string_view 段 : m_路径段) {
            特征 |= 算法::从文本创建(段);
        }
        return 特征;
    }
    if (列 != 列类型::文件路径 && 列 != 列类型::父路径) {
        return ~std::uint64_t{0};
    }
    const std::int32_t 父 = 取父(m_ID);
    std::uint64_t 特征 = 0;
    if (父 >= 0) {
        if (m_有父路径特征 && m_缓存特征父ID == 父) {
            特征 = m_缓存父路径特征;
        } else {
            // 种子 = 路径里"不在任何名字槽内"的字符：盘符冒号 + 两种分隔符。
            // 漏掉 '/' 会让 POSIX 路径的 Path/ParentPath LIKE 必要条件预筛误判不命中。
            特征 = 算法::从文本创建(":\\/");
            std::int32_t 当前 = 父;
            int 层 = 0;
            while (当前 >= 0 && 层 < 512) {
                const std::int32_t 槽 = m_库.取文件名索引(当前);
                if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
                    m_名字池.是否有效(static_cast<std::size_t>(槽))) {
                    特征 |= m_名字池.取特征(static_cast<std::size_t>(槽));
                }
                当前 = 取父(当前);
                ++层;
            }
            m_缓存特征父ID = 父;
            m_缓存父路径特征 = 特征;
            m_有父路径特征 = true;
        }
    }
    if (列 == 列类型::文件路径) {
        const std::int32_t 槽 = m_库.取文件名索引(m_ID);
        if (槽 >= 0 && static_cast<std::size_t>(槽) < m_名字池.成员数() &&
            m_名字池.是否有效(static_cast<std::size_t>(槽))) {
            特征 |= m_名字池.取特征(static_cast<std::size_t>(槽));
        }
    }
    return 特征;
}

std::string_view 数据库行取值::取文本(列类型 列) const {
    if (是自定义列(列)) {
        if (自定义列类型值(列) != 存储::字段类型_字符串) return {};
        const auto *字段 = 取自定义字段(列);
        if (字段 == nullptr) return {};
        const char *数据 = nullptr;
        int 长度 = 0;
        if (!字段->取字符串值(m_ID, 数据, 长度) || 数据 == nullptr) return {};
        return std::string_view(数据, static_cast<std::size_t>(长度));
    }
    switch (列) {
        case 列类型::文件类型: {
            if (m_筛选器 == nullptr) {
                return {};
            }
            const std::uint8_t 类型 = static_cast<std::uint8_t>(m_库.取文件类型(m_ID));
            if (!m_文件类型名缓存) {
                m_文件类型名缓存 = std::make_unique<类型名称缓存>();
            }
            const std::uint64_t 修订 = m_筛选器->修订号();
            if (修订 != m_文件类型名缓存->修订号) {
                m_筛选器->复制类型名称表(m_文件类型名缓存->表);
                m_文件类型名缓存->修订号 = 修订;
            }
            return m_文件类型名缓存->表[类型];
        }
        case 列类型::文件名:
            return 自身名();
        case 列类型::主文件名:
            return 主文件名();
        case 列类型::扩展名:
            return 扩展名();
        case 列类型::父名称:
            return 父名称();
        case 列类型::父路径:
            return 父路径();
        case 列类型::文件路径:
            return 文件路径();
        case 列类型::根目录:
            return 根名称();
        case 列类型::任何父名称:
            // 旧源 SQL字段:844-910 求值_取文本列视图 没有 AnyParent 分支：
            // 它是多值条件列（谓词按自身名+父链逐段比较），SELECT 投影输出为空。
            return {};
        case 列类型::文件内容:
            if (m_读取限制 == nullptr) {
                return {};
            }
            if (!m_内容缓存有效 || m_内容缓存ID != m_ID) {
                m_文件内容.clear();
                const int 动作 = (m_内容动作ID == m_ID) ? m_内容动作 : 0;
                if (动作 == 1 || 动作 == 3) {
                    // 禁止读取/无条件命中都不读盘；强制命中由谓词求值层在叶子短路，这里清空供投影使用。
                } else {
                    const bool 触发结果回调 =
                        m_内容读取结果回调 && m_内容谓词判定ID == m_ID;
                    std::string 读取路径;
                    std::chrono::steady_clock::time_point 开始;
                    if (触发结果回调) {
                        读取路径.assign(文件路径());
                        开始 = std::chrono::steady_clock::now();
                    }
                    存储::内容读取状态 状态 = 存储::内容读取状态::成功;
                    const bool 读取成功 = 存储::取文件内容(
                        m_库, m_名字池, *m_读取限制, m_ID, m_文件内容, m_取消, 动作 == 2, &状态);
                    if (触发结果回调) {
                        const auto 耗时 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::now() - 开始)
                                               .count();
                        m_内容读取结果回调(
                            m_ID, 读取路径, static_cast<int>(状态),
                            读取成功 ? static_cast<std::int64_t>(m_文件内容.size()) : 0,
                            static_cast<std::int64_t>(耗时));
                    }
                }
                m_内容缓存ID = m_ID;
                m_内容缓存有效 = true;
            }
            return m_文件内容;
        case 列类型::文件属性: {
            // P0-11：Fattr 是**文本列**（旧源 SQL字段:480 缓冲槽位 2 / :893 数据库_取文件属性视图），
            // 值为压缩属性位的字母视图（数据库类型:74-160 复制属性文本）。
            const std::int64_t 属性 = m_库.取文件属性(m_ID);  // 缓存偏移直读，免每行字符串哈希查表
            if (m_属性文本ID != m_ID || m_属性文本值 != 属性) {
                m_属性文本.clear();
                // 顺序照旧源 文件属性压缩表 A/S/H/R/D/I/O/T/P/C/E/V/N/U/L/G
                static constexpr struct {
                    std::uint16_t 位;
                    char 字母;
                } 表[] = {
                    {0x0001, 'A'}, {0x0002, 'S'}, {0x0004, 'H'}, {0x0008, 'R'},
                    {0x0010, 'D'}, {0x0020, 'I'}, {0x0040, 'O'}, {0x0080, 'T'},
                    {0x0100, 'P'}, {0x0200, 'C'}, {0x0400, 'E'}, {0x0800, 'V'},
                    {0x1000, 'N'}, {0x2000, 'U'}, {0x4000, 'L'}, {0x8000, 'G'},
                };
                const std::uint16_t 压缩 = static_cast<std::uint16_t>(属性 & 0xFFFF);
                for (const auto &项 : 表) {
                    if ((压缩 & 项.位) != 0) {
                        m_属性文本.push_back(项.字母);
                    }
                }
                m_属性文本ID = m_ID;
                m_属性文本值 = 属性;
            }
            return m_属性文本;
        }
        // 别名：ID → 名字池槽（旧源 数据库_取别名索引）；无别名表/无别名返回空。
        case 列类型::别名: {
            if (m_别名表 == nullptr) return {};
            std::int32_t 槽 = -1;
            if (!m_别名表->取(m_ID, 槽) || 槽 < 0 ||
                static_cast<std::size_t>(槽) >= m_名字池.成员数() ||
                !m_名字池.是否有效(static_cast<std::size_t>(槽))) {
                return {};
            }
            return m_名字池.取文本(static_cast<std::size_t>(槽));
        }
        default:
            return {};
    }
}

int 数据库行取值::文件内容读取动作() const {
    // 标记本行确实走了“内容条件”求值路径；没有前回调时也要标记，供 AFTER_READ_CONTENT 使用。
    m_内容谓词判定ID = m_ID;
    if (!m_内容读取回调) {
        return 0;
    }
    if (m_内容动作ID == m_ID) {
        return m_内容动作;
    }
    const std::string &完整路径 = 文件路径();
    const std::int64_t 大小 = m_库.取文件大小(m_ID);
    int 动作 = m_内容读取回调(m_ID, 完整路径, 大小);
    if (动作 < 0 || 动作 > 3) {
        动作 = 0;
    }
    m_内容动作ID = m_ID;
    m_内容动作 = 动作;
    return 动作;
}

}  // namespace 迅捷搜::SQL
