// 平台/Unix/平台_POSIX_文件与时间.cpp
// POSIX 文件内容读取、MD5、Lua 文本模式转换与时区偏移。
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "../../工具/摘要.h"
#include "Unicode大小写表.h"
#include "Unicode特殊大小写表.h"
#include "../平台.h"

namespace 迅捷搜::平台 {

// ============================================================================
// 9.1 文件内容读取（旧源 文件句柄类：只读打开 → 取真实大小 → 按上限整份读入）
// ============================================================================
bool 取文件大小(const std::string& 路径, std::size_t& 字节数) {
    struct stat 状态{};
    if (::stat(路径.c_str(), &状态) != 0 || !S_ISREG(状态.st_mode)) {
        return false;
    }
    字节数 = static_cast<std::size_t>(状态.st_size);
    return true;
}

bool 内容读取跳过路径(const std::string& 路径) {
#if defined(__APPLE__)
    /* macOS 的 TCC/Data Vault：个别容器内的 plist 在 open/read 阶段会无限等待
       （2026-12-05 实测 com.apple.MobileSMS.plist），正文搜索会把查询线程永久卡住。
       这些系统/容器目录不属于用户文档，正文读取直接跳过；文件名检索仍照常。 */
    static const char* const 前缀[] = {
        "/System/", "/Library/", "/private/var/", "/Applications/"
    };
    for (const char* 项 : 前缀) {
        if (路径.rfind(项, 0) == 0) return true;
    }
    static const char* const 用户库目录[] = {
        "/Library/Containers/", "/Library/Caches/", "/Library/Preferences/",
        "/Library/Metadata/", "/Library/Saved Application State/"
    };
    for (const char* 项 : 用户库目录) {
        if (路径.find(项) != std::string::npos) return true;
    }
#else
    (void)路径;
#endif
    return false;
}

class POSIX随机读文件 final : public 随机读文件 {
public:
    ~POSIX随机读文件() override { 关闭(); }

    bool 打开(const std::string& 路径, std::string* 错误) override {
        关闭();
        const int 句柄 = ::open(路径.c_str(), O_RDONLY);
        if (句柄 < 0) {
            if (错误 != nullptr) *错误 = "打开文件失败";
            return false;
        }
        struct stat 状态{};
        if (::fstat(句柄, &状态) != 0 || !S_ISREG(状态.st_mode) || 状态.st_size < 0) {
            ::close(句柄);
            if (错误 != nullptr) *错误 = "读取文件大小失败";
            return false;
        }
        m_句柄 = 句柄;
        m_长度 = static_cast<std::uint64_t>(状态.st_size);
        return true;
    }

    std::uint64_t 长度() const override { return m_长度; }

    bool 读取(std::uint64_t 偏移, void* 目标, std::size_t 字节数) override {
        if (m_句柄 < 0) return false;
        if (字节数 == 0) return true;
        if (目标 == nullptr || 偏移 > m_长度 || 字节数 > m_长度 - 偏移) return false;
        auto* 输出 = static_cast<std::uint8_t*>(目标);
        std::size_t 已读 = 0;
        while (已读 < 字节数) {
            const ssize_t 本次读到 =
                ::pread(m_句柄, 输出 + 已读, 字节数 - 已读,
                        static_cast<off_t>(偏移 + 已读));
            if (本次读到 < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (本次读到 == 0) return false;
            已读 += static_cast<std::size_t>(本次读到);
        }
        return true;
    }

    void 关闭() override {
        if (m_句柄 >= 0) {
            ::close(m_句柄);
            m_句柄 = -1;
        }
        m_长度 = 0;
    }

private:
    int m_句柄 = -1;
    std::uint64_t m_长度 = 0;
};

std::unique_ptr<随机读文件> 创建随机读文件() { return std::make_unique<POSIX随机读文件>(); }

bool 读取文件内容(const std::string& 路径, std::size_t 最大字节, std::string& 目标,
                  const std::function<bool()>& 取消) {
    目标.clear();
    if (内容读取跳过路径(路径)) {
        return false;
    }
    /* O_NONBLOCK：macOS 上 open 一个 FIFO 会一直等写端，正文搜索会在 UI 线程的
       查询 join 里永久卡住（2026-12-05 实测）。普通文件不受影响；FIFO/socket/
       设备由后面的 S_ISREG 拒掉。 */
    const int 句柄 = ::open(路径.c_str(), O_RDONLY | O_NONBLOCK);
    if (句柄 < 0) {
        return false;
    }
    struct stat 状态{};
    if (::fstat(句柄, &状态) != 0 || !S_ISREG(状态.st_mode) ||
        static_cast<std::size_t>(状态.st_size) > 最大字节) {
        ::close(句柄);
        return false;
    }
    const std::size_t 长度 = static_cast<std::size_t>(状态.st_size);
    目标.resize(长度);
    std::size_t 已读 = 0;
    while (已读 < 长度) {
        if (取消 && 取消()) {
            目标.clear();
            ::close(句柄);
            return false;
        }
        const std::size_t 本次上限 =
            (长度 - 已读) > (std::size_t{1} << 20) ? (std::size_t{1} << 20) : (长度 - 已读);
        const ssize_t 本次读到 = ::read(句柄, 目标.data() + 已读, 本次上限);
        if (本次读到 <= 0) {
            目标.clear();
            ::close(句柄);
            return false;
        }
        已读 += static_cast<std::size_t>(本次读到);
    }
    ::close(句柄);
    return true;
}

bool 计算文件MD5(const std::string& 路径, std::string& 摘要大写,
                 const std::function<bool()>& 取消) {
    摘要大写.clear();
    const int 句柄 = ::open(路径.c_str(), O_RDONLY | O_NONBLOCK);
    if (句柄 < 0) {
        return false;
    }
    struct stat 状态{};
    if (::fstat(句柄, &状态) != 0 || !S_ISREG(状态.st_mode)) {
        ::close(句柄);
        return false;
    }
    工具::摘要MD5 计算器;
    计算器.重置();
    std::string 缓冲;
    缓冲.resize(std::size_t{1} << 20);
    bool 成功 = true;
    while (true) {
        if (取消 && 取消()) {
            成功 = false;
            break;
        }
        const ssize_t 本次读到 = ::read(句柄, 缓冲.data(), 缓冲.size());
        if (本次读到 < 0) {
            成功 = false;
            break;
        }
        if (本次读到 == 0) break;
        计算器.更新(缓冲.data(), static_cast<std::size_t>(本次读到));
    }
    ::close(句柄);
    if (!成功) return false;
    摘要大写 = 工具::摘要转大写(计算器.完成());
    return true;
}
// ============================================================================
// 9.2 文本映射（Lua 五表文本访问器的 模式 参数）
// POSIX 无 LCMapStringW 的 invariant casing 表：大小写只折 ASCII；全/半角按
// U+FF01..U+FF5E ↔ U+0021..U+007E 与 U+3000 ↔ U+0020 精确换算；其余码点原样（Q-014）。
// ============================================================================
namespace {
// 解一个 UTF-8 码点；非法序列按单字节原样传递（返回 0 表示"未识别"）
std::uint32_t 解UTF8(std::string_view 源, std::size_t &位置) {
    const unsigned char 首 = static_cast<unsigned char>(源[位置]);
    if (首 < 0x80) {
        ++位置;
        return 首;
    }
    std::size_t 后续 = 0;
    std::uint32_t 值 = 0;
    if ((首 & 0xE0) == 0xC0) {
        后续 = 1;
        值 = 首 & 0x1Fu;
    } else if ((首 & 0xF0) == 0xE0) {
        后续 = 2;
        值 = 首 & 0x0Fu;
    } else if ((首 & 0xF8) == 0xF0) {
        后续 = 3;
        值 = 首 & 0x07u;
    } else {
        ++位置;
        return 0;
    }
    if (位置 + 后续 >= 源.size()) {
        ++位置;
        return 0;
    }
    for (std::size_t i = 1; i <= 后续; ++i) {
        const unsigned char 字节 = static_cast<unsigned char>(源[位置 + i]);
        if ((字节 & 0xC0) != 0x80) {
            ++位置;
            return 0;
        }
        值 = (值 << 6) | (字节 & 0x3Fu);
    }
    位置 += 后续 + 1;
    return 值;
}

void 压UTF8(std::string &目标, std::uint32_t 码点) {
    if (码点 < 0x80) {
        目标.push_back(static_cast<char>(码点));
    } else if (码点 < 0x800) {
        目标.push_back(static_cast<char>(0xC0 | (码点 >> 6)));
        目标.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
    } else if (码点 < 0x10000) {
        目标.push_back(static_cast<char>(0xE0 | (码点 >> 12)));
        目标.push_back(static_cast<char>(0x80 | ((码点 >> 6) & 0x3F)));
        目标.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
    } else {
        目标.push_back(static_cast<char>(0xF0 | (码点 >> 18)));
        目标.push_back(static_cast<char>(0x80 | ((码点 >> 12) & 0x3F)));
        目标.push_back(static_cast<char>(0x80 | ((码点 >> 6) & 0x3F)));
        目标.push_back(static_cast<char>(0x80 | (码点 & 0x3F)));
    }
}
}  // namespace

// D-151/D-159：简单一对一 Unicode 大小写映射；返回 0 表示无映射。
std::uint32_t 映射Unicode大小写(std::uint32_t 码点, bool 到大写) noexcept {
    const Unix::Unicode大小写区间* 表 = nullptr;
    std::size_t 数量 = 0;
    if (码点 <= 0xFFFF) {
        表 = 到大写 ? Unix::大写表 : Unix::小写表;
        数量 = 到大写 ? sizeof(Unix::大写表) / sizeof(Unix::大写表[0])
                     : sizeof(Unix::小写表) / sizeof(Unix::小写表[0]);
    } else {
        // D-159：补充平面（Deseret/Adlam 等）简单映射，仍按区间二分。
        表 = 到大写 ? Unix::补充大写表 : Unix::补充小写表;
        数量 = 到大写 ? Unix::补充大写表长度 : Unix::补充小写表长度;
    }
    std::size_t 左 = 0;
    std::size_t 右 = 数量;
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (码点 < 表[中].起点) {
            右 = 中;
        } else if (码点 > 表[中].终点) {
            左 = 中 + 1;
        } else {
            return 码点 + static_cast<std::uint32_t>(表[中].增量);
        }
    }
    return 0;
}

const Unix::Unicode特殊大小写* 查找Unicode特殊大小写(std::uint32_t 码点) noexcept {
    std::size_t 左 = 0;
    std::size_t 右 = Unix::特殊大小写表长度;
    while (左 < 右) {
        const std::size_t 中 = 左 + (右 - 左) / 2;
        if (码点 < Unix::特殊大小写表[中].码点) {
            右 = 中;
        } else if (码点 > Unix::特殊大小写表[中].码点) {
            左 = 中 + 1;
        } else {
            return &Unix::特殊大小写表[中];
        }
    }
    return nullptr;
}

bool 转换文本(std::string_view 源, int 模式, std::string &目标) {
    if (源.empty()) {
        目标.clear();
        return true;
    }
    if (模式 == 1 || 模式 == 2) {
        bool 全ASCII = true;
        for (const char 字符 : 源) {
            if (static_cast<unsigned char>(字符) >= 0x80) {
                全ASCII = false;
                break;
            }
        }
        if (全ASCII) {
            // 与 Windows 快路径同口径：纯 ASCII 名字不逐码点解 UTF-8，结果一致。
            const bool 到大写 = 模式 == 2;
            目标.resize(源.size());
            for (std::size_t i = 0; i < 源.size(); ++i) {
                unsigned char 字符 = static_cast<unsigned char>(源[i]);
                if (到大写) {
                    if (字符 >= 'a' && 字符 <= 'z') 字符 = static_cast<unsigned char>(字符 - 32);
                } else {
                    if (字符 >= 'A' && 字符 <= 'Z') 字符 = static_cast<unsigned char>(字符 + 32);
                }
                目标[i] = static_cast<char>(字符);
            }
            return true;
        }
    }
    目标.clear();
    目标.reserve(源.size());
    if (模式 < 1 || 模式 > 4) {
        目标.assign(源.begin(), 源.end());
        return true;
    }
    std::size_t 位置 = 0;
    while (位置 < 源.size()) {
        const std::size_t 起点 = 位置;
        const std::uint32_t 码点 = 解UTF8(源, 位置);
        if (码点 == 0) {  // 非法序列：原样输出被吃掉的字节
            目标.append(源.substr(起点, 位置 - 起点));
            continue;
        }
        switch (模式) {
            case 1:
            case 2: {
                const bool 到大写 = 模式 == 2;
                if (码点 < 0x80) {
                    const std::uint32_t 映射 = 到大写
                        ? ((码点 >= 'a' && 码点 <= 'z') ? 码点 - 32 : 码点)
                        : ((码点 >= 'A' && 码点 <= 'Z') ? 码点 + 32 : 码点);
                    压UTF8(目标, 映射);
                    continue;
                }
                if (const auto* 特殊 = 查找Unicode特殊大小写(码点); 特殊 != nullptr) {
                    // D-159：无条件多码点映射优先于简单一对一（ß→SS、İ→i̇、ﬃ→FFI）。
                    const std::uint32_t* 序列 = 到大写 ? 特殊->大写 : 特殊->小写;
                    for (int 位 = 0; 位 < 3 && 序列[位] != 0; ++位) {
                        压UTF8(目标, 序列[位]);
                    }
                    continue;
                }
                if (const std::uint32_t 映射 = 映射Unicode大小写(码点, 到大写); 映射 != 0) {
                    压UTF8(目标, 映射);
                    continue;
                }
                break;
            }
            case 3:
                if (码点 >= 0xFF01 && 码点 <= 0xFF5E) {
                    压UTF8(目标, 码点 - 0xFEE0);
                    continue;
                }
                if (码点 == 0x3000) {
                    压UTF8(目标, 0x20);
                    continue;
                }
                break;
            case 4:
                if (码点 >= 0x21 && 码点 <= 0x7E) {
                    压UTF8(目标, 码点 + 0xFEE0);
                    continue;
                }
                if (码点 == 0x20) {
                    压UTF8(目标, 0x3000);
                    continue;
                }
                break;
            default:
                break;
        }
        压UTF8(目标, 码点);
    }
    return true;
}

// ============================================================================
// 10.1 时区偏移（分钟，Bias 约定 UTC = 本地 + Bias，东八区 = -480）
// ============================================================================
int 取时区偏移分钟() {
    const std::time_t 当前 = std::time(nullptr);
    std::tm 本地{};
    if (::localtime_r(&当前, &本地) == nullptr) {
        return 0;
    }
    // tm_gmtoff 是"本地相对 UTC 的秒数"（东八区 +28800）；Bias 取相反数
    return -static_cast<int>(本地.tm_gmtoff / 60);
}

}  // namespace 迅捷搜::平台
