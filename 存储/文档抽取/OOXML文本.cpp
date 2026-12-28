// 存储/文档抽取/OOXML文本.cpp
#include "OOXML文本.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "Zip容器.h"

namespace 迅捷搜::存储::文档抽取 {
namespace {

constexpr std::size_t 单条目解压上限 = 24u * 1024u * 1024u;
constexpr std::size_t 共享串条数上限 = 200000;
constexpr std::size_t 单个共享串上限 = 128u * 1024u;

bool 是空白(char 字符) {
    return 字符 == ' ' || 字符 == '\t' || 字符 == '\r' || 字符 == '\n';
}

bool 是ASCII数字(char 字符) {
    return 字符 >= '0' && 字符 <= '9';
}

struct Xml标签 {
    std::size_t 标签起点 = 0;  // '<'
    std::size_t 开标签终 = 0;  // '>'
    std::size_t 内容起 = 0;
    std::size_t 内容终 = 0;
    std::size_t 后位置 = 0;
    bool 自闭合 = false;
    std::string_view 名;
};

// 从 起点 开始找 '<'，解析开标签（忽略闭合标签/注释/处理指令/DOCTYPE）。
bool 扫描下一个开标签(std::string_view xml, std::size_t 起点, std::size_t 范围终, Xml标签* 出) {
    if (出 == nullptr) {
        return false;
    }
    const std::size_t 上限 = std::min(范围终, xml.size());
    std::size_t 位置 = 起点;
    while (位置 < 上限) {
        const std::size_t 小于 = xml.find('<', 位置);
        if (小于 == std::string_view::npos || 小于 >= 上限) {
            return false;
        }
        if (小于 + 1 >= 上限) {
            return false;
        }
        const char 次字符 = xml[小于 + 1];
        if (次字符 == '/' || 次字符 == '!' || 次字符 == '?') {
            位置 = 小于 + 2;
            continue;
        }
        std::size_t 名终 = 小于 + 1;
        while (名终 < 上限 && !是空白(xml[名终]) && xml[名终] != '/' && xml[名终] != '>') {
            ++名终;
        }
        if (名终 == 小于 + 1) {
            位置 = 小于 + 1;
            continue;
        }
        // 找标签结束 '>'，跳过引号内的 '>'。
        std::size_t 扫描 = 名终;
        char 引号 = 0;
        bool 找到结束 = false;
        std::size_t 大于 = 0;
        while (扫描 < 上限) {
            const char 字符 = xml[扫描];
            if (引号 != 0) {
                if (字符 == 引号) {
                    引号 = 0;
                }
            } else if (字符 == '"' || 字符 == '\'') {
                引号 = 字符;
            } else if (字符 == '>') {
                找到结束 = true;
                大于 = 扫描;
                break;
            }
            ++扫描;
        }
        if (!找到结束) {
            return false;
        }
        std::size_t 回看 = 大于;
        while (回看 > 名终 && 是空白(xml[回看 - 1])) {
            --回看;
        }
        const bool 自闭合 = 回看 > 名终 && xml[回看 - 1] == '/';
        出->标签起点 = 小于;
        出->开标签终 = 大于;
        const std::size_t 名起 = 小于 + 1;
        出->名 = xml.substr(名起, 名终 - 名起);
        if (自闭合) {
            出->自闭合 = true;
            出->内容起 = 大于 + 1;
            出->内容终 = 大于 + 1;
            出->后位置 = 大于 + 1;
            return true;
        }
        // 找同名闭合标签（忽略属性空白差异：闭合标签名后只允许空白或 '>'）。
        const std::string 闭合串 = "</" + std::string(出->名);
        std::size_t 闭合位置 = 大于 + 1;
        bool 找到闭合 = false;
        while (闭合位置 < 上限) {
            const std::size_t 候选 = xml.find(闭合串, 闭合位置);
            if (候选 == std::string_view::npos || 候选 >= 上限) {
                break;
            }
            std::size_t 名后 = 候选 + 闭合串.size();
            while (名后 < 上限 && 是空白(xml[名后])) {
                ++名后;
            }
            if (名后 < 上限 && xml[名后] == '>') {
                出->内容起 = 大于 + 1;
                出->内容终 = 候选;
                出->后位置 = 名后 + 1;
                出->自闭合 = false;
                找到闭合 = true;
                break;
            }
            闭合位置 = 候选 + 1;
        }
        if (!找到闭合) {
            return false;
        }
        return true;
    }
    return false;
}

// 在 [起点, 范围终) 内找指定名字的开标签；找到后填充 出。
bool 查找标签(std::string_view xml, std::size_t 起点, std::size_t 范围终, std::string_view 目标名, Xml标签* 出) {
    std::size_t 位置 = 起点;
    while (位置 < 范围终) {
        Xml标签 标签;
        if (!扫描下一个开标签(xml, 位置, 范围终, &标签)) {
            return false;
        }
        if (标签.名 == 目标名) {
            *出 = 标签;
            return true;
        }
        位置 = 标签.开标签终 + 1;
        if (位置 <= 标签.标签起点) {
            break;
        }
    }
    return false;
}

bool 是十六进制(char 字符) {
    return (字符 >= '0' && 字符 <= '9') || (字符 >= 'a' && 字符 <= 'f') || (字符 >= 'A' && 字符 <= 'F');
}

std::uint32_t 解析ASCII整数(std::string_view 文本, bool 十六进制) {
    std::uint32_t 值 = 0;
    for (const char 字符 : 文本) {
        std::uint32_t 位 = 0;
        if (字符 >= '0' && 字符 <= '9') {
            位 = static_cast<std::uint32_t>(字符 - '0');
        } else if (十六进制 && 字符 >= 'a' && 字符 <= 'f') {
            位 = static_cast<std::uint32_t>(字符 - 'a' + 10);
        } else if (十六进制 && 字符 >= 'A' && 字符 <= 'F') {
            位 = static_cast<std::uint32_t>(字符 - 'A' + 10);
        } else {
            return 0xFFFFFFFFu;
        }
        if (值 > 0x10FFFFu >> 4) {
            return 0xFFFFFFFFu;
        }
        值 = 值 * (十六进制 ? 16u : 10u) + 位;
        if (值 > 0x10FFFFu) {
            return 0xFFFFFFFFu;
        }
    }
    return 值;
}

// XML 实体解码并写入 UTF-8 文本输出；无法识别的实体按原样保留。
bool 解码XML片段(std::string_view 片段, 文本输出& 输出) {
    std::size_t 位置 = 0;
    while (位置 < 片段.size()) {
        if (输出.已满()) {
            return false;
        }
        const std::size_t 与 = 片段.find('&', 位置);
        if (与 == std::string_view::npos) {
            return 输出.追加UTF8(片段.substr(位置));
        }
        if (与 > 位置) {
            if (!输出.追加UTF8(片段.substr(位置, 与 - 位置))) {
                return false;
            }
        }
        const std::size_t 分号 = 片段.find(';', 与 + 1);
        if (分号 == std::string_view::npos || 分号 - 与 > 24) {
            if (!输出.追加UTF8("&")) {
                return false;
            }
            位置 = 与 + 1;
            continue;
        }
        const std::string_view 实体 = 片段.substr(与 + 1, 分号 - 与 - 1);
        bool 已处理 = true;
        if (实体 == "amp") {
            已处理 = 输出.追加码点('&');
        } else if (实体 == "lt") {
            已处理 = 输出.追加码点('<');
        } else if (实体 == "gt") {
            已处理 = 输出.追加码点('>');
        } else if (实体 == "quot") {
            已处理 = 输出.追加码点('"');
        } else if (实体 == "apos") {
            已处理 = 输出.追加码点('\'');
        } else if (!实体.empty() && 实体[0] == '#') {
            std::uint32_t 码点 = 0xFFFFFFFFu;
            if (实体.size() >= 2 && (实体[1] == 'x' || 实体[1] == 'X')) {
                if (实体.size() > 2) {
                    bool 全十六进制 = true;
                    for (std::size_t 索引 = 2; 索引 < 实体.size(); ++索引) {
                        if (!是十六进制(实体[索引])) {
                            全十六进制 = false;
                            break;
                        }
                    }
                    if (全十六进制) {
                        码点 = 解析ASCII整数(实体.substr(2), true);
                    }
                }
            } else if (实体.size() > 1) {
                bool 全数字 = true;
                for (std::size_t 索引 = 1; 索引 < 实体.size(); ++索引) {
                    if (!是ASCII数字(实体[索引])) {
                        全数字 = false;
                        break;
                    }
                }
                if (全数字) {
                    码点 = 解析ASCII整数(实体.substr(1), false);
                }
            }
            if (码点 == 0 || 码点 == 0xFFFFFFFFu) {
                已处理 = 输出.追加UTF8("&") && 输出.追加UTF8(片段.substr(与 + 1, 分号 - 与)) &&
                         输出.追加UTF8(";");
            } else {
                已处理 = 输出.追加码点(码点);
            }
        } else {
            已处理 = 输出.追加UTF8("&") && 输出.追加UTF8(片段.substr(与 + 1, 分号 - 与)) && 输出.追加UTF8(";");
        }
        if (!已处理) {
            return false;
        }
        位置 = 分号 + 1;
    }
    return true;
}

std::string 解码XML字符串(std::string_view 片段) {
    文本输出 临时(std::min<std::size_t>(片段.size() * 2 + 16, 65536));
    解码XML片段(片段, 临时);
    return 临时.取走文本();
}

// 从开标签文本（含 '<' 与 '>'）中取属性值；找不到返回 false。属性值不做实体解码。
bool 取属性原始(std::string_view 标签文本, std::string_view 属性名, std::string_view* 值) {
    std::size_t 位置 = 1;
    while (位置 < 标签文本.size()) {
        // 跳空白
        while (位置 < 标签文本.size() && 是空白(标签文本[位置])) {
            ++位置;
        }
        if (位置 >= 标签文本.size() || 标签文本[位置] == '>' || 标签文本[位置] == '/') {
            break;
        }
        const std::size_t 名起 = 位置;
        while (位置 < 标签文本.size() && !是空白(标签文本[位置]) && 标签文本[位置] != '=' &&
               标签文本[位置] != '>' && 标签文本[位置] != '/') {
            ++位置;
        }
        const std::string_view 名 = 标签文本.substr(名起, 位置 - 名起);
        while (位置 < 标签文本.size() && 是空白(标签文本[位置])) {
            ++位置;
        }
        if (位置 >= 标签文本.size() || 标签文本[位置] != '=') {
            continue;
        }
        ++位置;
        while (位置 < 标签文本.size() && 是空白(标签文本[位置])) {
            ++位置;
        }
        if (位置 >= 标签文本.size()) {
            break;
        }
        const char 引号 = 标签文本[位置];
        if (引号 != '"' && 引号 != '\'') {
            continue;
        }
        ++位置;
        const std::size_t 值起 = 位置;
        while (位置 < 标签文本.size() && 标签文本[位置] != 引号) {
            ++位置;
        }
        const std::string_view 属性值 = 标签文本.substr(值起, 位置 - 值起);
        if (位置 < 标签文本.size()) {
            ++位置;  // 跳过结束引号
        }
        if (名 == 属性名) {
            *值 = 属性值;
            return true;
        }
    }
    return false;
}

bool 取属性(std::string_view 标签文本, std::string_view 属性名, std::string* 值) {
    std::string_view 原始;
    if (!取属性原始(标签文本, 属性名, &原始)) {
        return false;
    }
    *值 = 解码XML字符串(原始);
    return true;
}

// 抽取某标签（如 w:t / t）内容区的文本，追加到输出。
bool 追加标签文本(std::string_view xml, const Xml标签& 标签, 文本输出& 输出) {
    if (标签.自闭合) {
        return true;
    }
    return 解码XML片段(xml.substr(标签.内容起, 标签.内容终 - 标签.内容起), 输出);
}

bool 匹配编号文件名(std::string_view 名, std::string_view 前缀, std::string_view 后缀, int* 编号) {
    if (名.size() <= 前缀.size() + 后缀.size()) {
        return false;
    }
    if (名.substr(0, 前缀.size()) != 前缀 || 名.substr(名.size() - 后缀.size()) != 后缀) {
        return false;
    }
    const std::string_view 中间 = 名.substr(前缀.size(), 名.size() - 前缀.size() - 后缀.size());
    if (中间.empty()) {
        return false;
    }
    int 值 = 0;
    for (const char 字符 : 中间) {
        if (!是ASCII数字(字符)) {
            return false;
        }
        if (值 > 1000000) {
            return false;
        }
        值 = 值 * 10 + (字符 - '0');
    }
    *编号 = 值;
    return true;
}

void 追加头部(文本输出& 输出, const std::string& 标题) {
    if (输出.已满()) {
        return;
    }
    输出.追加UTF8("\n");
    输出.追加UTF8(标题);
    输出.追加UTF8("\n");
}

// ---- Word ----

bool 扫描Word正文(std::string_view xml, 文本输出& 输出, const 取消函数& 取消) {
    std::size_t 位置 = 0;
    std::size_t 计数 = 0;
    while (位置 < xml.size() && !输出.已满()) {
        if ((++计数 & 0x3FFu) == 0 && 已请求取消(取消)) {
            return false;
        }
        Xml标签 标签;
        if (!扫描下一个开标签(xml, 位置, xml.size(), &标签)) {
            break;
        }
        位置 = 标签.开标签终 + 1;
        if (标签.名 == "w:t") {
            if (!标签.自闭合) {
                if (!解码XML片段(xml.substr(标签.内容起, 标签.内容终 - 标签.内容起), 输出)) {
                    break;
                }
                位置 = 标签.后位置;
            }
        } else if (标签.名 == "w:tab") {
            输出.追加码点('\t');
        } else if (标签.名 == "w:br" || 标签.名 == "w:cr") {
            输出.追加码点('\n');
        } else if (标签.名 == "w:p") {
            输出.追加码点('\n');
        } else {
            // 其余标签不进内容区，按顺序继续扫描内部标签（w:r 内的 w:t 需要被看到）。
        }
    }
    return !已请求取消(取消);
}

// ---- Excel ----

void 抽取共享串(std::string_view xml, std::vector<std::string>& 共享串, const 取消函数& 取消) {
    std::size_t 位置 = 0;
    while (位置 < xml.size() && 共享串.size() < 共享串条数上限) {
        if (已请求取消(取消)) {
            return;
        }
        Xml标签 si;
        if (!查找标签(xml, 位置, xml.size(), "si", &si)) {
            break;
        }
        位置 = si.后位置;
        std::string 文本;
        if (!si.自闭合) {
            文本输出 临时(单个共享串上限);
            std::size_t 内部 = si.内容起;
            while (内部 < si.内容终) {
                Xml标签 子;
                if (!扫描下一个开标签(xml, 内部, si.内容终, &子)) {
                    break;
                }
                内部 = 子.开标签终 + 1;
                if (子.名 == "rPh" || 子.名 == "phoneticPr") {
                    内部 = 子.后位置;
                    continue;
                }
                if (子.名 == "t") {
                    if (!子.自闭合) {
                        解码XML片段(xml.substr(子.内容起, 子.内容终 - 子.内容起), 临时);
                        内部 = 子.后位置;
                    }
                }
            }
            文本 = 临时.取走文本();
        }
        共享串.push_back(std::move(文本));
    }
}

void 抽取工作表名(std::string_view xml, std::vector<std::string>& 名称表) {
    std::size_t 位置 = 0;
    while (位置 < xml.size()) {
        Xml标签 标签;
        if (!查找标签(xml, 位置, xml.size(), "sheet", &标签)) {
            break;
        }
        位置 = 标签.开标签终 + 1;
        const std::string_view 开标签 = xml.substr(标签.标签起点, 标签.开标签终 - 标签.标签起点 + 1);
        std::string 名称;
        if (取属性(开标签, "name", &名称)) {
            名称表.push_back(std::move(名称));
        } else {
            名称表.emplace_back();
        }
    }
}

void 扫描工作表XML(std::string_view xml, const std::vector<std::string>& 共享串, 文本输出& 输出,
                    const 取消函数& 取消) {
    std::size_t 位置 = 0;
    std::size_t 计数 = 0;
    while (位置 < xml.size() && !输出.已满()) {
        if ((++计数 & 0xFFu) == 0 && 已请求取消(取消)) {
            return;
        }
        Xml标签 行;
        if (!查找标签(xml, 位置, xml.size(), "row", &行)) {
            break;
        }
        位置 = 行.后位置;
        if (行.自闭合) {
            continue;
        }
        bool 行内有单元格 = false;
        const std::size_t 行尾 = std::min(行.内容终, xml.size());
        std::size_t 内部 = 行.内容起;
        while (内部 < 行尾 && !输出.已满()) {
            Xml标签 格;
            if (!查找标签(xml, 内部, 行尾, "c", &格)) {
                break;
            }
            内部 = 格.后位置;
            if (格.自闭合) {
                continue;
            }
            const std::string_view 开标签 = xml.substr(格.标签起点, 格.开标签终 - 格.标签起点 + 1);
            std::string 类型;
            取属性(开标签, "t", &类型);
            std::string 值;
            if (类型 == "inlineStr") {
                文本输出 临时(单个共享串上限);
                const std::size_t 格尾 = std::min(格.内容终, xml.size());
                std::size_t 子位置 = 格.内容起;
                while (子位置 < 格尾) {
                    Xml标签 子;
                    if (!扫描下一个开标签(xml, 子位置, 格尾, &子)) {
                        break;
                    }
                    子位置 = 子.开标签终 + 1;
                    if (子.名 == "t") {
                        if (!子.自闭合) {
                            解码XML片段(xml.substr(子.内容起, 子.内容终 - 子.内容起), 临时);
                            子位置 = 子.后位置;
                        }
                    }
                }
                值 = 临时.取走文本();
            } else {
                Xml标签 值标签;
                if (查找标签(xml, 格.内容起, std::min(格.内容终, xml.size()), "v", &值标签)) {
                    文本输出 临时(单个共享串上限);
                    if (追加标签文本(xml, 值标签, 临时)) {
                        值 = 临时.取走文本();
                    }
                }
                if (类型 == "s") {
                    std::uint32_t 索引 = 0;
                    bool 有效 = !值.empty();
                    for (const char 字符 : 值) {
                        if (!是ASCII数字(字符)) {
                            有效 = false;
                            break;
                        }
                        索引 = 索引 * 10 + static_cast<std::uint32_t>(字符 - '0');
                        if (索引 > 10000000u) {
                            有效 = false;
                            break;
                        }
                    }
                    if (有效 && 索引 < 共享串.size()) {
                        值 = 共享串[索引];
                    } else {
                        值.clear();
                    }
                } else if (类型 == "b") {
                    值 = (值 == "1") ? "TRUE" : (值 == "0" ? "FALSE" : 值);
                }
            }
            if (!值.empty()) {
                if (行内有单元格) {
                    输出.追加码点('\t');
                }
                输出.追加UTF8(值);
                行内有单元格 = true;
            }
        }
        if (行内有单元格) {
            输出.追加码点('\n');
        }
    }
}

}  // namespace

bool 抽取WordXML文本(std::string_view 包字节, 文本输出& 输出, const 取消函数& 取消) {
    Zip归档 归档;
    if (!归档.打开(包字节)) {
        return false;
    }
    std::vector<const Zip条目*> 部件;
    for (const auto& 条目 : 归档.条目列表()) {
        const std::string 小写名 = ASCII小写(条目.名);
        const bool 正文 = (小写名 == "word/document.xml");
        bool 附属 = false;
        if (!正文 && 小写名.size() > 5 && 小写名.substr(0, 5) == "word/") {
            const std::string_view 剩余(小写名.data() + 5, 小写名.size() - 5);
            const bool 是页眉页脚 = 剩余.size() > 6 && (剩余.substr(0, 6) == "header" || 剩余.substr(0, 6) == "footer");
            if (是页眉页脚 || 剩余 == "footnotes.xml" || 剩余 == "endnotes.xml" || 剩余 == "comments.xml") {
                附属 = true;
            }
        }
        if (正文 || 附属) {
            部件.push_back(&条目);
        }
    }
    if (部件.empty()) {
        return false;
    }
    std::sort(部件.begin(), 部件.end(), [](const Zip条目* 左, const Zip条目* 右) {
        const std::string 甲 = ASCII小写(左->名);
        const std::string 乙 = ASCII小写(右->名);
        const bool 甲主 = (甲 == "word/document.xml");
        const bool 乙主 = (乙 == "word/document.xml");
        if (甲主 != 乙主) {
            return 甲主;
        }
        return 甲 < 乙;
    });
    bool 读到正文 = false;
    for (const Zip条目* 条目 : 部件) {
        if (输出.已满() || 已请求取消(取消)) {
            break;
        }
        std::string xml;
        if (!归档.读取条目(*条目, xml, 单条目解压上限, 取消)) {
            continue;
        }
        if (ASCII小写(条目->名) == "word/document.xml") {
            读到正文 = true;
        } else {
            追加头部(输出, "[Word 附属：" + 条目->名 + "]");
        }
        if (!扫描Word正文(xml, 输出, 取消)) {
            return false;
        }
    }
    return 读到正文;
}

bool 抽取ExcelXML文本(std::string_view 包字节, 文本输出& 输出, const 取消函数& 取消) {
    Zip归档 归档;
    if (!归档.打开(包字节)) {
        return false;
    }
    std::vector<std::string> 共享串;
    {
        std::string xml;
        if (归档.读取条目("xl/sharedStrings.xml", xml, 单条目解压上限, 取消)) {
            抽取共享串(xml, 共享串, 取消);
        }
    }
    std::vector<std::string> 工作表名;
    {
        std::string xml;
        if (归档.读取条目("xl/workbook.xml", xml, 单条目解压上限, 取消)) {
            抽取工作表名(xml, 工作表名);
        }
    }
    std::vector<std::pair<int, const Zip条目*>> 工作表;
    for (const auto& 条目 : 归档.条目列表()) {
        int 编号 = 0;
        if (匹配编号文件名(ASCII小写(条目.名), "xl/worksheets/sheet", ".xml", &编号)) {
            工作表.emplace_back(编号, &条目);
        }
    }
    std::sort(工作表.begin(), 工作表.end(), [](const auto& 左, const auto& 右) { return 左.first < 右.first; });
    if (工作表.empty()) {
        return false;
    }
    std::size_t 序号 = 0;
    for (const auto& 项 : 工作表) {
        if (输出.已满() || 已请求取消(取消)) {
            break;
        }
        const std::string 名 =
            (序号 < 工作表名.size()) ? 工作表名[序号] : ("工作表 " + std::to_string(序号 + 1));
        ++序号;
        追加头部(输出, "[Excel 工作表：" + 名 + "]");
        std::string xml;
        if (!归档.读取条目(*项.second, xml, 单条目解压上限, 取消)) {
            continue;
        }
        扫描工作表XML(xml, 共享串, 输出, 取消);
    }
    return 序号 > 0;
}

bool 抽取PowerPointXML文本(std::string_view 包字节, 文本输出& 输出, const 取消函数& 取消) {
    Zip归档 归档;
    if (!归档.打开(包字节)) {
        return false;
    }
    std::vector<std::pair<int, const Zip条目*>> 幻灯片;
    for (const auto& 条目 : 归档.条目列表()) {
        int 编号 = 0;
        if (匹配编号文件名(ASCII小写(条目.名), "ppt/slides/slide", ".xml", &编号)) {
            幻灯片.emplace_back(编号, &条目);
        }
    }
    std::sort(幻灯片.begin(), 幻灯片.end(), [](const auto& 左, const auto& 右) { return 左.first < 右.first; });
    if (幻灯片.empty()) {
        return false;
    }
    for (const auto& 项 : 幻灯片) {
        if (输出.已满() || 已请求取消(取消)) {
            break;
        }
        追加头部(输出, "[PPT 第 " + std::to_string(项.first) + " 页]");
        std::string xml;
        if (!归档.读取条目(*项.second, xml, 单条目解压上限, 取消)) {
            continue;
        }
        std::size_t 位置 = 0;
        std::size_t 计数 = 0;
        while (位置 < xml.size() && !输出.已满()) {
            if ((++计数 & 0x3FFu) == 0 && 已请求取消(取消)) {
                return false;
            }
            Xml标签 标签;
            if (!扫描下一个开标签(xml, 位置, xml.size(), &标签)) {
                break;
            }
            位置 = 标签.开标签终 + 1;
            if (标签.名 == "a:t") {
                if (!标签.自闭合) {
                    解码XML片段(xml.substr(标签.内容起, 标签.内容终 - 标签.内容起), 输出);
                    位置 = 标签.后位置;
                }
            } else if (标签.名 == "a:p") {
                输出.追加码点('\n');
            } else if (标签.名 == "a:br") {
                输出.追加码点('\n');
            } else if (标签.名 == "a:tab") {
                输出.追加码点('\t');
            }
        }
    }
    return true;
}

}  // namespace 迅捷搜::存储::文档抽取