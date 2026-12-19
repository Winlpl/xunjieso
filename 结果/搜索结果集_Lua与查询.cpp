// 结果/搜索结果集_Lua与查询.cpp
// 从 搜索结果集.cpp 拆出：Lua 统计列、结果数组读取、排序状态。
#include "搜索结果集.h"

#include "排序类型.h"
#include "../平台/内存.h"

#include <algorithm>

namespace 迅捷搜::结果 {

int 搜索结果集::Lua_建输出列(std::string_view 主键, std::int32_t 列类型, std::size_t 槽数) {
    // G-9：原版 主键长度==0 → -1（建列失败），空名不是合法列名。
    std::lock_guard<std::mutex> 锁(m_互斥锁);  // 建列/补容量动结构，与统计列_清空、宿主读列互斥
    return m_Lua统计列.建列(主键, 列类型, 槽数);
}

int 搜索结果集::Lua_取列类型(int 列索引) const { return m_Lua统计列.取列类型(列索引); }

bool 搜索结果集::Lua_置统计值(int 列索引, std::int64_t ID, std::int64_t 统计值) {
    return m_Lua统计列.置统计值(列索引, ID, 统计值);
}

bool 搜索结果集::Lua_取统计值(int 列索引, std::int64_t ID, std::int64_t &统计值) const {
    return m_Lua统计列.取统计值(列索引, ID, 统计值);
}

bool 搜索结果集::Lua_加统计值(int 列索引, std::int64_t ID, std::int64_t 增量, std::int64_t &新值) {
    return m_Lua统计列.加统计值(列索引, ID, 增量, 新值);
}

int 搜索结果集::Lua_取列索引(std::string_view 列名) const { return m_Lua统计列.取主键索引(列名); }

bool 搜索结果集::Lua_是否列写过(std::string_view 列名, std::int64_t ID) const {
    const int 索引 = m_Lua统计列.取主键索引(列名);
    if (索引 == -1) {
        return false;
    }
    std::int64_t 值 = 0;
    return m_Lua统计列.取统计值(索引, ID, 值);
}

void 搜索结果集::Lua_清空统计列() {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_Lua统计列.清空();
    m_LUA排序列名.clear();
    m_LUA排序升序 = false;
    Lua_是否列排序 = false;
}

// ---------------------------------------------------------------------------
// 7-7 Lua_按列排序（旧源 src/搜索结果:5471-5558）
// ---------------------------------------------------------------------------
bool 搜索结果集::Lua_按列排序(std::string_view 列名, bool 从小到大,
                              const Lua列排序平局键 &取平局键) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    const int 列索引 = m_Lua统计列.取主键索引(列名);  // 现解析：脚本动态建列，索引每轮重查
    if (列索引 == -1) {
        return false;  // 本轮没建这列：保持原序，不拿上一轮旧索引硬排
    }
    if (m_数组.empty()) {
        return false;
    }

    const std::size_t 行数 = m_数组.size();
    std::vector<std::int64_t> 值数组(行数, 0);
    for (std::size_t 行 = 0; 行 < 行数; ++行) {
        std::int64_t 值 = 0;
        m_Lua统计列.取统计值(列索引, m_数组[行], 值);  // 假=这行没写过，值保持 0
        值数组[行] = 值;
    }

    std::vector<std::uint64_t> 平局键(行数, 0);
    if (取平局键) {
        for (std::size_t 行 = 0; 行 < 行数; ++行) {
            平局键[行] = 取平局键(m_数组[行]);
        }
    }

    std::vector<std::int32_t> 排序后(行数);
    std::vector<std::size_t> 下标(行数);
    for (std::size_t 行 = 0; 行 < 行数; ++行) {
        下标[行] = 行;
    }
    std::stable_sort(下标.begin(), 下标.end(), [&](std::size_t 左, std::size_t 右) {
        if (值数组[左] != 值数组[右]) {
            return 从小到大 ? 值数组[左] < 值数组[右] : 值数组[左] > 值数组[右];
        }
        if (平局键[左] != 平局键[右]) {
            return 从小到大 ? 平局键[左] < 平局键[右] : 平局键[左] > 平局键[右];
        }
        return m_数组[左] < m_数组[右];  // 无回调时按 ID 稳定兜底（旧源由数据库组合键给出）
    });
    for (std::size_t 行 = 0; 行 < 行数; ++行) {
        排序后[行] = m_数组[下标[行]];
    }
    m_数组.swap(排序后);
    m_LUA排序列名.assign(列名);
    m_LUA排序升序 = 从小到大;
    Lua_是否列排序 = true;  // 旧源 :5556-5557：列序≠字段序，同步维护走线性分支
    是否乱序 = true;
    return true;
}

bool 搜索结果集::Lua_按列排序数组(std::string_view 列名, bool 从小到大,
                                std::vector<std::int32_t> &ID数组) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    const int 列索引 = m_Lua统计列.取主键索引(列名);
    if (列索引 == -1 || ID数组.empty()) {
        return false;
    }
    const std::size_t 行数 = ID数组.size();
    std::vector<std::int64_t> 值数组(行数, 0);
    for (std::size_t 行 = 0; 行 < 行数; ++行) {
        std::int64_t 值 = 0;
        m_Lua统计列.取统计值(列索引, ID数组[行], 值);
        值数组[行] = 值;
    }
    std::vector<std::size_t> 下标(行数);
    for (std::size_t 行 = 0; 行 < 行数; ++行) {
        下标[行] = 行;
    }
    std::stable_sort(下标.begin(), 下标.end(), [&](std::size_t 左, std::size_t 右) {
        if (值数组[左] != 值数组[右]) {
            return 从小到大 ? 值数组[左] < 值数组[右] : 值数组[左] > 值数组[右];
        }
        return ID数组[左] < ID数组[右];
    });
    std::vector<std::int32_t> 排序后(行数);
    for (std::size_t 行 = 0; 行 < 行数; ++行) {
        排序后[行] = ID数组[下标[行]];
    }
    ID数组.swap(排序后);
    m_LUA排序列名.assign(列名);
    m_LUA排序升序 = 从小到大;
    Lua_是否列排序 = true;
    是否乱序 = true;
    return true;
}

std::string 搜索结果集::Lua_取列排序名() const {    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_LUA排序列名;
}

bool 搜索结果集::Lua_取列排序方式() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_LUA排序升序;
}

// ---------------------------------------------------------------------------
// 结果对象级用户 C 函数（旧源 :5625-5660）：注册表自带锁，不拿结果对象锁
// ---------------------------------------------------------------------------
bool 搜索结果集::Lua_注册用户函数(const char *类名, const char *方法名,
                                  Lua脚本::用户函数地址 函数) {
    return m_Lua用户函数.注册(类名, 方法名, 函数);
}

bool 搜索结果集::Lua_注销用户函数(const char *类名, const char *方法名) {
    return m_Lua用户函数.注销(类名, 方法名);
}

std::vector<std::int32_t> 搜索结果集::取ID数组() const {
    if (结果直读默认 && 直读默认复制ID) {
        // 直读默认：零拷贝视图，按需从库默认查询序复制
        std::vector<std::int32_t> 数组(直读默认数量 ? 直读默认数量() : 0);
        if (!数组.empty() && 直读默认复制ID) {
            const std::size_t 实际 = 直读默认复制ID(数组.data(), 数组.size());
            数组.resize(实际);
        }
        return 数组;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_数组;
}

std::size_t 搜索结果集::删除搜索ID(const std::int32_t* ID数组, std::size_t 成员数) {
    // 旧源 搜索结果:3606-3720：聚合结果的 m_数组 是分组键，不能按文件 ID 删，直接 0。
    if (ID数组 == nullptr || 成员数 == 0) {
        return 0;
    }
    std::unordered_set<std::int32_t> 删除集;
    删除集.reserve(成员数);
    for (std::size_t i = 0; i < 成员数; ++i) {
        if (ID数组[i] >= 0) {
            删除集.insert(ID数组[i]);
        }
    }
    if (删除集.empty()) {
        return 0;
    }

    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_SQL是否聚合查询) {
        return 0;
    }
    std::vector<std::int32_t> 保留;
    std::vector<std::size_t> 保留索引;
    保留.reserve(m_数组.size());
    保留索引.reserve(m_数组.size());
    std::unordered_set<std::int32_t> 实际删除;
    for (std::size_t i = 0; i < m_数组.size(); ++i) {
        const std::int32_t ID = m_数组[i];
        if (删除集.contains(ID)) {
            实际删除.insert(ID);
        } else {
            保留.push_back(ID);
            保留索引.push_back(i);
        }
    }
    if (实际删除.empty()) {
        return 0;
    }
    m_数组.swap(保留);
    for (const auto ID : 实际删除) {
        选中删(ID);
    }
    if (!m_SQL输出.字段值数组.empty()) {
        m_SQL输出.仅保留索引成员(保留索引);  // 旧源同款：保持 m_数组 与 SQL 列式逐行对齐
    }
    return 实际删除.size();
}

std::size_t 搜索结果集::重置搜索ID(const std::int32_t* ID数组, std::size_t 成员数) {
    // 旧源 搜索结果:1373-1425：清 SQL 读回/错误区间/选中位，按传入 ID 重建结果并置乱序标记。
    if (ID数组 == nullptr && 成员数 != 0) {
        return 0;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_数组.clear();
    m_数组.reserve(成员数);
    禁用创建更新.store(true, std::memory_order_relaxed);  // 旧源 :1396：用户自设 ID，搜索词未知
    结果直读默认 = false;
    是否乱序 = true;
    m_SQL是否聚合查询 = false;
    m_SQL输出.清空(true);  // 注入的新 ID 集不带上一轮 SQL 列/分组，容量同样没有复用路径
    m_SQL排序列名.clear();
    m_SQL排序倒序.clear();
    m_SQL错误信息.clear();
    m_SQL错误位置 = -1;
    m_SQL错误长度 = 0;
    选中清();
    // D-226：去重改用位图（4.7M 行传入时 unordered_set ≈190MB，位图 ≈0.6MB），两遍扫：
    // 先取最大 ID 定成员数，再置位去重。
    // F-4：旧源 :1404-1414 比特数组按 **取槽数()** 建、数据库_ID是否有效 为假直接丢弃——
    // 宿主传垃圾 ID（越界/已释放行）原版不入结果；位图按宿主最大 ID 分配的旧做法传
    // 0x7FFFFFFF 会触发 ~512MB 分配（旧源被槽数上限钳住）。引擎注入 槽数/行有效 钩子后
    // 按旧源口径过滤；未注入（测试环境）退回旧行为。
    const std::size_t 库槽数 = 数据库槽数 ? 数据库槽数() : 0;
    std::int32_t 最大ID = 0;
    for (std::size_t i = 0; i < 成员数; ++i) {
        const std::int32_t ID = ID数组[i];
        if (ID > 最大ID) {
            最大ID = ID;
        }
    }
    const bool 有钩子 = 库槽数 > 0 && 数据库行有效 != nullptr;
    const std::size_t 位图长 = 有钩子 ? 库槽数 : (static_cast<std::size_t>(最大ID) + 1);
    算法::位图 已加入(位图长);
    for (std::size_t i = 0; i < 成员数; ++i) {
        const std::int32_t ID = ID数组[i];
        if (ID < 0) {
            continue;
        }
        if (有钩子) {
            if (static_cast<std::size_t>(ID) >= 库槽数) {
                continue;  // 数据库_ID是否有效：槽数外即无效
            }
            if (!数据库行有效(ID)) {
                continue;  // 无效行（空槽/已释放）原版直接丢弃
            }
        }
        if (已加入.取位(static_cast<std::size_t>(ID))) {
            continue;  // 重复 ID
        }
        已加入.置位(static_cast<std::size_t>(ID));
        m_数组.push_back(ID);
    }
    return m_数组.size();
}

std::size_t 搜索结果集::取结果数量() const {
    if (结果直读默认 && 直读默认数量) {
        return 直读默认数量();  // 直读默认：库默认查询序成员数（回调内部持引擎读锁）
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_数组.size();
}

std::size_t 搜索结果集::SQL输出行数() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_SQL输出.字段值数组.empty() ? 0 : m_SQL输出.字段值数组.front().size();
}

bool 搜索结果集::当前结果数组为空() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_数组.empty();
}

std::size_t 搜索结果集::当前结果数组容量() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_数组.capacity();
}

std::int32_t 搜索结果集::取文件ID(int 索引) const {
    if (索引 < 0) {
        return -1;
    }
    if (结果直读默认 && 直读默认取ID) {
        return 直读默认取ID(static_cast<std::size_t>(索引));
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    const std::size_t 位 = static_cast<std::size_t>(索引);
    return 位 < m_数组.size() ? m_数组[位] : -1;  // 旧源 :4659 越界 -1
}

std::int32_t 搜索结果集::取文件ID索引(std::int32_t ID) const {
    if (结果直读默认 && 直读默认ID索引) {
        return 直读默认ID索引(ID);  // 直读默认：库默认查询序线性扫（回调内部持读锁）
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    // 旧源 :5885：优先二分、找不到再线性。本层结果数组按查询字段排序，ID 不保证单调，
    // 故直接线性查；数组顺序即展示顺序，返回首个匹配。
    for (std::size_t i = 0; i < m_数组.size(); ++i) {
        if (m_数组[i] == ID) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

int 搜索结果集::复制全部ID(int* 缓冲, int 容量) const {
    if (缓冲 == nullptr || 容量 <= 0) {
        return 0;
    }
    if (结果直读默认 && 直读默认复制ID && 直读默认数量) {
        // 直读默认：从库默认查询序复制 min(容量, 成员数)——D-232 直接写目标缓冲，
        // 不再过一份 暂存（4.7M 行全量复制省一次 19MB 搬移）
        const std::size_t 总数 = 直读默认数量();
        const std::size_t 数量 = (总数 < static_cast<std::size_t>(容量))
                                     ? 总数
                                     : static_cast<std::size_t>(容量);
        return static_cast<int>(直读默认复制ID(缓冲, 数量));
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    const std::size_t 数量 = (m_数组.size() < static_cast<std::size_t>(容量))
                                 ? m_数组.size()
                                 : static_cast<std::size_t>(容量);
    std::copy_n(m_数组.begin(), 数量, 缓冲);
    return static_cast<int>(数量);
}

int 搜索结果集::复制范围ID(int 起始索引, int* 缓冲, int 容量) const {
    if (缓冲 == nullptr || 容量 <= 0 || 起始索引 < 0) {
        return 0;
    }
    if (结果直读默认 && 直读默认数量) {
        // 直读默认：范围批量复制（D-232：单次读锁取一段；旧实现逐下标回调，
        // 每下标一对加/解读锁——复制 1000 行 = 2000 次锁操作）
        const std::size_t 总数 = 直读默认数量();
        const std::size_t 起始 = static_cast<std::size_t>(起始索引);
        if (起始 >= 总数) {
            return 0;
        }
        const std::size_t 剩余 = 总数 - 起始;
        const std::size_t 数量 = (剩余 < static_cast<std::size_t>(容量))
                                     ? 剩余
                                     : static_cast<std::size_t>(容量);
        if (直读默认复制范围ID) {
            return static_cast<int>(直读默认复制范围ID(起始, 缓冲, 数量));
        }
        if (直读默认取ID) {
            for (std::size_t i = 0; i < 数量; ++i) {
                缓冲[i] = 直读默认取ID(起始 + i);
            }
            return static_cast<int>(数量);
        }
        return 0;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    const std::size_t 起始 = static_cast<std::size_t>(起始索引);
    if (起始 >= m_数组.size()) {
        return 0;
    }
    const std::size_t 剩余 = m_数组.size() - 起始;
    const std::size_t 数量 = (剩余 < static_cast<std::size_t>(容量))
                                 ? 剩余
                                 : static_cast<std::size_t>(容量);
    std::copy_n(m_数组.begin() + static_cast<std::ptrdiff_t>(起始), 数量, 缓冲);
    return static_cast<int>(数量);
}

std::string 搜索结果集::取排序字段名() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (Lua_是否列排序) {
        return m_LUA排序列名;  // 旧源 :5478：列排序回显列名，不回显未生效的原字段
    }
    const auto 字段 = static_cast<排序字段>(m_当前排序字段);
    if (static_cast<std::int32_t>(字段) < 0 ||
        static_cast<std::int32_t>(字段) >= 排序字段总数) {
        return std::string(排序名称(排序字段::文件评分));
    }
    return std::string(排序名称(字段));
}

bool 搜索结果集::置排序字段(std::string_view 名称, bool 从小到大) {
    // 旧源 API:5434-5443：只认数据库字段（内建 26 字段）；拼错直接拒绝，不静默降级到文件评分。
    if (!是否内建字段(名称)) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_当前排序字段 = static_cast<std::int32_t>(取排序字段(名称));
    m_排序_从小到大 = 从小到大;
    m_排序显式设置 = true;  // 调用方显式选择（API 层的未知字段重定向也算），空查询不再对齐库默认序
    return true;
}

void 搜索结果集::对齐默认排序(std::int32_t 字段, bool 从小到大) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_当前排序字段 = 字段;
    m_排序_从小到大 = 从小到大;
    // 刻意不置 m_排序显式设置：这是引擎按库默认序推导的对齐，不是调用方的显式选择。
}

bool 搜索结果集::排序状态相同(std::string_view 名称, bool 从小到大) const {
    // SetSortField 同字段同方向重复设置检测：状态一致 → 调用方可直接无视，
    // 省掉 刷新查询顺序/构建排序候选 的无意义重跑（用户指正的原版语义）。
    if (!是否内建字段(名称)) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_当前排序字段 == static_cast<std::int32_t>(取排序字段(名称)) &&
           m_排序_从小到大 == 从小到大;
}

}  // namespace 迅捷搜::结果
