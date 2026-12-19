// 平台/Windows/监听路径_Windows.cpp
// 实现逐字搬自 引擎/引擎对象.cpp（D-413 规则不变），仅命名空间改为 迅捷搜::平台::Windows。
#include "平台_Windows_监听路径.h"

#include "../平台.h"

#include <cctype>
#include <windows.h>

namespace 迅捷搜::平台::Windows {

std::string 规范监听路径(std::string_view 路径) {
    std::string 输出;
    输出.reserve(路径.size());
    for (const char 字符 : 路径) {
        输出.push_back(字符 == '/' ? '\\' : 字符);
    }
    if (输出.size() >= 2 && 输出[1] == ':' && std::isalpha(static_cast<unsigned char>(输出[0]))) {
        输出[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(输出[0])));
    }
    // 卷根 "C:\\" 规范成 "C:"；目录去尾部分隔符，避免 "D:\\foo" 与 "D:\\foo\\" 两份键。
    while (输出.size() > 3 && 输出.back() == '\\') {
        输出.pop_back();
    }
    if (输出.size() == 3 && 输出[1] == ':' && 输出[2] == '\\') {
        输出.resize(2);
    }
    return 输出;
}

bool 监听路径是卷根(const std::string& 键) {
    return (键.size() == 2 && 键[1] == ':' &&
            std::isalpha(static_cast<unsigned char>(键[0]))) ||
           (键.size() == 3 && 键[1] == ':' && 键[2] == '\\' &&
            std::isalpha(static_cast<unsigned char>(键[0])));
}

bool 监听路径是目录(const std::string& 键) {
    if (键.size() <= 3 || !std::isalpha(static_cast<unsigned char>(键[0])) ||
        键[1] != ':' || 键[2] != '\\') {
        return false;
    }
    return !监听路径是卷根(键);
}

std::wstring UTF8转宽路径(std::string_view 源) {
    if (源.empty()) return {};
    const int 长度 = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, 源.data(),
                                           static_cast<int>(源.size()), nullptr, 0);
    if (长度 <= 0) return {};
    std::wstring 输出(static_cast<std::size_t>(长度), L'\0');
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, 源.data(),
                              static_cast<int>(源.size()), 输出.data(), 长度) != 长度) {
        return {};
    }
    return 输出;
}

}  // namespace 迅捷搜::平台::Windows

namespace 迅捷搜::平台 {

bool 规范盘符键(char 盘符, std::string& 输出) {
    if (!std::isalpha(static_cast<unsigned char>(盘符))) return false;
    输出.assign(1, static_cast<char>(std::toupper(static_cast<unsigned char>(盘符))));
    输出.push_back(':');
    return true;
}

bool 规范监控路径(const char* 路径, std::string& 输出) {
    if (路径 == nullptr || *路径 == '\0') return false;
    const std::string 规范 = Windows::规范监听路径(路径);
    if (!Windows::监听路径是卷根(规范) && !Windows::监听路径是目录(规范)) {
        return false;
    }
    输出 = 规范;
    return true;
}

bool 路径需要补齐(const std::string& 键) {
    if (Windows::监听路径是目录(键)) return true;
    if (Windows::监听路径是卷根(键) && 键.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(键[0]))) {
        return 取盘符卷类型(键[0]) != static_cast<int>(卷类型::固定);
    }
    return true;
}

int 监听键卷类型(const std::string& 键) {
    if (键.size() >= 2 && 键[1] == ':' && std::isalpha(static_cast<unsigned char>(键[0]))) {
        return 取盘符卷类型(键[0]);
    }
    return 0;
}

bool 监听键模式冲突(const std::string& 已有键, const std::string& 新键) {
    if (已有键.empty() || 新键.empty()) return false;
    const bool 旧卷根 = Windows::监听路径是卷根(已有键);
    const bool 新卷根 = Windows::监听路径是卷根(新键);
    if (旧卷根 == 新卷根) return false;  // 同为卷根或同为目录监听，不冲突
    if (已有键.size() < 2 || 新键.size() < 2 ||
        已有键[1] != ':' || 新键[1] != ':') {
        return false;
    }
    return std::toupper(static_cast<unsigned char>(已有键[0])) ==
           std::toupper(static_cast<unsigned char>(新键[0]));
}

bool 规范文件夹监听根(const std::string& 原始路径, std::string& 规范路径) {
    const std::string 规范 = Windows::规范监听路径(原始路径);
    if (Windows::监听路径是卷根(规范) || !Windows::监听路径是目录(规范)) {
        return false;
    }
    规范路径 = 规范;
    return true;
}

}  // namespace 迅捷搜::平台