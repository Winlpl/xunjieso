// 引擎/盘符记录.cpp
// 盘符同步断点（附加数据["盘符数组"]）的唯一读写入口。
// 从 引擎对象.cpp 拆出：本文件只关心持久化格式与附加数据锁，
// 不碰同步线程生命周期，便于单独审阅磁盘断点的迁移规则。
#include "引擎对象.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace 迅捷搜::引擎 {

namespace {

std::string 盘符状态键(char 盘符字母) {
    char 大写 = static_cast<char>(std::toupper(static_cast<unsigned char>(盘符字母)));
    return std::string(1, 大写) + ":";
}

bool 找盘符项(const 迅捷搜::存储::键值表& 项, std::string_view 盘符) {
    auto 迭代 = 项.find("盘符");
    return 迭代 != 项.end() && 迭代->second.文本值 == 盘符;
}

迅捷搜::存储::值 造整数值(std::int64_t 数值) {
    迅捷搜::存储::值 值;
    值.种类 = 迅捷搜::存储::值类型::整数;
    值.整数值 = 数值;
    return 值;
}

迅捷搜::存储::值 造文本值(std::string_view 文本) {
    迅捷搜::存储::值 值;
    值.种类 = 迅捷搜::存储::值类型::文本;
    值.文本值.assign(文本);
    return 值;
}

}  // namespace

// 调用方必须先持有 引擎->附加数据锁：本函数只搬数据，不参与加锁，
// 避免在已被 盘符状态_*/盘符记录_* 持锁的路径里二次加锁。
void 盘符数组_取(const xjs_engine* 引擎, std::vector<迅捷搜::存储::键值表>& 数组) {
    数组.clear();
    if (引擎 == nullptr) return;
    const auto* 值 = 引擎->附加数据.取("盘符数组");
    if (值 != nullptr && 值->种类 == 迅捷搜::存储::值类型::子表数组) {
        数组 = 值->数组项;
    }
}

bool 盘符状态_确保(xjs_engine* 引擎, char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号) {
    if (引擎 == nullptr) return false;
    const std::string 盘符 = 盘符状态键(盘符字母);
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        if (会话编号 != 0) 项["USN会话"] = 造整数值(会话编号);
        if (起点编号 != 0) 项["USN编号"] = 造整数值(起点编号);
        return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
    }
    迅捷搜::存储::键值表 项;
    项["盘符"] = 造文本值(盘符);
    项["USN会话"] = 造整数值(会话编号);
    项["USN编号"] = 造整数值(起点编号);
    项["自动同步"] = 造整数值(1);
    项["待补齐"] = 造整数值(0);
    数组.push_back(std::move(项));
    return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
}

bool 盘符状态_取(xjs_engine* 引擎, char 盘符字母, std::int64_t& 会话编号, std::int64_t& 起点编号) {
    会话编号 = 0;
    起点编号 = 0;
    if (引擎 == nullptr) return false;
    const std::string 盘符 = 盘符状态键(盘符字母);
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (const auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        const auto 会话 = 项.find("USN会话");
        const auto 编号 = 项.find("USN编号");
        if (会话 != 项.end()) 会话编号 = 会话->second.整数值;
        if (编号 != 项.end()) 起点编号 = 编号->second.整数值;
        return true;
    }
    return false;
}

void 盘符状态_更新(xjs_engine* 引擎, char 盘符字母, std::int64_t 会话编号, std::int64_t 起点编号) {
    盘符状态_确保(引擎, 盘符字母, 会话编号, 起点编号);
}

void 盘符状态_删除(xjs_engine* 引擎, char 盘符字母) {
    if (引擎 == nullptr) return;
    const std::string 盘符 = 盘符状态键(盘符字母);
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    数组.erase(std::remove_if(数组.begin(), 数组.end(), [&](迅捷搜::存储::键值表& 项) {
        return 找盘符项(项, 盘符);
    }), 数组.end());
    引擎->附加数据.置子表数组("盘符数组", std::move(数组));
}

bool 盘符记录_确保(xjs_engine* 引擎, const std::string& 盘符) {
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        return true;  // 已登记：保留既有 USN 断点
    }
    迅捷搜::存储::键值表 项;
    项["盘符"] = 造文本值(盘符);
    项["USN会话"] = 造整数值(0);
    项["USN编号"] = 造整数值(0);
    项["自动同步"] = 造整数值(1);
    数组.push_back(std::move(项));
    return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
}

bool 盘符记录_删除(xjs_engine* 引擎, const std::string& 盘符) {
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    const std::size_t 原数 = 数组.size();
    数组.erase(std::remove_if(数组.begin(), 数组.end(), [&](迅捷搜::存储::键值表& 项) {
        return 找盘符项(项, 盘符);
    }), 数组.end());
    if (数组.size() == 原数) return false;
    return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
}

bool 盘符自动同步_取(xjs_engine* 引擎, const std::string& 盘符, bool& 自动同步) {
    自动同步 = true;
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (const auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        const auto 迭代 = 项.find("自动同步");
        if (迭代 != 项.end() && 迭代->second.种类 == 迅捷搜::存储::值类型::整数) {
            自动同步 = 迭代->second.整数值 != 0;
        }
        return true;
    }
    return false;
}

bool 盘符自动同步_设置(xjs_engine* 引擎, const std::string& 盘符, bool 自动同步) {
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        项["自动同步"] = 造整数值(自动同步 ? 1 : 0);
        return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
    }
    迅捷搜::存储::键值表 项;
    项["盘符"] = 造文本值(盘符);
    项["USN会话"] = 造整数值(0);
    项["USN编号"] = 造整数值(0);
    项["自动同步"] = 造整数值(自动同步 ? 1 : 0);
    项["待补齐"] = 造整数值(0);
    数组.push_back(std::move(项));
    return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
}

bool 盘符待补齐_取(xjs_engine* 引擎, const std::string& 盘符, bool& 待补齐) {
    待补齐 = false;
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (const auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        const auto 迭代 = 项.find("待补齐");
        if (迭代 != 项.end() && 迭代->second.种类 == 迅捷搜::存储::值类型::整数)
            待补齐 = 迭代->second.整数值 != 0;
        return true;
    }
    return false;
}

bool 盘符待补齐_设置(xjs_engine* 引擎, const std::string& 盘符, bool 待补齐) {
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        项["待补齐"] = 造整数值(待补齐 ? 1 : 0);
        return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
    }
    return false;
}

int 盘符断点状态(xjs_engine* 引擎, const std::string& 盘符) {
    if (引擎 == nullptr || 盘符.empty()) return 0;
    // 目录不是卷断点；非固定盘没有 USN 语义，均不参与“断点失效”告警。
    // POSIX 无盘符断点（监控键需要盘符断点 恒 false），直接返回 0。
    if (!迅捷搜::平台::监控键需要盘符断点(盘符)) return 0;
    if (盘符.size() < 2 || 盘符[1] != ':') return 0;
    if (迅捷搜::平台::取盘符卷类型(盘符[0]) !=
        static_cast<int>(迅捷搜::平台::卷类型::固定)) return 0;
    bool 有编号 = false;
    {
        std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
        std::vector<迅捷搜::存储::键值表> 数组;
        盘符数组_取(引擎, 数组);
        for (const auto& 项 : 数组) {
            if (!找盘符项(项, 盘符)) continue;
            const auto 迭代 = 项.find("USN编号");
            if (迭代 != 项.end() && 迭代->second.种类 == 迅捷搜::存储::值类型::整数 &&
                迭代->second.整数值 != 0)
                有编号 = true;
            break;
        }
    }
    if (!有编号) return 3;
    return 盘符断点有效(引擎, 盘符) ? 1 : 2;
}

bool 盘符断点清零(xjs_engine* 引擎, const std::string& 盘符) {
    if (引擎 == nullptr || 盘符.empty()) return false;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    std::vector<迅捷搜::存储::键值表> 数组;
    盘符数组_取(引擎, 数组);
    for (auto& 项 : 数组) {
        if (!找盘符项(项, 盘符)) continue;
        项["USN会话"] = 造整数值(0);
        项["USN编号"] = 造整数值(0);
        return 引擎->附加数据.置子表数组("盘符数组", std::move(数组));
    }
    return false;
}

}  // namespace 迅捷搜::引擎
