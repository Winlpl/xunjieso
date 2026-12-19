// 工具/线程缓冲.cpp
// 旧源：API:106-193（自定义分配_固定 / 自定义分配 / 重新分配 / 类_清理）
#include "线程缓冲.h"

#include "../平台/内存.h"

#include <cstring>

namespace 迅捷搜::工具 {

线程缓冲& 线程缓冲::当前线程() noexcept {
    thread_local 线程缓冲 实例;
    return 实例;
}

线程缓冲::~线程缓冲() { 清理(); }

void 线程缓冲::清理() noexcept {
    for (槽& 项 : m_槽位) {
        if (项.地址 != nullptr) {
            平台::内存::释放(项.地址);
            项.地址 = nullptr;
        }
        项.容量 = 0;
    }
    m_轮转索引 = 0;
}

void* 线程缓冲::取槽(槽& 目标, std::size_t 要求长度, bool 清零) noexcept {
    if (要求长度 == 0) {
        return nullptr;
    }
    if (要求长度 > 目标.容量) {
        // 旧实现：先释放旧块再分配（不复用旧内容，数据本就不跨调用保留）
        if (目标.地址 != nullptr) {
            平台::内存::释放(目标.地址);
            目标.地址 = nullptr;
        }
        目标.地址 = static_cast<unsigned char*>(平台::内存::申请(要求长度));
        目标.容量 = 目标.地址 != nullptr ? 要求长度 : 0;
        if (目标.地址 == nullptr) {
            return nullptr;
        }
        清零 = true;  // 新块内容未初始化，必须清零（旧实现同样先清零）
    }
    if (清零) {
        std::memset(目标.地址, 0, 目标.容量);
    }
    return 目标.地址;
}

void* 线程缓冲::取固定(std::size_t 槽位, std::size_t 要求长度, bool 清零) noexcept {
    if (槽位 >= 槽位数) {
        return nullptr;
    }
    return 取槽(m_槽位[槽位], 要求长度, 清零);
}

void* 线程缓冲::取轮转(std::size_t 要求长度, bool 清零) noexcept {
    // 旧实现：m_线程分配索引 + 1 后对槽位数取模
    m_轮转索引 = (m_轮转索引 + 1) % 槽位数;
    return 取槽(m_槽位[m_轮转索引], 要求长度, 清零);
}

}  // namespace 迅捷搜::工具
