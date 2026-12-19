#include "名字池.h"
#include "名字池内部.h"

#include "../算法/文本特征.h"
#include "../工具/字节序.h"
#include "../工具/变长整数.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/parallel_sort.h>
#include <unordered_set>


namespace 迅捷搜::存储 {

namespace {

constexpr std::size_t 记录池尾部尺寸 = 10000;

平台::大页分配器& 记录池分配器() {
    static auto 分配器 = 平台::创建大页分配器();
    return *分配器;
}

}  // namespace

namespace 名字池内部 {

std::unique_ptr<工具::多规格内存池> 创建记录池() {
    auto 池 = std::make_unique<工具::多规格内存池>(记录池分配器());
    // 原版 文件名合集 的扩容回调：块尺寸 = 申请尺寸向上取偶；
    // ≤30B 建 50000 块，≤64B 建 20000，≤80B 建 15000，≤128B 建 10000；
    // >128B 回调返回 0，池分配失败后系统兜底。
    池->设置最大块尺寸(名字池最大块尺寸);
    池->设置扩容策略([](std::size_t 申请大小, std::size_t& 块数量,
                         std::size_t& 块尺寸) {
        块尺寸 = 向上取偶(申请大小);
        if (块尺寸 <= 30) {
            块数量 = 50000;
        } else if (块尺寸 <= 64) {
            块数量 = 20000;
        } else if (块尺寸 <= 80) {
            块数量 = 15000;
        } else if (块尺寸 <= 128) {
            块数量 = 10000;
        } else {
            return false;
        }
        return true;
    });
    return 池;
}

}  // namespace 名字池内部

using namespace 名字池内部;

名字池::名字池() : m_记录池(创建记录池()) {}

名字池::~名字池() { 全部清空(); }

名字池& 名字池::operator=(名字池&& 源) noexcept {
    if (this == &源) {
        return *this;
    }
    全部清空();  // 先释放目标旧记录（>128B 的记录不在块池内，必须逐条 free）
    m_槽指针 = std::move(源.m_槽指针);
    m_特征 = std::move(源.m_特征);
    m_排序 = std::move(源.m_排序);
    m_排序已排序 = 源.m_排序已排序;
    m_排序有序数 = 源.m_排序有序数;
    m_哈希槽 = std::move(源.m_哈希槽);
    m_哈希占用 = 源.m_哈希占用;
    m_尾哈希 = std::move(源.m_尾哈希);
    m_尾哈希占用 = 源.m_尾哈希占用;
    m_空闲 = std::move(源.m_空闲);
    m_待回收槽 = std::move(源.m_待回收槽);
    m_有效数 = 源.m_有效数;
    m_堆记录字节 = 源.m_堆记录字节;
    m_记录池 = std::move(源.m_记录池);
    源.m_排序有序数 = 0;
    源.m_哈希占用 = 0;
    源.m_尾哈希占用 = 0;
    源.m_有效数 = 0;
    源.m_堆记录字节 = 0;
    return *this;
}

名字池::名字池(const 名字池& 源) : 名字池() { *this = 源; }

名字池& 名字池::operator=(const 名字池& 源) {
    if (this == &源) {
        return *this;
    }
    全部清空();
    if (m_记录池 == nullptr) {
        m_记录池 = 创建记录池();
    }

    m_槽指针.reserve(源.m_槽指针.capacity());
    m_特征.reserve(源.m_特征.capacity());
    m_槽指针.assign(源.m_槽指针.size(), 0);
    m_特征.assign(源.m_特征.size(), 0);
    for (std::size_t 槽 = 0; 槽 < 源.m_槽指针.size(); ++槽) {
        const std::uint8_t* 源记录 = 源.取记录(槽);
        if (源记录 == nullptr) {
            continue;
        }
        const std::string_view 名(reinterpret_cast<const char*>(源记录 + 名字偏移_文本),
                                  源.读长度(源记录));
        if (!追加记录(槽, 名, 源.读引用(源记录), false)) {
            全部清空();
            return *this;
        }
        m_特征[槽] = 源.m_特征[槽];
    }
    m_排序 = 源.m_排序;
    m_排序已排序 = 源.m_排序已排序;
    m_排序有序数 = 源.m_排序有序数;
    m_空闲 = 源.m_空闲;
    m_待回收槽 = 源.m_待回收槽;
    m_有效数 = 源.m_有效数;
    std::vector<std::uint32_t>().swap(m_哈希槽);
    m_哈希占用 = 0;
    尾哈希清空();
    return *this;
}

std::size_t 名字池::成员数() const noexcept { return m_槽指针.size(); }

std::size_t 名字池::有效数() const noexcept { return m_有效数; }

std::size_t 名字池::空闲数() const noexcept { return m_空闲.size(); }

bool 名字池::是否有效(std::size_t 槽) const noexcept {
    const std::uint8_t* 记录 = 取记录(槽);
    return 记录 != nullptr && 读引用(记录) > 0;
}

std::uint32_t 名字池::取引用计次(std::size_t 槽) const noexcept {
    const std::uint8_t* 记录 = 取记录(槽);
    return 记录 == nullptr ? 0 : 读引用(记录);
}

std::string_view 名字池::取文本(std::size_t 槽) const noexcept {
    const std::uint8_t* 记录 = 取记录(槽);
    if (记录 == nullptr) {
        return std::string_view{};
    }
    return std::string_view{reinterpret_cast<const char*>(记录 + 名字偏移_文本), 读长度(记录)};
}

bool 名字池::确保槽容量(std::size_t 需要) {
    if (需要 <= m_槽指针.capacity()) {
        return true;
    }
    // D-328：同步只新增几千个名字时，原版口径“旧容量 + 当前成员数”会把
    // 1,749,465 槽的表直接扩到 ~3.35M（13.38MB → 26.83MB，白占 26.8MB）。
    // 改为“成员数 + 25% + 尾部 10000”，首次溢出只多留约 43 万槽，
    // 长时间同步也够用；容量仍只增不减，不引入逐批收缩的拷贝开销。
    const std::size_t 增长 = std::max<std::size_t>(记录池尾部尺寸, m_槽指针.size() / 4);
    std::size_t 新容量 = m_槽指针.size() + 增长;
    if (新容量 < 需要) {
        新容量 = 需要;
    }
    m_槽指针.reserve(新容量);
    m_特征.reserve(新容量);
    return true;
}

bool 名字池::追加记录(std::size_t 槽, std::string_view 名, std::uint32_t 引用计次,
                      bool 计算特征) {
    const std::size_t 申请字节 = 名字偏移_文本 + 名.size() + 1;  // 5B 头 + 文本 + NUL
    void* 内存 = nullptr;
    if (申请字节 > 名字池最大块尺寸) {
        内存 = 平台::内存::申请(申请字节);  // 原版回调返回 0 后系统堆兜底
    } else {
        内存 = m_记录池->分配(申请字节);
        if (内存 == nullptr) {
            内存 = 平台::内存::申请(申请字节);
        }
    }
    if (内存 == nullptr) {
        return false;
    }
    std::uint8_t* 记录 = static_cast<std::uint8_t*>(内存);    写引用(记录, 引用计次);
    记录[名字偏移_文本长度] = static_cast<std::uint8_t>(名.size() & 0xFFu);
    记录[名字偏移_文本长度 + 1] = static_cast<std::uint8_t>((名.size() >> 8) & 0xFFu);
    if (!名.empty()) {
        std::memcpy(记录 + 名字偏移_文本, 名.data(), 名.size());
    }
    记录[名字偏移_文本 + 名.size()] = 0;
    m_槽指针[槽] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(记录));
    m_特征[槽] = 计算特征 ? 算法::从文本创建(名) : 0;
    if (申请字节 > 名字池最大块尺寸) {
        m_堆记录字节 += 申请字节;
    }
    return true;
}

void 名字池::释放记录(void* 记录) noexcept {
    if (记录 == nullptr) {
        return;
    }
    const std::uint8_t* 字节 = static_cast<const std::uint8_t*>(记录);
    const std::size_t 申请字节 = 名字偏移_文本 + 读长度(字节) + 1;
    if (申请字节 > 名字池最大块尺寸) {
        if (m_堆记录字节 >= 申请字节) {
            m_堆记录字节 -= 申请字节;
        }
        平台::内存::释放(记录);
        return;
    }
    if (m_记录池 == nullptr || !m_记录池->释放(记录, 申请字节)) {
        平台::内存::释放(记录);
    }
}

void 名字池::全部清空() noexcept {
    for (const std::uint64_t 指针 : m_槽指针) {
        if (指针 != 0) {
            释放记录(reinterpret_cast<void*>(static_cast<std::uintptr_t>(指针)));
        }
    }
    // 原版 rg_ShanChuSuoYouChengYuan102(FALSE)：Count=0，指针表/特征表容量保留；
    // 块归还池，池本身不销毁，后续新增可复用。
    m_槽指针.clear();
    m_特征.clear();
    m_排序.clear();
    m_空闲.clear();
    m_待回收槽.clear();
    m_有效数 = 0;
    m_哈希槽.clear();
    m_哈希占用 = 0;
    尾哈希清空();
    m_堆记录字节 = 0;
    m_排序已排序 = true;
    m_排序有序数 = 0;
}


std::size_t 名字池::内存占用字节() const noexcept {
    std::size_t 池字节 = 0;
    if (m_记录池 != nullptr) {
        池字节 = m_记录池->池已申请字节();
    }
    return sizeof(*this) + (m_记录池 != nullptr ? m_记录池->池管理开销字节() : 0) +
           m_槽指针.capacity() * sizeof(std::uint64_t) +
           m_特征.capacity() * sizeof(std::uint64_t) +
           m_排序.capacity() * sizeof(std::uint32_t) +
           m_空闲.capacity() * sizeof(std::uint32_t) +
           m_待回收槽.capacity() * sizeof(std::uint32_t) +
           m_哈希槽.capacity() * sizeof(std::uint32_t) + 池字节 + m_堆记录字节 +
           m_尾哈希.capacity() * sizeof(std::uint32_t);
}

void 名字池::诊断容量(std::size_t& 槽数, std::size_t& 槽容量, std::size_t& 文本容量,
                      std::size_t& 特征容量, std::size_t& 排序容量, std::size_t& 空闲容量,
                      std::size_t& 哈希容量) const noexcept {
    槽数 = m_槽指针.size();
    槽容量 = m_槽指针.capacity();
    文本容量 = m_记录池 != nullptr ? m_记录池->池已申请字节() : 0;
    特征容量 = m_特征.capacity();
    排序容量 = m_排序.capacity();
    空闲容量 = m_空闲.capacity();
    哈希容量 = m_哈希槽.capacity() + m_尾哈希.capacity();
}

void 名字池::加载后收缩容量() {
    // 旧库 blob 里可能有引用计次 0 的空洞记录；先压实成真正的空洞再收缩容量。
    压实回收槽();
    // 只在容量明显超出实际长度时收缩，避免每次加载都触发一次 28MB 的搬家。
    if (m_槽指针.capacity() > m_槽指针.size() + m_槽指针.size() / 4) {
        std::vector<std::uint64_t> 新槽指针(m_槽指针.begin(), m_槽指针.end());
        m_槽指针.swap(新槽指针);
    }
    if (m_特征.capacity() > m_特征.size() + m_特征.size() / 4) {
        std::vector<std::uint64_t> 新特征(m_特征.begin(), m_特征.end());
        m_特征.swap(新特征);
    }
    if (m_排序.capacity() > m_排序.size() + m_排序.size() / 4) {
        std::vector<std::uint32_t> 新排序(m_排序.begin(), m_排序.end());
        m_排序.swap(新排序);
    }
    if (m_空闲.capacity() > m_空闲.size() + m_空闲.size() / 4) {
        std::vector<std::uint32_t> 新空闲(m_空闲.begin(), m_空闲.end());
        m_空闲.swap(新空闲);
    }
    // 关键：容量不能刚好等于 size。加载完成后宿主立刻下发 Alias.json，插入第一个别名
    // 就会触发 vector 按 2 倍扩容（1,739,003 → 3,488,006，白吃 28MB）。
    // 预留 4096 个槽的余量（约 80KB），把这类少量插入吸收掉。
    constexpr std::size_t 余量 = 4096;
    if (m_槽指针.capacity() < m_槽指针.size() + 余量) {
        m_槽指针.reserve(m_槽指针.size() + 余量);
    }
    if (m_特征.capacity() < m_特征.size() + 余量) {
        m_特征.reserve(m_特征.size() + 余量);
    }
    if (m_排序.capacity() < m_排序.size() + 余量) {
        m_排序.reserve(m_排序.size() + 余量);
    }
    if (m_空闲.capacity() < m_空闲.size() + 余量) {
        m_空闲.reserve(m_空闲.size() + 余量);
    }
}

bool 名字池::空闲收缩容量() {
    // 先清掉待回收死槽：删完一批后槽表/排序表仍留着死项，压实后容量才有意义。
    压实回收槽();
    bool 变化 = false;
    const auto 收缩 = [&变化](auto& 容器) {
        // 余量 = 12.5%（原 1/32 = 3%）：容器的扩容系数是 1.5~2 倍，
        // 收缩到"几乎等于 size"之后，只要再插入几十条就会立刻重新扩容 ——
        // 实测 30 秒一次的收缩里每次都在真做事（三张表各 7MB memcpy ≈ 20ms），
        // 与扩容来回抖动。留 12.5% 余量后，正常同步速率要几小时才填满，
        // 收缩从"周期开销"变回"真有大量空闲时才发生"。
        const std::size_t 余量 = 容器.size() / 8 > 16384 ? 容器.size() / 8 : 16384;
        const std::size_t 目标 = 容器.size() + 余量;
        if (容器.capacity() <= 目标) {
            return;
        }
        try {
            std::vector<typename std::decay_t<decltype(容器)>::value_type> 新容器;
            新容器.reserve(目标);
            新容器.assign(容器.begin(), 容器.end());
            容器.swap(新容器);
        } catch (...) {
            return;  // 空闲收缩尽力而为，分配失败保持原容量
        }
        变化 = true;
    };
    收缩(m_槽指针);
    收缩(m_特征);
    收缩(m_排序);
    收缩(m_空闲);
    // 记录池（名字文本 blob）里“整池都没在用”的尺寸池直接归还；仍被槽指针引用的池不是全空，不受影响。
    if (m_记录池 != nullptr && m_记录池->释放全空池() != 0) {
        变化 = true;
    }
    return 变化;
}


std::size_t 名字池::公共前缀长(std::string_view A, std::string_view B) noexcept {
    if (A.empty() || B.empty()) {
        return 0;
    }
    std::size_t 上限 = A.size() < B.size() ? A.size() : B.size();
    if (上限 > 255) {
        上限 = 255;
    }
    std::size_t i = 0;
    while (i + 8 <= 上限) {
        if (std::memcmp(A.data() + i, B.data() + i, 8) != 0) {
            break;
        }
        i += 8;
    }
    while (i < 上限 && A[i] == B[i]) {
        ++i;
    }
    return i;
}


}  // namespace 迅捷搜::存储
