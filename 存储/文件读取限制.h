// 存储/文件读取限制.h
// 旧源：数据库:22-38 `文件黑白名单` + :40 `通配符文件读取过滤数组` + :42-334 `限制文件读取`
//       （类_初始化默认名单 / 取读取上限字节 / 批量添加白名单·黑名单 / 文件是否可读取 /
//         从JSON载入 / 取过滤项 / 取JSON）
//
// 定位：内容读取的白名单（放开哪些文本）+ 黑名单（整树屏蔽哪些目录）+ 大小限制。
// 纯内存配置，由 m_互斥锁 保护；收口在 数据库_取文件内容视图（本层只判「能不能读」）。
// 不随数据库保存 —— 引擎重建即回到类内默认值，宿主每次启动都要重新设置。
// 读路径在内核里是每文件一次：黑名单命中即拒（优先于白名单），白名单为空 = 不作限制。
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::公共 {
struct JSON值;
}

namespace 迅捷搜::存储 {

// 旧源 数据库:22 一条读取过滤规则（白名单/黑名单共用此结构，JSON 里就是一个对象）
struct 文件黑白名单 {
    std::string 通配符;          // UTF-8；Windows 形路径的分隔符归一到当前平台，POSIX 原生 '\\' 保留
    std::string 说明;            // 仅供界面列表显示，不参与匹配；Get 原样回显
    std::int64_t 限制大小 = 0;   // 单位 M；仅白名单生效，且只能在全局上限之下再收紧；0=跟随全局
    bool 匹配路径 = false;       // 由 置通配符 按「规则里有没有平台分隔符」算出，不读 JSON

    // 旧源 :294 `置通配符`：分隔符统一成当前平台分隔符，并算出比对文件名还是完整路径
    void 置通配符(std::string_view 值);
};

// 旧源 数据库:42 `限制文件读取`
class 文件读取限制 {
public:
    // 旧源 :44 读取大小限制=0（不设置限制）时的单次读取硬上限（200M）
    static constexpr std::int64_t 单次读取上限 = 209715200;
    static constexpr std::int64_t 每M字节 = 1024 * 1024;

    文件读取限制();  // 旧源 :51 类_初始化：默认 2M + 内置白/黑名单

    文件读取限制(const 文件读取限制&) = delete;
    文件读取限制& operator=(const 文件读取限制&) = delete;

    // 旧源 :131/:137 读取大小限制（单位 M；0=不设置限制）
    void 置文件读取大小限制(std::int64_t 兆字节) noexcept {
        m_限制读取大小.store(兆字节, std::memory_order_relaxed);
    }
    std::int64_t 取文件读取大小限制() const noexcept {
        return m_限制读取大小.load(std::memory_order_relaxed);
    }
    // 旧源 :76 生效的单次读取上限（字节）：限制为 0 → 内置 200M
    std::int64_t 取读取上限字节() const noexcept;

    // 旧源 :142/:154 添加一条规则（空通配符直接丢弃：空串会匹配到空文件名）
    void 添加白名单(std::string_view 通配符, std::string_view 说明);
    void 添加黑名单(std::string_view 通配符, std::string_view 说明);
    // 旧源 :87/:106 批量添加：分号分隔的一批通配符，共用一个说明
    void 批量添加白名单(std::string_view 分号列表, std::string_view 说明);
    void 批量添加黑名单(std::string_view 分号列表, std::string_view 说明);

    std::size_t 白名单数量() const;
    std::size_t 黑名单数量() const;

    // 旧源 :166 文件是否可读取：先卡全局上限 → 黑名单命中即拒 → 白名单为空放行 →
    // 白名单逐条试（条目自带 限制大小 只能在全局之下再收紧）
    bool 文件是否可读取(std::string_view 文件名, std::string_view 完整路径,
                       std::int64_t 文件大小) const;

    // 旧源 :233 从JSON载入（部分更新：只替换 JSON 里出现的字段；名单整体替换，空数组即清空）
    bool 从JSON载入(std::string_view JSON文本);
    // 旧源 :304 取JSON：字段与 从JSON载入 一致，每条规则固定输出 通配符/限制大小/说明 三键
    std::string 取JSON() const;

private:
    文件黑白名单 取过滤项(const 公共::JSON值& 源) const;

    std::atomic<std::int64_t> m_限制读取大小{0};
    mutable std::mutex m_互斥锁;
    std::vector<文件黑白名单> m_白名单;
    std::vector<文件黑白名单> m_黑名单;
};

}  // namespace 迅捷搜::存储
