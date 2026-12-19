// 平台/Windows/评分规则_Windows.cpp
// Windows 平台的评分方案：旧源 枚举_评分:220-505、:630-734 的原口径
// （盘符加分 + Program Files / 开始菜单 / 回收站 / System32 / AppData 等）。
// 只有 Windows 构建编入本文件；Linux / macOS 各用自己的 评分规则_Linux / 评分规则_macOS，
// 三份规则表互不混用（契约见 评分/评分规则.h）。
#include "../../评分/评分规则.h"
#include "../../评分/评分规则构建.h"

#include "../../工具/系统关联后缀.h"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::评分 {
namespace {

std::string 读环境(const char* 名) {
#ifdef _MSC_VER
    // MSVC 的 std::getenv 会报 C4996；直接走安全的 _dupenv_s（缓冲由 malloc 分配）
    char* 值 = nullptr;
    std::size_t 容量 = 0;
    if (_dupenv_s(&值, &容量, 名) != 0 || 值 == nullptr) {
        return std::string();
    }
    std::string 结果(值);
    std::free(值);
    return 结果;
#else
    const char* 值 = std::getenv(名);
    return 值 != nullptr ? std::string(值) : std::string();
#endif
}

}  // namespace

// 加前缀 / 加路径规则 的唯一实现在 评分/评分规则构建.h（三平台共用）。
// 本平台只负责提供目录与分数。

评分目录 默认评分目录() {
    return 评分目录{读环境("SystemRoot"), 读环境("ProgramFiles"), 读环境("ProgramFiles(x86)"),
                    读环境("ProgramData"), 读环境("LOCALAPPDATA"), 读环境("USERPROFILE")};
}

评分规则表 构建评分规则(const 评分目录& 目录) {
    评分规则表 表;

    // 内置扩展名表（旧 枚举_评分:633-732 CFileScorer 静态初始化）
    表.扩展名表 = {
        {".doc", 15}, {".docx", 15}, {".xls", 15}, {".xlsx", 15}, {".ppt", 15}, {".pptx", 15},
        {".pdf", 15}, {".txt", 10}, {".md", 10}, {".csv", 10},
        {".jpg", 12}, {".jpeg", 12}, {".png", 12}, {".bmp", 12}, {".gif", 12}, {".psd", 12},
        {".mp4", 12}, {".avi", 12}, {".mkv", 12}, {".mp3", 12}, {".wav", 12}, {".flac", 12},
        {".h", 10}, {".hpp", 10}, {".cpp", 10}, {".c", 10}, {".cs", 10}, {".java", 10}, {".py", 10},
        {".html", 8}, {".css", 8}, {".js", 8}, {".ts", 8},
        {".exe", 2}, {".bat", 0}, {".cmd", 0},
        {".zip", -5}, {".rar", -5}, {".7z", -5}, {".tar", -5}, {".gz", -5}, {".iso", -5}, {".msi", -8},
        {".ini", -5}, {".cfg", -5}, {".conf", -5}, {".yaml", -5}, {".yml", -5}, {".xml", -5},
        {".json", -5}, {".reg", -8}, {".db", -5}, {".sqlite", -5},
        {".dll", -10}, {".sys", -15}, {".drv", -15}, {".cat", -10}, {".mui", -10},
        {".obj", -15}, {".o", -15}, {".pdb", -15}, {".ilk", -15}, {".idb", -15}, {".lib", -10},
        {".exp", -10}, {".res", -10}, {".class", -10}, {".pyc", -10},
        {".tmp", -20}, {".temp", -20}, {".log", -15}, {".cache", -20}, {".bak", -15}, {".old", -15},
    };

    // 旧 枚举_评分:220-242 的 后缀加分表（JSON，键不含点）
    表.后缀加分表 = {
        {"lnk", 7}, {"exe", 6},
        {"doc", 5}, {"csv", 5}, {"pdf", 5}, {"pptx", 5}, {"ppt", 5}, {"docx", 5},
        {"xlsx", 5}, {"xls", 5}, {"et", 5}, {"ett", 5}, {"xlt", 5}, {"xlsm", 5},
        {"dbf", 5}, {"prn", 5},
        {"rar", 4}, {"zip", 4}, {"zipx", 4}, {"7z", 4}, {"iso", 4}, {"img", 4}, {"isz", 4},
        {"cab", 4}, {"arj", 4}, {"ace", 4}, {"alz", 4}, {"uue", 4}, {"tar", 4}, {"gz", 4},
        {"gzip", 4}, {"tgz", 4}, {"tpz", 4}, {"bzip2", 4}, {"bz2", 4}, {"bz", 4}, {"tbz", 4},
        {"xpi", 4}, {"wim", 4}, {"swm", 4}, {"xar", 4}, {"deb", 4}, {"dmg", 4}, {"hfs", 4},
        {"cpio", 4}, {"lzma", 4}, {"lzma86", 4}, {"split", 4}, {"001", 4},
        {"mp4", 3}, {"mov", 3}, {"avi", 3}, {"flv", 3}, {"wmv", 3}, {"mpeg", 3}, {"mkv", 3},
        {"asf", 3}, {"rm", 3}, {"rmvb", 3}, {"vob", 3}, {"ts", 3}, {"dat", 3},
        {"bmp", 2}, {"gif", 2}, {"jpg", 2}, {"jpeg", 2}, {"png", 2}, {"ico", 2}, {"tiff", 2},
        {"psd", 2}, {"svg", 2}, {"webp", 2}, {"pcx", 2}, {"tga", 2}, {"exif", 2}, {"fpx", 2},
        {"cdr", 2}, {"pcd", 2}, {"dxf", 2}, {"ufo", 2}, {"eps", 2}, {"ai", 2}, {"hdri", 2},
        {"raw", 2}, {"wmf", 2}, {"flic", 2}, {"emf", 2},
        {"txt", 1}, {"html", 1}, {"cpp", 1}, {"ini", 1}, {"xml", 1}, {"csc", 1},
    };

    // 旧 枚举_评分:383-432 的 初始化所有关联后缀（注册表枚举结果的兜底表）。
    // 兜底表只保留 Windows 默认安装后确实带打开命令的类型；.tmp/.log/.bak/.dll/.sys 这类
    // 没有关联的类型不得混进来（原版会对它们扣 50）。建设置环境后用注册表结果覆盖。
    表.默认已关联后缀 = {
        "exe", "lnk", "com", "bat", "cmd", "msi", "msc", "cpl", "scr", "jar",
        "txt", "md", "rtf", "doc", "docx", "docm", "dot", "dotx", "wps", "wpt",
        "xls", "xlsx", "xlsm", "xlsb", "csv", "et", "ett", "ppt", "pptx", "pptm",
        "pps", "ppsx", "pdf", "xps", "oxps", "epub", "mobi", "azw3",
        "jpg", "jpeg", "jpe", "png", "bmp", "gif", "tif", "tiff", "ico", "webp",
        "svg", "psd", "ai", "cdr", "heic", "heif", "raw", "cr2", "nef", "arw", "dng",
        "mp4", "m4v", "mov", "avi", "mkv", "wmv", "flv", "webm", "mpg", "mpeg",
        "ts", "m2ts", "vob", "3gp", "rm", "rmvb", "asf", "ogv",
        "mp3", "wav", "flac", "aac", "m4a", "ogg", "oga", "opus", "wma", "aiff", "ape", "mid",
        "zip", "rar", "7z", "tar", "gz", "tgz", "bz2", "xz", "zst", "cab", "iso",
        "img", "wim", "esd", "vhd", "vhdx", "vmdk", "qcow2",
        "h", "hpp", "hxx", "c", "cc", "cpp", "cxx", "cs", "java", "kt", "py", "pyw",
        "js", "mjs", "cjs", "ts", "tsx", "jsx", "vue", "go", "rs", "rb", "php", "pl",
        "lua", "sh", "bash", "zsh", "ps1", "psm1", "vbs", "vbe",
        "html", "htm", "css", "scss", "less", "xml", "xsl", "xslt", "json", "yaml",
        "yml", "toml", "ini", "reg", "inf", "sql",
        "ttf", "otf", "woff", "woff2", "eot",
    };

    // 前缀规则（旧 枚举_评分:491-498）：遮蔽型重扣分排在加分之前
    加前缀(表, 目录.系统目录, "Installer", -60, -20, false);
    加前缀(表, 目录.程序目录, "WindowsApps", -40, -40, false);
    加前缀(表, 目录.公共数据, "Package Cache", -30, -30, false);
    加前缀(表, 目录.本地数据, "Temp", -30, -20, false);
    加前缀(表, 目录.用户目录, "Downloads", 20, 30, false);
    加前缀(表, 目录.本地数据, nullptr, 20, 0, true);
    加前缀(表, 目录.程序目录, nullptr, 20, 0, true);
    加前缀(表, 目录.程序目录X86, nullptr, 20, 0, true);

    // 段规则（旧 枚举_评分:500-504）
    表.段规则 = {
        {"node_modules", -40},
        {"GPUCache", -20},
        {"INetCache", -20},
        {"xwechat_files", 25},
        {"IM File", 20},
    };

    // 通配路径规则（旧 枚举_评分:248-274 的 添加路径评分；顺序即优先级，负分表先查）
    const std::string 系统盘 =
        目录.系统目录.empty() ? std::string() : std::string(1, 目录.系统目录.front());
    const std::string 桌面 =
        目录.用户目录.empty() ? std::string() : 目录.用户目录 + "\\Desktop";
    const std::string 开始菜单 =
        目录.公共数据.empty() ? std::string()
                              : 目录.公共数据 + "\\Microsoft\\Windows\\Start Menu\\Programs";
    const std::string 文档 =
        目录.用户目录.empty() ? std::string() : 目录.用户目录 + "\\Documents";
    const std::string 收藏夹 =
        目录.用户目录.empty() ? std::string() : 目录.用户目录 + "\\Favorites";
    const std::string 启动菜单 = 开始菜单.empty() ? std::string() : 开始菜单 + "\\Startup";
    const std::string 临时 =
        目录.本地数据.empty() ? std::string() : 目录.本地数据 + "\\Temp";

    if (!系统盘.empty() && !目录.公共数据.empty()) {
        加路径规则(表, 系统盘 + ":\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\*.lnk",
                   100, 80);
    }
    // P1-30：原版这些目录经 取特定目录 出来自带尾 `\`，规则本身是死规则（永不命中）；
    // 这里显式补尾分隔符，保持"目录行自身不命中、只在子目录内按子目录分计"的原版语义。
    if (!桌面.empty()) 加路径规则(表, 桌面 + "*.lnk", 100, 80);
    加路径规则(表, "*\\wxid_*\\msg\\file\\*\\*", 25, 1);
    if (!桌面.empty()) 加路径规则(表, 桌面 + "*", 19, 1);
    if (!开始菜单.empty()) 加路径规则(表, 开始菜单 + "\\", 18, 1);
    if (!文档.empty()) 加路径规则(表, 文档 + "\\", 17, 1);
    if (!收藏夹.empty()) 加路径规则(表, 收藏夹 + "\\", 15, 1);
    if (!启动菜单.empty()) 加路径规则(表, 启动菜单 + "\\", 14, 1);
    if (!系统盘.empty()) {
        加路径规则(表, 系统盘 + ":\\Windows\\System32\\drivers\\etc\\*", 20, 20);
        加路径规则(表, 系统盘 + ":\\Windows\\System32\\*.exe", 10, 5);
        加路径规则(表, 系统盘 + ":\\Windows\\SysWOW64\\*.exe", 8, 4);
    }
    if (!临时.empty()) 加路径规则(表, 临时 + "\\", -80, -50);
    加路径规则(表, "?:\\$RECYCLE.BIN\\*", -100, -100);
    if (!目录.系统目录.empty()) {
        加路径规则(表, 目录.系统目录 + "\\", -10, -10);
        加路径规则(表, 目录.系统目录 + "\\System32\\", -10, -10);
    }
    加路径规则(表, "?:\\Program Files (x86)\\*.dll", -3, -3);
    加路径规则(表, "?:\\Program Files\\*.dll", -3, -3);
    加路径规则(表, "*\\.git\\**", -50, -50);

    return 表;
}

void 默认路径关键词(std::vector<std::pair<std::string, std::int32_t>>& 词表) {
    // 旧 文件评分.hpp ScorerConfig::Default，并按 枚举_评分:728-732 的 置路径关键词
    // "同名改值"口径合并（appdata/downloads/node_modules 归零、下载 +12、CacheCache -20）。
    词表 = {
        {"temp", -15}, {"tmp", -15}, {"cache", -15}, {"node_modules", 0},
        {"appdata", 0}, {"roaming", -15}, {"programdata", -15}, {"prefetch", -15},
        {".nuget", -15}, {"downloads", 0},
        {"backup", -15}, {"bak", -15}, {"restore", -15}, {"old", -15},
        {"备份", -15}, {"还原", -15}, {"旧版", -15},
        {"test", -15}, {"tests", -15}, {"configs", -15}, {"config", -15},
        {"docs", -15}, {"doc", -15}, {"samples", -15}, {"examples", -15},
        {"build", -15}, {"dist", -15}, {"debug", -15}, {"release", -15},
        {"下载", 12}, {"cachecache", -20},
    };
}

std::vector<std::string> 枚举平台已关联后缀() {
    // Windows 走注册表（工具/系统关联后缀.cpp）；枚举失败返回空表 = 原版口径（无兜底）
    return 工具::枚举系统已关联后缀();
}

std::int32_t 平台盘符加分(std::uint8_t 盘符) noexcept {
    if (盘符 == static_cast<std::uint8_t>('D')) {
        return 3;
    }
    if (盘符 == static_cast<std::uint8_t>('E')) {
        return 2;
    }
    if (盘符 == static_cast<std::uint8_t>('F')) {
        return 1;
    }
    return 0;
}

}  // namespace 迅捷搜::评分
