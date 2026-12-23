// 筛选器/文件筛选器.h
// 旧源：文件筛选器:18-260（文件筛选器：类型字节 0~255、名称表、后缀表、JSON 读写）
// 本层先落配置容器：0=全部、255=目录，其余类型字节由配置自定义；后缀仅保留原始逗号串供取JSON还原。
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace 迅捷搜::筛选器 {

struct 类型成员 {
    std::string 名称;
    std::uint8_t 类型 = 0;
    std::string 后缀;
    // 宿主图标的稳定主键（宿主解释，引擎只原样存取）：
    //   内置:<后缀|文件夹|全部>  /  插件:<插件id>/<图标标识>
    // 空 = 未选图标。旧 Filter.json 没有这个键时保持空，不影响分类/后缀行为。
    std::string 图标;
};

class 文件筛选器 {
public:
    static constexpr std::uint8_t 类型_全部 = 0;
    static constexpr std::uint8_t 类型_目录 = 255;
    static constexpr std::size_t 类型数 = 256;

    文件筛选器();

    // 旧源 文件筛选器:18-220：解析失败回退默认配置；越界/重复类型条目跳过。
    bool 从JSON(std::string_view JSON文本);
    // 旧源 :220-247：按类型字节升序输出，空槽跳过。
    std::string 取JSON() const;
    // 在同一把读锁内枚举非空类型（结果统计出口用，禁止访问器回调里再调本类写接口）。
    template <typename 访问器>
    void 遍历类型(访问器 &&访问) const {
        std::shared_lock<std::shared_mutex> 锁(m_锁);
        for (const auto &成员 : m_数组) {
            if (!成员.名称.empty()) {
                访问(成员);
            }
        }
    }

    // 旧源 :230-239：名称 → 类型字节；不存在 -1（保留名由 取项目名称类型 兜底）。
    int 取项目名称索引(std::string_view 名称) const;
    // 旧源 :241-258：未知名称按全部（0），目录/文件夹按 255。
    std::uint8_t 取项目名称类型(std::string_view 名称) const;
    // 旧源 文件筛选器 枚举入库口径：后缀（不含点，忽略大小写）→ 类型字节；无命中/空后缀返回 0=全部。
    std::uint8_t 取后缀类型(std::string_view 后缀) const;
    // 旧源 :258-280：空名称槽：255 显示“目录”，其余显示“全部”。
    std::string 取类型名称(std::uint8_t 类型) const;
    // 配置修订号：从JSON 成功写锁更新后递增；SQL 行缓存用它判断类型名缓存是否过期。
    std::uint64_t 修订号() const noexcept { return m_修订号.load(std::memory_order_acquire); }
    // 一次持读锁复制全部 256 个展示名，供行缓存批量刷新，避免每行取名称加锁。
    void 复制类型名称表(std::array<std::string, 类型数>& 输出) const;

    static std::string_view 默认JSON();

private:
    mutable std::shared_mutex m_锁;
    std::atomic<std::uint64_t> m_修订号{0};
    std::array<类型成员, 类型数> m_数组;
    // 后缀（大写、去首尾空白）→ 类型字节；在 从JSON 写锁内一次建好，
    // 扫描期 取后缀类型 只做一次哈希查表，避免每行遍历所有类型的逗号串。
    std::unordered_map<std::string, std::uint8_t> m_后缀表;
};

}  // namespace 迅捷搜::筛选器
