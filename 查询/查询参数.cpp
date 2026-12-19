// 查询/查询参数.cpp
#include "查询参数.h"

#include "../平台/平台.h"

namespace 迅捷搜::查询 {

bool 搜索筛选条件::添加搜索父ID(std::int32_t ID, bool 递归子目录) {
    if (ID <= -1) {
        return false;  // 旧源 :1559
    }
    for (const auto& 项 : m_搜索父ID) {
        if (项.递归子目录 == 递归子目录 && 项.父ID == ID) {
            return false;
        }
    }
    搜索父ID 项;
    项.父ID = ID;
    项.递归子目录 = 递归子目录;
    m_搜索父ID.push_back(项);
    if (递归子目录) {
        m_包含递归子目录 = true;
    }
    return true;
}

bool 搜索筛选条件::覆盖全部根(const std::vector<std::int32_t> &根ID列表) const noexcept {
    if (范围不可满足()) {
        return false;  // 声明了范围但没解析到：绝不能当成"覆盖全部根"
    }
    if (m_搜索父ID.empty() || 根ID列表.empty()) {
        return false;
    }
    for (const std::int32_t 根 : 根ID列表) {
        bool 命中 = false;
        for (const auto &项 : m_搜索父ID) {
            if (项.父ID == 根 && 项.递归子目录) {
                命中 = true;
                break;
            }
        }
        if (!命中) {
            return false;
        }
    }
    return true;
}

bool 搜索筛选条件::搜索过程_是否允许搜索(const 父ID来源& 来源, std::int32_t ID) const noexcept {
    if (范围不可满足()) {
        return false;  // 声明了范围但一条都没解析到：本轮全拒（不能退化成全库）
    }
    if (m_搜索父ID.empty()) {
        return true;  // 没有硬性条件
    }
    std::int32_t 向上ID = ID;
    if (!来源.ID是否有效(向上ID)) {
        return false;
    }
    int 迭代次数 = 0;
    while (向上ID != -1 && 迭代次数 < 500) {
        if (!来源.ID在槽数内(向上ID)) {
            break;  // 旧源此处报警后跳出，最终返回假
        }
        if (!来源.ID是否有效(向上ID)) {
            break;
        }
        const std::int32_t 父ID = 来源.取父目录ID(向上ID);
        for (const auto& 项 : m_搜索父ID) {
            // 旧源 :1627：非自身、且该项不递归 → 不参与比较
            if (向上ID != ID && !项.递归子目录) {
                continue;
            }
            if (父ID == 项.父ID) {
                return true;
            }
        }
        if (!m_包含递归子目录) {
            return false;  // 不包含递归子目录：一层比较完就收工
        }
        if (父ID == -1) {
            break;  // 到根节点
        }
        向上ID = 父ID;
        ++迭代次数;
    }
    return false;
}

匹配目标类型 匹配目标_解析(匹配目标类型 指定, bool 形态为路径) noexcept {
    if (指定 != 匹配目标类型::自动) {
        return 指定;
    }
    return 形态为路径 ? 匹配目标类型::完整路径 : 匹配目标类型::完整文件名;
}

std::string 规范化搜索词(std::string_view 搜索词) {
    // 旧源 搜索查询:715：通配符分支整词只做 '/'→'\' 替换，不做整词补星。
    // 目录词补星由文本条件匹配器解析期间的 收到查找内容 事件【逐段】触发
    // （搜索查询:1322-1336，匹配算法:1174 每段调用），已移入
    // 匹配::构建条件项（G-14）：每段独立判定、首字符任意、`|` 混合通配段的左段照样补星。
    // 跨平台：Windows 形路径（盘符 / UNC）双分隔符都折成 '\'；POSIX 原生路径只认 '/'，
    // 文件名里的 '\' 是合法字符，不能替换成 '/'。
    const char 规范分隔符 = 平台::是Windows形路径(搜索词) ? '\\' : 平台::路径分隔符();
    std::string 结果;
    结果.reserve(搜索词.size());
    for (const char 字 : 搜索词) {
        if (字 != 规范分隔符 && 平台::是路径分隔符(搜索词, 字)) {
            结果.push_back(规范分隔符);
        } else {
            结果.push_back(字);
        }
    }
    return 结果;
}

}  // namespace 迅捷搜::查询
