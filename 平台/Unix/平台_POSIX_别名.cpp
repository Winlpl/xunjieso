// 平台/Unix/平台_POSIX_别名.cpp
// POSIX 别名来源：desktop.ini LocalizedFileNames；macOS .app/.localized 显示名。
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../平台.h"
#include "POSIX内部.h"

namespace 迅捷搜::平台 {
namespace {

class POSIX别名来源 final : public 别名来源 {
public:
    std::vector<std::string> 取别名(std::string_view 完整路径) override {
        std::vector<std::string> 结果;
        if (完整路径.empty()) {
            return 结果;
        }
        const std::size_t 斜杠 = 完整路径.find_last_of('/');
        const std::string 文件名(斜杠 == std::string_view::npos
                                     ? 完整路径
                                     : 完整路径.substr(斜杠 + 1));
        if (文件名.empty()) {
            return 结果;
        }
        const std::string 目录(斜杠 == std::string_view::npos
                                   ? std::string()
                                   : std::string(完整路径.substr(0, 斜杠)));
#if defined(__linux__)
        if (小写后缀(完整路径) == "desktop") {
            const std::string 显示名 = 读桌面入口显示名(std::string(完整路径));
            if (!显示名.empty() && 显示名 != 文件名) {
                结果.push_back(显示名);
            }
        }
#endif
#if defined(__APPLE__)
        bool 包显示名命中 = false;
        std::string 包回退名;
        if (小写后缀(完整路径) == "app") {
            包回退名 = 读应用包显示名(std::string(完整路径), &包显示名命中);
            // 包内本地化串或 Spotlight 显示名才是 Finder 显示名，排第一。
            if (包显示名命中 && !包回退名.empty() && 包回退名 != 文件名) {
                结果.push_back(包回退名);
            }
        }
        // 普通文件/目录/别名也取 Finder 显示名；扩展名隐藏、.localized、别名文案都由 LaunchServices 处理。
        const std::string 显示名 = 读Finder显示名(std::string(完整路径));
        if (!显示名.empty() && 显示名 != 文件名 &&
            std::find(结果.begin(), 结果.end(), 显示名) == 结果.end()) {
            结果.push_back(显示名);
        }
        // 没有本地化串的包（例：Automator.app）先用 Finder 的本地化名；
        // Info.plist 英文名只作最后回退，不能抢在 Finder 前面。
        if (!包回退名.empty() && !包显示名命中 && 包回退名 != 文件名 &&
            std::find(结果.begin(), 结果.end(), 包回退名) == 结果.end()) {
            结果.push_back(包回退名);
        }
        struct stat 信息 {};
        if (::stat(std::string(完整路径).c_str(), &信息) == 0 && S_ISDIR(信息.st_mode)) {
            const std::string 本地化 = 读本地化目录名(std::string(完整路径));
            if (!本地化.empty() && 本地化 != 文件名) {
                结果.push_back(本地化);
            }
        }
#endif
        // 原版 LocalizedFileNames 键与文件名都转小写，按完整文件名精确匹配；
        // 不做“完整名找不到再找主名”的回退（原版全仓库无此行为）。
        const std::shared_ptr<const 目录数据> 数据 = 取目录数据(目录);
        const auto 迭代 = 数据->文件别名.find(小写ASCII(文件名));
        if (迭代 != 数据->文件别名.end()) {
            const std::string 解析后 = 解析本地化值(迭代->second);
            if (!解析后.empty() && std::find(结果.begin(), 结果.end(), 解析后) == 结果.end()) {
                结果.push_back(解析后);
            }
        }
        return 结果;
    }

    std::string 取目录别名(std::string_view desktop_ini路径) override {
        if (desktop_ini路径.empty()) {
            return {};
        }
        std::string 路径(desktop_ini路径);
        const std::size_t 斜杠 = 路径.find_last_of('/');
        const std::string 目录 = (斜杠 == std::string::npos) ? std::string() : 路径.substr(0, 斜杠);
        const std::shared_ptr<const 目录数据> 数据 = 取目录数据(目录);
        return 解析本地化值(数据->目录别名);
    }

    void 清空缓存() override {
        std::lock_guard<std::mutex> 锁(m_缓存锁);
        m_目录缓存.clear();
    }

private:
    struct 目录数据 {
        std::unordered_map<std::string, std::string> 文件别名;  // 小写完整文件名 → 原始值
        std::string 目录别名;                                   // [.ShellClassInfo] LocalizedResourceName
    };

    static std::string 小写ASCII(std::string_view 文本) {
        std::string 结果(文本);
        for (char& 字符 : 结果) {
            字符 = static_cast<char>(std::tolower(static_cast<unsigned char>(字符)));
        }
        return 结果;
    }

    // 每个目录只读一次 desktop.ini；同目录上千个文件不再逐个 open/read。
    // 缓存按目录失效由 清空缓存 统一负责（同步改动 desktop.ini 后调用）。
    std::shared_ptr<const 目录数据> 取目录数据(const std::string& 目录) {
        {
            std::lock_guard<std::mutex> 锁(m_缓存锁);
            const auto 已缓存 = m_目录缓存.find(目录);
            if (已缓存 != m_目录缓存.end()) {
                return 已缓存->second;
            }
        }
        目录数据 数据;
        const std::string ini = (目录.empty() ? std::string() : 目录 + "/") + "desktop.ini";
        std::ifstream 流(ini);
        if (流) {
            bool 在文件别名节 = false;
            bool 在目录节 = false;
            std::string 行;
            while (std::getline(流, 行)) {
                if (行.empty() || 行.front() == ';' || 行.front() == '#') {
                    continue;
                }
                if (行.front() == '[') {
                    const std::size_t 右 = 行.find(']');
                    if (右 != std::string::npos) {
                        const std::string_view 节 = std::string_view(行).substr(1, 右 - 1);
                        在文件别名节 = 相等不区分大小写(节, "LocalizedFileNames");
                        在目录节 = 相等不区分大小写(节, ".ShellClassInfo");
                    }
                    continue;
                }
                if (!在文件别名节 && !在目录节) {
                    continue;
                }
                const std::size_t 等号 = 行.find('=');
                if (等号 == std::string::npos) {
                    continue;
                }
                const std::string 键 = 去空白(std::string_view(行).substr(0, 等号));
                const std::string 值 = 去空白(std::string_view(行).substr(等号 + 1));
                // desktop.ini 的本地化值可能带 ,0 资源后缀；这里原样保存，解析本地化值时再处理。
                if (在文件别名节) {
                    数据.文件别名.emplace(小写ASCII(键), 值);
                } else if (数据.目录别名.empty() && 相等不区分大小写(键, "LocalizedResourceName")) {
                    数据.目录别名 = 值;
                }
            }
        }
        auto 项 = std::make_shared<const 目录数据>(std::move(数据));
        std::lock_guard<std::mutex> 锁(m_缓存锁);
        if (m_目录缓存.size() >= 目录缓存预算) {
            m_目录缓存.clear();
        }
        const auto 插入 = m_目录缓存.emplace(目录, 项);
        return 插入.first->second;
    }

    static std::string 去空白(std::string_view 文本) {
        std::size_t 左 = 0;
        std::size_t 右 = 文本.size();
        while (左 < 右 && (文本[左] == ' ' || 文本[左] == '\t' || 文本[左] == '\r')) {
            ++左;
        }
        while (右 > 左 && (文本[右 - 1] == ' ' || 文本[右 - 1] == '\t' || 文本[右 - 1] == '\r')) {
            --右;
        }
        return std::string(文本.substr(左, 右 - 左));
    }

    static bool 相等不区分大小写(std::string_view 左, std::string_view 右) {
        if (左.size() != 右.size()) {
            return false;
        }
        for (std::size_t i = 0; i < 左.size(); ++i) {
            unsigned char a = static_cast<unsigned char>(左[i]);
            unsigned char b = static_cast<unsigned char>(右[i]);
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + 32);
            if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b + 32);
            if (a != b) {
                return false;
            }
        }
        return true;
    }

    // POSIX 没有 shlwapi/SHLoadIndirectString：资源引用串不可解析，按原版“失败返回空”，
    // 绝不把 @... 原串当别名；desktop.ini 里的纯文本别名原样返回。
    static std::string 解析本地化值(const std::string& 值) {
        if (值.empty() || 值.front() == '@') {
            return {};
        }
        return 值;
    }

    std::mutex m_缓存锁;
    std::unordered_map<std::string, std::shared_ptr<const 目录数据>> m_目录缓存;
    static constexpr std::size_t 目录缓存预算 = 1u << 15;
};
}  // namespace

std::unique_ptr<别名来源> 创建别名来源() { return std::make_unique<POSIX别名来源>(); }

}  // namespace 迅捷搜::平台

