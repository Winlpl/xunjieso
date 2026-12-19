// 引擎/引擎对象_内存明细.cpp
// D-238 引擎自报内存分项：数据库/名字池/索引/默认序/别名/同步队列/结果缓存。
#include "引擎对象.h"

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

namespace 迅捷搜::引擎 {

// ============================================================================
// D-238 内存明细：引擎自报分项（口径见 引擎对象.h 的 内存分项 注释）
//   旁表/配置类容器没有统一的内存接口，这里按"容量 + 节点"估：
//   map/set 节点 = 三指针 + 颜色 + 值，按 4 指针 + 值 计；string 只加 capacity。
// ============================================================================
namespace {
std::size_t 串表容量(const std::vector<std::string>& 表) noexcept {
    std::size_t 字节 = 表.capacity() * sizeof(std::string);
    for (const auto& 项 : 表) {
        字节 += 项.capacity();
    }
    return 字节;
}
}  // namespace

内存分项 统计引擎内存(const xjs_engine* 引擎) noexcept {
    内存分项 项;
    if (引擎 == nullptr) {
        return 项;
    }
    if (引擎->数据库) {
        项.数据表 = 引擎->数据库->内存占用字节();
        项.数据表账面 = 引擎->数据库->行数据占用字节();
        项.空ID数量 = 引擎->数据库->槽数() - 引擎->数据库->记录数量();
        项.空ID字节 = 项.空ID数量 * sizeof(std::int32_t);
    }
    项.文件名池 = 引擎->文件名池.内存占用字节();
    项.名字池槽表 = 引擎->文件名池.槽表字节();
    项.名字池特征 = 引擎->文件名池.特征字节();
    项.名字池排序表 = 引擎->文件名池.排序表字节();
    项.名字池成员数 = 引擎->文件名池.成员数();
    if (引擎->索引) {
        项.文件编号索引 = 引擎->索引->内存占用字节();
    }
    if (引擎->默认查询序) {
        项.默认查询序 = 引擎->默认查询序->内存占用字节();
        项.默认序成员数 = 引擎->默认查询序->成员数();
        项.默认序待归并 = 引擎->默认查询序->待提交数();
    }
    项.别名 = 引擎->别名索引.内存占用字节() + sizeof(引擎->别名表);
    for (const auto& 条目 : 引擎->别名表) {
        // unordered_map 节点 = 下一个指针 + 哈希 + 值（键与值是 int/string，值串单独计容量）
        项.别名 += sizeof(条目) + 2 * sizeof(void*) + 条目.second.capacity();
    }

    std::size_t 其它 = sizeof(xjs_engine);
    项.引擎结构 = sizeof(xjs_engine);
    项.同步字节 = 引擎->同步事件队列.内存占用字节();
    项.同步积压 = 引擎->同步事件队列.数量();
    其它 += 项.同步字节;
    // 字段表：字段数组 + 每项名称串 + 名称到下标哈希表
    项.字段表 = 引擎->数据库字段表.字段列表().capacity() * sizeof(存储::字段);
    for (const auto& 字段项 : 引擎->数据库字段表.字段列表()) {
        项.字段表 += 字段项.名称.capacity() + 2 * sizeof(void*);
    }
    项.字段表 += 引擎->数据库字段表.字段数() * (sizeof(std::string) + sizeof(std::size_t) + 2 * sizeof(void*));
    项.字段表 += 串表容量(引擎->可选字段注册);
    其它 += 项.字段表;
    项.排除目录 = 串表容量(引擎->排除目录);
    项.排除目录 += 引擎->同步监控盘.size() * (sizeof(std::string) + 4 * sizeof(void*));
    for (const auto& 盘 : 引擎->同步监控盘) {
        项.排除目录 += 盘.capacity();
    }
    其它 += 项.排除目录;
    // 路径别名配置：键/值两串 + 节点
    项.路径别名 = 引擎->路径别名配置.size() * (sizeof(std::pair<const std::string, std::string>) + 4 * sizeof(void*));
    for (const auto& 项2 : 引擎->路径别名配置) {
        项.路径别名 += 项2.first.capacity() + 项2.second.capacity();
    }
    其它 += 项.路径别名;
    // 附加数据（属性表）：条目少（盘符/保存时间/USN 断点…），按条目固定估 96B
    项.附加数据 = 引擎->附加数据.条目数() * 96;
    其它 += 项.附加数据;
    项.自定义字段 = 引擎->自定义字段.估算内存字节();
    // 结果对象「就绪待取走」图标 PNG：存在结果句柄里，不经过引擎字段，
    // 必须单独计入，否则 4096 张 128px PNG 会从内存自报里整个消失。
    项.图标字节 = 引擎->图标缓存字节.load(std::memory_order_relaxed);
    项.图标待处理 = static_cast<std::size_t>(引擎->图标待处理数.load(std::memory_order_relaxed));
    其它 += 项.图标字节;
    // 结果登记/待删队列：句柄指针级，按条目 3 指针估
    其它 += 引擎->结果登记.size() * (sizeof(void*) + 2 * sizeof(void*));
    其它 += 引擎->待删除结果.size() * (sizeof(void*) + 2 * sizeof(void*));
    项.其它 = 其它;
    return 项;
}

}  // namespace 迅捷搜::引擎
