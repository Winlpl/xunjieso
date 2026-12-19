// 索引/父目录子链_前驱表.cpp
// 大目录前驱表：内存统计、查找、插入、更新、删除与按当前链全量建表。
#include "父目录子链.h"
#include "父目录子链内部.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace 迅捷搜::索引 {
namespace {

using 内部::前驱槽位;
using 内部::前驱步进;

}  // namespace

std::size_t 父目录子链索引::前驱表内存占用() const noexcept {
    std::size_t 合计 = 0;
    for (const auto& 项 : m_前驱表) {
        合计 += sizeof(项.first) + sizeof(目录前驱表);
        合计 += (项.second.桶.capacity() + 项.second.前驱.capacity()) * sizeof(std::int32_t);
    }
    return 合计;
}

bool 父目录子链索引::前驱表查找(const 目录前驱表& 表, std::int32_t 子ID,
                                 std::int32_t& 前一个ID) const noexcept {
    const std::size_t 容量 = 表.桶.size();
    if (容量 == 0) {
        return false;
    }
    std::size_t 槽 = 前驱槽位(子ID, 容量);
    for (std::size_t 探测 = 0; 探测 < 容量; ++探测) {
        const std::int32_t 键 = 表.桶[槽];
        if (键 == -1) {
            return false;
        }
        if (键 == 子ID) {
            前一个ID = 表.前驱[槽];
            return true;
        }
        槽 = 前驱步进(槽, 容量);
    }
    return false;
}

void 父目录子链索引::前驱表插入(std::int32_t 父目录ID, std::int32_t 子ID, std::int32_t 前一个ID) {
    const auto 表项 = m_前驱表.find(父目录ID);
    if (表项 == m_前驱表.end()) {
        return;  // 未建表：小目录/未触发，不自动建（建表只在 摘除按值 走链超阈值）
    }
    目录前驱表& 表 = 表项->second;
    if (表.桶.empty()) {
        表.桶.assign(8192, -1);
        表.前驱.assign(8192, -1);
    }
    // 已存在同键：只更新前驱（添加路径不会出现，防御一致性）
    {
        std::size_t 槽 = 前驱槽位(子ID, 表.桶.size());
        for (std::size_t 探测 = 0; 探测 < 表.桶.size(); ++探测) {
            if (表.桶[槽] == 子ID) {
                表.前驱[槽] = 前一个ID;
                return;
            }
            if (表.桶[槽] == -1) {
                break;
            }
            槽 = 前驱步进(槽, 表.桶.size());
        }
    }
    if (表.成员 * 4 >= 表.桶.size() * 3) {
        // 负载 0.75 扩容：容量 ×4/3 + 1，重插全部非空项（内存约 10.7B/项）。
        const std::size_t 新容量 = 表.桶.size() * 4 / 3 + 1;
        目录前驱表 新表;
        新表.桶.assign(新容量, -1);
        新表.前驱.assign(新容量, -1);
        for (std::size_t i = 0; i < 表.桶.size(); ++i) {
            const std::int32_t 键 = 表.桶[i];
            if (键 == -1) {
                continue;
            }
            std::size_t 槽 = 前驱槽位(键, 新容量);
            while (新表.桶[槽] != -1) {
                槽 = 前驱步进(槽, 新容量);
            }
            新表.桶[槽] = 键;
            新表.前驱[槽] = 表.前驱[i];
            ++新表.成员;
        }
        表.桶.swap(新表.桶);
        表.前驱.swap(新表.前驱);
        表.成员 = 新表.成员;
    }
    std::size_t 槽 = 前驱槽位(子ID, 表.桶.size());
    while (表.桶[槽] != -1) {
        槽 = 前驱步进(槽, 表.桶.size());
    }
    表.桶[槽] = 子ID;
    表.前驱[槽] = 前一个ID;
    ++表.成员;
}

void 父目录子链索引::前驱表更新前驱(std::int32_t 父目录ID, std::int32_t 子ID,
                                     std::int32_t 新前一个ID) {
    const auto 表项 = m_前驱表.find(父目录ID);
    if (表项 == m_前驱表.end()) {
        return;
    }
    目录前驱表& 表 = 表项->second;
    const std::size_t 容量 = 表.桶.size();
    if (容量 == 0) {
        return;
    }
    std::size_t 槽 = 前驱槽位(子ID, 容量);
    for (std::size_t 探测 = 0; 探测 < 容量; ++探测) {
        if (表.桶[槽] == -1) {
            return;
        }
        if (表.桶[槽] == 子ID) {
            表.前驱[槽] = 新前一个ID;
            return;
        }
        槽 = 前驱步进(槽, 容量);
    }
}

void 父目录子链索引::前驱表删除(std::int32_t 父目录ID, std::int32_t 子ID) {
    const auto 表项 = m_前驱表.find(父目录ID);
    if (表项 == m_前驱表.end()) {
        return;
    }
    目录前驱表& 表 = 表项->second;
    const std::size_t 容量 = 表.桶.size();
    if (容量 == 0) {
        m_前驱表.erase(表项);
        return;
    }
    std::size_t 槽 = 前驱槽位(子ID, 容量);
    std::size_t 探测 = 0;
    for (; 探测 < 容量; ++探测) {
        if (表.桶[槽] == -1) {
            return;  // 未找到
        }
        if (表.桶[槽] == 子ID) {
            break;
        }
        槽 = 前驱步进(槽, 容量);
    }
    if (探测 == 容量) {
        return;
    }
    // 线性探测删除：向后找到“主位置不在 (空洞, 扫描] 环形区间”的项回填，查找路径不断链。
    std::size_t 空洞 = 槽;
    表.桶[空洞] = -1;
    表.前驱[空洞] = -1;
    --表.成员;
    std::size_t 扫描 = 前驱步进(空洞, 容量);
    while (表.桶[扫描] != -1) {
        const std::size_t 主位置 = 前驱槽位(表.桶[扫描], 容量);
        const bool 在区间 = (空洞 < 扫描) ? (主位置 > 空洞 && 主位置 <= 扫描)
                                          : (主位置 > 空洞 || 主位置 <= 扫描);
        if (!在区间) {
            表.桶[空洞] = 表.桶[扫描];
            表.前驱[空洞] = 表.前驱[扫描];
            表.桶[扫描] = -1;
            表.前驱[扫描] = -1;
            空洞 = 扫描;
        }
        扫描 = 前驱步进(扫描, 容量);
    }
    if (表.成员 == 0) {
        m_前驱表.erase(表项);  // 空表即释放，内存随删除归还
    }
}

void 父目录子链索引::前驱表建立(std::int32_t 父目录ID) {
    if (m_前驱表.find(父目录ID) != m_前驱表.end()) {
        return;
    }
    const std::size_t 上限 = 走链上限();
    // 第一遍：数链长（环兜底）。按 链长×4/3 精确分配（负载 0.75，内存约 10.7B/项），
    // 免多次扩容拷贝；链长超硬上限则不建表（继续走链），防超大目录撑爆内存。
    std::size_t 链长 = 0;
    for (std::int32_t 子 = 取首子ID(父目录ID); 子 >= 0 && 链长 < 上限;
         子 = 取下一兄弟(子)) {
        ++链长;
    }
    if (链长 == 0 || 链长 > 前驱表最大子项数) {
        return;  // 超硬上限不建表：继续走链（防超大目录把表撑爆）
    }
    目录前驱表 新表;
    新表.桶.assign(链长 * 4 / 3 + 1, -1);
    新表.前驱.assign(链长 * 4 / 3 + 1, -1);
    // 第二遍：按链序插入（每项记录其前驱）。
    std::int32_t 前驱 = -1;
    std::int32_t 子 = 取首子ID(父目录ID);
    for (std::size_t 步 = 0; 子 >= 0 && 步 < 链长 + 1; ++步) {
        std::size_t 槽 = 前驱槽位(子, 新表.桶.size());
        while (新表.桶[槽] != -1) {
            槽 = 前驱步进(槽, 新表.桶.size());
        }
        新表.桶[槽] = 子;
        新表.前驱[槽] = 前驱;
        ++新表.成员;
        前驱 = 子;
        子 = 取下一兄弟(子);
    }
    if (新表.成员 > 0) {
        m_前驱表.emplace(父目录ID, std::move(新表));
    }
}

}  // namespace 迅捷搜::索引
