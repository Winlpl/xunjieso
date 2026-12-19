// 评分/文件评分器_关键词.cpp
// 文件名/路径关键词的 AC 自动机、平台默认词表与进程内共享词表。
#include "文件评分器内部.h"
#include "评分规则.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {
namespace {

class 词匹配器 {
public:
    struct 节点 {
        std::vector<std::pair<std::uint8_t, std::int32_t>> 子;
        std::int32_t 失配 = 0;
        std::int32_t 终止链 = -1;
        std::int32_t 自身分 = 0;
        std::int32_t 深度 = 0;
    };

    void 重置() {
        m_节点.clear();
        m_节点.emplace_back();
        m_转移.clear();
        m_宽度 = 0;
        m_列.fill(0);
        m_列字节.clear();
        m_列字节.push_back(0);
    }

    void 插入(std::string_view 模式, std::int32_t 分数) {
        if (模式.empty()) return;
        std::int32_t 当前 = 0;
        for (char 字符 : 模式) {
            std::uint8_t 值 = static_cast<std::uint8_t>(字符);
            if (值 >= 'A' && 值 <= 'Z') 值 = static_cast<std::uint8_t>(值 | 0x20);
            std::int32_t 子 = -1;
            for (const auto& 项 : m_节点[static_cast<std::size_t>(当前)].子) {
                if (项.first == 值) {
                    子 = 项.second;
                    break;
                }
            }
            if (子 < 0) {
                子 = static_cast<std::int32_t>(m_节点.size());
                m_节点[static_cast<std::size_t>(当前)].子.emplace_back(值, 子);
                m_节点.emplace_back();
                m_节点[static_cast<std::size_t>(子)].深度 =
                    m_节点[static_cast<std::size_t>(当前)].深度 + 1;
            }
            当前 = 子;
        }
        m_节点[static_cast<std::size_t>(当前)].自身分 += 分数;
    }

    void 构建() {
        if (m_节点.empty()) return;
        for (const auto& 节点项 : m_节点) {
            for (const auto& 边 : 节点项.子) {
                if (m_列[边.first] == 0) {
                    m_列[边.first] = static_cast<std::int16_t>(m_列字节.size());
                    m_列字节.push_back(边.first);
                }
            }
        }
        m_宽度 = static_cast<std::int32_t>(m_列字节.size());
        m_转移.assign(m_节点.size() * static_cast<std::size_t>(m_宽度), 0);

        std::vector<std::int32_t> 顺序;
        顺序.reserve(m_节点.size());
        m_节点[0].失配 = 0;
        m_节点[0].终止链 = (m_节点[0].自身分 != 0) ? 0 : -1;

        std::int32_t* 根行 = m_转移.data();
        for (const auto& 边 : m_节点[0].子) {
            根行[m_列[边.first]] = 边.second;
            m_节点[static_cast<std::size_t>(边.second)].失配 = 0;
            顺序.push_back(边.second);
        }

        for (std::size_t 头 = 0; 头 < 顺序.size(); ++头) {
            const std::int32_t 当前 = 顺序[头];
            const std::int32_t 失配 = m_节点[static_cast<std::size_t>(当前)].失配;
            std::int32_t* 当前行 = m_转移.data() +
                                  static_cast<std::size_t>(当前) * static_cast<std::size_t>(m_宽度);
            const std::int32_t* 失配行 = m_转移.data() +
                                        static_cast<std::size_t>(失配) *
                                            static_cast<std::size_t>(m_宽度);
            std::copy(失配行, 失配行 + m_宽度, 当前行);
            for (const auto& 边 : m_节点[static_cast<std::size_t>(当前)].子) {
                const std::int32_t 列 = m_列[边.first];
                当前行[列] = 边.second;
                m_节点[static_cast<std::size_t>(边.second)].失配 = 失配行[列];
                顺序.push_back(边.second);
            }
            m_节点[static_cast<std::size_t>(当前)].终止链 =
                (m_节点[static_cast<std::size_t>(当前)].自身分 != 0)
                    ? 当前
                    : m_节点[static_cast<std::size_t>(失配)].终止链;
        }

        for (auto& 节点项 : m_节点) {
            节点项.子.clear();
            节点项.子.shrink_to_fit();
        }
    }

    static bool 是词字节(std::uint8_t 值) noexcept {
        return (值 >= 'a' && 值 <= 'z') || (值 >= 'A' && 值 <= 'Z') || (值 >= '0' && 值 <= '9');
    }

    static bool 边界成立(std::string_view 文本, int 起, int 止) noexcept {
        if (起 > 0 && 是词字节(static_cast<std::uint8_t>(文本[static_cast<std::size_t>(起) - 1]))) {
            return false;
        }
        const int 长 = static_cast<int>(文本.size());
        if (止 + 1 < 长 &&
            是词字节(static_cast<std::uint8_t>(文本[static_cast<std::size_t>(止) + 1]))) {
            return false;
        }
        return true;
    }

    std::int32_t 匹配总分(std::string_view 文本) const noexcept {
        if (m_转移.empty() || 文本.empty()) return 0;
        const int 长 = static_cast<int>(文本.size());
        std::int32_t 状态 = 0;
        std::int32_t 合计 = 0;
        int 下次起点 = 0;
        for (int i = 0; i < 长; ++i) {
            std::uint8_t 值 = static_cast<std::uint8_t>(文本[static_cast<std::size_t>(i)]);
            if (值 >= 'A' && 值 <= 'Z') 值 = static_cast<std::uint8_t>(值 | 0x20);
            状态 = m_转移[static_cast<std::size_t>(状态) * static_cast<std::size_t>(m_宽度) +
                          static_cast<std::size_t>(m_列[值])];
            for (std::int32_t 终止 = m_节点[static_cast<std::size_t>(状态)].终止链; 终止 >= 0;
                 终止 = m_节点[static_cast<std::size_t>(
                            m_节点[static_cast<std::size_t>(终止)].失配)]
                            .终止链) {
                const int 起点 = i - m_节点[static_cast<std::size_t>(终止)].深度 + 1;
                if (起点 >= 下次起点 && 边界成立(文本, 起点, i)) {
                    合计 += m_节点[static_cast<std::size_t>(终止)].自身分;
                    下次起点 = i + 1;
                    break;
                }
            }
        }
        return 合计;
    }

    bool 为空() const noexcept { return m_转移.empty(); }

private:
    std::vector<节点> m_节点;
    std::vector<std::int32_t> m_转移;
    std::int32_t m_宽度 = 0;
    std::array<std::int16_t, 256> m_列{};
    std::vector<std::uint8_t> m_列字节;
};

// 旧 文件评分.hpp ScorerConfig::Default 的路径/文件名关键词（原版从未清空，一直参与评分）。
// 路径关键词平台差异大（Windows 的 appdata/roaming/prefetch 在 POSIX 不存在），改由
// 平台/<OS>/评分规则_<OS>.cpp 的 默认路径关键词() 提供；文件名关键词是通用词，全平台共用。
// 旧源 枚举_评分:728-732 的 置路径关键词 是"同名改值"（下载 +12、CacheCache -20 追加），
// Windows 平台表已按该口径合并。
void 装默认关键词(词匹配器& 路径词, 词匹配器& 文件名词) {
    路径词.重置();
    文件名词.重置();
    std::vector<std::pair<std::string, std::int32_t>> 路径默认;
    默认路径关键词(路径默认);
    for (const auto& [词, 分] : 路径默认) {
        路径词.插入(词, 分);
    }

    const std::pair<const char*, std::int32_t> 文件名默认[] = {
        {"uninstall", -10}, {"setup", -10}, {"remove", -10}, {"install", -10},
        {"卸载", -10}, {"安装", -10},
        {"temp", -10}, {"tmp", -10}, {"cache", -10}, {"log", -10}, {"logs", -10},
        {"临时", -10}, {"缓存", -10}, {"日志", -10},
        {"backup", -10}, {"bak", -10}, {"old", -10}, {"copy", -10},
        {"备份", -10}, {"副本", -10}, {"旧版", -10}, {"还原", -10},
    };
    for (const auto& [词, 分] : 文件名默认) {
        文件名词.插入(词, 分);
    }
    路径词.构建();
    文件名词.构建();
}

// 扩展名表由平台规则提供（旧 文件评分.hpp ScorerConfig::Default 的最终生效值，见各平台 评分规则_*）。

// 进程内共享的只读词表（构建一次，之后只读；旧源 静态初始化 同语义）
struct 共享词表 {
    词匹配器 路径词;
    词匹配器 文件名词;
    共享词表() { 装默认关键词(路径词, 文件名词); }
};

const 共享词表& 取共享词表() {
    static const 共享词表 表;
    return 表;
}
}  // namespace

std::int32_t 文件名关键词得分(std::string_view 文本) {
    return 取共享词表().文件名词.匹配总分(文本);
}

std::int32_t 路径关键词得分(std::string_view 文本) {
    return 取共享词表().路径词.匹配总分(文本);
}

}  // namespace 迅捷搜::评分
