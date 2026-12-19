// 结果/用户输入.cpp
// 旧源：搜索查询:1655-1856 搜索输入管理器 的实现体
#include "用户输入.h"

#include "../公共/JSON读取.h"

#include <cmath>
#include <limits>

namespace 迅捷搜::结果 {

namespace {

// Lua 预算钳制：double→int64 越界在 C++ 是未定义行为（1e300 / 超 int64 整数字面量都能触发），
// 所以先按 double 范围收敛再转。极大正值 = 不限（与 0 同效），负值由 取Lua时间预算毫秒 收敛为 0。
std::int64_t 钳制Lua预算(const 公共::JSON值 &值) {
    if (值.是整数) {
        return 值.整数值;
    }
    constexpr double 界 = 9223372036854775808.0;  // 2^63：double 能精确表示
    if (!std::isfinite(值.数字)) {
        return 值.数字 > 0 ? std::numeric_limits<std::int64_t>::max()
                           : std::numeric_limits<std::int64_t>::min();  // inf/NaN 一律不进转换
    }
    if (值.数字 >= 界) {
        return std::numeric_limits<std::int64_t>::max();
    }
    if (值.数字 <= -界) {
        return std::numeric_limits<std::int64_t>::min();
    }
    return static_cast<std::int64_t>(值.数字);
}

}  // namespace

bool 搜索筛选::从JSON载入(const std::string &JSON文本) {
    // 整体替换：新值先装到局部，全部键校验通过才提交 —— 失败时本对象保持原样（由调用方整趟拒绝）
    搜索筛选 新值;
    if (JSON文本.empty()) {
        *this = std::move(新值);  // NULL/空文本 = 不过滤：必须清掉上一趟的范围/内容词/预算
        return true;
    }
    公共::JSON值 根;
    std::string 解析错误;
    if (!公共::解析JSON(JSON文本, 根, 解析错误)) {
        return false;  // 坏 JSON 不能静默沿用上一趟的筛选
    }
    if (根.类型 != 公共::JSON类型::对象) {
        return false;
    }
    if (const 公共::JSON值 *范围 = 根.取("搜索范围"); 范围 != nullptr) {
        if (范围->类型 != 公共::JSON类型::数组) {
            return false;
        }
        for (const auto &项 : 范围->数组) {
            if (项.类型 != 公共::JSON类型::对象) {
                return false;
            }
            const 公共::JSON值 *路径 = 项.取("路径");
            // 空路径没有语义（取文件路径ID("") 恒 miss），直接拒绝而不是留脏条目
            if (路径 == nullptr || 路径->类型 != 公共::JSON类型::字符串 || 路径->字符串.empty()) {
                return false;
            }
            搜索筛选条目 条目;
            条目.路径 = 路径->字符串;
            // 递归子目录必须是布尔：写 0/"false"/null 以前会落到默认 true，把"仅本层"放大成整棵盘
            if (const 公共::JSON值 *递归 = 项.取("递归子目录"); 递归 != nullptr) {
                if (递归->类型 != 公共::JSON类型::布尔) {
                    return false;
                }
                条目.递归子目录 = 递归->布尔;
            }
            新值.搜索范围.push_back(std::move(条目));
        }
    }
    if (const 公共::JSON值 *内容 = 根.取("内容包含"); 内容 != nullptr) {
        if (内容->类型 != 公共::JSON类型::字符串) {
            return false;
        }
        新值.内容包含 = 内容->字符串;
    }
    if (const 公共::JSON值 *预算 = 根.取("Lua时间预算毫秒"); 预算 != nullptr) {
        if (预算->类型 != 公共::JSON类型::数字) {
            return false;
        }
        新值.Lua时间预算毫秒 = 钳制Lua预算(*预算);
    }
    *this = std::move(新值);
    return true;
}

std::int32_t 用户输入管理器::写内容(std::string_view 文本, 查询::搜索类型 类型,
                                    const std::string &筛选JSON) {
    // 先解析筛选再落状态：失败时不半更新（否则会出现"新词配旧范围"，比整趟拒绝更难排查）
    搜索筛选 装配后;
    if (!装配后.从JSON载入(筛选JSON)) {
        return 0;
    }
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        m_搜索词.assign(文本);
        m_筛选 = std::move(装配后);
        // 类型与搜索词同临界区写入，避免并发提交时类型错位（旧源 :1849-1851）
    }
    置搜索类型(类型);
    // 旧源 :1852 搜索指纹 = m_搜索指纹.加(1) + 1（先加后取，从 1 起）
    const std::int32_t 指纹 = m_搜索指纹.fetch_add(1, std::memory_order_relaxed) + 1;
    return 指纹;
    // 旧源 :1854 写完还 m_输入计次.加(1) 唤醒搜索线程——线程调度属引擎层（8-A 接线）
}

std::string 用户输入管理器::取内容() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_搜索词;
}

bool 用户输入管理器::搜索词是否为空() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_搜索词.empty();
}

查询::搜索类型 用户输入管理器::取用户输入类型() const {
    // 旧源 :1698-1710：SQL语句 不应该使用此方法来检测哦——非通配/正则一律回退通配符
    const 查询::搜索类型 类型 = 搜索类型();
    if (类型 == 查询::搜索类型::通配符 || 类型 == 查询::搜索类型::正则) {
        return 类型;
    }
    return 查询::搜索类型::通配符;
}

bool 用户输入管理器::是否搜索完成(std::int32_t 指纹) const {
    if (指纹 != 取本次搜索指纹()) {  // 与本次搜索的指纹不一致!
        return true;
    }
    return m_搜索完成指纹.load(std::memory_order_acquire) == 指纹;
}

查询::搜索筛选条件 用户输入管理器::拷贝搜索条件(std::int32_t (*路径转ID)(const std::string &)) const {
    // 旧源 :1775-1785 锁内仅逐元素拷出到私有数组（临界区最小化），锁外路径→ID 解析
    std::vector<搜索筛选条目> 范围;
    std::string 内容词;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        范围 = m_筛选.搜索范围;
        内容词 = m_筛选.内容包含;
    }
    查询::搜索筛选条件 条件;
    条件.内容包含 = 内容词;
    if (路径转ID == nullptr) {
        return 条件;  // 解析器未注入：范围本轮不落（调用方决定语义，声明条数也保持 0）
    }
    // 声明条数先记账：下面解析失败的条目会被跳过，全部失败时本轮必须全拒（不能退化全库）
    条件.置声明范围条数(范围.size());
    for (const 搜索筛选条目 &条目 : 范围) {
        const std::int32_t ID = 路径转ID(条目.路径);
        if (ID != -1) {
            条件.添加搜索父ID(ID, 条目.递归子目录);
        }
    }
    return 条件;
}

std::int64_t 用户输入管理器::取Lua时间预算毫秒() const {
    std::int64_t 值 = 0;
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        值 = m_筛选.Lua时间预算毫秒;
    }
    if (值 < 0) {
        return 0;  // 负数按"不限"收敛, 不把非法值带进超时检查
    }
    return 值;
}

}  // namespace 迅捷搜::结果
