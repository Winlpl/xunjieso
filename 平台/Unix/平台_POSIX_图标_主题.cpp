// 平台/Unix/平台_POSIX_图标_主题.cpp
// 图标包与 Freedesktop 主题查找；从 平台_POSIX_图标.cpp 拆出，不涉及 macOS 原生图标。
#include <dirent.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"
#include "平台_POSIX_图标内部.h"

namespace 迅捷搜::平台 {

bool 读PNG文件(const std::string& 路径, std::vector<unsigned char>& PNG) {
    std::ifstream 流(路径, std::ios::binary);
    if (!流) {
        return false;
    }
    std::vector<unsigned char> 字节((std::istreambuf_iterator<char>(流)),
                                    std::istreambuf_iterator<char>());
    if (字节.size() < 8 || 字节[0] != 0x89 || 字节[1] != 'P' || 字节[2] != 'N' ||
        字节[3] != 'G') {
        return false;
    }
    PNG = std::move(字节);
    return true;
}

namespace {

// 图标包：跨平台"图标随数据走"的落地形态。
// 索引/浏览侧（Windows 那台机器）把每条文件的 PNG 按 "<FNV1a64(完整路径)>-<边长>.png"
// 落进包目录；本机只读、命中优先，Freedesktop 主题图标退为回退。
// 包目录 = 环境变量 XJS_ICON_PACK，缺省 $HOME/.local/share/xjs/icons。
// 命名规则是引擎与写包方的唯一契约，改动要两边一起改。
std::string 图标包目录() {
    const char* 环境 = std::getenv("XJS_ICON_PACK");
    if (环境 != nullptr && *环境 != '\0') {
        return std::string(环境);
    }
    const std::string 家 = 家目录();
    return 家.empty() ? std::string() : 家 + "/.local/share/xjs/icons";
}

unsigned long long 路径散列(std::string_view 文本) {
    unsigned long long 值 = 1469598103934665603ULL;   // FNV-1a 64
    for (char 字符 : 文本) {
        值 ^= static_cast<unsigned char>(字符);
        值 *= 1099511628211ULL;
    }
    return 值;
}

// 主题查找是"按候选路径逐个 stat"，一次未命中要试 8 主题 × 4 根 × 10 尺寸 × 候选
// ≈ 640 次 stat（实测 540ms/新后缀）。这里把"目录里有哪些文件"按目录缓存：
// 同一目录只 opendir 一次，之后按名字查表（一次查找 O(1)），不存在的组合不再 stat。
class 主题目录索引 {
public:
    bool 有(const std::string& 目录, const std::string& 文件名) {
        std::lock_guard<std::mutex> 锁(m_锁);
        auto 命中 = m_目录.find(目录);
        if (命中 == m_目录.end()) {
            std::unordered_set<std::string> 名;
            if (DIR* d = ::opendir(目录.c_str())) {
                while (const dirent* 项 = ::readdir(d)) {
                    名.insert(项->d_name);
                }
                ::closedir(d);
            }
            命中 = m_目录.emplace(目录, std::move(名)).first;
        }
        return 命中->second.find(文件名) != 命中->second.end();
    }

private:
    std::mutex m_锁;
    std::unordered_map<std::string, std::unordered_set<std::string>> m_目录;
};

主题目录索引& 取主题目录索引() {
    static 主题目录索引 实例;
    return 实例;
}

}  // namespace

bool 查图标包(std::string_view 路径, int 边长, std::vector<unsigned char>& PNG) {
    const std::string 包目录 = 图标包目录();
    if (包目录.empty()) {
        return false;
    }
    const int 期望 = 边长 > 0 ? 边长 : 48;
    char 包名[96];
    std::snprintf(包名, sizeof(包名), "/%016llx-%d.png", 路径散列(路径), 期望);
    return 读PNG文件(包目录 + 包名, PNG);
}

// 按"主题 × 根 × 尺寸 × 候选"顺序找 PNG；apps 类别也走同一套目录索引。
bool 查找Freedesktop图标(const std::vector<std::string>& 候选, const std::string& 类别,
                        int 期望, std::vector<unsigned char>& PNG) {
    std::vector<std::string> 尺寸;
    尺寸.push_back(std::to_string(期望) + "x" + std::to_string(期望));
    for (const int 值 : {48, 64, 32, 128, 256, 96, 24, 22, 16}) {
        if (值 != 期望) {
            尺寸.push_back(std::to_string(值) + "x" + std::to_string(值));
        }
    }
    const std::vector<std::string> 主题 = {"hicolor", "Adwaita", "gnome", "Tango",
                                           "breeze", "Papirus", "elementary", "oxygen"};
    std::vector<std::string> 根;
    const std::string 家 = 家目录();
    if (!家.empty()) {
        根.push_back(家 + "/.local/share/icons");
        根.push_back(家 + "/.icons");
    }
    根.push_back("/usr/share/icons");
    根.push_back("/usr/local/share/icons");
    for (const auto& 主题名 : 主题) {
        for (const auto& 根目录 : 根) {
            for (const auto& 尺 : 尺寸) {
                for (const auto& 名 : 候选) {
                    const std::string 图标 = 根目录 + "/" + 主题名 + "/" + 尺 + "/" +
                                             类别 + "/" + 名 + ".png";
                    const std::size_t 斜 = 图标.find_last_of('/');
                    if (!取主题目录索引().有(图标.substr(0, 斜), 图标.substr(斜 + 1))) {
                        continue;
                    }
                    if (读PNG文件(图标, PNG)) {
                        return true;
                    }
                }
            }
        }
    }
    // pixmaps 扁平布局（旧桌面主题）：目录图标名优先。
    for (const auto& 名 : 候选) {
        for (const auto& 根目录 : {std::string("/usr/share/pixmaps"),
                                  家.empty() ? std::string() : 家 + "/.local/share/pixmaps"}) {
            if (根目录.empty()) {
                continue;
            }
            const std::string 图标 = 根目录 + "/" + 名 + ".png";
            if (取主题目录索引().有(根目录, 名 + ".png") && 读PNG文件(图标, PNG)) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace 迅捷搜::平台
