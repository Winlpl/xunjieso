// 结果/搜索结果集_顺序与选中.cpp
// 从 搜索结果集.cpp 拆出：按比较定位、筛选标题、选中集与 SQL 错误信息。
#include "搜索结果集.h"

#include "../公共/JSON文本.h"
#include "../公共/JSON读取.h"

#include <algorithm>

namespace 迅捷搜::结果 {

using 迅捷搜::公共::JSON转义;

namespace {

// P0-18：按调用方给定的「前于」严格弱序在有序数组里二分定位。
std::size_t 二分前于(const std::vector<std::int32_t> &数组,
                     const std::function<bool(std::int32_t, std::int32_t)> &前于,
                     std::int32_t ID) {
    std::size_t 左 = 0;
    std::size_t 右 = 数组.size();
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (前于(数组[中], ID)) {
            左 = 中 + 1;
        } else {
            右 = 中;
        }
    }
    return 左;
}

}  // namespace

bool 搜索结果集::预定位移除结果位置(std::int32_t ID, const 前于函数 &前于) {
    if (ID < 0 || !前于) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_数组.empty() || 是否乱序 || 结果直读默认) {
        return false;  // 乱序/直读默认态不按键定位（原版这些态本就不做局部重定位）
    }
    const std::size_t 起点 = 二分前于(m_数组, 前于, ID);
    for (std::size_t i = 起点; i < m_数组.size(); ++i) {
        if (m_数组[i] == ID) {
            m_数组.erase(m_数组.begin() + static_cast<std::ptrdiff_t>(i));
            是否乱序 = false;
            return true;
        }
        if (i + 1 < m_数组.size() && 前于(ID, m_数组[i + 1])) {
            break;
        }
    }
    return false;
}

bool 搜索结果集::移动结果位置_重插(std::int32_t ID, const 前于函数 &前于) {
    if (ID < 0 || !前于) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (是否乱序 || 结果直读默认) {
        return false;
    }
    const std::size_t 插入 = 二分前于(m_数组, 前于, ID);
    if (插入 < m_数组.size() && m_数组[插入] == ID) {
        return false;  // 前/后两段之间若已被别的路径补回同 ID，重插不得产生第二份
    }
    m_数组.insert(m_数组.begin() + static_cast<std::ptrdiff_t>(插入), ID);
    return true;
}

void 搜索结果集::删除查询ID_按比较(std::int32_t ID, const 前于函数 &前于) {
    if (ID < 0 || !前于) {
        return;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_等待查询ID.empty()) {
        return;  // 直读默认态：默认序由数据库内部维护
    }
    const std::size_t 起点 = 二分前于(m_等待查询ID, 前于, ID);
    for (std::size_t i = 起点; i < m_等待查询ID.size(); ++i) {
        if (m_等待查询ID[i] == ID) {
            m_等待查询ID.erase(m_等待查询ID.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
        if (i + 1 < m_等待查询ID.size() && 前于(ID, m_等待查询ID[i + 1])) {
            break;
        }
    }
}

void 搜索结果集::添加查询顺序ID_按比较(std::int32_t ID, const 前于函数 &前于) {
    if (ID < 0 || !前于) {
        return;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_等待查询ID.empty()) {
        return;  // 直读默认态：默认序由数据库内部维护
    }
    const std::size_t 插入 = 二分前于(m_等待查询ID, 前于, ID);
    if (插入 < m_等待查询ID.size() && m_等待查询ID[插入] == ID) {
        return;  // 候选序已有同 ID：重复补候选会令后续 SQL/多重搜索按候选返回双份
    }
    m_等待查询ID.insert(m_等待查询ID.begin() + static_cast<std::ptrdiff_t>(插入), ID);
}

bool 搜索结果集::置筛选标题(std::string_view 选中标题) {    // 旧源 搜索结果:2347-2379：JSON 数组按名称逐个置位；单个名称按旧单选入参处理。
    // 未知名称跳过（不能落到 0=全部，否则写错一个名字会把多选放大成全部）。
    if (筛选配置 == nullptr) {
        return false;
    }
    公共::JSON值 根;
    std::string 错误;
    const bool 是数组 = 公共::解析JSON(选中标题, 根, 错误) && 根.类型 == 公共::JSON类型::数组;
    查询::类型筛选 新选择;
    新选择.全不选();
    bool 有选中 = false;
    auto 置名称 = [&](std::string_view 名称) {
        const std::string_view 去空 = 名称;
        if (去空.empty()) {
            return;
        }
        const int 类型索引 = 筛选配置->取项目名称索引(去空);
        if (类型索引 == -1 && 去空 != "全部" && 去空 != "目录" && 去空 != "文件夹") {
            return;
        }
        新选择.置(筛选配置->取项目名称类型(去空), true);
        有选中 = true;
    };
    if (是数组) {
        for (const auto& 项 : 根.数组) {
            if (项.类型 == 公共::JSON类型::字符串) {
                置名称(项.字符串);
            }
        }
    } else {
        置名称(选中标题);
    }
    if (!有选中) {
        新选择.置(0, true);  // 一个都没选中 → 全部（0）
    }
    新选择.全部选中 = 新选择.选中.取位(0);  // 旧源以位 0 作为“全部”标记
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_筛选器选中类型 = 新选择;
    return true;
}

std::string 搜索结果集::取筛选标题() const {
    // 旧源 搜索结果:2381-2395：先快照位图，再逐位取名称入 JSON 数组。
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    if (m_筛选器选中类型.是否选中全部()) {
        return "[\"全部\"]";
    }
    std::string JSON = "[";
    bool 首项 = true;
    for (std::size_t 类型 = 0; 类型 < 查询::类型筛选::类型数; ++类型) {
        if (!m_筛选器选中类型.选中.取位(类型)) {
            continue;
        }
        const std::size_t 字节 = 类型;
        const std::uint8_t 类型字节 = static_cast<std::uint8_t>(字节);
        if (!首项) {
            JSON += ",";
        }
        首项 = false;
        JSON += "\"";
        JSON += JSON转义(筛选配置 != nullptr ? 筛选配置->取类型名称(类型字节) : "全部");
        JSON += "\"";
    }
    JSON += "]";
    return JSON;
}

bool 搜索结果集::取排序方向() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return Lua_是否列排序 ? m_LUA排序升序 : m_排序_从小到大;
}

// ── 选中集（旧源 src/搜索结果:3852-3985）──
bool 搜索结果集::选中_添加(std::int32_t ID) {
    // ID 0 是**合法行**：数据库 分配ID 从槽数 0 开始（数据库内存.cpp:113-126），
    // 建库时最先分配的那一行就是 0 号——现场正是系统盘 "C:" 根行（FileId=0）。
    // 旧源 选中ID数组类.添加 只把 -1 当无效（搜索结果_选中:30），
    // 这里若按 <=0 拦，0 号行就永远选不中（宿主列表点它没反应）。
    if (ID < 0) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return 选中加(ID);  // 旧源：已存在返回假
}

bool 搜索结果集::选中_删除(std::int32_t ID) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return 选中删(ID);  // 旧源：原本未选中返回假
}

void 搜索结果集::选中_清空() {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    选中清();
}

bool 搜索结果集::选中_是否选中(std::int32_t ID) const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return 选中含(ID);
}

bool 搜索结果集::选中_表项是否选中(int 索引) const {
    if (索引 < 0) {
        return false;
    }
    if (结果直读默认 && 直读默认取ID) {
        // 直读默认：m_数组 为空，按下标经直读视图取 ID 后查选中集
        const std::int32_t ID = 直读默认取ID(static_cast<std::size_t>(索引));
        if (ID < 0) {
            return false;
        }
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        return 选中含(ID);
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    const std::size_t 位 = static_cast<std::size_t>(索引);
    return 位 < m_数组.size() && 选中含(m_数组[位]);
}

std::int32_t 搜索结果集::选中_取数量() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return static_cast<std::int32_t>(m_选中数量);
}

int 搜索结果集::选中_复制ID(int* 缓冲, int 容量) const {
    if (缓冲 == nullptr || 容量 <= 0) {
        return 0;
    }
    if (结果直读默认 && 直读默认复制ID && 直读默认数量) {
        // 直读默认：先复制库默认序再按选中集过滤（选中集很小，复制仅在选择操作时发生）。
        // 锁序铁律：引擎读写锁 → 结果集 m_互斥锁（同步线程是 引擎写锁 → 结果集锁）。
        // 直读默认回调内部要拿引擎读锁，若持 m_互斥锁调用，会和「同步线程持引擎写锁
        // 等结果集锁」互等成 ABBA 死锁（同步删文件时宿主复制选中 → 整个程序卡死）。
        {
            std::lock_guard<std::mutex> 锁(m_互斥锁);
            if (m_选中数量 == 0) {
                return 0;
            }
        }
        const std::size_t 总数 = 直读默认数量();
        std::vector<std::int32_t> 暂存(总数);
        const std::size_t 实际 = 直读默认复制ID(暂存.data(), 暂存.size());
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        int 已复制 = 0;
        for (std::size_t i = 0; i < 实际 && 已复制 < 容量; ++i) {
            if (选中含(暂存[i])) {
                缓冲[已复制++] = 暂存[i];
            }
        }
        return 已复制;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    int 已复制 = 0;
    for (const auto ID : m_数组) {  // 旧源 :3930：按当前结果数组顺序过滤选中项
        if (已复制 >= 容量) {
            break;
        }
        if (选中含(ID)) {
            缓冲[已复制++] = ID;
        }
    }
    return 已复制;
}

bool 搜索结果集::选中_全选() {
    if (结果直读默认 && 直读默认复制ID && 直读默认数量) {
        // 直读默认：全选 = 整个库默认查询序。
        // 锁序铁律：引擎读写锁 → 结果集 m_互斥锁；直读默认回调内部要拿引擎读锁，
        // 必须在锁外取快照，持 m_互斥锁调用会与同步线程（引擎写锁 → 结果集锁）死锁。
        const std::size_t 总数 = 直读默认数量();
        std::vector<std::int32_t> 暂存(总数);
        const std::size_t 实际 = 直读默认复制ID(暂存.data(), 暂存.size());
        std::int32_t 最大ID = 0;
        for (std::size_t i = 0; i < 实际; ++i) {
            if (暂存[i] > 最大ID) {
                最大ID = 暂存[i];
            }
        }
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        m_选中位.重置(static_cast<std::size_t>(最大ID) + 1);  // 全清零，按库 ID 空间一次备好
        m_选中数量 = 0;
        for (std::size_t i = 0; i < 实际; ++i) {
            // ID 0 是合法行（D-231：首个分配的槽常是系统盘根行），-1 才是无效
            if (暂存[i] >= 0) {
                m_选中位.置位(static_cast<std::size_t>(暂存[i]));
                ++m_选中数量;
            }
        }
        return true;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    std::int32_t 最大ID = 0;
    for (const auto ID : m_数组) {
        if (ID > 最大ID) {
            最大ID = ID;
        }
    }
    m_选中位.重置(static_cast<std::size_t>(最大ID) + 1);
    m_选中数量 = 0;
    for (const auto ID : m_数组) {
        if (ID >= 0) {
            m_选中位.置位(static_cast<std::size_t>(ID));
            ++m_选中数量;
        }
    }
    return true;
}

bool 搜索结果集::SQL_设置错误信息(std::string_view 错误信息) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_SQL错误信息.assign(错误信息);
    return true;
}

bool 搜索结果集::SQL_设置错误位置(std::int32_t 错误位置, std::int32_t 错误长度) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_SQL错误位置 = 错误位置;
    m_SQL错误长度 = 错误长度;
    return true;
}

bool 搜索结果集::SQL_设置错误(std::string_view 错误信息, std::int32_t 错误位置,
                           std::int32_t 错误长度) {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_SQL错误信息.assign(错误信息);
    m_SQL错误位置 = 错误位置;
    m_SQL错误长度 = 错误长度;
    return true;
}

void 搜索结果集::SQL_复位错误() {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_SQL错误信息.clear();
    m_SQL错误位置 = -1;
    m_SQL错误长度 = 0;
}

std::string 搜索结果集::SQL_取错误信息() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_SQL错误信息;
}

std::int32_t 搜索结果集::SQL_取错误位置() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_SQL错误位置;
}

std::int32_t 搜索结果集::SQL_取错误长度() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_SQL错误长度;
}

}  // namespace 迅捷搜::结果
