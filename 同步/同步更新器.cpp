// 同步/同步更新器.cpp
// 旧源：src/文件同步更新:756-1200（___同步添加/修改文件内容/重命名/删除 的改库段）
#include "同步更新器.h"
#include "../存储/文件属性压缩.h"
#include "../索引/文件路径索引.h"
#include "../索引/路径拼接.h"
#include "../平台/平台.h"
#include "../工具/时间戳.h"

#include <chrono>
#include <string>
#include <vector>

namespace 迅捷搜::同步 {

同步更新器::同步更新器(存储::数据库内存& 内存, 存储::名字池& 名字, 索引::索引集合& 索引,
                         评分::文件评分器* 评分器, 存储::默认查询顺序* 默认序,
                         迅捷搜::工具::性能统计* 统计表,
                         int 统计_评分计算添加, int 统计_评分计算重命名,
                         std::function<void(std::int32_t)> 别名移除,
                         std::function<std::uint8_t(std::string_view)> 取后缀类型,
                         存储::自定义字段集* 自定义字段,
                         std::shared_ptr<std::atomic<std::uint64_t>> 批内缓存代际,
                         const std::atomic<bool>* 统计开关)
    : m_内存(内存), m_名字(名字), m_索引(索引), m_评分器(评分器), m_默认序(默认序),
      m_统计表(统计表), m_统计_评分计算添加(统计_评分计算添加),
      m_统计_评分计算重命名(统计_评分计算重命名), m_统计开关(统计开关),
      m_别名移除(std::move(别名移除)),
      m_取后缀类型(std::move(取后缀类型)), m_自定义字段(自定义字段),
      m_缓存代际(批内缓存代际 ? std::move(批内缓存代际)
                              : std::make_shared<std::atomic<std::uint64_t>>(0)) {
    m_批内分配器 = 迅捷搜::平台::创建大页分配器();
    m_批内查表 = std::make_unique<迅捷搜::工具::平铺表>(*m_批内分配器);
    m_批内目录状态 = std::make_unique<迅捷搜::工具::平铺表>(*m_批内分配器);
    // D-232：构造期缓存字段描述（先例 盘符入库器.cpp）——每条事件此前要按字符串名
    // 哈希查表 7~9 次（添加）+ 修改/重命名各 3~5 次，写字段(const 字段*) 直写免查表。
    m_字段_文件编号 = 内存.取字段项("文件编号");
    m_字段_文件类型 = 内存.取字段项("文件类型");
    m_字段_文件大小 = 内存.取字段项("文件大小");
    m_字段_创建时间 = 内存.取字段项("创建时间");
    m_字段_修改时间 = 内存.取字段项("修改时间");
    m_字段_访问时间 = 内存.取字段项("访问时间");
    m_字段_文件属性 = 内存.取字段项("文件属性");
    m_字段_文件评分 = 内存.取字段项("文件评分");
    m_字段_父索引 = 内存.取字段项("父索引");
}

namespace {
// 评分器的「当前时间」口径 = 1601 起 UTC 秒（与 工具/时间戳.h 一致）
std::int64_t 当前数据库秒() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
               .count() +
           11644473600LL;
}

}  // namespace

std::string 同步更新器::取行完整路径(std::int32_t ID) const {
    std::string 路径;
    if (!索引::取完整路径(m_内存, m_名字, ID, 路径)) {
        return {};
    }
    return 路径;
}

std::string 同步更新器::组路径(std::int32_t 父ID, std::string_view 文件名) const {
    // 父路径前缀批内缓存：同批大量事件共享父目录，逐级上溯拼串只做一次（目录重命名全清）。
    // reserve 前缀+名字：避免「赋值时按前缀容量分配、append 名字再 realloc 一次」。
    std::string 路径;
    const auto 前缀 = m_批内父路径.find(父ID);
    if (前缀 != m_批内父路径.end()) {
        路径.reserve(前缀->second.size() + 文件名.size());
        路径 = 前缀->second;
    } else {
        路径 = 取行完整路径(父ID);
        if (路径.empty()) {
            return {};
        }
        if (!迅捷搜::平台::是路径分隔符(路径.back())) {
            路径.push_back(迅捷搜::平台::路径分隔符());
        }
        路径.reserve(路径.size() + 文件名.size());
        m_批内父路径.emplace(父ID, 路径);
    }
    路径.append(文件名);
    return 路径;
}

std::int16_t 同步更新器::计算评分(std::int32_t 父ID, std::string_view 文件名, bool 目录,
                                   std::int64_t 修改时间, std::int16_t 兜底) const {
    if (m_评分器 == nullptr || 文件名.empty()) {
        return 兜底;
    }
    const std::string 完整路径 = 组路径(父ID, 文件名);
    if (完整路径.empty()) {
        return 兜底;
    }
    return m_评分器->取文件评分(文件名, 完整路径, 目录, 修改时间, 当前数据库秒());
}

// 行所属卷：沿父索引走到根行（父索引 = -1），根行名就是盘符（"C:"、"D:"…）。
// 实测跨卷同号是常态（MFT 建库只落记录号），按编号反查父目录时必须靠它消歧。
char 同步更新器::行所在盘(std::int32_t ID) const {
    std::int32_t 当前 = ID;
    for (int 层 = 0; 层 < 64; ++层) {
        if (当前 < 0 || m_内存.取有效行地址(当前) == nullptr) {
            return 0;
        }
        const std::int32_t 父 = m_内存.取父索引(当前);
        if (父 < 0) {
            const std::int32_t 名索引 = m_内存.取文件名索引(当前);
            if (名索引 < 0) {
                return 0;
            }
            const std::string_view 名 = m_名字.取文本(static_cast<std::size_t>(名索引));
            if (名.empty()) {
                return 0;
            }
            const char 首 = 名.front();
            return (首 >= 'a' && 首 <= 'z') ? static_cast<char>(首 - 'a' + 'A') : 首;
        }
        当前 = 父;
    }
    return 0;
}

std::int32_t 同步更新器::按文件编号找目录ID(std::int64_t 文件编号, char 盘符) const {
    std::vector<std::int32_t> 候选;
    (void)m_索引.目录索引().查找映射(文件编号, 候选);
    if (候选.empty()) {
        return -1;
    }
    // A-2：原版 数据库:2331-2346 对**每个**候选都做根目录(盘符)比对，不匹配跳过；
    // 无匹配返回 -1。唯一候选同样要校验盘符——单候选跨卷/断链场景原版丢事件，
    // 不写错父（旧实现"唯一候选直返"会把文件挂到别卷同号目录）。
    const char 目标盘 = (盘符 >= 'a' && 盘符 <= 'z') ? static_cast<char>(盘符 - 'a' + 'A') : 盘符;
    for (const std::int32_t 行ID : 候选) {
        if (行所在盘(行ID) == 目标盘) {
            return 行ID;
        }
    }
    return -1;  // 同卷候选不存在 → 本卷该目录未入库（宁丢本次事件，不写错父目录）
}

std::int64_t 同步更新器::取文件编号(std::int32_t ID) const {
    return m_内存.取文件编号(ID);
}

bool 同步更新器::是否目录(std::int32_t ID) const {
    return m_内存.是否目录(ID);
}

std::int64_t 同步更新器::计算目录大小(std::int32_t 目录ID, bool 级联, int 深度) const {
    if (深度 > 索引::目录遍历最大深度) {
        return 0;  // 父链成环/超深：与 遍历目录下所有ID 同口径，防递归栈溢出
    }
    std::int64_t 合计 = 0;
    for (std::int32_t 子 = m_索引.子链().取首子ID(目录ID); 子 >= 0;
         子 = m_索引.子链().取下一兄弟(子)) {
        if (m_内存.取有效行地址(子) == nullptr) {
            continue;
        }
        if (m_内存.是否目录(子)) {
            if (级联) 合计 += 计算目录大小(子, true, 深度 + 1);
        } else {
            合计 += m_内存.取文件大小(子);  // 缓存偏移直读，免每子项字符串哈希查表
        }
    }
    return 合计;
}

std::int64_t 同步更新器::取文件大小(std::int32_t ID) const {
    if (ID < 0 || m_内存.取有效行地址(ID) == nullptr) return 0;
    return m_内存.取文件大小(ID);
}

void 同步更新器::提交默认序() {
    if (m_默认序 != nullptr) {
        m_默认序->提交插入();
    }
}

void 同步更新器::准备默认序归并() {
    if (m_默认序 != nullptr) {
        m_默认序->准备归并();
    }
}

bool 同步更新器::确认默认序归并() {
    return m_默认序 != nullptr && m_默认序->确认归并();
}

bool 同步更新器::默认序有待提交() const {
    return m_默认序 != nullptr && m_默认序->有待插入();
}

bool 同步更新器::有待压实删除() const {
    return m_默认序 != nullptr && m_默认序->待删除数() > 0;
}

void 同步更新器::准备压实删除() {
    if (m_默认序 != nullptr) {
        m_默认序->准备压实();
    }
}

bool 同步更新器::确认压实删除() {
    return m_默认序 != nullptr && m_默认序->确认压实();
}

void 同步更新器::压实待删除() {
    if (m_默认序 != nullptr) {
        m_默认序->压实待删除();
    }
}

std::size_t 同步更新器::默认序待提交数() const {
    return m_默认序 != nullptr ? m_默认序->待提交数() : 0;
}

void 同步更新器::增量更新目录大小(std::int32_t 父目录ID, std::int64_t 增量, bool 级联) {
    if (父目录ID < 0 || 增量 == 0) return;
    std::int32_t 当前 = 父目录ID;
    for (std::int32_t 层 = 0; 当前 >= 0 && 层 < 512; ++层) {
        if (m_内存.取有效行地址(当前) == nullptr) return;
        const std::int64_t 旧值 = m_内存.取文件大小(当前);
        const std::int64_t 新值 = 旧值 + 增量;
        // 目录大小是“子文件大小之和”的统计值，不可能为负；出现负值即账目错乱，
        // 而负值会让保存序列化的 写大小 直接判失败（退出保存弹“数据库保存失败”）。
        // 负值一律钳到 0 阻断污染扩散。
        m_内存.写字段(当前, 迅捷搜::存储::字段_文件大小, 新值 < 0 ? 0 : 新值);
        if (!级联) return;  // 默认口径：目录大小只统计直接子文件，不向更上级传播
        const std::int32_t 父 = m_内存.取父索引(当前);
        if (父 < 0 || 父 == 当前) return;
        当前 = 父;
    }
}

void 同步更新器::重算目录大小(std::int32_t 目录ID, bool 级联) {
    std::int32_t 当前 = 目录ID;
    // 父链最多 512 层，防御损坏库里的自指/环。
    for (std::int32_t 层 = 0; 当前 >= 0 && 层 < 512; ++层) {
        if (m_内存.取有效行地址(当前) == nullptr) {
            return;
        }
        m_内存.写字段(当前, 迅捷搜::存储::字段_文件大小, 计算目录大小(当前, 级联));
        const std::int32_t 父 = m_内存.取父索引(当前);
        if (父 < 0 || 父 == 当前) {
            return;
        }
        当前 = 父;
    }
}

void 同步更新器::重挂父(std::int32_t ID, std::int32_t 新父) {
    const std::int32_t 旧父 = m_内存.取父索引(ID);
    m_内存.写字段(ID, m_字段_父索引, 新父);
    if (旧父 >= 0) {
        m_索引.子链().摘除按值(旧父, ID);
    }
    if (新父 >= 0) {
        m_索引.子链().添加子ID(新父, ID);
    }
    if (旧父 == -1) {
        m_索引.根表().移除(ID);
    }
    if (新父 == -1) {
        m_索引.根表().加入(ID);
    }
}

void 同步更新器::摘除行(std::int32_t ID, bool 已批量摘链) {
    const std::int32_t 父 = m_内存.取父索引(ID);
    const std::int32_t 文件名索引 = m_内存.取文件名索引(ID);
    if (!已批量摘链) {
        // 逐行路径：从链头走到目标摘除（O(兄弟数)）；删除子树 走批量走链预摘除后置 已批量摘链
        if (父 >= 0) {
            m_索引.子链().摘除按值(父, ID);
        }
    }
    if (父 == -1) {
        m_索引.根表().移除(ID);
    }
    递增批内缓存代际();  // 删除改变父子链，其它更新器实例的批内缓存须整体失效
    m_内存.释放ID(ID);
    if (m_自定义字段 != nullptr) {
        m_自定义字段->删除文件ID(ID);
    }
    if (文件名索引 >= 0) {
        m_名字.删除引用(static_cast<std::size_t>(文件名索引));
    }
    // 原版 rg_BieMing_YiChuBiaoXiang：行释放同时移除其别名表项——否则已删行残留别名，
    // ID 复用后会拿到旧行的别名，且别名索引随删除无限累积。
    if (m_别名移除) {
        m_别名移除(ID);
    }
    // 批内子项缓存无需摘除：命中校验（行有效 + 父索引/名字索引 匹配）会让陈旧条目自愈。
}

void 同步更新器::修复目录映射(std::int64_t 目录磁盘编号, std::int32_t 父ID) {
    if (目录磁盘编号 == 0 || 父ID < 0) {
        return;
    }
    std::vector<std::int32_t> 已有映射;
    if (m_索引.目录索引().查找映射(目录磁盘编号, 已有映射)) {
        bool 已含目标 = false;
        // 目录编号只在卷内唯一，跨卷同号并存是常态（D-228）。这里只能摘"同卷"的
        // 陈旧映射，绝不能动其它卷同号目录的映射——否则该编号在本卷之外只剩一条，
        // 其它卷的 USN 事件会被挂到错卷目录（或按"父目录未入库"丢弃），且错误随
        // XJPX 段落盘跨重启持久。目标盘定不出来时一律不摘（宁留陈旧，勿删他人）。
        const char 目标盘 = 行所在盘(父ID);
        for (const std::int32_t 旧ID : 已有映射) {
            if (旧ID == 父ID) {
                已含目标 = true;  // 目标映射已在：绝不能再添加
            } else if (目标盘 != 0 && 行所在盘(旧ID) == 目标盘) {
                (void)m_索引.目录索引().删除映射(目录磁盘编号, 旧ID);
            }
        }
        if (已含目标) {
            return;
        }
    }
    // 添加映射 是排布数组 O(N) 插入且不去重：API 添加/重命名每条事件都走到这里，
    // 若映射已存在还继续插，同父映射会被重复堆几十万条，每次插入都是 2MB 级 memmove
    // （实测一次 2 万文件灌目录，仅此一处 14.2 秒），索引也会随运行无限膨胀。
    (void)m_索引.目录索引().添加映射(目录磁盘编号, 父ID);
}

}  // namespace 迅捷搜::同步
