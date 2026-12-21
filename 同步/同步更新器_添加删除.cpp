// 同步/同步更新器_添加删除.cpp
// 单条新增/删除/删除子树：父定位、查重、写字段、评分、目录索引与默认序维护。
#include "同步更新器.h"
#include "../存储/文件属性压缩.h"
#include "../索引/文件路径索引.h"
#include "../索引/路径拼接.h"
#include "../平台/平台.h"
#include "../工具/时间戳.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace 迅捷搜::同步 {

std::int32_t 同步更新器::添加(const 新增参数& 参数, std::int32_t 已知父ID) {
    if (参数.文件名.empty()) {
        return -1;
    }
    const std::int32_t 父ID = (已知父ID >= 0) ? 已知父ID
                                              : 按文件编号找目录ID(参数.父目录编号, 参数.盘符);
    if (父ID < 0 || m_内存.取有效行地址(父ID) == nullptr || !m_内存.是否目录(父ID)) {
        return -1;  // 旧源 :776-794：父目录不存在 / 不是目录 → 拒绝
    }
    // API 路径事件已拿到权威父行；若目录索引里该磁盘编号缺失/错位，用这次已知关系补回，
    // 后续同一目录的 USN 事件也能按编号找到父行（老库索引片段可能落后于行区）。
    if (已知父ID >= 0 && 参数.父目录编号 != 0) {
        修复目录映射(参数.父目录编号, 已知父ID);
    }
    if (查同父同名(父ID, 参数.文件名) >= 0) {
        return -2;  // 同父同名已存在：不能重复添加（-2 供调用方区分"重复事件"，免于再查一次）
    }

    const std::int32_t 文件名索引 = m_名字.新建(参数.文件名);  // 查重复用并 +1 引用
    if (文件名索引 < 0) {
        return -1;
    }
    const std::int32_t ID = m_内存.分配ID(true);
    if (ID < 0) {
        m_名字.删除引用(static_cast<std::size_t>(文件名索引));
        return -1;
    }
    // 复用空槽：先清掉可能残留的自定义字段值，避免旧 ID 数据串到新文件。
    if (m_自定义字段 != nullptr) {
        m_自定义字段->删除文件ID(ID);
    }
    m_内存.置文件名索引(ID, 文件名索引);
    重挂父(ID, 父ID);
    // D-460：路径托管行在真正落行时才领号，失败路径不消耗号码；分配后本行生命周期内不变。
    const std::int64_t 文件编号 =
        参数.使用路径托管号 ? m_内存.分配路径托管号() : 参数.文件编号;
    m_内存.写字段(ID, m_字段_文件编号, 文件编号);
    /* 只补“未知/全部”的入参：USN/API 新建与重命名一直传 1，而重扫对账已经算好类型；
       后者若也逐行回调筛选表，会在百万级补建时白付一次大写化 + 共享锁。 */
    const std::int32_t 实际文件类型 =
        参数.目录 ? 存储::文件类型_目录
                  : ((m_取后缀类型 && 参数.文件类型 <= 1)
                         ? static_cast<std::int32_t>(m_取后缀类型(取文件名后缀(参数.文件名)))
                         : 参数.文件类型);
    m_内存.写字段(ID, m_字段_文件类型, 实际文件类型);
    // 旧源 :825-828：大小不允许负数（-1 会写成 6 字节全 FF = 256TB）
    m_内存.写字段(ID, m_字段_文件大小, 参数.目录 ? 0 : (参数.文件大小 < 0 ? 0 : 参数.文件大小));
    m_内存.写字段(ID, m_字段_创建时间, 参数.创建时间);
    m_内存.写字段(ID, m_字段_修改时间, 参数.修改时间);
    m_内存.写字段(ID, m_字段_访问时间, 参数.访问时间);
    m_内存.写字段(ID, m_字段_文件属性, 存储::压缩文件属性(static_cast<std::uint32_t>(参数.文件属性)));
    // 旧源 ___同步添加：查重后按「文件名 + 完整路径 + 时间」算评分写行（不是恒 0）。
    {
        std::optional<迅捷搜::工具::性能统计::计时> 评分计时;
        if (m_统计表 != nullptr && m_统计_评分计算添加 >= 0 && 统计启用()) {
            评分计时.emplace(*m_统计表, m_统计_评分计算添加, true);
        }
        m_内存.写字段(ID, m_字段_文件评分, 计算评分(父ID, 参数.文件名, 参数.目录, 参数.修改时间, 参数.评分));
    }
    if (参数.目录) {
        m_索引.目录索引().添加映射(文件编号, ID);
    }
    // 批内子项缓存维护：目录已建表时新行立即可查（否则下次查询会命中过期的未命中负缓存）
    批内缓存插入(父ID, 文件名索引, ID);
    递增批内缓存代际();  // 通知其它更新器实例（重扫/消费各一）其批内缓存已过时
    // 旧源 数据库_添加ID → 数据库_默认查询_添加ID：新行必须进默认查询序，
    // 否则搜索「默认查询序」直读数组看不到新文件（新建 RTF 搜不到的真正末环）。
    if (m_默认序 != nullptr) {
        m_默认序->添加ID(ID);
        新增行待可见.fetch_add(1, std::memory_order_relaxed);
    }
    return ID;
}

bool 同步更新器::修改(std::int32_t ID, std::int64_t 创建时间, std::int64_t 修改时间,
                       std::int64_t 访问时间, std::int64_t 文件大小, std::int32_t 文件属性,
                       bool 目录) {
    if (m_内存.取有效行地址(ID) == nullptr) {
        return false;  // 旧源 :971：行已被标记 NULL
    }
    // 旧源 :876-883：行类型与事件类型不一致（目录被原地替换成同名文件等竞态）→ 拒绝本次修改
    if (目录 != m_内存.是否目录(ID)) {
        return false;
    }
    // 旧源 文件同步更新:876-923：修改事件只写时间/大小/属性，**不重算评分、
    // 不移动默认查询序**。评分只在添加/重命名（路径变化）时重算，避免每次写入都
    // 变更默认视图位置（P2-12）。
    m_内存.写字段(ID, m_字段_创建时间, 创建时间);
    m_内存.写字段(ID, m_字段_修改时间, 修改时间);
    m_内存.写字段(ID, m_字段_访问时间, 访问时间);
    if (!目录) {
        // 旧源 :920-923：目录大小是统计值，不随磁盘原始大小变化；
        // 文件大小 < 0 表示本事件未取到大小（USN 修改事件不带大小），保留库内旧值。
        if (文件大小 >= 0) {
            m_内存.写字段(ID, m_字段_文件大小, 文件大小);
        }
    }
    m_内存.写字段(ID, m_字段_文件属性, 存储::压缩文件属性(static_cast<std::uint32_t>(文件属性)));
    return true;
}

bool 同步更新器::重命名(std::int32_t ID, std::string_view 新文件名, std::int64_t 新父目录编号,
                         std::int32_t 文件类型, std::int16_t 新评分, std::int32_t 已知新父ID) {
    if (新文件名.empty() || m_内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    // D-460：文件编号是行的不可变身份（真实 FILEID 或路径托管号）。改名/移动只改名字与父指针，
    // 不改编号、不重算后代、也不迁移目录编号索引映射（映射键仍指向本行 ID）。
    const std::int32_t 旧名索引 = m_内存.取文件名索引(ID);
    // P2-10 / 旧源 :1087-1105：重命名评分随身迁移 = 新路径评分 + (旧存储分 − 旧路径评分)。
    // 旧路径分必须在改名/改父之前算，否则基准漂移会把宿主手工加分吃掉。
    const std::int32_t 旧父ID = m_内存.取父索引(ID);
    const std::int16_t 旧存储分 = static_cast<std::int16_t>(m_内存.取文件评分(ID));
    std::int16_t 旧路径分 = 0;
    const bool 迁移评分 = (m_评分器 != nullptr && 旧名索引 >= 0);
    if (迁移评分) {
        旧路径分 = 计算评分(旧父ID, m_名字.取文本(static_cast<std::size_t>(旧名索引)),
                             m_内存.是否目录(ID), m_内存.取修改时间(ID), 0);
    }
    std::int32_t 新名索引 = -1;
    if (旧名索引 >= 0 &&
        m_名字.取文本(static_cast<std::size_t>(旧名索引)) == 新文件名) {
        新名索引 = 旧名索引;  // 改名前后同名：复用原槽，不新建也不再领引用（D-464）
    } else {
        新名索引 = m_名字.新建(新文件名);  // 查重复用并 +1 引用
        if (新名索引 < 0) {
            return false;
        }
    }
    if (m_默认序 != nullptr) {
        m_默认序->删除ID(ID);  // 旧名/旧评分先在默认序里摘除，改完再插回
    }
    m_内存.置文件名索引(ID, 新名索引);
    if (旧名索引 >= 0 && 旧名索引 != 新名索引) {
        m_名字.删除引用(static_cast<std::size_t>(旧名索引));
    }

    // 新父按编号反查：用本行所属卷消歧（跨卷同号目录会把改名后的行挂到别卷去）
    const char 本行盘 = 行所在盘(ID);
    const std::int32_t 新父ID = (已知新父ID >= 0)
                                    ? 已知新父ID
                                    : 按文件编号找目录ID(新父目录编号, 本行盘);
    if (已知新父ID >= 0 && 新父目录编号 != 0) {
        修复目录映射(新父目录编号, 已知新父ID);
    }
    if (新父ID < 0) {
        // 新父未入库：保持原父，等父目录事件到达后由后续重命名/添加修正（旧源重命名不因父缺失回滚）
    } else if (新父ID != m_内存.取父索引(ID)) {
        重挂父(ID, 新父ID);
    }
    // 批内缓存维护：(生效父,新名) 插入（(旧父,旧名) 旧条目由命中校验自愈，无需摘除）；
    // 目录改名使后代完整路径前缀全部变化 → 父路径前缀缓存全清
    // （在下方 计算评分 前清，保证本行按新路径算分）。
    批内缓存插入(m_内存.取父索引(ID), 新名索引, ID);
    递增批内缓存代际();
    if (m_内存.是否目录(ID)) {
        std::unordered_map<std::int32_t, std::string>().swap(m_批内父路径);
    }
    const bool 是目录 = m_内存.是否目录(ID);
    /* 同 添加：重命名调用方只给“未知(1)”，带后缀表时按最终文件名重算；已知类型不重复查表。 */
    const std::int32_t 实际文件类型 =
        是目录 ? 存储::文件类型_目录
               : ((m_取后缀类型 && 文件类型 <= 1)
                      ? static_cast<std::int32_t>(m_取后缀类型(取文件名后缀(新文件名)))
                      : 文件类型);
    m_内存.写字段(ID, m_字段_文件类型, 实际文件类型);
    const std::int32_t 计分父ID = (新父ID >= 0) ? 新父ID : m_内存.取父索引(ID);
    {
        std::optional<迅捷搜::工具::性能统计::计时> 评分计时;
        if (m_统计表 != nullptr && m_统计_评分计算重命名 >= 0 && 统计启用()) {
            评分计时.emplace(*m_统计表, m_统计_评分计算重命名, true);
        }
        std::int16_t 最终分 = 计算评分(计分父ID, 新文件名, m_内存.是否目录(ID),
                                     m_内存.取修改时间(ID), 新评分);
        if (迁移评分) {
            const std::int32_t 迁移 = static_cast<std::int32_t>(最终分) +
                                      static_cast<std::int32_t>(旧存储分) -
                                      static_cast<std::int32_t>(旧路径分);
            最终分 = static_cast<std::int16_t>(std::clamp(迁移, -32768, 32767));
        }
        m_内存.写字段(ID, m_字段_文件评分, 最终分);
    }
    if (m_默认序 != nullptr) {
        m_默认序->添加ID(ID);
    }
    return true;
}

bool 同步更新器::删除(std::int32_t ID, bool 维护默认序, bool 已批量摘链) {
    if (m_内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    if (维护默认序 && m_默认序 != nullptr) {
        m_默认序->移除ID(ID);  // 行释放：记进默认序删除缓冲，批末一次 O(N) 压实（D-225，不在此处物理搬移）
    }
    if (m_内存.是否目录(ID)) {
        m_索引.目录索引().删除映射(m_内存.取文件编号(ID), ID);
    }
    摘除行(ID, 已批量摘链);
    return true;
}

// 旧源 ___同步删除 -> 数据库_取目录下所有ID + 数据库_删除ID数组：
// 目录事件不会为每个子项单独发事件，必须由父行一次性枚举整棵子树。
std::size_t 同步更新器::枚举子树ID(std::int32_t 目录ID,
                                std::vector<std::int32_t>& 输出, bool* 完整) const {
    if (完整 != nullptr) *完整 = false;
    if (m_内存.取有效行地址(目录ID) == nullptr) {
        return 0;
    }
    if (完整 != nullptr) *完整 = true;
    const std::size_t 起始 = 输出.size();
    输出.push_back(目录ID);  // 遍历目录下所有ID 不含根自身，这里补上
    (void)索引::遍历目录下所有ID(m_内存, m_索引.子链(), 目录ID, /*含子树*/ true,
                              [&输出](std::int32_t 行ID) {
                                  输出.push_back(行ID);
                                  return 0;  // 不提前停止
                              }, 完整);
    return 输出.size() - 起始;
}

bool 同步更新器::删除子树(std::int32_t ID, std::vector<std::int32_t> &被删除ID) {
    被删除ID.clear();
    if (m_内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    // 单行/空目录快速路径：不枚举、不建待删列表、不建两个集合。
    // 直接 删除() 走 摘除按值；大目录已有前驱表时 O(1) 摘链（表命中），
    // 小目录仍是一次走链，和批量路径的摘链成本同级，但省掉全部临时容器。
    if (!m_内存.是否目录(ID) || m_索引.子链().取首子ID(ID) < 0) {
        if (!删除(ID, true, false)) {
            return false;
        }
        被删除ID.push_back(ID);
        return true;
    }
    // 环防护收口：复用 枚举子树ID -> 索引::遍历目录下所有ID，它自带 500 层深度上限、
    // 每目录 槽数+1 走链上限、父索引校验（僵尸跳过）。原先自写 BFS 无任何上限：
    // A<->B 互挂成环时 待遍历 无限 push，而本函数在 处理一条 的**写锁内**执行 ——
    // 写锁永不释放，搜索/写入全部阻塞（整引擎假死）。
    // 顺带修正：父索引校验使“改挂到别处、旧链残留”的僵尸不再被当作本子树删除。
    std::vector<std::int32_t> 待删;
    bool 完整 = false;
    (void)枚举子树ID(ID, 待删, &完整);
    if (待删.empty()) {
        return false;  // 枚举失败：宁可不删，也不能只删根把子项变成孤儿
    }
    if (待删.size() == 1) {
        // 枚举被截断（环/超深/链长上限）且确认还有首子时，宁可拒绝半删；枚举完整时
        // 只枚举到根只可能是首子已失效（死行/错父），直接删根不会漏掉有效子项。
        if (!完整 && m_内存.是否目录(ID) && m_索引.子链().取首子ID(ID) >= 0) {
            return false;
        }
        return 删除(ID, true, false) ? (被删除ID.push_back(ID), true) : false;
    }
    if (!完整) {
        // 环/超深/链长截断：先判断是否有重复 ID。重复说明是环/损坏链，退回旧批量
        // 路径（它自带去重与链长上限）；没有重复则宁可拒绝，不能让旧路径只删掉
        // 已枚举的一部分、把深层兄弟留成不可达孤儿。
        std::sort(待删.begin(), 待删.end());
        if (std::adjacent_find(待删.begin(), 待删.end()) != 待删.end()) {
            return 删除多行(待删, 被删除ID);
        }
        return false;
    }
    return 删除整树(待删, 被删除ID);
}

bool 同步更新器::删除整树(const std::vector<std::int32_t>& 待删ID,
                        std::vector<std::int32_t>& 已删除ID) {
    已删除ID.clear();
    std::vector<std::int32_t> 有效;
    有效.reserve(待删ID.size());
    for (const std::int32_t 行ID : 待删ID) {
        if (m_内存.取有效行地址(行ID) != nullptr) {
            有效.push_back(行ID);
        }
    }
    if (有效.empty()) {
        return true;
    }
    if (m_默认序 != nullptr) {
        m_默认序->移除ID数组(有效);
    }
    // 完整子树：每个目录的全部直接子项都在本批释放，头槽置 -1 即可，逐子摘链全省。
    for (const std::int32_t 行ID : 有效) {
        if (m_内存.是否目录(行ID)) {
            m_索引.子链().清空目录子链(行ID);
        }
    }
    // 根目录的父不在子树内：只把这一个孩子从外部父链摘掉（大目录走前驱表 O(1)）。
    const std::int32_t 根ID = 有效.front();
    const std::int32_t 根父 = m_内存.取父索引(根ID);
    if (根父 >= 0) {
        // 不为此单次摘链新建前驱表：整树删除已顺手清掉子树内所有大目录表，
        // 根父若还没表就按整条兄弟链走一遍，避免多出一份大目录表的内存。
        m_索引.子链().摘除按值(根父, 根ID, false);
    }
    for (auto 迭代 = 有效.rbegin(); 迭代 != 有效.rend(); ++迭代) {
        if (删除整树行(*迭代)) {
            已删除ID.push_back(*迭代);
        }
    }
    return true;
}

bool 同步更新器::删除整树行(std::int32_t ID) {
    if (m_内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    if (m_内存.是否目录(ID)) {
        m_索引.目录索引().删除映射整树(m_内存.取文件编号(ID), ID);
    }
    摘除行(ID, true);
    return true;
}

bool 同步更新器::删除多行(const std::vector<std::int32_t>& 待删ID,
                        std::vector<std::int32_t>& 已删除ID) {
    已删除ID.clear();
    std::vector<std::int32_t> 有效;
    有效.reserve(待删ID.size());
    for (const std::int32_t 行ID : 待删ID) {
        if (m_内存.取有效行地址(行ID) != nullptr) {
            有效.push_back(行ID);
        }
    }
    if (有效.empty()) {
        return true;
    }
    // 默认查询序整批物理压实**一次**（原版 删除ID数组EX 口径：K 行删除只付一次 O(N) 压实，
    // 逐行压实是 O(K×N)——大目录删除分钟级灾难）。必须在行释放前做：定位需行键。
    if (m_默认序 != nullptr) {
        m_默认序->移除ID数组(有效);
    }
    // 原版 数据库_删除ID数组 的 按父一次走链批量摘链（rg_YiZouLianDeFu 位图，vpkg_数据库.cpp
    // :3160-3188）：每个出现的父目录只走一遍链、一次摘掉链上全部待删孩子——逐行 摘除按值
    // 是 O(K×兄弟数)（原版注释：整树删除同一父 K 个孩子逐个摘 → 平方走链是分钟级灾难）。
    {
        const std::unordered_set<std::int32_t> 待删集(有效.begin(), 有效.end());
        std::unordered_set<std::int32_t> 已走父;
        // 环兜底：正常一条链的长度 < 槽数；父链被损坏成 A<->B 环时走满上限即停，
        // 否则下面的 while 永不退出（在写锁内 = 整引擎假死）。
        const std::size_t 上限 = m_索引.子链().走链上限();
        for (const std::int32_t 行ID : 有效) {
            const std::int32_t 父 = m_内存.取父索引(行ID);
            if (父 < 0 || 已走父.contains(父)) {
                continue;
            }
            已走父.insert(父);
            std::int32_t 前ID = -1;
            std::int32_t 子 = m_索引.子链().取首子ID(父);
            for (std::size_t 步 = 0; 子 >= 0 && 步 < 上限; ++步) {
                const std::int32_t 下一 = m_索引.子链().取下一兄弟(子);
                if (待删集.contains(子)) {
                    m_索引.子链().摘除(父, 前ID, 子);  // 带前驱 O(1) 摘除
                } else {
                    前ID = 子;
                }
                子 = 下一;
            }
        }
    }
    // 删除 返回假只有一种原因：该行已在本批被前面的重复项释放（环/自指枚举会重复回调
    // 同一 ID）。这是枚举去重问题，不是删除失败，故本函数不设失败返回（恒真）。
    for (auto 迭代 = 有效.rbegin(); 迭代 != 有效.rend(); ++迭代) {
        if (删除(*迭代, false, true)) {
            已删除ID.push_back(*迭代);
        }
    }
    return true;
}


}  // namespace 迅捷搜::同步
