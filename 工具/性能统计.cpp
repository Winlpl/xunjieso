// 工具/性能统计.cpp
// 旧源：蜗牛模块/时间:740-1014（清零/添加/计时/取耗时行/到自动时间/树形递归）
#include "性能统计.h"

#include "../公共/JSON文本.h"

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <utility>

namespace 迅捷搜::工具 {
namespace {

// 模拟旧 到文本(四舍五入(x, N))：定点小数后去掉尾随 0 与孤立小数点。
std::string 格式化小数(double 值, int 小数位) {
    std::ostringstream 流;
    流 << std::fixed << std::setprecision(小数位) << 值;
    std::string 文本 = 流.str();
    const std::size_t 点 = 文本.find('.');
    if (点 != std::string::npos) {
        std::size_t 尾 = 文本.size();
        while (尾 > 点 + 1 && 文本[尾 - 1] == '0') {
            --尾;
        }
        if (尾 == 点 + 1) {
            --尾;  // 去掉小数点
        }
        文本.resize(尾);
    }
    if (文本 == "-0") {
        文本 = "0";
    }
    return 文本;
}

// 旧 到自动时间：纳秒 < 1000 → 纳秒，<1e6 → 微秒，<1e9 → 毫秒，<6e10 → 秒，
// <3.6e12 → 分钟，否则小时；统一保留 3 位并去尾零。
std::string 到自动时间(double 纳秒) {
    if (纳秒 < 1000.0) {
        return 格式化小数(纳秒, 3) + "纳秒";
    }
    if (纳秒 < 1000000.0) {
        return 格式化小数(纳秒 / 1000.0, 3) + "微秒";
    }
    if (纳秒 < 1000000000.0) {
        return 格式化小数(纳秒 / 1000000.0, 3) + "毫秒";
    }
    if (纳秒 < 60000000000.0) {
        return 格式化小数(纳秒 / 1000000000.0, 3) + "秒";
    }
    if (纳秒 < 3600000000000.0) {
        return 格式化小数(纳秒 / 60000000000.0, 3) + "分钟";
    }
    return 格式化小数(纳秒 / 3600000000000.0, 3) + "小时";
}

// 旧 哈希表.拼接文本(模板)：{键} 原位替换，未知键原样保留。
std::string 渲染模板(std::string_view 模板,
                    const std::vector<std::pair<std::string, std::string>>& 表) {
    std::string 结果;
    结果.reserve(模板.size() + 32);
    for (std::size_t 位置 = 0; 位置 < 模板.size();) {
        if (模板[位置] == '{') {
            const std::size_t 右 = 模板.find('}', 位置 + 1);
            if (右 != std::string_view::npos) {
                const std::string_view 键 = 模板.substr(位置 + 1, 右 - 位置 - 1);
                bool 命中 = false;
                for (const auto& 项 : 表) {
                    if (项.first == 键) {
                        结果 += 项.second;
                        命中 = true;
                        break;
                    }
                }
                if (命中) {
                    位置 = 右 + 1;
                    continue;
                }
            }
        }
        结果.push_back(模板[位置]);
        ++位置;
    }
    return 结果;
}

}  // namespace

性能统计::性能统计(std::string_view 根名称) {
    const std::string 名称 = 根名称.empty() ? std::string("总耗时") : std::string(根名称);
    // 树从唯一根节点开始；后续所有顶层阶段（父索引 -1/非法）都挂到它下面。
    m_表.push_back(记录{0, 0, 名称, 0, -1});
}

int 性能统计::添加统计名称(std::string_view 名称, int 父索引) {
    // 不变量：构造时已建唯一根节点（m_表[0]）。m_表 为空只可能是 moved-from 误用，
    // 不静默补根掩盖（否则树根凭空复活，看调用方代码也查不出对象失效）。
    // 根固定为 0；父索引非法（-1 也视为非法）一律挂根，禁止再造第二个根。
    const int 父 = (父索引 >= 0 && 父索引 < static_cast<int>(m_表.size())) ? 父索引 : 0;
    const int 层 = m_表[static_cast<std::size_t>(父)].层数 + 1;
    m_表.push_back(记录{0, 0, std::string(名称), 层, 父});
    return static_cast<int>(m_表.size()) - 1;
}

int 性能统计::成员数() const noexcept { return static_cast<int>(m_表.size()); }

void 性能统计::清零() {
    for (记录& 项 : m_表) {
        项.耗时纳秒 = 0;
        项.次数 = 0;
    }
}

int 性能统计::层数(int 索引) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return 0;
    }
    return m_表[static_cast<std::size_t>(索引)].层数;
}

int 性能统计::父索引(int 索引) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return -1;
    }
    return m_表[static_cast<std::size_t>(索引)].父索引;
}

std::uint64_t 性能统计::累计耗时纳秒(int 索引) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return 0;
    }
    return m_表[static_cast<std::size_t>(索引)].耗时纳秒;
}

std::uint64_t 性能统计::调用次数(int 索引) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return 0;
    }
    return m_表[static_cast<std::size_t>(索引)].次数;
}

bool 性能统计::有名称(int 索引) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return false;
    }
    return !m_表[static_cast<std::size_t>(索引)].名称.empty();
}

std::string_view 性能统计::名称(int 索引) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return {};
    }
    return m_表[static_cast<std::size_t>(索引)].名称;
}

void 性能统计::累加(int 索引, std::uint64_t 纳秒) {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return;
    }
    记录& 项 = m_表[static_cast<std::size_t>(索引)];
    项.耗时纳秒 += 纳秒;
    ++项.次数;
}

性能统计::计时::计时(性能统计& 表, int 索引, bool 是否统计) noexcept
    : m_表(表), m_索引(索引), m_是否统计(是否统计) {
    if (m_是否统计) {
        m_起点 = std::chrono::steady_clock::now();
    }
}

性能统计::计时::~计时() {
    if (!m_是否统计) {
        return;
    }
    const auto 耗时 = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now() - m_起点)
                          .count();
    m_表.累加(m_索引, static_cast<std::uint64_t>(耗时));
}

性能统计::行指标 性能统计::计算行指标(int 索引) const {
    行指标 指标;
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return 指标;
    }
    const 记录& 当前 = m_表[static_cast<std::size_t>(索引)];
    const std::uint64_t 累计 = 当前.耗时纳秒;
    const std::uint64_t 次数 = 当前.次数;
    const double 平均 = 次数 > 0 ? static_cast<double>(累计) / static_cast<double>(次数) : 0.0;

    // 自身耗时 = 自己 - 全部直接子节点累计（子已含其后代），负数归 0
    std::uint64_t 子累计 = 0;
    for (int i = 0; i < static_cast<int>(m_表.size()); ++i) {
        if (i != 索引 && m_表[i].父索引 == 索引) {
            子累计 += m_表[i].耗时纳秒;
        }
    }
    const std::uint64_t 自身 = 累计 > 子累计 ? 累计 - 子累计 : 0;

    // 占父：根固定 100，父累计为 0 时也保持 100
    double 占比 = 100.0;
    if (当前.父索引 >= 0 && m_表[static_cast<std::size_t>(当前.父索引)].耗时纳秒 > 0) {
        占比 = static_cast<double>(累计) * 100.0 /
               static_cast<double>(m_表[static_cast<std::size_t>(当前.父索引)].耗时纳秒);
    }
    const double 吞吐 = 累计 > 0 ? static_cast<double>(次数) * 1e9 / static_cast<double>(累计) : 0.0;

    指标.累计纳秒 = 累计;
    指标.次数 = 次数;
    指标.自身纳秒 = 自身;
    指标.平均纳秒 = 平均;
    指标.父占比 = 占比;
    指标.吞吐量 = 吞吐;
    指标.耗时自动 = 到自动时间(static_cast<double>(累计));
    指标.平均自动 = 到自动时间(平均);
    指标.自身自动 = 到自动时间(static_cast<double>(自身));
    指标.占比文本 = 格式化小数(占比, 2);
    指标.吞吐文本 = 格式化小数(吞吐, 2);
    return 指标;
}

std::string 性能统计::取耗时行(int 索引, std::string_view 模板) const {
    if (索引 < 0 || 索引 >= static_cast<int>(m_表.size())) {
        return {};
    }
    const 记录& 当前 = m_表[static_cast<std::size_t>(索引)];
    const 行指标 指标 = 计算行指标(索引);

    std::vector<std::pair<std::string, std::string>> 键值;
    键值.emplace_back("名称", 当前.名称.empty() ? std::string("无") : 当前.名称);
    键值.emplace_back("索引", std::to_string(索引));
    键值.emplace_back("父索引", std::to_string(当前.父索引));
    键值.emplace_back("层数", std::to_string(当前.层数));
    键值.emplace_back("调用次数", std::to_string(指标.次数));
    键值.emplace_back("耗时纳秒", std::to_string(指标.累计纳秒));
    键值.emplace_back("耗时微秒", 格式化小数(static_cast<double>(指标.累计纳秒) / 1000.0, 3));
    键值.emplace_back("耗时毫秒", 格式化小数(static_cast<double>(指标.累计纳秒) / 1000000.0, 3));
    键值.emplace_back("耗时秒", 格式化小数(static_cast<double>(指标.累计纳秒) / 1000000000.0, 3));
    键值.emplace_back("耗时分钟", 格式化小数(static_cast<double>(指标.累计纳秒) / 60000000000.0, 3));
    键值.emplace_back("耗时小时", 格式化小数(static_cast<double>(指标.累计纳秒) / 3600000000000.0, 3));
    键值.emplace_back("耗时自动", 指标.耗时自动);
    键值.emplace_back("耗时", 指标.耗时自动);
    键值.emplace_back("平均纳秒", 格式化小数(指标.平均纳秒, 0));
    键值.emplace_back("平均微秒", 格式化小数(指标.平均纳秒 / 1000.0, 3));
    键值.emplace_back("平均毫秒", 格式化小数(指标.平均纳秒 / 1000000.0, 3));
    键值.emplace_back("平均秒", 格式化小数(指标.平均纳秒 / 1000000000.0, 3));
    键值.emplace_back("平均分钟", 格式化小数(指标.平均纳秒 / 60000000000.0, 3));
    键值.emplace_back("平均小时", 格式化小数(指标.平均纳秒 / 3600000000000.0, 3));
    键值.emplace_back("平均自动", 指标.平均自动);
    键值.emplace_back("平均", 指标.平均自动);
    键值.emplace_back("自身纳秒", std::to_string(指标.自身纳秒));
    键值.emplace_back("自身自动", 指标.自身自动);
    键值.emplace_back("父占比", 指标.占比文本);
    键值.emplace_back("吞吐量", 指标.吞吐文本);
    键值.emplace_back("吞吐量整数", 格式化小数(指标.吞吐量, 0));

    return 渲染模板(模板, 键值);
}

std::string 性能统计::取耗时树JSON(std::string_view 附加文本) const {
    // 节点顺序/可见集与 取耗时树文本 完全一致：先根后子、表格序、跳过空名。
    std::vector<std::string> 节点文本;
    auto 追加节点 = [&](auto&& 自身, int 表索引, int 父输出索引) -> void {
        if (表索引 < 0 || 表索引 >= static_cast<int>(m_表.size())) {
            return;
        }
        const 记录& 项 = m_表[static_cast<std::size_t>(表索引)];
        if (项.名称.empty()) {
            return;
        }
        const 行指标 指标 = 计算行指标(表索引);
        const int 输出索引 = static_cast<int>(节点文本.size());
        std::string 节点;
        节点.reserve(320);
        节点 += "{\"名称\":\"";
        节点 += 公共::JSON转义(项.名称);
        节点 += "\",\"层数\":";
        节点 += std::to_string(项.层数);
        节点 += ",\"父索引\":";
        节点 += std::to_string(父输出索引);
        节点 += ",\"调用次数\":";
        节点 += std::to_string(指标.次数);
        节点 += ",\"耗时纳秒\":";
        节点 += std::to_string(指标.累计纳秒);
        节点 += ",\"平均纳秒\":";
        节点 += 格式化小数(指标.平均纳秒, 3);
        节点 += ",\"自身纳秒\":";
        节点 += std::to_string(指标.自身纳秒);
        节点 += ",\"父占比\":";
        节点 += 指标.占比文本;
        节点 += ",\"吞吐量\":";
        节点 += 指标.吞吐文本;
        节点 += ",\"耗时\":\"";
        节点 += 公共::JSON转义(指标.耗时自动);
        节点 += "\",\"平均\":\"";
        节点 += 公共::JSON转义(指标.平均自动);
        节点 += "\",\"自身\":\"";
        节点 += 公共::JSON转义(指标.自身自动);
        节点 += "\",\"占父\":\"";
        节点 += 公共::JSON转义(指标.占比文本);
        节点 += "%\",\"吞吐\":\"";
        节点 += 公共::JSON转义(指标.吞吐文本);
        节点 += "/秒\"}";
        节点文本.push_back(std::move(节点));

        for (int i = 0; i < static_cast<int>(m_表.size()); ++i) {
            if (!m_表[static_cast<std::size_t>(i)].名称.empty() &&
                m_表[static_cast<std::size_t>(i)].父索引 == 表索引) {
                自身(自身, i, 输出索引);
            }
        }
    };
    for (int i = 0; i < static_cast<int>(m_表.size()); ++i) {
        if (!m_表[static_cast<std::size_t>(i)].名称.empty() &&
            m_表[static_cast<std::size_t>(i)].父索引 == -1) {
            追加节点(追加节点, i, -1);
        }
    }

    std::string 结果;
    结果.reserve(64 + 节点文本.size() * 240 + 附加文本.size());
    结果 += "{\"节点\":[";
    for (std::size_t i = 0; i < 节点文本.size(); ++i) {
        if (i != 0) {
            结果 += ',';
        }
        结果 += 节点文本[i];
    }
    结果 += "],\"附注\":[";
    bool 首附注 = true;
    for (std::size_t 位置 = 0; 位置 < 附加文本.size();) {
        std::size_t 行尾 = 附加文本.find('\n', 位置);
        if (行尾 == std::string_view::npos) {
            行尾 = 附加文本.size();
        }
        std::string_view 行 = 附加文本.substr(位置, 行尾 - 位置);
        if (!行.empty() && 行.back() == '\r') {
            行.remove_suffix(1);
        }
        if (!行.empty()) {
            if (!首附注) {
                结果 += ',';
            }
            首附注 = false;
            结果 += '"';
            结果 += 公共::JSON转义(行);
            结果 += '"';
        }
        if (行尾 == 附加文本.size()) {
            break;
        }
        位置 = 行尾 + 1;
    }
    结果 += "]}";
    return 结果;
}

std::string 性能统计::取耗时树文本(std::string_view 模板) const {
    std::string 结果;
    for (int i = 0; i < static_cast<int>(m_表.size()); ++i) {
        if (!m_表[static_cast<std::size_t>(i)].名称.empty() &&
            m_表[static_cast<std::size_t>(i)].父索引 == -1) {
            结果 += 取耗时行(i, 模板) + "\r\n";
            取耗时树文本_递归(i, "", 结果, 模板);
        }
    }
    return 结果;
}

void 性能统计::取耗时树文本_递归(int 父索引, const std::string& 前缀, std::string& 结果,
                                  std::string_view 模板) const {
    int 最后子 = -1;
    for (int i = 0; i < static_cast<int>(m_表.size()); ++i) {
        if (!m_表[static_cast<std::size_t>(i)].名称.empty() &&
            m_表[static_cast<std::size_t>(i)].父索引 == 父索引) {
            最后子 = i;
        }
    }
    for (int i = 0; i < static_cast<int>(m_表.size()); ++i) {
        if (m_表[static_cast<std::size_t>(i)].名称.empty() ||
            m_表[static_cast<std::size_t>(i)].父索引 != 父索引) {
            continue;
        }
        if (i == 最后子) {
            结果 += 前缀 + "└─ " + 取耗时行(i, 模板) + "\r\n";
            取耗时树文本_递归(i, 前缀 + "      ", 结果, 模板);
        } else {
            结果 += 前缀 + "├─ " + 取耗时行(i, 模板) + "\r\n";
            取耗时树文本_递归(i, 前缀 + "│      ", 结果, 模板);
        }
    }
}

}  // namespace 迅捷搜::工具
