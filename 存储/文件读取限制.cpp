// 存储/文件读取限制.cpp
// 旧源：数据库:42-334 `限制文件读取`（逐方法照搬，含默认名单原文）。
#include "文件读取限制.h"

#include "../平台/平台.h"
#include "../匹配/匹配掩码.h"
#include "../匹配/通配内核.h"
#include "../公共/JSON文本.h"
#include "../公共/JSON读取.h"

#include <cstdio>
#include <sstream>

namespace 迅捷搜::存储 {
namespace {

// 旧源 文件是否可读取 的通配口径：区分大小写=假 / 支持星号=真 / 支持问号=真
constexpr std::uint32_t 读取限制掩码 = 匹配::掩码_星号 | 匹配::掩码_问号;

std::string_view 去空格(std::string_view 文本) {
    while (!文本.empty() && (文本.front() == ' ' || 文本.front() == '\t')) {
        文本.remove_prefix(1);
    }
    while (!文本.empty() && (文本.back() == ' ' || 文本.back() == '\t' || 文本.back() == '\r')) {
        文本.remove_suffix(1);
    }
    return 文本;
}

// JSON 字符串转义：统一走 公共/JSON文本（此前只处理三个字符，控制字符会产出非法 JSON）
using 迅捷搜::公共::JSON转义;

}  // namespace

void 文件黑白名单::置通配符(std::string_view 值) {
    通配符.assign(值);
    // 规则可能来自旧配置（Windows 反斜杠）或跨平台种子；只归一 Windows 形路径的分隔符，
    // POSIX 原生模式里的 '\' 是合法文件名字符，保持原样（否则永远匹配不到真实文件名）。
    const char 分隔符 = 迅捷搜::平台::路径分隔符();
    const char* 分隔符集 = 迅捷搜::平台::路径分隔符字符集(通配符);
    for (char& 字符 : 通配符) {
        if (字符 != 分隔符 && std::string_view(分隔符集).find(字符) != std::string_view::npos) {
            字符 = 分隔符;
        }
    }
    // 带分隔符 → 比对完整路径；只写文件名模式 → 比对文件名（旧源口径，不需要开关）
    匹配路径 = (通配符.find_first_of(分隔符集) != std::string::npos);
}

文件读取限制::文件读取限制() {
    m_限制读取大小.store(0, std::memory_order_relaxed);
    置文件读取大小限制(5);  // 默认 5M

    // ===== 旧源 :56-64 白名单：默认只放开「当纯文本读才有意义」的类别（名单为空=全部放行）=====
    批量添加白名单(
        "*.txt;*.md;*.markdown;*.mdown;*.rst;*.adoc;*.rtf;*.log;*.nfo;*.readme;*.license;*.copying;*.authors;*.changelog",
        "文本文档/说明");
    批量添加白名单(
        "*.ini;*.cfg;*.conf;*.config;*.properties;*.plist;*.toml;*.yaml;*.yml;*.json;*.jsonc;*.json5;*.xml;*.reg;"
        "*.env;*.prf;*.api;*.inf;*.ins",
        "配置与数据描述");
    批量添加白名单(
        "*.service;*.socket;*.desktop;*.editorconfig;*.gitignore;*.gitattributes;*.gitmodules;*.dockerfile;*.mak;"
        "*.mk;*.cmake;*.gradle;*.pro;*.pri;*.sln;*.vcxproj;*.vcproj;*.props;*.targets;*.nuspec;*.qrc;*.ui;*.csproj;"
        "*.fsproj",
        "工程与构建文件");
    批量添加白名单(
        "*.html;*.htm;*.xhtml;*.shtml;*.hta;*.css;*.scss;*.less;*.styl;*.svg;*.dtd;*.xsd;*.xsl;*.wsdl", "网页与样式");
    批量添加白名单(
        "*.c;*.h;*.cpp;*.hpp;*.cc;*.cxx;*.hh;*.cs;*.java;*.kt;*.kts;*.swift;*.m;*.mm;*.scala;*.go;*.rs;*.rb;*.pl;"
        "*.pm;*.php;*.lua;*.py;*.pyw;*.asm;*.pas;*.pp;*.dart;*.ex;*.exs;*.erl;*.hs;*.nim;*.zig;*.groovy;*.fs;*.ml;"
        "*.vba;*.bas",
        "源代码");
    批量添加白名单(
        "*.bat;*.cmd;*.ps1;*.psm1;*.psd1;*.sh;*.bash;*.zsh;*.awk;*.vbs;*.ahk;*.autoit;*.sql;*.jsonl;*.ndjson",
        "脚本与查询");
    批量添加白名单(
        "*.srt;*.ass;*.ssa;*.vtt;*.sub;*.idx;*.lrc;*.m3u;*.m3u8;*.pls;*.cue;*.ics;*.vcf;*.eml;*.mht;*.mhtml",
        "字幕/播放列表/邮件");
    批量添加白名单("*.tex;*.sty;*.cls;*.bib;*.dtx;*.ly;*.gpx;*.kml;*.gcode", "排版/地图/打印");
    批量添加白名单(
        "*.doc;*.dot;*.docx;*.docm;*.dotx;*.dotm;*.xls;*.xlt;*.xlsx;*.xlsm;*.xltx;*.xltm;"
        "*.ppt;*.pot;*.pptx;*.pptm;*.potx;*.potm",
        "Office 文档（抽取正文）");

    // ===== 旧源 :65-73 黑名单：只用来整树屏蔽目录；命中即拒，优先级高于白名单 =====
    // 默认名单按编译平台选：Windows 的盘符/系统目录规则在 macOS/Linux 上既匹配不到，
    // 还会把设置页塞满无意义的 Windows 路径。三份名单只共享“开发缓存/游戏库”这类同形规则。
    for (const auto& 组 : 迅捷搜::平台::平台默认黑名单组()) {
        批量添加黑名单(组.通配符, 组.说明);
    }
    批量添加黑名单("*/.git/*;*/.svn/*;*/.hg/*;*/node_modules/*;*/bower_components/*;*/__pycache__/*;"
                "*/.venv/*",
                "版本库与依赖目录");
    批量添加黑名单("*/.nuget/packages/*;*/.gradle/caches/*;*/.m2/repository/*;*/.cargo/registry/*;"
                "*/.npm/*;*/.pnpm-store/*;*/.yarn/*;*/.rustup/*",
                "开发包缓存");
    批量添加黑名单("*/.docker/*;*/VirtualBox VMs/*;*/Virtual Machines/*;*/SteamLibrary/*;"
                "*/Steam/steamapps/*",
                "镜像与游戏库目录");
}

std::int64_t 文件读取限制::取读取上限字节() const noexcept {
    const std::int64_t 限制大小 = 取文件读取大小限制();
    if (限制大小 == 0) {
        return 单次读取上限;  // 旧源 :76-85
    }
    return 限制大小 * 每M字节;
}

void 文件读取限制::添加白名单(std::string_view 通配符, std::string_view 说明) {
    if (通配符.empty()) {
        return;  // 空串会匹配到空文件名，一律丢掉
    }
    文件黑白名单 项;
    项.置通配符(通配符);
    项.说明.assign(说明);
    项.限制大小 = 0;
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_白名单.push_back(std::move(项));
}

void 文件读取限制::添加黑名单(std::string_view 通配符, std::string_view 说明) {
    if (通配符.empty()) {
        return;
    }
    文件黑白名单 项;
    项.置通配符(通配符);
    项.说明.assign(说明);
    项.限制大小 = 0;  // 旧源：黑名单项忽略 限制大小
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    m_黑名单.push_back(std::move(项));
}

void 文件读取限制::批量添加白名单(std::string_view 分号列表, std::string_view 说明) {
    std::size_t 起 = 0;
    while (起 <= 分号列表.size()) {
        const std::size_t 分号 = 分号列表.find(';', 起);
        const std::size_t 止 = (分号 == std::string_view::npos) ? 分号列表.size() : 分号;
        const std::string_view 项 = 去空格(分号列表.substr(起, 止 - 起));
        if (!项.empty()) {
            添加白名单(项, 说明);
        }
        if (分号 == std::string_view::npos) {
            break;
        }
        起 = 分号 + 1;
    }
}

void 文件读取限制::批量添加黑名单(std::string_view 分号列表, std::string_view 说明) {
    std::size_t 起 = 0;
    while (起 <= 分号列表.size()) {
        const std::size_t 分号 = 分号列表.find(';', 起);
        const std::size_t 止 = (分号 == std::string_view::npos) ? 分号列表.size() : 分号;
        const std::string_view 项 = 去空格(分号列表.substr(起, 止 - 起));
        if (!项.empty()) {
            添加黑名单(项, 说明);
        }
        if (分号 == std::string_view::npos) {
            break;
        }
        起 = 分号 + 1;
    }
}

std::size_t 文件读取限制::白名单数量() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_白名单.size();
}

std::size_t 文件读取限制::黑名单数量() const {
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    return m_黑名单.size();
}

bool 文件读取限制::文件是否可读取(std::string_view 文件名, std::string_view 完整路径,
                             std::int64_t 文件大小) const {
    // 旧源 :176 全局天花板（限制为 0 时 = 内置单次上限）；名单里的 限制大小 只能在这之下再收紧
    if (文件大小 > 取读取上限字节()) {
        return false;
    }
    std::lock_guard<std::mutex> 锁(m_互斥锁);
    for (const 文件黑白名单& 项 : m_黑名单) {
        const std::string_view 比对 = 项.匹配路径 ? 完整路径 : 文件名;
        if (匹配::通配是否匹配(比对, 项.通配符, 读取限制掩码)) {
            return false;  // 命中黑名单，直接拒（优先级高于白名单）
        }
    }
    if (m_白名单.empty()) {
        return true;  // 白名单为空 = 不作限制，全部放行
    }
    for (const 文件黑白名单& 项 : m_白名单) {
        // 这条虽然匹配，但文件超过它自己声明的上限：换下一条白名单试（可能别的条目更宽）
        if (项.限制大小 != 0 && 文件大小 > 项.限制大小 * 每M字节) {
            continue;
        }
        const std::string_view 比对 = 项.匹配路径 ? 完整路径 : 文件名;
        if (!匹配::通配是否匹配(比对, 项.通配符, 读取限制掩码)) {
            continue;
        }
        return true;
    }
    return false;
}

文件黑白名单 文件读取限制::取过滤项(const 公共::JSON值& 源) const {
    文件黑白名单 项;
    项.置通配符(源.取文本("通配符"));
    项.说明.assign(源.取文本("说明"));
    const 公共::JSON值* 限制 = 源.取("限制大小");
    项.限制大小 = (限制 != nullptr && 限制->类型 == 公共::JSON类型::数字)
                        ? static_cast<std::int64_t>(限制->数字)
                        : 0;
    return 项;
}

bool 文件读取限制::从JSON载入(std::string_view JSON文本) {
    公共::JSON值 根;
    std::string 错误;
    if (!公共::解析JSON(JSON文本, 根, 错误) || 根.类型 != 公共::JSON类型::对象) {
        return false;  // 旧源 :244 解析失败
    }
    const 公共::JSON值* 限制键 = 根.取("读取大小限制");
    std::int64_t 限制大小 = 取文件读取大小限制();
    if (限制键 != nullptr) {
        限制大小 = (限制键->类型 == 公共::JSON类型::数字)
                       ? static_cast<std::int64_t>(限制键->数字)
                       : -1;  // 与 取JSON 的置长整数配对，保证自己导出的 JSON 能原样读回
        if (限制大小 < 0) {
            return false;  // 0=不设置限制合法；负值无意义：拒载而不是静默变成「什么都读不到」
        }
    }

    // 名单先在锁外解析成整体，再一次性换入（搜索线程不会看到半张名单）
    std::vector<文件黑白名单> 新白名单;
    std::vector<文件黑白名单> 新黑名单;
    bool 换白名单 = false;
    bool 换黑名单 = false;
    if (const 公共::JSON值* 白 = 根.取("白名单"); 白 != nullptr) {
        换白名单 = true;
        if (白->类型 == 公共::JSON类型::数组) {
            for (const 公共::JSON值& 项 : 白->数组) {
                if (项.类型 != 公共::JSON类型::对象) {
                    continue;
                }
                文件黑白名单 过滤 = 取过滤项(项);
                if (过滤.通配符.empty()) {
                    continue;
                }
                新白名单.push_back(std::move(过滤));
            }
        }
    }
    if (const 公共::JSON值* 黑 = 根.取("黑名单"); 黑 != nullptr) {
        换黑名单 = true;
        if (黑->类型 == 公共::JSON类型::数组) {
            for (const 公共::JSON值& 项 : 黑->数组) {
                if (项.类型 != 公共::JSON类型::对象) {
                    continue;
                }
                文件黑白名单 过滤 = 取过滤项(项);
                if (过滤.通配符.empty()) {
                    continue;
                }
                新黑名单.push_back(std::move(过滤));
            }
        }
    }
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        if (换白名单) {
            m_白名单.swap(新白名单);
        }
        if (换黑名单) {
            m_黑名单.swap(新黑名单);
        }
    }
    if (限制键 != nullptr) {
        置文件读取大小限制(限制大小);  // 原子量，不必进名单锁
    }
    return true;
}

std::string 文件读取限制::取JSON() const {
    std::ostringstream 输出;
    输出 << "{\"读取大小限制\":" << 取文件读取大小限制() << ",\"白名单\":[";
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        bool 首项 = true;
        for (const 文件黑白名单& 项 : m_白名单) {
            if (!首项) {
                输出 << ',';
            }
            首项 = false;
            输出 << "{\"通配符\":\"" << JSON转义(项.通配符) << "\",\"限制大小\":" << 项.限制大小
                 << ",\"说明\":\"" << JSON转义(项.说明) << "\"}";
        }
    }
    输出 << "],\"黑名单\":[";
    {
        std::lock_guard<std::mutex> 锁(m_互斥锁);
        bool 首项 = true;
        for (const 文件黑白名单& 项 : m_黑名单) {
            if (!首项) {
                输出 << ',';
            }
            首项 = false;
            输出 << "{\"通配符\":\"" << JSON转义(项.通配符) << "\",\"限制大小\":" << 项.限制大小
                 << ",\"说明\":\"" << JSON转义(项.说明) << "\"}";
        }
    }
    输出 << "]}";
    return 输出.str();
}

}  // namespace 迅捷搜::存储
