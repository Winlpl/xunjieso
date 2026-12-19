// 查询/内容片段.cpp
// 旧源：SQL/SQL查询:2135-2352 `推送内容片段`（算法逐行照搬，只把内嵌 C++ 搬到正式模块）。
#include "内容片段.h"

#include "../平台/平台.h"

#include <cstring>
#include <string>
#include <vector>

namespace 迅捷搜::查询 {
namespace {

constexpr char 折叠小写(char 字符) noexcept {
    return (字符 >= 'A' && 字符 <= 'Z') ? static_cast<char>(字符 + 32) : 字符;
}

// UTF-8 序列长度；0 = 非法序列（与旧源 utf8_len lambda 逐条同判，含超长/代理/越界检查）
std::int64_t UTF8序列长(const unsigned char* 源, std::int64_t 可用) noexcept {
    const unsigned char 首 = 源[0];
    if (首 < 0x80) {
        return 1;
    }
    if (首 >= 0xC2 && 首 <= 0xDF) {
        return (可用 >= 2 && (源[1] & 0xC0) == 0x80) ? 2 : 0;
    }
    if (首 >= 0xE0 && 首 <= 0xEF) {
        if (可用 < 3 || (源[1] & 0xC0) != 0x80 || (源[2] & 0xC0) != 0x80) {
            return 0;
        }
        if (首 == 0xE0 && 源[1] < 0xA0) {
            return 0;
        }
        if (首 == 0xED && 源[1] >= 0xA0) {
            return 0;
        }
        return 3;
    }
    if (首 >= 0xF0 && 首 <= 0xF4) {
        if (可用 < 4 || (源[1] & 0xC0) != 0x80 || (源[2] & 0xC0) != 0x80 || (源[3] & 0xC0) != 0x80) {
            return 0;
        }
        if (首 == 0xF0 && 源[1] < 0x90) {
            return 0;
        }
        if (首 == 0xF4 && 源[1] >= 0x90) {
            return 0;
        }
        return 4;
    }
    return 0;
}

/* UTF-8 窗口两端对齐：只把窗口边界退到完整字符，不改变关键词本身。
   仅用于整窗合法/几乎合法两条路径；ANSI 正文走下面的双字节对齐，别把这套 continuation
   判据套到 GBK 上（GBK 尾字节也常落在 0x80-0xBF）。 */
void UTF8窗口对齐(const char* 缓冲, std::int64_t 总长, std::int64_t 命中起,
                  std::int64_t& 窗起, std::int64_t& 窗止, std::int64_t 上限) noexcept {
    while (窗起 < 命中起 && (static_cast<unsigned char>(缓冲[窗起]) & 0xC0) == 0x80) {
        ++窗起;
    }
    while (窗止 < 总长 && (static_cast<unsigned char>(缓冲[窗止]) & 0xC0) == 0x80) {
        ++窗止;
    }
    if (窗止 - 窗起 > 上限) {
        窗止 = 窗起 + 上限;
    }
    while (窗止 > 窗起 && 窗止 < 总长 && (static_cast<unsigned char>(缓冲[窗止]) & 0xC0) == 0x80) {
        --窗止;
    }
}

std::int64_t 查找字节(const char* 文本, std::int64_t 文本长, const char* 模式, std::int64_t 模式长,
                  bool 忽略大小写) noexcept {
    if (模式长 <= 0 || 模式长 > 文本长) {
        return -1;
    }
    for (std::int64_t 位置 = 0; 位置 + 模式长 <= 文本长; ++位置) {
        std::int64_t 匹配 = 0;
        while (匹配 < 模式长) {
            const char 左 = 忽略大小写 ? 折叠小写(文本[位置 + 匹配]) : 文本[位置 + 匹配];
            const char 右 = 忽略大小写 ? 折叠小写(模式[匹配]) : 模式[匹配];
            if (左 != 右) {
                break;
            }
            ++匹配;
        }
        if (匹配 == 模式长) {
            return 位置;
        }
    }
    return -1;
}

}  // namespace

bool 推送内容片段(结果::搜索结果集 &结果对象, std::int32_t 搜索指纹, std::int32_t ID,
                std::string_view 正文, std::int64_t 起始, std::int64_t 结束,
                std::string_view 关键词常量, bool 忽略大小写) {
    // 旧源 :2166 宿主没要片段：下面整段一次都不执行（定位/窗口/校验/转码/行数都省）
    if (!结果对象.有片段回调()) {
        return false;
    }
    if (正文.empty()) {
        return false;
    }
    const std::int64_t 上限 = 结果对象.取内容片段上限();

    const char* 缓冲 = 正文.data();
    const std::int64_t 总长 = static_cast<std::int64_t>(正文.size());
    std::int64_t 命中起 = 起始;
    std::int64_t 命中止 = 结束;

    // 旧源 :2233-2244 LIKE/等于 拿不到位置时：按 % 与 _ 把右值切成字面片段，取最长的一片去正文里定位
    if (!关键词常量.empty() && 命中起 < 0) {
        std::int64_t 最优起 = 0;
        std::int64_t 最优长 = 0;
        std::int64_t 段起 = 0;
        const std::int64_t 模式长 = static_cast<std::int64_t>(关键词常量.size());
        for (std::int64_t 位置 = 0; 位置 <= 模式长; ++位置) {
            const char 字符 = (位置 < 模式长) ? 关键词常量[static_cast<std::size_t>(位置)] : '\0';
            if (位置 == 模式长 || 字符 == '%' || 字符 == '_') {
                if (位置 - 段起 > 最优长) {
                    最优长 = 位置 - 段起;
                    最优起 = 段起;
                }
                段起 = 位置 + 1;
            }
        }
        if (最优长 > 0) {
            const std::int64_t 位置 =
                查找字节(缓冲, 总长, 关键词常量.data() + 最优起, 最优长, 忽略大小写);
            if (位置 >= 0) {
                命中起 = 位置;
                命中止 = 位置 + 最优长;
            }
        }
    }
    if (命中起 < 0 || 命中止 <= 命中起 || 命中起 >= 总长) {
        return false;
    }
    if (命中止 > 总长) {
        命中止 = 总长;
    }

    // 旧源 :2246 整段匹配超过上限：先截关键词本身并回退到字符边界
    if (命中止 - 命中起 > 上限) {
        命中止 = 命中起 + 上限;
        while (命中止 > 命中起 && 命中止 < 总长 &&
               (static_cast<unsigned char>(缓冲[命中止]) & 0xC0) == 0x80) {
            --命中止;
        }
    }
    const std::int64_t 跨度 = 命中止 - 命中起;
    const std::int64_t 上下文 = (跨度 >= 上限) ? 0 : (上限 - 跨度);

    // 旧源 :2251-2262 窗口：左边先被命中行行首卡住，再被 上下文/4 与 前置上下文上限 卡住；
    // 右边拿剩下的预算；右边顶到文件尾才把额度还回左边（补的本行前缀，仍不越行首）
    std::int64_t 行首 = 0;
    // 从命中点向前找换行；显式从 位置-1 读，命中在第 2 行时也能看到第 0 字节的换行。
    for (std::int64_t 位置 = 命中起; 位置 > 0; --位置) {
        if (缓冲[位置 - 1] == '\n') {
            行首 = 位置;
            break;
        }
    }
    const std::int64_t 行内可用 = 命中起 - 行首;
    std::int64_t 前置 = 行内可用;
    if (前置 > 上下文 / 4) {
        前置 = 上下文 / 4;
    }
    if (前置 > 前置上下文上限) {
        前置 = 前置上下文上限;
    }
    std::int64_t 窗起 = 命中起 - 前置;
    std::int64_t 窗止 = 命中止 + (上下文 - 前置);
    if (窗止 > 总长) {
        窗止 = 总长;
    }
    if (窗止 - 窗起 < 上限) {
        std::int64_t 补 = 上限 - (窗止 - 窗起);
        const std::int64_t 可补 = 行内可用 - 前置;
        if (补 > 可补) {
            补 = 可补;
        }
        窗起 -= 补;
    }
    // 编码分支决定边界按 UTF-8 还是 ANSI 双字节对齐；两者不能共用同一套判断。
    // 旧源 :2263 二进制正文（窗口里有 NUL）不推片段
    for (std::int64_t 位置 = 窗起; 位置 < 窗止; ++位置) {
        if (缓冲[位置] == '\0') {
            return false;
        }
    }

    // 旧源 :2267-2270 窗口内 UTF-8 合法字节数 / 非法字节数
    std::int64_t 合法 = 0;
    std::int64_t 非法 = 0;
    for (std::int64_t 位置 = 窗起; 位置 < 窗止;) {
        const std::int64_t 序列 = UTF8序列长(reinterpret_cast<const unsigned char*>(缓冲) + 位置,
                                          窗止 - 位置);
        if (序列 > 0) {
            合法 += 序列;
            位置 += 序列;
            continue;
        }
        ++非法;
        ++位置;
    }

    std::string 片段;
    std::int64_t 关键词偏移 = 0;
    std::int64_t 关键词长度 = 0;
    bool 成功 = false;

    if (非法 == 0) {
        // 整窗合法：原样透传
        UTF8窗口对齐(缓冲, 总长, 命中起, 窗起, 窗止, 上限);
        片段.assign(缓冲 + 窗起, static_cast<std::size_t>(窗止 - 窗起));
        关键词偏移 = 命中起 - 窗起;
        关键词长度 = 命中止 - 命中起;
        成功 = true;
    } else if (合法 * 20 >= 窗止 - 窗起) {
        // 整窗几乎全是 UTF-8，只零星几个字节不合法：逐字符走，认不出的那字节单独按 ANSI 转
        UTF8窗口对齐(缓冲, 总长, 命中起, 窗起, 窗止, 上限);
        bool 已记偏移 = false;
        bool 已记长度 = false;
        std::string 转换;
        for (std::int64_t 位置 = 窗起; 位置 < 窗止;) {
            if (!已记偏移 && 位置 >= 命中起) {
                关键词偏移 = static_cast<std::int64_t>(片段.size());
                已记偏移 = true;
            }
            if (!已记长度 && 位置 >= 命中止) {
                关键词长度 = static_cast<std::int64_t>(片段.size()) - 关键词偏移;
                已记长度 = true;
            }
            const std::int64_t 序列 = UTF8序列长(reinterpret_cast<const unsigned char*>(缓冲) + 位置,
                                              窗止 - 位置);
            if (序列 > 0) {
                片段.append(缓冲 + 位置, static_cast<std::size_t>(序列));
                位置 += 序列;
                continue;
            }
            const std::int64_t 步长 =
                (static_cast<unsigned char>(缓冲[位置]) >= 0x81 && 位置 + 2 <= 窗止) ? 2 : 1;
            if (迅捷搜::平台::本地编码转UTF8(缓冲 + 位置, static_cast<int>(步长), 转换) && !转换.empty()) {
                片段 += 转换;
            } else {
                片段 += '?';
            }
            位置 += 步长;
        }
        if (!已记偏移) {
            关键词偏移 = static_cast<std::int64_t>(片段.size());
        }
        if (!已记长度) {
            关键词长度 = static_cast<std::int64_t>(片段.size()) - 关键词偏移;
        }
        成功 = !片段.empty();
    } else {
        // 大面积不是 UTF-8 → 判为 ANSI 正文整段转；两端先对齐到完整双字节边界
        迅捷搜::平台::本地编码对齐窗口(缓冲, 总长, 行首, 窗起, 窗止);
        std::string 前段;
        std::string 中段;
        std::string 后段;
        const bool 三段都成 =
            迅捷搜::平台::本地编码转UTF8(缓冲 + 窗起, static_cast<int>(命中起 - 窗起), 前段) &&
            迅捷搜::平台::本地编码转UTF8(缓冲 + 命中起, static_cast<int>(命中止 - 命中起), 中段) &&
            迅捷搜::平台::本地编码转UTF8(缓冲 + 命中止, static_cast<int>(窗止 - 命中止), 后段);
        if (三段都成) {
            if (static_cast<std::int64_t>(中段.size()) > 上限) {
                std::size_t 长 = static_cast<std::size_t>(上限);
                while (长 > 0 && 长 < 中段.size() &&
                       (static_cast<unsigned char>(中段[长]) & 0xC0) == 0x80) {
                    --长;
                }
                中段.resize(长);
            }
            std::int64_t 余量 = 上限 - static_cast<std::int64_t>(中段.size());
            std::int64_t 左留 = static_cast<std::int64_t>(前段.size());
            if (左留 > 余量) {
                左留 = 余量;
            }
            if (左留 > 前置上下文上限) {
                左留 = 前置上下文上限;   // 与 UTF-8 路径同一口径：关键词前最多 48 字节
            }
            std::int64_t 右留 = static_cast<std::int64_t>(后段.size());
            if (右留 > 余量 - 左留) {
                右留 = 余量 - 左留;
            }
            while (左留 > 0 &&
                   (static_cast<unsigned char>(前段[前段.size() - static_cast<std::size_t>(左留)]) & 0xC0) == 0x80) {
                --左留;
            }
            while (右留 < static_cast<std::int64_t>(后段.size()) &&
                   (static_cast<unsigned char>(后段[static_cast<std::size_t>(右留)]) & 0xC0) == 0x80) {
                ++右留;
            }
            片段 = 前段.substr(前段.size() - static_cast<std::size_t>(左留));
            片段 += 中段;
            片段.append(后段, 0, static_cast<std::size_t>(右留));
            关键词偏移 = 左留;
            关键词长度 = static_cast<std::int64_t>(中段.size());
            成功 = true;
        }
    }

    if (!成功) {
        return false;
    }

    // 旧源 :2313-2332 转码后总长仍超上限：先裁右边（绝不动关键词），不够再裁左边并回退到字符边界
    if (static_cast<std::int64_t>(片段.size()) > 上限) {
        std::int64_t 超出 = static_cast<std::int64_t>(片段.size()) - 上限;
        const std::int64_t 右侧可裁 = static_cast<std::int64_t>(片段.size()) - (关键词偏移 + 关键词长度);
        std::int64_t 裁 = (超出 < 右侧可裁) ? 超出 : 右侧可裁;
        if (裁 > 0) {
            片段.resize(片段.size() - static_cast<std::size_t>(裁));
            超出 -= 裁;
            while (!片段.empty() && (static_cast<unsigned char>(片段.back()) & 0xC0) == 0x80) {
                片段.pop_back();
            }
            if (!片段.empty() && static_cast<unsigned char>(片段.back()) >= 0xC0) {
                片段.pop_back();
            }
        }
        if (超出 > 0) {
            std::size_t 起点 = static_cast<std::size_t>(超出);
            while (起点 < 片段.size() && (static_cast<unsigned char>(片段[起点]) & 0xC0) == 0x80) {
                ++起点;
            }
            片段.erase(0, 起点);
            关键词偏移 -= static_cast<std::int64_t>(起点);
        }
        if (关键词偏移 < 0) {
            关键词偏移 = 0;
        }
        if (关键词长度 < 0) {
            关键词长度 = 0;
        }
        if (关键词偏移 + 关键词长度 > static_cast<std::int64_t>(片段.size())) {
            关键词长度 = static_cast<std::int64_t>(片段.size()) - 关键词偏移;
        }
    }

    // 旧源 :2339-2341 行号：从正文头数到命中起点（\n 计数，1 基）
    std::int32_t 行号 = 1;
    for (std::int64_t 位置 = 0; 位置 < 命中起; ++位置) {
        if (缓冲[位置] == '\n') {
            ++行号;
        }
    }

    结果对象.事件_内容片段(搜索指纹, ID, 片段.data(), 片段.size(),
                        static_cast<std::size_t>(关键词偏移), static_cast<std::size_t>(关键词长度),
                        行号);
    return true;
}

}  // namespace 迅捷搜::查询
