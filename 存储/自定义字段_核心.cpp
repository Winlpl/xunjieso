// 存储/自定义字段_核心.cpp
// 自定义字段的类型校验、日期时间换算、稀疏/稠密自适应存储与字符串字典。
#include "自定义字段.h"

#include <algorithm>
#include <cassert>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace 迅捷搜::存储 {

namespace {

bool 是ASCII空白(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

char 折叠ASCII(char c) {
    if (c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 'a');
    return c;
}

bool 解析固定数字(std::string_view 文本, std::size_t 起点, std::size_t 长度, int& 输出) {
    if (起点 + 长度 > 文本.size() || 长度 == 0) return false;
    int 值 = 0;
    for (std::size_t i = 0; i < 长度; ++i) {
        const char c = 文本[起点 + i];
        if (c < '0' || c > '9') return false;
        值 = 值 * 10 + (c - '0');
    }
    输出 = 值;
    return true;
}

bool 闰年(int 年) {
    return (年 % 4 == 0 && 年 % 100 != 0) || (年 % 400 == 0);
}

int 月天数(int 年, int 月) {
    static constexpr int 表[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (月 < 1 || 月 > 12) return 0;
    if (月 == 2 && 闰年(年)) return 29;
    return 表[月 - 1];
}

// Howard Hinnant 的 days_from_civil（公历、支持负数年份内部换算）。
std::int64_t 日期到天数原始(int 年, int 月, int 日) {
    年 -= (月 <= 2) ? 1 : 0;
    const int 纪元 = (年 >= 0 ? 年 : 年 - 399) / 400;
    const int 年内 = 年 - 纪元 * 400;
    const int 调整月 = 月 + (月 > 2 ? -3 : 9);
    const int 年内日 = (153 * 调整月 + 2) / 5 + 日 - 1;
    const int 纪元日 = 年内 * 365 + 年内 / 4 - 年内 / 100 + 年内日;
    return static_cast<std::int64_t>(纪元) * 146097 + 纪元日 - 719468;
}

void 天数到日期原始(std::int64_t 天数, int& 年, int& 月, int& 日) {
    std::int64_t z = 天数 + 719468;
    const std::int64_t 纪元 = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t 纪元日 = z - 纪元 * 146097;
    const std::int64_t 年内 = (纪元日 - 纪元日 / 1460 + 纪元日 / 36524 - 纪元日 / 146096) / 365;
    const std::int64_t y = 年内 + 纪元 * 400;
    const std::int64_t 年内日 = 纪元日 - (365 * 年内 + 年内 / 4 - 年内 / 100);
    const std::int64_t mp = (5 * 年内日 + 2) / 153;
    日 = static_cast<int>(年内日 - (153 * mp + 2) / 5 + 1);
    月 = static_cast<int>(mp + (mp < 10 ? 3 : -9));
    年 = static_cast<int>(y + (月 <= 2 ? 1 : 0));
}

std::int64_t 截断除法向下(std::int64_t a, std::int64_t b) {
    std::int64_t q = a / b;
    const std::int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) --q;
    return q;
}

std::int64_t 最小日期天数() { return 日期到天数原始(1, 1, 1); }
std::int64_t 最大日期天数() { return 日期到天数原始(9999, 12, 31); }
std::int64_t 最小日期时间毫秒() { return 最小日期天数() * 86400000LL; }
std::int64_t 最大日期时间毫秒() { return 最大日期天数() * 86400000LL + 86399999LL; }

bool 解析日期主体(std::string_view 文本, int& 年, int& 月, int& 日) {
    if (文本.size() != 10 || 文本[4] != '-' || 文本[7] != '-') return false;
    if (!解析固定数字(文本, 0, 4, 年) || !解析固定数字(文本, 5, 2, 月) || !解析固定数字(文本, 8, 2, 日)) return false;
    if (年 < 1 || 年 > 9999 || 月 < 1 || 月 > 12 || 日 < 1 || 日 > 月天数(年, 月)) return false;
    return true;
}

bool 解析时间主体(std::string_view 文本, int& 时, int& 分, int& 秒, int& 毫秒) {
    if (文本.size() < 8 || 文本[2] != ':' || 文本[5] != ':') return false;
    if (!解析固定数字(文本, 0, 2, 时) || !解析固定数字(文本, 3, 2, 分) || !解析固定数字(文本, 6, 2, 秒)) return false;
    毫秒 = 0;
    if (文本.size() > 8) {
        if (文本[8] != '.') return false;
        const std::size_t 小数位数 = 文本.size() - 9;
        if (小数位数 == 0 || 小数位数 > 3) return false;
        int 小数 = 0;
        if (!解析固定数字(文本, 9, 小数位数, 小数)) return false;
        if (小数位数 == 1) 小数 *= 100;
        else if (小数位数 == 2) 小数 *= 10;
        毫秒 = 小数;
    }
    if (时 < 0 || 时 > 23 || 分 < 0 || 分 > 59 || 秒 < 0 || 秒 > 59 || 毫秒 < 0 || 毫秒 > 999) return false;
    return true;
}

}  // namespace

bool 字段类型有效(std::int32_t 类型) {
    return 类型 >= 字段类型_字符串 && 类型 <= 字段类型_日期时间;
}

std::string 字段名折叠(std::string_view 名称) {
    std::string 结果;
    结果.reserve(名称.size());
    for (char c : 名称) 结果.push_back(折叠ASCII(c));
    return 结果;
}

bool UTF8合法(std::string_view 文本) {
    const auto* 数据 = reinterpret_cast<const unsigned char*>(文本.data());
    const std::size_t 长度 = 文本.size();
    std::size_t i = 0;
    while (i < 长度) {
        const unsigned char c = 数据[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        int 后续 = 0;
        unsigned int 码点 = 0;
        if ((c & 0xE0) == 0xC0) {
            后续 = 1;
            码点 = c & 0x1F;
            if (码点 == 0) return false;
        } else if ((c & 0xF0) == 0xE0) {
            后续 = 2;
            码点 = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            后续 = 3;
            码点 = c & 0x07;
        } else {
            return false;
        }
        if (i + static_cast<std::size_t>(后续) >= 长度) return false;
        for (int k = 1; k <= 后续; ++k) {
            const unsigned char cc = 数据[i + k];
            if ((cc & 0xC0) != 0x80) return false;
            码点 = (码点 << 6) | (cc & 0x3F);
        }
        if (后续 == 1 && 码点 < 0x80) return false;
        if (后续 == 2 && (码点 < 0x800 || (码点 >= 0xD800 && 码点 <= 0xDFFF))) return false;
        if (后续 == 3 && (码点 < 0x10000 || 码点 > 0x10FFFF)) return false;
        i += static_cast<std::size_t>(后续) + 1;
    }
    return true;
}

bool 是保留字段名(std::string_view 名称) {
    static constexpr const char* 保留名[] = {
        "IsDir", "是否为目录", "FileType", "文件类型", "FName", "文件名", "FNameNoExt", "主文件名",
        "Depth", "层数", "TreeFileCount", "子树文件数", "TreeDirCount", "子树目录数",
        "TreeItemCount", "子树条目数", "ChildFileCount", "直接子文件数", "ChildDirCount", "直接子目录数",
        "ParentName", "父名称", "AnyParent", "任何父名称", "ParentPath", "父路径", "RootDir", "根目录",
        "Size", "文件大小", "ModTime", "修改时间", "CreateTime", "创建时间", "AccessTime", "访问时间",
        "Score", "文件评分", "Ext", "扩展名", "Path", "文件路径", "ID", "编号", "ParentID", "父目录ID",
        "Fattr", "文件属性", "Alias", "别名", "FileContent", "文件内容", "FileNumber", "文件编号", "Frn"
    };
    const std::string 折叠 = 字段名折叠(名称);
    for (const char* 名 : 保留名) {
        if (字段名折叠(名) == 折叠) return true;
    }
    return false;
}

bool 字段名合法(std::string_view 名称) {
    if (名称.empty() || 名称.size() > 自定义字段最大字节名) return false;
    if (名称.front() == ' ' || 名称.front() == '\t' || 名称.back() == ' ' || 名称.back() == '\t') return false;
    if (!UTF8合法(名称)) return false;
    for (char c : 名称) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) return false;
    }
    if (是保留字段名(名称)) return false;
    return true;
}

bool 日期天数合法(std::int32_t 天数) {
    return static_cast<std::int64_t>(天数) >= 最小日期天数() &&
           static_cast<std::int64_t>(天数) <= 最大日期天数();
}

bool 时间毫秒合法(std::int32_t 毫秒) { return 毫秒 >= 0 && 毫秒 <= 86399999; }

bool 日期时间毫秒合法(std::int64_t 毫秒) {
    return 毫秒 >= 最小日期时间毫秒() && 毫秒 <= 最大日期时间毫秒();
}

bool 解析日期文本(std::string_view 文本, std::int32_t& 输出天数) {
    int 年 = 0, 月 = 0, 日 = 0;
    if (!解析日期主体(文本, 年, 月, 日)) return false;
    const std::int64_t 天数 = 日期到天数原始(年, 月, 日);
    if (天数 < 最小日期天数() || 天数 > 最大日期天数()) return false;
    输出天数 = static_cast<std::int32_t>(天数);
    return true;
}

std::string 格式化日期(std::int32_t 天数) {
    int 年 = 0, 月 = 0, 日 = 0;
    天数到日期原始(天数, 年, 月, 日);
    char 缓冲[16];
    std::snprintf(缓冲, sizeof(缓冲), "%04d-%02d-%02d", 年, 月, 日);
    return 缓冲;
}

bool 解析时间文本(std::string_view 文本, std::int32_t& 输出毫秒) {
    int 时 = 0, 分 = 0, 秒 = 0, 毫秒 = 0;
    if (文本.size() != 12 || 文本[8] != '.') return false;
    if (!解析时间主体(文本, 时, 分, 秒, 毫秒)) return false;
    输出毫秒 = ((时 * 60 + 分) * 60 + 秒) * 1000 + 毫秒;
    return true;
}

std::string 格式化时间(std::int32_t 毫秒) {
    const int 时 = 毫秒 / 3600000;
    毫秒 %= 3600000;
    const int 分 = 毫秒 / 60000;
    毫秒 %= 60000;
    const int 秒 = 毫秒 / 1000;
    毫秒 %= 1000;
    char 缓冲[20];
    std::snprintf(缓冲, sizeof(缓冲), "%02d:%02d:%02d.%03d", 时, 分, 秒, 毫秒);
    return 缓冲;
}

bool 解析日期时间文本(std::string_view 文本, std::int64_t& 输出毫秒) {
    // 接受 YYYY-MM-DDTHH:MM:SS[.mmm]，后接 Z 或 ±HH:MM；统一归一化到 UTC。
    if (文本.size() < 20 || (文本[10] != 'T' && 文本[10] != 't')) return false;
    int 年 = 0, 月 = 0, 日 = 0;
    if (!解析日期主体(文本.substr(0, 10), 年, 月, 日)) return false;
    const std::size_t 时间起点 = 11;
    std::size_t 时区起点 = 时间起点;
    while (时区起点 < 文本.size() && 文本[时区起点] != 'Z' && 文本[时区起点] != 'z' &&
           文本[时区起点] != '+' && 文本[时区起点] != '-') {
        ++时区起点;
    }
    if (时区起点 == 文本.size()) return false;
    const std::string_view 时间部分 = 文本.substr(时间起点, 时区起点 - 时间起点);
    int 时 = 0, 分 = 0, 秒 = 0, 毫秒 = 0;
    if (!解析时间主体(时间部分, 时, 分, 秒, 毫秒)) return false;
    int 时区分钟 = 0;
    const char 时区符号 = 文本[时区起点];
    if (时区符号 == 'Z' || 时区符号 == 'z') {
        if (时区起点 + 1 != 文本.size()) return false;
    } else {
        if (时区起点 + 6 != 文本.size() || 文本[时区起点 + 3] != ':') return false;
        int 区时 = 0, 区号 = 0;
        if (!解析固定数字(文本, 时区起点 + 1, 2, 区时) || !解析固定数字(文本, 时区起点 + 4, 2, 区号)) return false;
        if (区时 > 23 || 区号 > 59) return false;
        时区分钟 = 区时 * 60 + 区号;
        if (时区符号 == '-') 时区分钟 = -时区分钟;
    }
    const std::int64_t 本地毫秒 = 日期到天数原始(年, 月, 日) * 86400000LL +
                                    ((static_cast<std::int64_t>(时) * 60 + 分) * 60 + 秒) * 1000 + 毫秒;
    const std::int64_t 结果 = 本地毫秒 - static_cast<std::int64_t>(时区分钟) * 60000LL;
    if (!日期时间毫秒合法(结果)) return false;
    输出毫秒 = 结果;
    return true;
}

std::string 格式化日期时间(std::int64_t 毫秒) {
    const std::int64_t 天 = 截断除法向下(毫秒, 86400000LL);
    std::int64_t 余 = 毫秒 - 天 * 86400000LL;
    if (余 < 0) 余 += 86400000LL;
    int 年 = 0, 月 = 0, 日 = 0;
    天数到日期原始(天, 年, 月, 日);
    const int 当日毫秒 = static_cast<int>(余);
    const int 时 = 当日毫秒 / 3600000;
    const int 分 = (当日毫秒 / 60000) % 60;
    const int 秒 = (当日毫秒 / 1000) % 60;
    const int 毫 = 当日毫秒 % 1000;
    char 缓冲[40];
    std::snprintf(缓冲, sizeof(缓冲), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", 年, 月, 日, 时, 分, 秒, 毫);
    return 缓冲;
}

// ── 自定义字段集 ───────────────────────────────────────────────────────────
自定义字段集::自定义字段集(const 自定义字段集& 其他) {
    *this = 其他;
}

自定义字段集& 自定义字段集::operator=(const 自定义字段集& 其他) {
    if (this == &其他) return *this;
    字段表.clear();
    名称到下标.clear();
    代号到下标.clear();
    下一个代号 = 其他.下一个代号;
    for (const auto& 源 : 其他.字段表) {
        auto 新字段 = std::make_unique<字段>(*源);
        const int 下标 = static_cast<int>(字段表.size());
        名称到下标[字段名折叠(新字段->名称)] = 下标;
        代号到下标[新字段->代号] = 下标;
        字段表.push_back(std::move(新字段));
    }
    return *this;
}

自定义字段集::自定义字段集(自定义字段集&&) noexcept = default;
自定义字段集& 自定义字段集::operator=(自定义字段集&&) noexcept = default;

bool 自定义字段集::注册字段(字段&& 新字段, bool 覆盖同名) {
    if (新字段.代号 < 1 || 新字段.代号 > 自定义字段最大代号) return false;
    const std::string 键 = 字段名折叠(新字段.名称);
    auto 迭代 = 名称到下标.find(键);
    if (迭代 != 名称到下标.end()) {
        if (!覆盖同名) return false;
        const int 下标 = 迭代->second;
        代号到下标.erase(字段表[下标]->代号);
        *字段表[下标] = std::move(新字段);
        代号到下标[字段表[下标]->代号] = 下标;
        return true;
    }
    if (static_cast<int>(字段表.size()) >= 自定义字段最大数量) return false;
    const int 下标 = static_cast<int>(字段表.size());
    名称到下标[键] = 下标;
    代号到下标[新字段.代号] = 下标;
    if (新字段.代号 >= 下一个代号) 下一个代号 = 新字段.代号 + 1;
    字段表.push_back(std::make_unique<字段>(std::move(新字段)));
    return true;
}

bool 自定义字段集::创建(const char* 名称, std::int32_t 类型) {
    if (名称 == nullptr || !字段名合法(名称) || !字段类型有效(类型)) return false;
    if (字段表.size() >= static_cast<std::size_t>(自定义字段最大数量)) return false;
    if (下一个代号 < 1 || 下一个代号 > 自定义字段最大代号) return false;
    if (按名称找只读(名称) != nullptr) return false;
    字段 新字段;
    新字段.代号 = 下一个代号++;
    新字段.名称 = 名称;
    新字段.类型 = 类型;
    新字段.字典.emplace_back();  // 0 号占位
    const std::string 键 = 字段名折叠(新字段.名称);
    const int 下标 = static_cast<int>(字段表.size());
    字段表.push_back(std::make_unique<字段>(std::move(新字段)));
    名称到下标[键] = 下标;
    代号到下标[字段表.back()->代号] = 下标;
    return true;
}

bool 自定义字段集::删除(const char* 名称) {
    if (名称 == nullptr) return false;
    const std::string 键 = 字段名折叠(名称);
    auto 迭代 = 名称到下标.find(键);
    if (迭代 == 名称到下标.end()) return false;
    const int 下标 = 迭代->second;
    const int 代号 = 字段表[下标]->代号;
    名称到下标.erase(迭代);
    代号到下标.erase(代号);
    字段表.erase(字段表.begin() + 下标);
    for (auto& 项 : 名称到下标) {
        if (项.second > 下标) --项.second;
    }
    for (auto& 项 : 代号到下标) {
        if (项.second > 下标) --项.second;
    }
    return true;
}

bool 自定义字段集::重命名(const char* 旧名, const char* 新名) {
    if (旧名 == nullptr || 新名 == nullptr || !字段名合法(新名)) return false;
    字段* 目标 = 按名称找可变(旧名);
    if (目标 == nullptr) return false;
    const std::string 新键 = 字段名折叠(新名);
    auto 现有 = 名称到下标.find(新键);
    if (现有 != 名称到下标.end() && 现有->second != 名称到下标[字段名折叠(旧名)]) return false;
    const int 下标 = 名称到下标[字段名折叠(旧名)];
    const int 代号 = 目标->代号;
    名称到下标.erase(字段名折叠(旧名));
    目标->名称 = 新名;
    名称到下标[新键] = 下标;
    代号到下标[代号] = 下标;
    return true;
}

bool 自定义字段集::存在(const char* 名称) const { return 按名称找只读(名称) != nullptr; }

std::int32_t 自定义字段集::取类型(const char* 名称) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr ? 目标->类型 : 字段类型_未知;
}

int 自定义字段集::取条目数(const char* 名称) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr ? 目标->有效条数 : -1;
}

bool 自定义字段集::清空值(const char* 名称) {
    字段* 目标 = 按名称找可变(名称);
    if (目标 == nullptr) return false;
    目标->清空值();
    return true;
}

bool 自定义字段集::有值(const char* 名称, int fileId) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->有值(fileId);
}

bool 自定义字段集::删除值(const char* 名称, int fileId) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->删除文件(fileId);
}

std::vector<int> 自定义字段集::取值ID列表(const char* 名称) const {
    std::vector<int> 输出;
    const 字段* 目标 = 按名称找只读(名称);
    if (目标 == nullptr) return 输出;
    输出.reserve(static_cast<std::size_t>(目标->有效条数));
    if (!目标->稠密) {
        for (int id : 目标->稀疏ID) 输出.push_back(id);
    } else {
        for (int slot = 0; slot < 目标->稠密槽数; ++slot) {
            if (目标->有值(slot)) 输出.push_back(slot);
        }
    }
    return 输出;
}

bool 自定义字段集::设布尔(const char* 名称, int fileId, bool 值) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_布尔 && 目标->设置布尔(fileId, 值);
}
bool 自定义字段集::设整数(const char* 名称, int fileId, std::int32_t 值) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_整数 && 目标->设置整数(fileId, 值);
}
bool 自定义字段集::设长整数(const char* 名称, int fileId, std::int64_t 值) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_长整数 && 目标->设置长整数(fileId, 值);
}
bool 自定义字段集::设单精度(const char* 名称, int fileId, float 值) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_单精度 && 目标->设置单精度(fileId, 值);
}
bool 自定义字段集::设双精度(const char* 名称, int fileId, double 值) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_双精度 && 目标->设置双精度(fileId, 值);
}
bool 自定义字段集::设字符串(const char* 名称, int fileId, const char* 值, int 字节长度) {
    字段* 目标 = 按名称找可变(名称);
    if (目标 == nullptr || 目标->类型 != 字段类型_字符串 || fileId < 0 || 字节长度 < 0 ||
        字节长度 > static_cast<int>(字符串值最大字节)) return false;
    if (字节长度 > 0 && 值 == nullptr) return false;
    return 目标->设置字符串(fileId, 值 == nullptr ? std::string_view() : std::string_view(值, static_cast<std::size_t>(字节长度)));
}
bool 自定义字段集::设日期(const char* 名称, int fileId, std::int32_t 天数) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_日期 && 目标->设置日期(fileId, 天数);
}
bool 自定义字段集::设时间(const char* 名称, int fileId, std::int32_t 毫秒) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_时间 && 目标->设置时间(fileId, 毫秒);
}
bool 自定义字段集::设日期时间(const char* 名称, int fileId, std::int64_t 毫秒) {
    字段* 目标 = 按名称找可变(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_日期时间 && 目标->设置日期时间(fileId, 毫秒);
}

bool 自定义字段集::取布尔(const char* 名称, int fileId, bool& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_布尔 && 目标->取布尔值(fileId, 输出);
}
bool 自定义字段集::取整数(const char* 名称, int fileId, std::int32_t& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_整数 && 目标->取整数值(fileId, 输出);
}
bool 自定义字段集::取长整数(const char* 名称, int fileId, std::int64_t& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_长整数 && 目标->取长整数值(fileId, 输出);
}
bool 自定义字段集::取单精度(const char* 名称, int fileId, float& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_单精度 && 目标->取单精度值(fileId, 输出);
}
bool 自定义字段集::取双精度(const char* 名称, int fileId, double& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_双精度 && 目标->取双精度值(fileId, 输出);
}
bool 自定义字段集::取字符串(const char* 名称, int fileId, const char*& 数据, int& 字节长度) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_字符串 && 目标->取字符串值(fileId, 数据, 字节长度);
}
bool 自定义字段集::取日期(const char* 名称, int fileId, std::int32_t& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_日期 && 目标->取整数值(fileId, 输出);
}
bool 自定义字段集::取时间(const char* 名称, int fileId, std::int32_t& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_时间 && 目标->取整数值(fileId, 输出);
}
bool 自定义字段集::取日期时间(const char* 名称, int fileId, std::int64_t& 输出) const {
    const 字段* 目标 = 按名称找只读(名称);
    return 目标 != nullptr && 目标->类型 == 字段类型_日期时间 && 目标->取长整数值(fileId, 输出);
}

const 自定义字段集::字段* 自定义字段集::按代号找(int 代号) const {
    auto 迭代 = 代号到下标.find(代号);
    return 迭代 == 代号到下标.end() ? nullptr : 字段表[迭代->second].get();
}

const 自定义字段集::字段* 自定义字段集::按名称找(const char* 名称) const { return 按名称找只读(名称); }

const 自定义字段集::字段* 自定义字段集::按名称找只读(const char* 名称) const {
    if (名称 == nullptr) return nullptr;
    auto 迭代 = 名称到下标.find(字段名折叠(名称));
    return 迭代 == 名称到下标.end() ? nullptr : 字段表[迭代->second].get();
}

自定义字段集::字段* 自定义字段集::按名称找可变(const char* 名称) {
    return const_cast<字段*>(按名称找只读(名称));
}

void 自定义字段集::删除文件ID(int fileId) {
    for (auto& 字段指针 : 字段表) 字段指针->删除文件(fileId);
}

void 自定义字段集::删除文件ID(const std::vector<int>& fileIds) {
    if (fileIds.empty()) return;
    for (auto& 字段指针 : 字段表) {
        for (int id : fileIds) 字段指针->删除文件(id);
    }
}

void 自定义字段集::清空全部值() {
    for (auto& 字段指针 : 字段表) 字段指针->清空值();
}

void 自定义字段集::清空全部() {
    字段表.clear();
    名称到下标.clear();
    代号到下标.clear();
    下一个代号 = 1;
}

void 自定义字段集::整理() {
    for (auto& 字段指针 : 字段表) {
        字段指针->整理字符串字典(false);
        字段指针->尝试切换形态();
    }
}

std::size_t 自定义字段集::估算内存字节() const {
    std::size_t 合计 = sizeof(*this);
    合计 += 字段表.capacity() * sizeof(std::unique_ptr<字段>);
    for (const auto& 字段指针 : 字段表) {
        合计 += 字段指针->估算内存字节();
    }
    // 字段名索引 / 代号索引：桶数组 + 每节点（含 std::string 键对象本身与堆容量）。
    合计 += sizeof(名称到下标) + 名称到下标.bucket_count() * sizeof(void*);
    合计 += 名称到下标.size() * (sizeof(std::pair<const std::string, int>) + sizeof(void*));
    for (const auto& 项 : 名称到下标) {
        合计 += 项.first.capacity();
    }
    合计 += sizeof(代号到下标) + 代号到下标.bucket_count() * sizeof(void*);
    合计 += 代号到下标.size() * (sizeof(std::pair<const int, int>) + sizeof(void*));
    return 合计;
}

// ── 字段存储实现 ───────────────────────────────────────────────────────────
std::size_t 自定义字段集::字段::条目数() const {
    if (!稠密) return 稀疏ID.size();
    return static_cast<std::size_t>(有效条数);
}

bool 自定义字段集::字段::有值(int fileId) const {
    if (fileId < 0) return false;
    if (!稠密) {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        return 位 != 稀疏ID.end() && *位 == fileId;
    }
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    if (fileId >= 稠密槽数) return false;
    if (类型 == 字段类型_字符串) return 槽 < 值32.size() && 值32[槽] != 0;
    if (槽 >= 位图.成员数()) return false;
    return 位图.取位(槽);
}

bool 自定义字段集::字段::取布尔值(int fileId, bool& 输出) const {
    if (类型 != 字段类型_布尔 || !有值(fileId)) return false;
    if (稠密) {
        const std::size_t 槽 = static_cast<std::size_t>(fileId);
        if (槽 >= 布尔值位图.成员数()) return false;
        输出 = 布尔值位图.取位(槽);
    } else {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        const std::size_t 下标 = static_cast<std::size_t>(位 - 稀疏ID.begin());
        if (下标 >= 布尔值位图.成员数()) return false;
        输出 = 布尔值位图.取位(下标);
    }
    return true;
}

bool 自定义字段集::字段::取整数值(int fileId, std::int32_t& 输出) const {
    if (!有值(fileId)) return false;
    if (类型 != 字段类型_整数 && 类型 != 字段类型_日期 && 类型 != 字段类型_时间) return false;
    if (稠密) 输出 = 值32[static_cast<std::size_t>(fileId)];
    else {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        输出 = 值32[static_cast<std::size_t>(位 - 稀疏ID.begin())];
    }
    return true;
}

bool 自定义字段集::字段::取长整数值(int fileId, std::int64_t& 输出) const {
    if (!有值(fileId)) return false;
    if (类型 != 字段类型_长整数 && 类型 != 字段类型_日期时间) return false;
    if (稠密) 输出 = 值64[static_cast<std::size_t>(fileId)];
    else {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        输出 = 值64[static_cast<std::size_t>(位 - 稀疏ID.begin())];
    }
    return true;
}

bool 自定义字段集::字段::取单精度值(int fileId, float& 输出) const {
    if (类型 != 字段类型_单精度 || !有值(fileId)) return false;
    if (稠密) 输出 = 浮32[static_cast<std::size_t>(fileId)];
    else {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        输出 = 浮32[static_cast<std::size_t>(位 - 稀疏ID.begin())];
    }
    return true;
}

bool 自定义字段集::字段::取双精度值(int fileId, double& 输出) const {
    if (类型 != 字段类型_双精度 || !有值(fileId)) return false;
    if (稠密) 输出 = 浮64[static_cast<std::size_t>(fileId)];
    else {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        输出 = 浮64[static_cast<std::size_t>(位 - 稀疏ID.begin())];
    }
    return true;
}

bool 自定义字段集::字段::取字符串值(int fileId, const char*& 数据, int& 字节长度) const {
    if (类型 != 字段类型_字符串 || !有值(fileId)) return false;
    std::uint32_t 编号 = 0;
    if (稠密) 编号 = 值32[static_cast<std::size_t>(fileId)];
    else {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        编号 = 串编号[static_cast<std::size_t>(位 - 稀疏ID.begin())];
    }
    if (编号 == 0 || 编号 >= 字典.size() || 字典[编号].死亡) return false;
    数据 = 字典[编号].文本.data();
    字节长度 = static_cast<int>(字典[编号].文本.size());
    return true;
}

namespace {

template <typename T>
void 稀疏插入(std::vector<std::int32_t>& IDs, std::vector<T>& 值, int fileId, T 新值) {
    auto 位 = std::lower_bound(IDs.begin(), IDs.end(), fileId);
    if (位 != IDs.end() && *位 == fileId) {
        值[static_cast<std::size_t>(位 - IDs.begin())] = 新值;
        return;
    }
    const std::size_t 下标 = static_cast<std::size_t>(位 - IDs.begin());
    IDs.insert(位, fileId);
    值.insert(值.begin() + static_cast<std::ptrdiff_t>(下标), 新值);
}

template <typename T>
bool 稀疏删除(std::vector<std::int32_t>& IDs, std::vector<T>& 值, int fileId) {
    auto 位 = std::lower_bound(IDs.begin(), IDs.end(), fileId);
    if (位 == IDs.end() || *位 != fileId) return false;
    const std::size_t 下标 = static_cast<std::size_t>(位 - IDs.begin());
    IDs.erase(位);
    值.erase(值.begin() + static_cast<std::ptrdiff_t>(下标));
    return true;
}

void 稠密扩容(自定义字段集::字段& 字段, int 新槽数) {
    if (新槽数 <= 字段.稠密槽数) return;
    const std::size_t 槽 = static_cast<std::size_t>(新槽数);
    字段.稠密槽数 = 新槽数;
    if (字段.类型 == 字段类型_布尔) {
        // 布尔稠密：存在位图 + 真值位图，各 1 bit/槽。
        字段.位图.重置(槽, false, true);
        字段.布尔值位图.重置(槽, false, true);
    } else if (字段.类型 == 字段类型_字符串) 字段.值32.resize(槽, 0);
    else {
        字段.位图.重置(槽, false, true);
        if (字段.类型 == 字段类型_整数 || 字段.类型 == 字段类型_日期 || 字段.类型 == 字段类型_时间) 字段.值32.resize(槽, 0);
        else if (字段.类型 == 字段类型_长整数 || 字段.类型 == 字段类型_日期时间) 字段.值64.resize(槽, 0);
        else if (字段.类型 == 字段类型_单精度) 字段.浮32.resize(槽, 0.0f);
        else if (字段.类型 == 字段类型_双精度) 字段.浮64.resize(槽, 0.0);
    }
}

void 设置稠密位图(自定义字段集::字段& 字段, std::size_t 槽, bool 有) {
    if (槽 >= 字段.位图.成员数()) return;
    字段.位图.置位(槽, 有);
}

std::uint32_t 字典查或建(自定义字段集::字段& 字段, std::string_view 文本) {
    if (字段.字典.empty()) 字段.字典.emplace_back();
    std::uint32_t 可复活 = 0;
    for (std::size_t i = 1; i < 字段.字典.size(); ++i) {
        if (字段.字典[i].文本 != 文本) continue;
        if (!字段.字典[i].死亡 && 字段.字典[i].引用数 != 0) return static_cast<std::uint32_t>(i);
        if (字段.字典[i].死亡 && 字段.字典[i].引用数 == 0 && 可复活 == 0) 可复活 = static_cast<std::uint32_t>(i);
    }
    if (可复活 != 0) {
        字段.字典[可复活].死亡 = false;
        if (字段.字典死亡数 > 0) --字段.字典死亡数;
        return 可复活;
    }
    字段.字典.emplace_back();
    const std::uint32_t 编号 = static_cast<std::uint32_t>(字段.字典.size() - 1);
    字段.字典[编号].文本.assign(文本.begin(), 文本.end());
    字段.字典[编号].引用数 = 0;
    字段.字典[编号].死亡 = false;
    return 编号;
}

void 字典加引用(自定义字段集::字段& 字段, std::uint32_t 编号) {
    if (编号 == 0 || 编号 >= 字段.字典.size()) return;
    if (字段.字典[编号].死亡) {
        字段.字典[编号].死亡 = false;
        if (字段.字典死亡数 > 0) --字段.字典死亡数;
    }
    ++字段.字典[编号].引用数;
}

void 字典减引用(自定义字段集::字段& 字段, std::uint32_t 编号) {
    if (编号 == 0 || 编号 >= 字段.字典.size()) return;
    if (字段.字典[编号].引用数 > 0) --字段.字典[编号].引用数;
    if (字段.字典[编号].引用数 == 0 && !字段.字典[编号].死亡) {
        字段.字典[编号].死亡 = true;
        ++字段.字典死亡数;
    }
}

// 运行期按阈值压实死字典项（强制全量整理只留给加载/批量导入）。
void 尝试压实字典(自定义字段集::字段& 字段) {
    if (字段.类型 != 存储::字段类型_字符串) return;
    const std::size_t 死数 = 字段.字典死亡数;
    if (死数 >= 4096 || (死数 >= 256 && 死数 * 4 >= 字段.字典.size())) {
        字段.整理字符串字典(false);
    }
}

bool 可进入稠密扩容(int fileId) {
    return fileId >= 0 && fileId < 80000000;
}

}  // namespace

bool 自定义字段集::字段::设置布尔(int fileId, bool 值) {
    if (类型 != 字段类型_布尔 || fileId < 0) return false;
    if (!稠密) {
        auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        if (位 != 稀疏ID.end() && *位 == fileId) {
            const std::size_t 下标 = static_cast<std::size_t>(位 - 稀疏ID.begin());
            布尔值位图.置位(下标, 值);
            return true;
        }
        const std::size_t 下标 = static_cast<std::size_t>(位 - 稀疏ID.begin());
        稀疏ID.insert(位, fileId);
        布尔值位图.插入位(下标, 值);
        有效条数++;
        尝试切换形态();
        return true;
    }
    if (!可进入稠密扩容(fileId)) return false;
    稠密扩容(*this, fileId + 1);
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    const bool 已有 = 位图.取位(槽);
    位图.置位(槽, true);
    布尔值位图.置位(槽, 值);
    if (!已有) {
        有效条数++;
        尝试切换形态();
    }
    return true;
}

bool 自定义字段集::字段::设置整数(int fileId, std::int32_t 值) {
    if ((类型 != 字段类型_整数 && 类型 != 字段类型_日期 && 类型 != 字段类型_时间) || fileId < 0) return false;
    if (!稠密) {
        auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        if (位 != 稀疏ID.end() && *位 == fileId) {
            值32[static_cast<std::size_t>(位 - 稀疏ID.begin())] = 值;
            return true;
        }
        稀疏插入(稀疏ID, 值32, fileId, 值);
        有效条数++;
        尝试切换形态();
        return true;
    }
    if (!可进入稠密扩容(fileId)) return false;
    稠密扩容(*this, fileId + 1);
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    const bool 已有 = 位图.取位(槽);
    值32[槽] = 值;
    设置稠密位图(*this, 槽, true);
    if (!已有) {
        有效条数++;
        尝试切换形态();
    }
    return true;
}

bool 自定义字段集::字段::设置长整数(int fileId, std::int64_t 值) {
    if ((类型 != 字段类型_长整数 && 类型 != 字段类型_日期时间) || fileId < 0) return false;
    if (!稠密) {
        auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        if (位 != 稀疏ID.end() && *位 == fileId) {
            值64[static_cast<std::size_t>(位 - 稀疏ID.begin())] = 值;
            return true;
        }
        稀疏插入(稀疏ID, 值64, fileId, 值);
        有效条数++;
        尝试切换形态();
        return true;
    }
    if (!可进入稠密扩容(fileId)) return false;
    稠密扩容(*this, fileId + 1);
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    const bool 已有 = 位图.取位(槽);
    值64[槽] = 值;
    设置稠密位图(*this, 槽, true);
    if (!已有) {
        有效条数++;
        尝试切换形态();
    }
    return true;
}

bool 自定义字段集::字段::设置单精度(int fileId, float 值) {
    if (类型 != 字段类型_单精度 || !std::isfinite(值) || fileId < 0) return false;
    if (!稠密) {
        auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        if (位 != 稀疏ID.end() && *位 == fileId) {
            浮32[static_cast<std::size_t>(位 - 稀疏ID.begin())] = 值;
            return true;
        }
        稀疏插入(稀疏ID, 浮32, fileId, 值);
        有效条数++;
        尝试切换形态();
        return true;
    }
    if (!可进入稠密扩容(fileId)) return false;
    稠密扩容(*this, fileId + 1);
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    const bool 已有 = 位图.取位(槽);
    浮32[槽] = 值;
    设置稠密位图(*this, 槽, true);
    if (!已有) {
        有效条数++;
        尝试切换形态();
    }
    return true;
}

bool 自定义字段集::字段::设置双精度(int fileId, double 值) {
    if (类型 != 字段类型_双精度 || !std::isfinite(值) || fileId < 0) return false;
    if (!稠密) {
        auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        if (位 != 稀疏ID.end() && *位 == fileId) {
            浮64[static_cast<std::size_t>(位 - 稀疏ID.begin())] = 值;
            return true;
        }
        稀疏插入(稀疏ID, 浮64, fileId, 值);
        有效条数++;
        尝试切换形态();
        return true;
    }
    if (!可进入稠密扩容(fileId)) return false;
    稠密扩容(*this, fileId + 1);
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    const bool 已有 = 位图.取位(槽);
    浮64[槽] = 值;
    设置稠密位图(*this, 槽, true);
    if (!已有) {
        有效条数++;
        尝试切换形态();
    }
    return true;
}

bool 自定义字段集::字段::设置字符串(int fileId, std::string_view 值) {
    if (类型 != 字段类型_字符串 || fileId < 0) return false;
    if (值.size() > 字符串值最大字节 || !UTF8合法(值)) return false;
    if (值.find('\0') != std::string_view::npos) return false;
    // 稠密扩容限制必须先于字典查或建：否则失败会残留无引用的活字典项。
    if (稠密 && !可进入稠密扩容(fileId)) return false;
    // 旧值若与新值完全相同，不调整引用计数。
    if (有值(fileId)) {
        const char* 旧数据 = nullptr;
        int 旧长度 = 0;
        if (取字符串值(fileId, 旧数据, 旧长度) &&
             static_cast<std::size_t>(旧长度) == 值.size() &&
             std::memcmp(旧数据, 值.data(), 值.size()) == 0) {
            return true;
        }
    }
    const std::uint32_t 新编号 = 字典查或建(*this, 值);
    std::uint32_t 旧编号 = 0;
    if (!稠密) {
        auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        if (位 != 稀疏ID.end() && *位 == fileId) {
            const std::size_t 下标 = static_cast<std::size_t>(位 - 稀疏ID.begin());
            旧编号 = 串编号[下标];
            串编号[下标] = 新编号;
        } else {
            const std::size_t 下标 = static_cast<std::size_t>(位 - 稀疏ID.begin());
            稀疏ID.insert(位, fileId);
            串编号.insert(串编号.begin() + static_cast<std::ptrdiff_t>(下标), 新编号);
            有效条数++;
        }
    } else {
        if (!可进入稠密扩容(fileId)) return false;
        稠密扩容(*this, fileId + 1);
        const std::size_t 槽 = static_cast<std::size_t>(fileId);
        旧编号 = 值32[槽];
        const bool 已有 = 旧编号 != 0;
        值32[槽] = 新编号;
        if (!已有) 有效条数++;
    }
    if (旧编号 != 0 && 旧编号 != 新编号) 字典减引用(*this, 旧编号);
    字典加引用(*this, 新编号);
    尝试压实字典(*this);
    尝试切换形态();
    return true;
}

bool 自定义字段集::字段::设置日期(int fileId, std::int32_t 天数) {
    if (类型 != 字段类型_日期 || !日期天数合法(天数)) return false;
    return 设置整数(fileId, 天数);
}
bool 自定义字段集::字段::设置时间(int fileId, std::int32_t 毫秒) {
    if (类型 != 字段类型_时间 || !时间毫秒合法(毫秒)) return false;
    return 设置整数(fileId, 毫秒);
}
bool 自定义字段集::字段::设置日期时间(int fileId, std::int64_t 毫秒) {
    if (类型 != 字段类型_日期时间 || !日期时间毫秒合法(毫秒)) return false;
    return 设置长整数(fileId, 毫秒);
}

bool 自定义字段集::字段::删除文件(int fileId) {
    if (fileId < 0 || !有值(fileId)) return false;
    if (!稠密) {
        const auto 位 = std::lower_bound(稀疏ID.begin(), 稀疏ID.end(), fileId);
        const std::size_t 下标 = static_cast<std::size_t>(位 - 稀疏ID.begin());
        稀疏ID.erase(位);
        switch (类型) {
            case 字段类型_布尔: 布尔值位图.删除位(下标); break;
            case 字段类型_整数:
            case 字段类型_日期:
            case 字段类型_时间: 值32.erase(值32.begin() + static_cast<std::ptrdiff_t>(下标)); break;
            case 字段类型_长整数:
            case 字段类型_日期时间: 值64.erase(值64.begin() + static_cast<std::ptrdiff_t>(下标)); break;
            case 字段类型_单精度: 浮32.erase(浮32.begin() + static_cast<std::ptrdiff_t>(下标)); break;
            case 字段类型_双精度: 浮64.erase(浮64.begin() + static_cast<std::ptrdiff_t>(下标)); break;
            case 字段类型_字符串: {
                const std::uint32_t 编号 = 串编号[下标];
                串编号.erase(串编号.begin() + static_cast<std::ptrdiff_t>(下标));
                字典减引用(*this, 编号);
                break;
            }
            default: break;
        }
        有效条数--;
        if (有效条数 == 0) {
            清空值();
            return true;
        }
        if (类型 == 字段类型_字符串) 尝试压实字典(*this);
        尝试切换形态();  // 删掉尾部大 ID 后最大 ID 缩小，稀疏态可能已值得切回稠密
        return true;
    }
    const std::size_t 槽 = static_cast<std::size_t>(fileId);
    if (类型 == 字段类型_布尔) {
        if (槽 < 位图.成员数()) 位图.置位(槽, false);
        if (槽 < 布尔值位图.成员数()) 布尔值位图.置位(槽, false);
    } else if (类型 == 字段类型_字符串) {
        const std::uint32_t 编号 = 值32[槽];
        值32[槽] = 0;
        字典减引用(*this, 编号);
    } else {
        设置稠密位图(*this, 槽, false);
    }
    有效条数--;
    if (有效条数 == 0) {
        清空值();
        return true;
    }
    if (类型 == 字段类型_字符串) 尝试压实字典(*this);
    尝试切换形态();
    return true;
}

void 自定义字段集::字段::清空值() {
    std::vector<std::int32_t>().swap(稀疏ID);
    std::vector<std::int32_t>().swap(值32);
    std::vector<std::int64_t>().swap(值64);
    std::vector<float>().swap(浮32);
    std::vector<double>().swap(浮64);
    std::vector<std::uint32_t>().swap(串编号);
    位图.清空();
    布尔值位图.清空();
    稠密 = false;
    稠密槽数 = 0;
    有效条数 = 0;
    字典.clear();
    字典.shrink_to_fit();
    字典.emplace_back();  // 0 号占位
    字典死亡数 = 0;
}

void 自定义字段集::字段::整理字符串字典(bool 强制压实) {
    if (类型 != 字段类型_字符串) return;
    if (字典.empty()) 字典.emplace_back();
    字典[0].死亡 = true;
    for (std::size_t i = 1; i < 字典.size(); ++i) {
        字典[i].引用数 = 0;
        字典[i].死亡 = true;
    }
    // 先从条目重算引用数；引用到的字典项复活。
    auto 统计编号 = [&](std::uint32_t 编号) {
        if (编号 == 0 || 编号 >= 字典.size()) return;
        ++字典[编号].引用数;
        字典[编号].死亡 = false;
    };
    if (!稠密) {
        for (std::uint32_t 编号 : 串编号) 统计编号(编号);
    } else {
        for (int slot = 0; slot < 稠密槽数; ++slot) {
            const std::uint32_t 编号 = 值32[static_cast<std::size_t>(slot)];
            if (编号 != 0) 统计编号(编号);
        }
    }
    std::size_t 死亡数 = 0;
    for (std::size_t i = 1; i < 字典.size(); ++i) {
        if (字典[i].引用数 == 0) ++死亡数;
    }
    字典死亡数 = 死亡数;
    if (死亡数 == 0) return;
    if (!强制压实 && 死亡数 < 4096 && 死亡数 * 4 < 字典.size()) return;
    std::vector<std::uint32_t> 新编号(字典.size(), 0);
    std::vector<字典项> 新字典;
    新字典.emplace_back();
    for (std::size_t i = 1; i < 字典.size(); ++i) {
        if (字典[i].引用数 == 0) continue;
        新字典.push_back(字典[i]);
        新编号[i] = static_cast<std::uint32_t>(新字典.size() - 1);
    }
    auto 重映射 = [&](std::uint32_t 旧) -> std::uint32_t {
        return 旧 < 新编号.size() ? 新编号[旧] : 0;
    };
    if (!稠密) {
        for (std::uint32_t& 编号 : 串编号) 编号 = 重映射(编号);
    } else {
        for (int slot = 0; slot < 稠密槽数; ++slot) {
            std::int32_t& 编号 = 值32[static_cast<std::size_t>(slot)];
            if (编号 != 0) 编号 = static_cast<std::int32_t>(重映射(static_cast<std::uint32_t>(编号)));
        }
    }
    字典 = std::move(新字典);
    字典死亡数 = 0;
}

bool 自定义字段集::字段::尝试切换形态() {
    const std::size_t 条数 = 条目数();
    if (条数 == 0) return false;
    const int 阈值 = [this] {
        switch (类型) {
            // 布尔稀疏 ≈ 4B ID + 1bit，稠密 = 2bit/槽；稠密占稀疏 <=50% 时切换（约 12% 槽密度起）。
            case 字段类型_布尔: return 50;
            case 字段类型_字符串: return 50;
            case 字段类型_长整数:
            case 字段类型_双精度:
            case 字段类型_日期时间: return 68;
            default: return 52;
        }
    }();
    const std::size_t 值宽 = [this]() -> std::size_t {
        switch (类型) {
            case 字段类型_布尔: return 0;  // 位图压缩，不按字节/槽计
            case 字段类型_整数:
            case 字段类型_日期:
            case 字段类型_时间:
            case 字段类型_单精度: return 4;
            case 字段类型_长整数:
            case 字段类型_双精度:
            case 字段类型_日期时间: return 8;
            case 字段类型_字符串: return 4;
            default: return 0;
        }
    }();
    const int 最大ID = 稠密 ? (稠密槽数 - 1) : (稀疏ID.empty() ? 0 : 稀疏ID.back());
    if (最大ID < 0) return false;
    const std::size_t 槽数 = static_cast<std::size_t>(最大ID) + 1;
    std::size_t 稀疏字节 = 0;
    std::size_t 稠密字节 = 0;
    if (类型 == 字段类型_布尔) {
        稀疏字节 = 条数 * 4 + ((条数 + 63) / 64) * 8;
        稠密字节 = ((槽数 + 63) / 64) * 8 * 2;  // 存在位图 + 真值位图
    } else {
        稀疏字节 = 条数 * (4 + 值宽);
        if (类型 == 字段类型_字符串) 稠密字节 = 槽数 * 4;
        else 稠密字节 = 槽数 * 值宽 + ((槽数 + 63) / 64) * 8;
    }
    if (稀疏字节 == 0) return false;
    const long long 比率 = static_cast<long long>(稠密字节 * 100 / 稀疏字节);
    if (!稠密) {
        // 满密度时比率接近盈亏平衡点，必须允许在 <= 阈值 时切稠密；
        // 反向切换留 +5% 滞回，避免删增边界抖动。
        if (比率 > 阈值) return false;
    } else {
        if (比率 < 阈值 + 5) return false;
    }
    // 保护性上限：避免异常高 ID 造成巨量分配（比率阈值本身已基本拦住）。
    if (槽数 > 80000000ULL) return false;
    if (!稠密) {
        std::vector<std::int32_t> 新值32;
        std::vector<std::int64_t> 新值64;
        std::vector<float> 新浮32;
        std::vector<double> 新浮64;
        算法::位图 新位图;
        算法::位图 新布尔位图;
        if (类型 == 字段类型_布尔) {
            新位图.重置(槽数, false, false);
            新布尔位图.重置(槽数, false, false);
        } else if (类型 == 字段类型_字符串) {
            新值32.assign(槽数, 0);
        } else {
            新位图.重置(槽数, false, false);
            if (类型 == 字段类型_整数 || 类型 == 字段类型_日期 || 类型 == 字段类型_时间) 新值32.assign(槽数, 0);
            else if (类型 == 字段类型_长整数 || 类型 == 字段类型_日期时间) 新值64.assign(槽数, 0);
            else if (类型 == 字段类型_单精度) 新浮32.assign(槽数, 0.0f);
            else if (类型 == 字段类型_双精度) 新浮64.assign(槽数, 0.0);
        }
        for (std::size_t i = 0; i < 稀疏ID.size(); ++i) {
            const std::size_t 槽 = static_cast<std::size_t>(稀疏ID[i]);
            if (类型 == 字段类型_布尔) {
                新位图.置位(槽, true);
                if (布尔值位图.取位(i)) 新布尔位图.置位(槽, true);
            } else if (类型 == 字段类型_字符串) {
                新值32[槽] = 串编号[i];
            } else {
                新位图.置位(槽, true);
                if (类型 == 字段类型_整数 || 类型 == 字段类型_日期 || 类型 == 字段类型_时间) 新值32[槽] = 值32[i];
                else if (类型 == 字段类型_长整数 || 类型 == 字段类型_日期时间) 新值64[槽] = 值64[i];
                else if (类型 == 字段类型_单精度) 新浮32[槽] = 浮32[i];
                else if (类型 == 字段类型_双精度) 新浮64[槽] = 浮64[i];
            }
        }
        稀疏ID.clear();
        串编号.clear();
        值32 = std::move(新值32);
        值64 = std::move(新值64);
        浮32 = std::move(新浮32);
        浮64 = std::move(新浮64);
        位图 = std::move(新位图);
        布尔值位图 = std::move(新布尔位图);
        稠密 = true;
        稠密槽数 = static_cast<int>(槽数);
        return true;
    }
    // 稠密 → 稀疏
    稀疏ID.clear();
    串编号.clear();
    std::vector<std::int32_t> 新值32;
    std::vector<std::int64_t> 新值64;
    std::vector<float> 新浮32;
    std::vector<double> 新浮64;
    算法::位图 新布尔位图;
    稀疏ID.reserve(条数);
    if (类型 == 字段类型_布尔) 新布尔位图.重置(条数, false, false);
    else if (类型 == 字段类型_字符串) 串编号.reserve(条数);
    else if (类型 == 字段类型_整数 || 类型 == 字段类型_日期 || 类型 == 字段类型_时间) 新值32.reserve(条数);
    else if (类型 == 字段类型_长整数 || 类型 == 字段类型_日期时间) 新值64.reserve(条数);
    else if (类型 == 字段类型_单精度) 新浮32.reserve(条数);
    else if (类型 == 字段类型_双精度) 新浮64.reserve(条数);
    for (int slot = 0; slot < 稠密槽数; ++slot) {
        if (!有值(slot)) continue;
        稀疏ID.push_back(slot);
        if (类型 == 字段类型_布尔) {
            const std::size_t 下标 = 稀疏ID.size() - 1;
            if (布尔值位图.取位(static_cast<std::size_t>(slot))) 新布尔位图.置位(下标, true);
        } else if (类型 == 字段类型_字符串) 串编号.push_back(值32[static_cast<std::size_t>(slot)]);
        else if (类型 == 字段类型_整数 || 类型 == 字段类型_日期 || 类型 == 字段类型_时间) 新值32.push_back(值32[static_cast<std::size_t>(slot)]);
        else if (类型 == 字段类型_长整数 || 类型 == 字段类型_日期时间) 新值64.push_back(值64[static_cast<std::size_t>(slot)]);
        else if (类型 == 字段类型_单精度) 新浮32.push_back(浮32[static_cast<std::size_t>(slot)]);
        else if (类型 == 字段类型_双精度) 新浮64.push_back(浮64[static_cast<std::size_t>(slot)]);
    }
    值32 = std::move(新值32);
    值64 = std::move(新值64);
    浮32 = std::move(新浮32);
    浮64 = std::move(新浮64);
    布尔值位图 = std::move(新布尔位图);
    位图.清空();
    稠密 = false;
    稠密槽数 = 0;
    return true;
}

std::size_t 自定义字段集::字段::估算内存字节() const {
    std::size_t 合计 = sizeof(*this) + 名称.capacity() + 稀疏ID.capacity() * sizeof(std::int32_t) +
                        值32.capacity() * 4 + 值64.capacity() * 8 + 浮32.capacity() * 4 +
                        浮64.capacity() * 8 + 串编号.capacity() * 4 + 位图.内存占用字节() +
                        布尔值位图.内存占用字节() + 字典.capacity() * sizeof(字典项);
    for (const auto& 项 : 字典) 合计 += 项.文本.capacity();
    return 合计;
}

}  // namespace 迅捷搜::存储