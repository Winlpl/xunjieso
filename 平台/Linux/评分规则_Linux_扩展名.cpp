// 平台/Linux/评分规则_Linux_扩展名.cpp
// Linux 扩展名分表与“已关联后缀”唯一清单；从 评分规则_Linux.cpp 拆出。
#include "评分规则_Linux内部.h"

namespace 迅捷搜::评分 {

// 本平台内置「已关联后缀」唯一一份：构建规则表与 枚举平台已关联后缀 共用，避免两份清单漂移。
// 含文件管理器/编辑器/浏览器默认可打开的类型；.so/.o/.a/.pyc/.class/.tmp/.log/.bak/.part
// 这类没有桌面打开命令的不进表（会按 -50 计）。
const std::unordered_set<std::string>& 本平台已关联后缀() {
    static const std::unordered_set<std::string> 表 = {
        // 文档 / 表格 / 演示
        "txt", "md", "markdown", "rst", "adoc", "org", "rtf", "doc", "docx", "docm", "dot",
        "dotx", "odt", "odg", "ods", "odp", "xls", "xlsx", "xlsm", "xlt", "xltx", "csv", "tsv",
        "ppt", "pptx", "pps", "ppsx", "pdf", "djvu", "epub", "mobi", "azw3", "xps", "tex", "bib",
        "ipynb",
        // 图片 / 设计
        "jpg", "jpeg", "jpe", "png", "bmp", "gif", "tif", "tiff", "ico", "webp", "svg", "psd",
        "ai", "cdr", "eps", "heic", "heif", "raw", "cr2", "nef", "arw", "dng", "exr", "xcf",
        // 视频 / 音频
        "mp4", "m4v", "mov", "avi", "mkv", "webm", "flv", "wmv", "mpg", "mpeg", "m2ts", "vob",
        "3gp", "ogv", "rm", "rmvb", "asf", "ts",
        "mp3", "wav", "flac", "aac", "m4a", "ogg", "oga", "opus", "wma", "aiff", "ape", "mid",
        "midi", "amr",
        // 压缩 / 安装包 / 镜像
        "zip", "rar", "7z", "tar", "gz", "tgz", "bz2", "tbz", "xz", "zst", "zstd", "cpio", "cab",
        "lz", "lzma", "img", "iso", "vhd", "vhdx", "vmdk", "qcow2", "ova",
        "whl", "gem", "crate", "nupkg", "jar",
        // 应用入口
        "desktop", "appimage", "flatpak", "snap", "deb", "rpm", "apk",
        // 代码 / 配置 / 文本工程文件
        "h", "hpp", "hxx", "c", "cc", "cpp", "cxx", "cs", "java", "kt", "kts", "scala", "py",
        "pyw", "go", "rs", "rb", "php", "pl", "lua", "swift", "m", "mm",
        "js", "mjs", "cjs", "tsx", "jsx", "vue", "svelte", "html", "htm", "css", "scss", "less",
        "sql", "sh", "bash", "zsh", "fish", "ps1", "xml", "xsl", "xslt", "json", "yaml", "yml",
        "toml", "ini", "conf", "cfg",
        // 字体 / 杂项
        "ttf", "otf", "woff", "woff2", "eot", "fon", "torrent", "ics", "vcf",
    };
    return 表;
}

void 填Linux扩展名表(评分规则表& 表) {
    // 扩展名表（Linux 口径）：按文档/图片/音视频/代码/安装包/压缩/配置/构建产物/字体分组。
    // 与 Windows 一样，这份表只负责"扩展名本身值多少分"，具体目录优先级交给前缀/通配/关键词。
    表.扩展名表 = {
        // 文档 / 表格 / 演示 / 电子书
        {".doc", 15}, {".docx", 15}, {".docm", 15}, {".dot", 12}, {".dotx", 12},
        {".odt", 15}, {".odg", 12}, {".ods", 15}, {".odp", 15},
        {".rtf", 10}, {".txt", 10}, {".md", 10}, {".markdown", 10}, {".rst", 10},
        {".adoc", 10}, {".org", 10}, {".tex", 10}, {".bib", 8},
        {".pdf", 15}, {".djvu", 12}, {".epub", 12}, {".mobi", 12}, {".azw3", 12},
        {".xps", 10}, {".csv", 10}, {".tsv", 10},
        {".xls", 15}, {".xlsx", 15}, {".xlsm", 12}, {".xlt", 10}, {".xltx", 10},
        {".ppt", 15}, {".pptx", 15}, {".pps", 12}, {".ppsx", 12},
        {".ipynb", 10}, {".rmd", 10}, {".qmd", 10},
        // 图片 / 设计
        {".jpg", 12}, {".jpeg", 12}, {".jpe", 12}, {".png", 12}, {".bmp", 12},
        {".gif", 12}, {".webp", 12}, {".tif", 12}, {".tiff", 12}, {".ico", 12},
        {".svg", 8}, {".psd", 12}, {".ai", 12}, {".cdr", 12}, {".eps", 8},
        {".heic", 12}, {".heif", 12}, {".raw", 12}, {".cr2", 12}, {".nef", 12},
        {".arw", 12}, {".dng", 12}, {".exr", 8}, {".tga", 6}, {".pcx", 6},
        // 视频 / 音频
        {".mp4", 12}, {".m4v", 12}, {".mov", 12}, {".avi", 12}, {".mkv", 12},
        {".webm", 12}, {".flv", 12}, {".wmv", 12}, {".mpg", 12}, {".mpeg", 12},
        {".m2ts", 12}, {".vob", 12}, {".3gp", 12}, {".rm", 12}, {".rmvb", 12},
        {".asf", 12}, {".ogv", 12}, {".ts", 8},
        {".mp3", 12}, {".wav", 12}, {".flac", 12}, {".aac", 12}, {".m4a", 12},
        {".ogg", 12}, {".oga", 12}, {".opus", 12}, {".wma", 12}, {".aiff", 12},
        {".ape", 12}, {".mid", 10}, {".midi", 10}, {".amr", 8}, {".au", 8},
        // 代码 / 文本工程
        {".h", 10}, {".hpp", 10}, {".hxx", 10}, {".c", 10}, {".cc", 10},
        {".cpp", 10}, {".cxx", 10}, {".cs", 10}, {".java", 10}, {".kt", 10},
        {".kts", 10}, {".scala", 10}, {".py", 10}, {".pyw", 10}, {".go", 10},
        {".rs", 10}, {".rb", 10}, {".php", 10}, {".pl", 10}, {".lua", 10},
        {".swift", 10}, {".m", 10}, {".mm", 10},
        {".js", 8}, {".mjs", 8}, {".cjs", 8}, {".tsx", 8}, {".jsx", 8},
        {".vue", 8}, {".svelte", 8}, {".html", 8}, {".htm", 8}, {".css", 8},
        {".scss", 8}, {".less", 8}, {".sql", 6},
        {".sh", 6}, {".bash", 6}, {".zsh", 6}, {".fish", 6}, {".ps1", 6},
        // 应用入口 / 安装包
        {".desktop", 8}, {".appimage", 6}, {".flatpak", 4}, {".snap", 4},
        {".deb", -6}, {".rpm", -6}, {".apk", -5}, {".jar", -3}, {".war", -5}, {".ear", -5},
        // 压缩 / 镜像
        {".zip", -5}, {".rar", -5}, {".7z", -5}, {".tar", -5}, {".gz", -5},
        {".xz", -5}, {".zst", -5}, {".bz2", -5}, {".tbz", -5}, {".tbz2", -5},
        {".cpio", -5}, {".lz", -5}, {".lzma", -5}, {".cab", -5}, {".iso", -5},
        {".img", -5}, {".vhd", -8}, {".vhdx", -8}, {".vmdk", -8}, {".qcow2", -8},
        {".ova", -8}, {".whl", -6}, {".egg", -6}, {".gem", -6}, {".crate", -5},
        {".nupkg", -5},
        // 配置 / 状态文件
        {".ini", -5}, {".cfg", -5}, {".conf", -5}, {".yaml", -5}, {".yml", -5},
        {".xml", -5}, {".json", -5}, {".toml", -5}, {".lock", -8},
        {".service", -5}, {".socket", -5}, {".timer", -5}, {".mount", -5},
        {".rules", -5}, {".policy", -5}, {".db", -5}, {".sqlite", -5}, {".sqlite3", -5},
        // 二进制 / 构建产物
        {".so", -10}, {".a", -10}, {".la", -10}, {".lo", -10}, {".ko", -15},
        {".o", -15}, {".obj", -15}, {".d", -10}, {".gcda", -10}, {".gcno", -10},
        {".profraw", -10}, {".profdata", -10}, {".pyc", -10}, {".pyo", -10},
        {".class", -10}, {".dex", -10}, {".odex", -10}, {".vdex", -10},
        // 临时 / 日志 / 崩溃
        {".tmp", -20}, {".temp", -20}, {".log", -15}, {".cache", -20}, {".bak", -15},
        {".old", -15}, {".orig", -15}, {".rej", -15}, {".part", -15},
        {".crdownload", -15}, {".download", -15}, {".swp", -10}, {".swo", -10},
        {".swn", -10}, {".pid", -10}, {".core", -30}, {".dmp", -20}, {".stackdump", -20},
        // 字体
        {".ttf", 10}, {".otf", 10}, {".woff", 8}, {".woff2", 8}, {".fon", 6},
        {".pfb", 6}, {".pfa", 6},
    };

    // 后缀加分表（键不含点；查表按原样比较，AppImage 常见两种写法都给键）
    表.后缀加分表 = {
        {"doc", 5}, {"docx", 5}, {"docm", 4}, {"dot", 4}, {"dotx", 4},
        {"odt", 5}, {"ods", 5}, {"odp", 5}, {"rtf", 4}, {"csv", 5}, {"tsv", 4},
        {"pdf", 5}, {"pptx", 5}, {"ppt", 5}, {"pps", 4}, {"ppsx", 4},
        {"xlsx", 5}, {"xls", 5}, {"xlsm", 4}, {"xlt", 4}, {"xltx", 4},
        {"epub", 4}, {"mobi", 4}, {"azw3", 4}, {"djvu", 4}, {"tex", 3}, {"bib", 3},
        {"ipynb", 4},
        {"rar", 4}, {"zip", 4}, {"7z", 4}, {"iso", 4}, {"img", 4}, {"tar", 4},
        {"gz", 4}, {"tgz", 4}, {"xz", 4}, {"zst", 4}, {"bz2", 4}, {"tbz", 4},
        {"tbz2", 4}, {"zstd", 4}, {"cpio", 4}, {"lz", 4}, {"lzma", 4}, {"cab", 4},
        {"deb", 4}, {"rpm", 4}, {"apk", 4}, {"whl", 3}, {"gem", 3}, {"crate", 3},
        {"appimage", 4}, {"AppImage", 4}, {"flatpak", 4}, {"snap", 4},
        {"mp4", 3}, {"mov", 3}, {"m4v", 3}, {"avi", 3}, {"flv", 3}, {"wmv", 3},
        {"mpeg", 3}, {"mpg", 3}, {"mkv", 3}, {"webm", 3}, {"m2ts", 3}, {"vob", 3},
        {"rm", 3}, {"rmvb", 3}, {"asf", 3}, {"3gp", 3}, {"ogv", 3}, {"ts", 3},
        {"mp3", 2}, {"m4a", 2}, {"flac", 2}, {"wav", 2}, {"aac", 2}, {"ogg", 2},
        {"oga", 2}, {"opus", 2}, {"wma", 2}, {"aiff", 2}, {"ape", 2}, {"mid", 2},
        {"midi", 2}, {"amr", 2},
        {"bmp", 2}, {"gif", 2}, {"jpg", 2}, {"jpeg", 2}, {"png", 2}, {"ico", 2},
        {"tiff", 2}, {"tif", 2}, {"psd", 2}, {"svg", 2}, {"webp", 2}, {"raw", 2},
        {"heic", 2}, {"heif", 2}, {"cr2", 2}, {"nef", 2}, {"arw", 2}, {"dng", 2},
        {"eps", 2}, {"ai", 2}, {"cdr", 2}, {"xcf", 2}, {"exr", 2},
        {"txt", 1}, {"md", 1}, {"markdown", 1}, {"html", 1}, {"htm", 1},
        {"cpp", 1}, {"c", 1}, {"h", 1}, {"py", 2}, {"js", 1}, {"css", 1},
        {"ini", 1}, {"xml", 1}, {"yaml", 1}, {"yml", 1}, {"toml", 1}, {"json", 1},
        {"sh", 3}, {"bash", 3}, {"zsh", 3}, {"fish", 3}, {"desktop", 6},
    };

    // 默认已关联后缀（本平台内置表，见 本平台已关联后缀）
    表.默认已关联后缀 = 本平台已关联后缀();
}

}  // namespace 迅捷搜::评分
