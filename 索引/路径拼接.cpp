// 索引/路径拼接.cpp
#include "路径拼接.h"

#include "../平台/平台.h"

#include <cstring>
#include <string_view>
#include <vector>

namespace 迅捷搜::索引 {

bool 尾部是路径分隔符(const char* 输出, std::size_t 长度) {
    if (长度 == 0) return false;
    // 按路径形态判断：POSIX 下读到 Windows 库的 UNC 根尾 '\' 仍是分隔符，
    // 原生 POSIX 路径尾 '\' 是文件名，不能当分隔符。
    return 平台::是路径分隔符(std::string_view(输出, 长度), 输出[长度 - 1]);
}

namespace {

constexpr std::size_t 最大父链深度 = 32768;

// 收集 [ID → 根] 的链（含自身与根）；false = 空行/断链/越界/成环
bool 收集父链(const 存储::数据库内存& 内存, std::int32_t ID, std::vector<std::int32_t>& 链,
              bool 允许根自指) {
    链.clear();
    if (ID < 0 || static_cast<std::size_t>(ID) >= 内存.槽数() || 内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    std::int32_t 当前 = ID;
    while (true) {
        链.push_back(当前);
        if (链.size() > 最大父链深度) {
            return false;  // 环防御
        }
        const std::int32_t 父 = 内存.取父索引(当前);
        if (父 == -1) {
            return true;  // 根：负值结束
        }
        if (父 == 当前) {
            return 允许根自指;  // 根自指：仅 API 取路径兼容；通用路径拼接仍按成环拒绝
        }
        if (父 < 0 || static_cast<std::size_t>(父) >= 内存.槽数() ||
            内存.取有效行地址(父) == nullptr) {
            return false;  // 断链
        }
        当前 = 父;
    }
}

// 只取名字视图：零拷贝，不构造 std::string（旧源 文件名_取文本指针 同口径）
std::string_view 取名字视图(const 存储::数据库内存& 内存, const 存储::名字池& 名字,
                          std::int32_t ID) {
    const std::int32_t 文件名索引 = 内存.取文件名索引(ID);
    if (文件名索引 < 0 || !名字.是否有效(static_cast<std::size_t>(文件名索引))) {
        return {};
    }
    return 名字.取文本(static_cast<std::size_t>(文件名索引));
}

// 盘符根（"C:"）与 UNC（"\\\\server\\share"）及其后代一律用反斜杠：
// Windows 库原样显示，Linux 读 Windows 库时也不改写路径。其余根（POSIX "/"）
// 用平台分隔符；判断统一交给平台层，业务侧不写死。
char 选择分隔符(const char* 输出, std::size_t 长度) {
    if (平台::是Windows形路径(std::string_view(输出, 长度))) {
        return '\\';
    }
    return 平台::路径分隔符();
}

// 追加一段：非首段补分隔符，并预留结尾 '\0'。
bool 追加路径段(char* 输出, std::size_t 容量, std::size_t& 长度, std::string_view 段) {
    if (段.empty()) return false;
    if (长度 != 0 && !尾部是路径分隔符(输出, 长度)) {
        if (长度 + 1 >= 容量) return false;
        输出[长度] = 选择分隔符(输出, 长度);
        ++长度;
    }
    if (长度 + 段.size() >= 容量) return false;
    std::memcpy(输出 + 长度, 段.data(), 段.size());
    长度 += 段.size();
    return true;
}

}  // namespace

bool 取完整路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
               std::string& 输出) {
    输出.clear();
    // 父链缓冲与输出缓冲都按线程复用：旧源 :2451 每线程一块 文件名缓冲区。
    // thread_local 保证多线程各自一份，容量验证后不再释放。
    thread_local std::vector<std::int32_t> 链;
    if (!收集父链(内存, ID, 链, false)) {
        return false;
    }
    for (auto 项 = 链.rbegin(); 项 != 链.rend(); ++项) {
        const std::string_view 段 = 取名字视图(内存, 名字, *项);
        if (段.empty()) {
            输出.clear();
            return false;
        }
        if (输出.empty()) {
            输出.assign(段);  // 根段（"C:"）不加前缀分隔符
        } else {
            if (!尾部是路径分隔符(输出.data(), 输出.size())) {
                输出 += 选择分隔符(输出.data(), 输出.size());
            }
            输出 += 段;
        }
    }
    return true;
}

bool 写完整路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
               char* 输出, std::size_t 容量, std::size_t& 长度, bool 允许根自指) {
    长度 = 0;
    if (输出 == nullptr || 容量 == 0) return false;
    thread_local std::vector<std::int32_t> 链;
    if (!收集父链(内存, ID, 链, 允许根自指)) {
        return false;
    }
    for (auto 项 = 链.rbegin(); 项 != 链.rend(); ++项) {
        const std::string_view 段 = 取名字视图(内存, 名字, *项);
        if (!追加路径段(输出, 容量, 长度, 段)) return false;
    }
    return true;
}

bool 写父目录路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
                 char* 输出, std::size_t 容量, std::size_t& 长度) {
    长度 = 0;
    if (输出 == nullptr || 容量 == 0) return false;
    thread_local std::vector<std::int32_t> 链;
    if (!收集父链(内存, ID, 链, true)) {
        return false;
    }
    // 旧源 拷贝目录（数据库:2493-2560）：自底向上每层写一个分隔符——目标层
    //「放弃文件名」只写 '\'，祖先层写 '\'+名字。等价自顶向下拼装 = 根名直起 +
    // 各祖先段（前缀分隔符）+ 尾分隔符（目录路径带尾分隔符，GetParentDirectory("a.TXT")="C:\"）；
    // 目标为根行（链仅 1 层）时无祖先名，结果恰为单个分隔符（旧源次数=1 只写 '\'）。
    for (std::size_t 段位 = 链.size() - 1; 段位 >= 1; --段位) {
        const std::string_view 段 = 取名字视图(内存, 名字, 链[段位]);
        if (!追加路径段(输出, 容量, 长度, 段)) return false;
    }
    if (长度 + 1 >= 容量) return false;
    输出[长度] = 选择分隔符(输出, 长度);
    ++长度;
    输出[长度] = '\0';
    return true;
}

bool 取文件名(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
             std::string& 输出) {
    输出.clear();
    if (ID < 0 || static_cast<std::size_t>(ID) >= 内存.槽数() || 内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    const std::string_view 视图 = 取名字视图(内存, 名字, ID);
    if (视图.empty()) {
        return false;
    }
    输出.assign(视图);
    return true;
}

}  // namespace 迅捷搜::索引
