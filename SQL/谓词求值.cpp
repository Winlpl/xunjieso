// SQL/谓词求值.cpp
#include "谓词.h"
#include "谓词内部.h"

#include "../存储/自定义字段.h"
#include "聚合.h"
#include "常量数值.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../公共/JSON读取.h"
#include "../匹配/通配内核.h"
#include "../匹配/正则引擎.h"
#include "../平台/平台.h"
#include "../算法/文本特征.h"
#include "../工具/摘要.h"
#include "../工具/文本编码.h"

namespace 迅捷搜::SQL {

using 迅捷搜::公共::JSON值;
using 迅捷搜::公共::JSON类型;

namespace {


// ---------- 求值 ----------
int 比较文本值(std::string_view 值, std::string_view 常量) { return 值.compare(常量); }

// 比较结果的无序哨兵：NaN 与任何整数都无序。判运算 遇到它一律返回假（SQL 三值逻辑）。
// 不能让 NaN 走到 static_cast<std::int64_t>（标准明确的 UB），也不能返回 0（相等）——
// 返回相等会让 `= NaN` / `<= NaN` / `>= NaN` 全部命中，比不做防护更糟。
// 取 INT_MIN：判运算 的另一个入参来源是 比较文本值（std::string_view::compare），
// 它的返回值只保证"小于/等于/大于 0"，实际可能是长度差之类的任意 int，
// 用 2 之类的常见值当哨兵会与它撞车。
inline constexpr int 比较无序 = (std::numeric_limits<int>::min)();

int 比较整数值(std::int64_t 值, const 常量值 &常量) {
    if (常量.是浮点) {
        const double 浮 = 常量.浮点;
        if (std::isnan(浮)) {
            return 比较无序;
        }
        // 不能直接 static_cast<double>(值)：int64 在 |值| ≥ 2^53 时 double 装不下全部精度，
        // 9007199254740993 与 9007199254740992 会转成同一个 double，比较结果错。
        // 先用 floor 把浮点落到整数轴上，再按整数比，剩下的小数部分单独判。
        const double 下取 = std::floor(浮);
        if (下取 < -9223372036854775808.0) {
            return 1;   // 浮 < -2^63 ≤ 任何 int64
        }
        if (下取 >= 9223372036854775808.0) {
            return -1;  // 浮 ≥ 2^63 > 任何 int64
        }
        const std::int64_t 整 = static_cast<std::int64_t>(下取);
        if (值 < 整) {
            return -1;
        }
        if (值 > 整) {
            return 1;
        }
        return 整 < 浮 ? -1 : 0;  // 值 == 整；浮带小数时 值 < 浮
    }
    if (值 < 常量.整数) {
        return -1;
    }
    return 值 > 常量.整数 ? 1 : 0;
}

int 比较双精度值(double 甲, double 乙) {
    if (std::isnan(甲) || std::isnan(乙)) return 比较无序;
    return 甲 < 乙 ? -1 : (甲 > 乙 ? 1 : 0);
}

// 浮点在前、整数在后的精确比较（子查询整数集遇到浮点外部列时用）。
int 比较双精度与整数(double 浮, std::int64_t 整) {
    if (std::isnan(浮)) return 比较无序;
    常量值 常量;
    常量.是浮点 = true;
    常量.浮点 = 浮;
    const int 比 = 比较整数值(整, 常量);  // 整 相对 浮
    return 比 == 0 ? 0 : (比 < 0 ? 1 : -1);
}

bool 常量转双精度(const 常量值 &常量, double &输出) {
    if (常量.是浮点) {
        输出 = 常量.浮点;
        return true;
    }
    if (!常量.是文本) {
        输出 = static_cast<double>(常量.整数);
        return true;
    }
    char *尾 = nullptr;
    const double 值 = std::strtod(常量.文本.c_str(), &尾);
    if (尾 == 常量.文本.c_str() || *尾 != '\0') return false;
    输出 = 值;
    return true;
}

bool 判运算(int 比, 比较运算 运算) {
    if (比 == 比较无序) {
        return false;  // NaN 与任何值比较都为假（不误命中，也不当成"相等"）
    }
    switch (运算) {
        case 比较运算::等于: return 比 == 0;
        case 比较运算::不等于: return 比 != 0;
        case 比较运算::小于: return 比 < 0;
        case 比较运算::小于等于: return 比 <= 0;
        case 比较运算::大于: return 比 > 0;
        case 比较运算::大于等于: return 比 >= 0;
        default: return false;
    }
}

// PCRE2 的 code 可多线程共享，但 match_data 必须每线程独立。
// 每线程只留一个槽，按「实例号 + code 指针」双键校验：
//  · 旧实现是按裸指针做 key 的 thread_local map 且永不清理 —— 每编译一个新正则就往
//    每线程 map 永久插一项（慢泄漏），且引擎析构后 pcre2_code 内存被新对象复用时
//    会拿旧 match_data 配新 code（ovector 容量按旧捕获组数分配 → 未定义行为）。
//  · 单条 SQL 的谓词树里正则节点通常只有一两个，单槽命中率已经足够。
bool 正则是否匹配(const 谓词 &p, std::string_view 文本) {
    if (!p.正则) return false;
    struct 槽 {
        std::uint64_t 实例号 = 0;
        const void* 代码 = nullptr;
        std::unique_ptr<迅捷搜::匹配::正则搜索结果> 结果;
    };
    thread_local 槽 当前;
    const void* 代码 = p.正则->原生();
    const std::uint64_t 实例号 = p.正则->取实例号();
    if (!当前.结果 || 当前.实例号 != 实例号 || 当前.代码 != 代码) {
        当前.结果 = std::make_unique<迅捷搜::匹配::正则搜索结果>();
        当前.结果->创建(p.正则->原生());
        当前.实例号 = 实例号;
        当前.代码 = 代码;
    }
    const int 结果 = p.正则->匹配(文本, 0, 迅捷搜::匹配::正则匹配选项_默认, 当前.结果.get());
    const bool 命中 = 结果 >= 0;
    const bool 无匹配 = (结果 == 迅捷搜::匹配::正则无匹配);
    if (p.运算 == 比较运算::正则不匹配 || p.运算 == 比较运算::正则不匹配不区分大小写) {
        return 无匹配;  // 正则语法/UTF 错误按「未命中」处理，取反不放大成真
    }
    return 命中;
}

// P2：LOWER/UPPER 的 ASCII 折叠口径（SQL 编译期折叠常量与运行期折叠列值共用）。
void 折叠ASCII文本(std::string &文本, bool 小写) noexcept {
    for (char &字符 : 文本) {
        if (字符 >= 'A' && 字符 <= 'Z' && 小写) 字符 = static_cast<char>(字符 + 32);
        else if (字符 >= 'a' && 字符 <= 'z' && !小写) 字符 = static_cast<char>(字符 - 32);
    }
}

bool 求值文本值(const 谓词 &p, const 行取值 &行, std::string_view 值) {
    if (p.运算 == 比较运算::正则匹配 || p.运算 == 比较运算::正则匹配不区分大小写 ||
        p.运算 == 比较运算::正则不匹配 || p.运算 == 比较运算::正则不匹配不区分大小写) {
        return 正则是否匹配(p, 值);
    }
    if (p.运算 == 比较运算::模糊匹配 || p.运算 == 比较运算::模糊匹配不区分大小写) {
        const std::uint32_t 掩码 =
            p.通配掩码 != 0
                ? p.通配掩码
                : (掩码_星号 | 掩码_问号 |
                   (p.运算 == 比较运算::模糊匹配 ? 掩码_区分大小写 : 0u));
        if (p.通配掩码 != 0) {
            return 迅捷搜::匹配::通配是否匹配(值, p.通配模式, 掩码);
        }
        const std::string 模式 = 转通配(p.常量.文本);
        return 迅捷搜::匹配::通配是否匹配(值, 模式, 掩码);
    }
    (void)行;
    return 判运算(比较文本值(值, p.常量.文本), p.运算);
}

bool 求值列列比较(const 谓词 &p, const 行取值 &行) {
    const 列类型 左列 = p.列;
    const 列类型 右列 = p.右列;
    if (行.是空值(左列) || 行.是空值(右列)) return false;
    if (是否浮点列(左列) || 是否浮点列(右列)) {
        double 左 = 行.取浮点(左列);
        double 右 = 行.取浮点(右列);
        const bool 单精度 =
            (是自定义列(左列) && 自定义列类型值(左列) == 存储::字段类型_单精度) ||
            (是自定义列(右列) && 自定义列类型值(右列) == 存储::字段类型_单精度);
        if (单精度) {
            左 = static_cast<float>(左);
            右 = static_cast<float>(右);
        }
        return 判运算(比较双精度值(左, 右), p.运算);
    }
    if (是否时间列(左列) && 是否时间列(右列) && !是自定义时间列(左列) &&
        !是自定义时间列(右列)) {
        常量值 右值;
        右值.整数 = 行.取时间秒(右列);
        return 判运算(比较整数值(行.取时间秒(左列), 右值), p.运算);
    }
    if (!是否文本列(左列) && !是否文本列(右列)) {
        常量值 右值;
        右值.整数 = 行.取整数(右列);
        return 判运算(比较整数值(行.取整数(左列), 右值), p.运算);
    }
    // AnyParent 是多值列：两侧都按「自身名 + 父链」逐段比，任一配对成立即命中。
    // 左侧 LOWER/UPPER 在比较前按同一 ASCII 口径折叠。
    const bool 折叠左 = (p.函数 == 谓词标量函数::小写 || p.函数 == 谓词标量函数::大写);
    const bool 左小写 = p.函数 == 谓词标量函数::小写;
    const auto 比较文本 = [&](std::string_view 左, std::string_view 右) {
        if (折叠左) {
            std::string 折叠(左.data(), 左.size());
            折叠ASCII文本(折叠, 左小写);
            return 判运算(比较文本值(折叠, 右), p.运算);
        }
        return 判运算(比较文本值(左, 右), p.运算);
    };
    if (左列 == 列类型::任何父名称 || 右列 == 列类型::任何父名称) {
        bool 命中 = false;
        if (左列 == 列类型::任何父名称 && 右列 == 列类型::任何父名称) {
            行.遍历文本(左列, [&](std::string_view 左段) {
                if (命中 || 左段.empty()) return;
                行.遍历文本(右列, [&](std::string_view 右段) {
                    if (!命中 && !右段.empty() && 比较文本(左段, 右段)) {
                        命中 = true;
                    }
                });
            });
        } else if (左列 == 列类型::任何父名称) {
            const std::string_view 右值 = 行.取文本(右列);
            行.遍历文本(左列, [&](std::string_view 左段) {
                if (!命中 && !左段.empty() && 比较文本(左段, 右值)) {
                    命中 = true;
                }
            });
        } else {
            const std::string_view 左值 = 行.取文本(左列);
            行.遍历文本(右列, [&](std::string_view 右段) {
                if (!命中 && !右段.empty() && 比较文本(左值, 右段)) {
                    命中 = true;
                }
            });
        }
        return 命中;
    }
    return 比较文本(行.取文本(左列), 行.取文本(右列));
}

namespace {

const 聚合累加器 *取组累加器(const std::vector<聚合累加器> *组累加器, int 索引) {
    if (组累加器 == nullptr || 索引 < 0 ||
        索引 >= static_cast<int>(组累加器->size())) {
        return nullptr;
    }
    return &(*组累加器)[static_cast<std::size_t>(索引)];
}

// 非 COUNT 聚合在组内全是 NULL 行时（取计数 == 0）结果是 SQL NULL，不是 0。
bool 聚合结果为空(const 聚合项 &项, const 聚合累加器 *累加) {
    return 累加 != nullptr && !项.目标为星号 && 项.函数 != 聚合函数::计数 &&
           累加->取计数() == 0;
}

bool 聚合比较含空结果(const 谓词 &p, const std::vector<聚合累加器> *组累加器) {
    if (p.是聚合 && 聚合结果为空(p.聚合, 取组累加器(组累加器, p.聚合索引))) return true;
    if (p.右是聚合 && 聚合结果为空(p.右聚合, 取组累加器(组累加器, p.右聚合索引))) return true;
    return false;
}

}  // namespace

// HAVING 聚合比较：左右操作数可以是聚合累加器、列或常量。
bool 求值聚合比较(const 谓词 &p, const 行取值 &行,
                  const std::vector<聚合累加器> *组累加器) {
    // 非聚合一侧的列操作数同样遵循 SQL NULL 传播（聚合侧的空结果已在外层/下方判定）。
    if (!p.是聚合 && p.列 != 列类型::未知 && 行.是空值(p.列)) return false;
    if (p.右列有效 && 行.是空值(p.右列)) return false;
    auto 取累加 = [&](int 索引) -> const 聚合累加器 * {
        if (组累加器 == nullptr || 索引 < 0 ||
            索引 >= static_cast<int>(组累加器->size())) {
            return nullptr;
        }
        return &(*组累加器)[static_cast<std::size_t>(索引)];
    };
    const 聚合累加器 *左累加 = p.是聚合 ? 取累加(p.聚合索引) : nullptr;
    const 聚合累加器 *右累加 = p.右是聚合 ? 取累加(p.右聚合索引) : nullptr;
    if ((p.是聚合 && 左累加 == nullptr) || (p.右是聚合 && 右累加 == nullptr)) {
        return false;
    }
    if ((p.是聚合 && 聚合结果为空(p.聚合, 左累加)) ||
        (p.右是聚合 && 聚合结果为空(p.右聚合, 右累加))) {
        return false;
    }

    const bool 右列文本 = p.右列有效 && 是否文本列(p.右列);
    const bool 左浮点聚合 = 左累加 != nullptr && !p.聚合.目标为星号 &&
                             p.聚合.函数 != 聚合函数::计数 && 是否浮点列(p.聚合.目标列);
    const bool 右浮点聚合 = 右累加 != nullptr && !p.右聚合.目标为星号 &&
                             p.右聚合.函数 != 聚合函数::计数 && 是否浮点列(p.右聚合.目标列);
    const bool 左浮点列 = !p.是聚合 && p.列 != 列类型::未知 && 是否浮点列(p.列);
    const bool 右浮点列 = p.右列有效 && 是否浮点列(p.右列);
    if (左浮点聚合 || 右浮点聚合 || 左浮点列 || 右浮点列) {
        auto 取浮点常量 = [](const 常量值 &常量) -> double {
            if (常量.是浮点) return 常量.浮点;
            if (常量.是文本) return std::strtod(常量.文本.c_str(), nullptr);
            return static_cast<double>(常量.整数);
        };
        const double 左 =
            左累加 != nullptr ? 左累加->取浮点()
                              : (左浮点列 ? 行.取浮点(p.列) : 取浮点常量(p.常量));
        double 右 =
            右累加 != nullptr ? 右累加->取浮点()
                              : (右浮点列 ? 行.取浮点(p.右列) : 取浮点常量(p.常量));
        double 左调整 = 左;
        const bool 单精度 =
            (左浮点列 && 是自定义列(p.列) && 自定义列类型值(p.列) == 存储::字段类型_单精度) ||
            (右浮点列 && 是自定义列(p.右列) && 自定义列类型值(p.右列) == 存储::字段类型_单精度);
        if (单精度) {
            左调整 = static_cast<float>(左调整);
            右 = static_cast<float>(右);
        }
        return 判运算(比较双精度值(左调整, 右), p.运算);
    }
    const bool 文本比较 = (左累加 != nullptr && 左累加->是文本聚合()) ||
                          (右累加 != nullptr && 右累加->是文本聚合()) ||
                          p.常量.是文本 || 右列文本;
    if (文本比较) {
        std::string 左文本;
        if (左累加 != nullptr) 左文本 = 左累加->取文本值();
        else if (!p.是聚合 && p.列 != 列类型::未知) 左文本.assign(行.取文本(p.列));
        else 左文本 = p.常量.文本;
        std::string 右文本;
        if (右累加 != nullptr) 右文本 = 右累加->取文本值();
        else if (p.右列有效) 右文本.assign(行.取文本(p.右列));
        else 右文本 = p.常量.文本;
        return 判运算(比较文本值(左文本, 右文本), p.运算);
    }

    常量值 右值;
    if (右累加 != nullptr) {
        右值.整数 = 右累加->取整数();
    } else if (p.右列有效) {
        右值.整数 = 是否时间列(p.右列) && !是自定义时间列(p.右列)
                        ? 行.取时间秒(p.右列)
                        : 行.取整数(p.右列);
    } else {
        右值 = p.常量;  // 保留浮点/文本标记，避免整数值比较丢掉 0.5 这类小数常量
    }
    const std::int64_t 左值 =
        左累加 != nullptr ? 左累加->取整数()
                          : (!p.是聚合 && p.列 != 列类型::未知 ? 行.取整数(p.列)
                                                              : p.常量.整数);
    return 判运算(比较整数值(左值, 右值), p.运算);
}

bool 求值比较(const 谓词 &p, const 行取值 &行,
              const std::vector<聚合累加器> *组累加器) {
    if (p.是聚合 || p.右是聚合) return 求值聚合比较(p, 行, 组累加器);
    const 列类型 列 = p.列;
    if (p.右列有效) {
        if (行.是空值(列) || 行.是空值(p.右列)) return false;
        return 求值列列比较(p, 行);
    }
    if (行.是空值(列) && p.函数 == 谓词标量函数::无) return false;
    if (p.函数 == 谓词标量函数::无 && 是否浮点列(列)) {
        double 右 = 0.0;
        if (!常量转双精度(p.常量, 右)) return false;
        double 左 = 行.取浮点(列);
        if (是自定义列(列) && 自定义列类型值(列) == 存储::字段类型_单精度) {
            左 = static_cast<float>(左);
            右 = static_cast<float>(右);
        }
        return 判运算(比较双精度值(左, 右), p.运算);
    }
    // 编译期已折叠的整数/时间常量：运行期直接按 64 位比较，不再构造 常量值、
    // 不再走 比较整数值 的文本/浮点分支。这是全表扫描里最热的比较路径。
    if (p.函数 == 谓词标量函数::无 && !p.列是文本 && !p.常量.是文本 &&
        !p.常量.是浮点 && !p.常量.是空值) {
        const std::int64_t 左 =
            (p.列是时间 && !是自定义时间列(列)) ? 行.取时间秒(列) : 行.取整数(列);
        const std::int64_t 右 = p.常量.整数;
        switch (p.运算) {
            case 比较运算::等于: return 左 == 右;
            case 比较运算::不等于: return 左 != 右;
            case 比较运算::小于: return 左 < 右;
            case 比较运算::小于等于: return 左 <= 右;
            case 比较运算::大于: return 左 > 右;
            case 比较运算::大于等于: return 左 >= 右;
            default: break;
        }
    }
    // 文本标量函数的单值求值：普通文本列传列值；AnyParent 多值列对每一段
    // 调用同一口径，任一段命中即可（不能落到 取文本(AnyParent) 的空串）。
    const auto 求值标量文本 = [&](std::string_view 原始, bool 列为空) -> bool {
        if (列为空 && p.函数 != 谓词标量函数::合并空 && p.函数 != 谓词标量函数::条件) {
            return false;  // 标量函数遇 NULL 传播为 NULL（三值逻辑由调用方判 UNKNOWN）
        }
        if ((p.函数 == 谓词标量函数::小写 || p.函数 == 谓词标量函数::大写) &&
            (p.运算 == 比较运算::模糊匹配 || p.运算 == 比较运算::模糊匹配不区分大小写)) {
            // LIKE 常量在编译期已按 LOWER/UPPER 折叠；直接对原始文本做 ASCII
            // 大小写不敏感通配匹配，省掉每行复制并折叠整串的临时字符串。
            const std::uint32_t 掩码 =
                (p.通配掩码 != 0
                     ? p.通配掩码
                     : (掩码_星号 | 掩码_问号 |
                        (p.运算 == 比较运算::模糊匹配 ? 掩码_区分大小写 : 0u))) &
                ~掩码_区分大小写;
            if (p.通配掩码 != 0) {
                return 迅捷搜::匹配::通配是否匹配(原始, p.通配模式, 掩码);
            }
            const std::string 模式 = 转通配(p.常量.文本);
            return 迅捷搜::匹配::通配是否匹配(原始, 模式, 掩码);
        }
        if (p.函数 == 谓词标量函数::类型转换 && p.参数2 == 1) {
            return 判运算(比较整数值(行.取整数(列), p.常量), p.运算);
        }
        if (p.函数 == 谓词标量函数::长度 || p.函数 == 谓词标量函数::字节长度) {
            const std::int64_t 值 = (p.函数 == 谓词标量函数::长度)
                                        ? static_cast<std::int64_t>(工具::UTF8字符数(原始))
                                        : static_cast<std::int64_t>(原始.size());
            return 判运算(比较整数值(值, p.常量), p.运算);
        }
        std::string 变换;
        if (p.函数 == 谓词标量函数::MD5) {
            变换 = 工具::计算MD5大写(原始);
        } else if (p.函数 == 谓词标量函数::条件) {
            变换 = (p.子条件 != nullptr && 求值(*p.子条件, 行, nullptr)) ? p.参数文本 : p.另一文本;
        } else if (p.函数 == 谓词标量函数::类型转换) {
            // CAST(数值/时间列 AS TEXT)：数值列取文本会得到空串，
            // 浮点列必须保留小数（按 max_digits10 格式化），整数列转十进制文本。
            if (是否文本列(列)) {
                变换.assign(原始.data(), 原始.size());
            } else if (是否浮点列(列)) {
                变换 = 浮点数值文本(行.取浮点(列));
            } else {
                变换 = std::to_string(行.取整数(列));
            }
        } else if (p.函数 == 谓词标量函数::子串) {
            const std::string_view 子 = 子串视图(原始, p.参数1, p.参数2);
            变换.assign(子.data(), 子.size());
        } else if (p.函数 == 谓词标量函数::合并空) {
            // 自定义字段的空串是合法值；只有真正的 SQL NULL 才走 COALESCE 回退。
            const bool 原始为空 = 列为空 || (原始.empty() && !是自定义列(列));
            if (!原始为空) {
                变换.assign(原始.data(), 原始.size());
            } else if (p.参数列有效) {
                if (行.是空值(p.参数列)) return false;
                // P2-36：回退到第二列的实际值；列缺失时等同 NULL 语义。
                const std::string_view 回退值 = 行.取文本(p.参数列);
                变换.assign(回退值.data(), 回退值.size());
            } else {
                变换 = p.参数文本;
            }
        } else if (p.函数 == 谓词标量函数::空值如果相等) {
            // P2-36 / 旧源：NULLIF(a,b) 相等时结果是 NULL，任何比较恒假；
            // 不得拿空串顶替 NULL 参与后续比较。
            // 第二参为列引用时逐行取该列文本比较；第二列本身为 NULL 时
            // a = NULL 为 UNKNOWN，NULLIF 返回 a，不能误判为相等。
            if (p.参数列有效) {
                if (!行.是空值(p.参数列) && 原始 == 行.取文本(p.参数列)) return false;
            } else if (原始 == p.参数文本) {
                return false;
            }
            变换.assign(原始.data(), 原始.size());
        } else {
            变换.assign(原始.data(), 原始.size());
            const bool 小写 = p.函数 == 谓词标量函数::小写;
            折叠ASCII文本(变换, 小写);
        }
        if (p.运算 == 比较运算::正则匹配 || p.运算 == 比较运算::正则匹配不区分大小写 ||
            p.运算 == 比较运算::正则不匹配 || p.运算 == 比较运算::正则不匹配不区分大小写) {
            return 正则是否匹配(p, 变换);
        }
        if (p.运算 == 比较运算::模糊匹配 || p.运算 == 比较运算::模糊匹配不区分大小写) {
            const std::uint32_t 掩码 =
                p.通配掩码 != 0
                    ? p.通配掩码
                    : (掩码_星号 | 掩码_问号 |
                       (p.运算 == 比较运算::模糊匹配 ? 掩码_区分大小写 : 0u));
            return 迅捷搜::匹配::通配是否匹配(变换, p.通配模式, 掩码);
        }
        return 判运算(比较文本值(变换, p.常量.文本), p.运算);
    };
    // AnyParent：旧源 SQL查询:833-891 逐段比较「自身名 + 全部父级名」，
    // 任一段满足即可，不是拿父路径整串比。
    if (列 == 列类型::任何父名称 && p.函数 == 谓词标量函数::无) {
        bool 命中 = false;
        行.遍历文本(列, [&](std::string_view 段) {
            if (!命中 && 求值文本值(p, 行, 段)) {
                命中 = true;
            }
        });
        return 命中;
    }
    // AnyParent 是多值列：所有文本标量函数（LOWER/UPPER/LENGTH/MD5/SUBSTRING/
    // COALESCE/NULLIF/CAST 等）都必须逐段求值。不能落到下方 `行.取文本(列)`
    // 的通用分支——该列按契约没有单值文本（返回空串），否则静默返回错值。
    if (列 == 列类型::任何父名称 && p.函数 != 谓词标量函数::无) {
        if (行.是空值(列)) return false;
        bool 命中 = false;
        行.遍历文本(列, [&](std::string_view 段) {
            if (!命中 && 求值标量文本(段, false)) {
                命中 = true;
            }
        });
        return 命中;
    }
    if (p.函数 != 谓词标量函数::无) {
        return 求值标量文本(行.取文本(列), 行.是空值(列));
    }
    if (是否文本列(列)) {
        if (p.运算 == 比较运算::模糊匹配 || p.运算 == 比较运算::模糊匹配不区分大小写) {
            // Path/ParentPath 的完整路径拼接昂贵：先用常量字符位图做必要条件预筛，
            // 位图不足直接判不命中；位图通过后仍由通配匹配器逐字节精判。
            // FName 同理：名字池槽自带建槽特征，全库 LIKE 扫描先过位图再进通配匹配。
            const bool 路径列 = (列 == 列类型::文件路径 || 列 == 列类型::父路径);
            if ((路径列 || 列 == 列类型::文件名) && p.常量特征 != 0) {
                const bool 不区分 = (p.运算 == 比较运算::模糊匹配不区分大小写);
                const std::uint64_t 行特征 = 行.取文本特征(列, 不区分);
                if (!算法::是否需要匹配(p.常量特征, 行特征, true)) {
                    return false;
                }
                if (路径列 && p.路径组件模式有效 &&
                    !行.路径组件是否匹配(列, p.通配模式, p.通配掩码)) {
                    return false;
                }
            }
        }
        return 求值文本值(p, 行, 行.取文本(列));
    }
    if (是否时间列(列)) {
        const bool 自定义时间 = 是自定义时间列(列);
        const std::int64_t 值秒 = 自定义时间 ? 行.取整数(列) : 行.取时间秒(列);
        std::int64_t 常量秒 = p.常量.整数;
        if (p.常量.是文本) {
            const bool 解析成功 = 自定义时间 ? 解析自定义时间文本(列, p.常量.文本, 常量秒)
                                             : 解析时间秒(p.常量.文本, 常量秒);
            if (!解析成功) {
                return false;  // 常量不是合法时间：视为不命中（旧源编译期就该拒绝）
            }
        }
        常量值 常量整数;
        常量整数.整数 = 常量秒;
        return 判运算(比较整数值(值秒, 常量整数), p.运算);
    }
    return 判运算(比较整数值(行.取整数(列), p.常量), p.运算);
}

bool 求值集合(const 谓词 &p, const 行取值 &行) {
    const 列类型 列 = p.列;
    if (行.是空值(列)) return false;
    if (是否浮点列(列)) {
        double 值 = 行.取浮点(列);
        const bool 单精度 = 是自定义列(列) && 自定义列类型值(列) == 存储::字段类型_单精度;
        if (单精度) 值 = static_cast<float>(值);
        for (const 常量值 &常量 : p.常量列表) {
            if (常量.是空值) continue;  // NULL 留给外层三值逻辑判 UNKNOWN
            double 右 = 0.0;
            if (常量转双精度(常量, 右)) {
                if (单精度) 右 = static_cast<float>(右);
                if (比较双精度值(值, 右) == 0) return true;
            }
        }
        return false;
    }
    if (是否文本列(列)) {
        if (列 == 列类型::任何父名称) {
            // IN 常量在编译期已按 LOWER/UPPER 折叠；多值列逐段应用同一折叠后再比。
            const bool 需折叠 = (p.函数 == 谓词标量函数::小写 || p.函数 == 谓词标量函数::大写);
            const bool 小写 = p.函数 == 谓词标量函数::小写;
            bool 命中 = false;
            行.遍历文本(列, [&](std::string_view 段) {
                if (命中) return;
                std::string 变换;
                std::string_view 值 = 段;
                if (需折叠) {
                    变换.assign(段.data(), 段.size());
                    折叠ASCII文本(变换, 小写);
                    值 = 变换;
                }
                if (!p.文本IN有序.empty()) {
                    if (std::binary_search(p.文本IN有序.begin(), p.文本IN有序.end(), 值)) {
                        命中 = true;
                    }
                    return;
                }
                for (const 常量值 &常量 : p.常量列表) {
                    if (常量.是空值) continue;
                    if (值 == 常量.文本) {
                        命中 = true;
                        return;
                    }
                }
            });
            return 命中;
        }
        std::string_view 值 = 行.取文本(列);
        std::string 变换;
        if (p.函数 == 谓词标量函数::小写 || p.函数 == 谓词标量函数::大写) {
            // 与比较路径同一口径：先对列值做 LOWER/UPPER，再与已折叠的常量比。
            变换.assign(值.data(), 值.size());
            折叠ASCII文本(变换, p.函数 == 谓词标量函数::小写);
            值 = 变换;
        }
        if (!p.文本IN有序.empty()) {
            // 编译期已排序：每行二分（log N 次比较）替代线性 N 次短串比较（Ext IN 全表扫描热点）。
            return std::binary_search(p.文本IN有序.begin(), p.文本IN有序.end(), 值);
        }
        for (const 常量值 &常量 : p.常量列表) {
            if (常量.是空值) continue;
            if (值 == 常量.文本) {
                return true;
            }
        }
        return false;
    }
    if (是否时间列(列)) {
        const bool 自定义时间 = 是自定义时间列(列);
        const std::int64_t 值秒 = 自定义时间 ? 行.取整数(列) : 行.取时间秒(列);
        for (const 常量值 &常量 : p.常量列表) {
            if (常量.是空值) continue;
            std::int64_t 常量秒 = 常量.整数;
            if (常量.是文本) {
                const bool 解析成功 = 自定义时间 ? 解析自定义时间文本(列, 常量.文本, 常量秒)
                                                 : 解析时间秒(常量.文本, 常量秒);
                if (!解析成功) continue;
            }
            if (值秒 == 常量秒) {
                return true;
            }
        }
        return false;
    }
    const std::int64_t 值 = 行.取整数(列);
    for (const 常量值 &常量 : p.常量列表) {
        if (常量.是空值) continue;
        if (比较整数值(值, 常量) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace


bool 是否文本列(列类型 列) {
    if (是自定义列(列)) {
        return 自定义列类型值(列) == 存储::字段类型_字符串;
    }
    switch (列) {
        case 列类型::文件类型:
        case 列类型::文件名:
        case 列类型::父名称:
        case 列类型::任何父名称:
        case 列类型::父路径:
        case 列类型::文件路径:
        case 列类型::扩展名:
        case 列类型::别名:
        case 列类型::文件内容:
        case 列类型::根目录:
        case 列类型::主文件名:
        // P0-11：Fattr 原版是文本列（SQL字段:423-426 值类型=文本值），
        // 谓词按属性视图字符串比较（如 Fattr LIKE '%H%'），不能当压缩位整数比较。
        case 列类型::文件属性:
            return true;
        default:
            return false;
    }
}

bool 是否时间列(列类型 列) {
    if (是自定义列(列)) {
        const std::int32_t 类型 = 自定义列类型值(列);
        return 类型 == 存储::字段类型_日期 || 类型 == 存储::字段类型_时间 ||
               类型 == 存储::字段类型_日期时间;
    }
    return 列 == 列类型::修改时间 || 列 == 列类型::创建时间 || 列 == 列类型::访问时间;
}

bool 是自定义时间列(列类型 列) noexcept { return 是自定义列(列) && 是否时间列(列); }

bool 解析自定义时间文本(列类型 列, std::string_view 文本, std::int64_t &值) noexcept {
    if (!是自定义时间列(列)) return false;
    const std::int32_t 类型 = 自定义列类型值(列);
    std::size_t 位 = 0;
    auto 读数字 = [&](int &出, int 位宽) -> bool {
        int 数 = 0;
        int 已读 = 0;
        while (位 < 文本.size() && 已读 < 位宽 &&
               std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
            数 = 数 * 10 + (文本[位] - '0');
            ++位;
            ++已读;
        }
        出 = 数;
        return 已读 == 位宽;
    };
    auto 读日期 = [&](std::int64_t &天数) -> bool {
        int 年 = 0, 月 = 0, 日 = 0;
        if (!读数字(年, 4) || 年 < 1 || 位 >= 文本.size() || (文本[位] != '-' && 文本[位] != '/')) return false;
        ++位;
        int 月读 = 0;
        while (位 < 文本.size() && 月读 < 2 && std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
            月 = 月 * 10 + (文本[位] - '0');
            ++位;
            ++月读;
        }
        if (月读 == 0 || 位 >= 文本.size() || (文本[位] != '-' && 文本[位] != '/')) return false;
        ++位;
        int 日读 = 0;
        while (位 < 文本.size() && 日读 < 2 && std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
            日 = 日 * 10 + (文本[位] - '0');
            ++位;
            ++日读;
        }
        if (日读 == 0 || 月 < 1 || 月 > 12 || 日 < 1 || 日 > 31) return false;
        static constexpr int 每月天数[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int 上限 = 每月天数[月 - 1];
        const bool 闰年 = (年 % 4 == 0 && 年 % 100 != 0) || (年 % 400 == 0);
        if (月 == 2 && 闰年) 上限 = 29;
        if (日 > 上限) return false;
        const int 年调 = 年 - (月 <= 2 ? 1 : 0);
        const int 纪 = 年调 / 400;
        const int 纪内 = 年调 - 纪 * 400;
        const int 月调 = 月 + (月 > 2 ? -3 : 9);
        const int 纪内日 = (153 * 月调 + 2) / 5 + 日 - 1;
        天数 = static_cast<std::int64_t>(纪) * 146097 + 纪内 * 365 + 纪内 / 4 - 纪内 / 100 +
               纪内日 - 719468;
        return true;
    };
    auto 读时分秒毫秒 = [&](int &时, int &分, int &秒, int &毫秒) -> bool {
        时 = 分 = 秒 = 毫秒 = 0;
        int 位宽 = 0;
        while (位 < 文本.size() && 位宽 < 2 && std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
            时 = 时 * 10 + (文本[位] - '0');
            ++位;
            ++位宽;
        }
        if (位宽 == 0 || 位 >= 文本.size() || 文本[位] != ':') return false;
        ++位;
        if (!读数字(分, 2)) return false;
        秒 = 0;
        if (位 < 文本.size() && 文本[位] == ':') {
            ++位;
            if (!读数字(秒, 2)) return false;
            if (位 < 文本.size() && 文本[位] == '.') {
                ++位;
                int 位宽小 = 0;
                int 小数 = 0;
                while (位 < 文本.size() && 位宽小 < 3 &&
                       std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
                    小数 = 小数 * 10 + (文本[位] - '0');
                    ++位;
                    ++位宽小;
                }
                if (位宽小 == 0) return false;
                while (位宽小 < 3) {
                    小数 *= 10;
                    ++位宽小;
                }
                毫秒 = 小数;
            }
        }
        if (时 > 23 || 分 > 59 || 秒 > 59) return false;
        return true;
    };
    if (类型 == 存储::字段类型_日期) {
        std::int64_t 天数 = 0;
        if (!读日期(天数) || 位 != 文本.size()) return false;
        值 = 天数;
        return true;
    }
    if (类型 == 存储::字段类型_时间) {
        int 时 = 0, 分 = 0, 秒 = 0, 毫秒 = 0;
        if (!读时分秒毫秒(时, 分, 秒, 毫秒) || 位 != 文本.size()) return false;
        值 = static_cast<std::int64_t>(时) * 3600000LL + 分 * 60000LL + 秒 * 1000LL + 毫秒;
        return true;
    }
    std::int64_t 天数 = 0;
    if (!读日期(天数) || 位 >= 文本.size() || (文本[位] != ' ' && 文本[位] != 'T')) return false;
    ++位;
    int 时 = 0, 分 = 0, 秒 = 0, 毫秒 = 0;
    if (!读时分秒毫秒(时, 分, 秒, 毫秒) || 位 != 文本.size()) return false;
    值 = 天数 * 86400000LL + static_cast<std::int64_t>(时) * 3600000LL + 分 * 60000LL + 秒 * 1000LL +
         毫秒;
    return true;
}

bool 是否浮点列(列类型 列) {
    if (!是自定义列(列)) return false;
    const std::int32_t 类型 = 自定义列类型值(列);
    return 类型 == 存储::字段类型_单精度 || 类型 == 存储::字段类型_双精度;
}

bool 是否整数列(列类型 列) { return !是否文本列(列); }

bool 解析时间秒(std::string_view 文本, std::int64_t &秒) {
    // 支持 YYYY-MM-DD / YYYY/MM/DD，可选 " HH:MM:SS"；朴素 UTC
    struct 分解 {
        int 年 = 0;
        int 月 = 0;
        int 日 = 0;
        int 时 = 0;
        int 分 = 0;
        int 秒 = 0;
    };
    分解 部;
    std::size_t 位 = 0;
    auto 读数字 = [&](int &出, int 位宽) -> bool {
        int 值 = 0;
        int 已读 = 0;
        while (位 < 文本.size() && 已读 < 位宽 && std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
            值 = 值 * 10 + (文本[位] - '0');
            ++位;
            ++已读;
        }
        出 = 值;
        return 已读 == 位宽;
    };
    // P2-36 / 旧源：日期月/日允许 1~2 位（2024-1-1 与 2024-01-01 等价）。
    auto 读日期数字 = [&](int &出) -> bool {
        int 值 = 0;
        int 已读 = 0;
        while (位 < 文本.size() && 已读 < 2 && std::isdigit(static_cast<unsigned char>(文本[位])) != 0) {
            值 = 值 * 10 + (文本[位] - '0');
            ++位;
            ++已读;
        }
        出 = 值;
        return 已读 >= 1;
    };
    if (!读数字(部.年, 4)) {
        return false;
    }
    if (位 >= 文本.size() || (文本[位] != '-' && 文本[位] != '/')) {
        return false;
    }
    ++位;
    if (!读日期数字(部.月)) {
        return false;
    }
    if (位 >= 文本.size() || (文本[位] != '-' && 文本[位] != '/')) {
        return false;
    }
    ++位;
    if (!读日期数字(部.日)) {
        return false;
    }
    if (位 < 文本.size() && (文本[位] == ' ' || 文本[位] == 'T')) {
        ++位;
        if (位 < 文本.size() && !读数字(部.时, 2)) {
            return false;
        }
        if (位 < 文本.size() && 文本[位] == ':') {
            ++位;
            if (!读数字(部.分, 2)) {
                return false;
            }
        }
        if (位 < 文本.size() && 文本[位] == ':') {
            ++位;
            if (!读数字(部.秒, 2)) {
                return false;
            }
        }
    }
    if (位 != 文本.size()) {
        return false;  // 只接受上述格式，多余内容（如 .123）不猜
    }
    if (部.月 < 1 || 部.月 > 12 || 部.日 < 1 || 部.日 > 31) {
        return false;
    }
    // 大小月/闰年校验：只查 月 1..12 / 日 1..31 会把 2024-02-30 当成合法日期并算出一个
    // 落在 3 月的秒值 —— 时间比较静默出错（用户以为在查 2 月底，实际比的是 3 月初）。
    {
        static constexpr int 每月天数[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int 上限 = 每月天数[部.月 - 1];
        const bool 闰年 = (部.年 % 4 == 0 && 部.年 % 100 != 0) || (部.年 % 400 == 0);
        if (部.月 == 2 && 闰年) {
            上限 = 29;
        }
        if (部.日 > 上限) {
            return false;
        }
    }
    if (部.时 > 23 || 部.分 > 59 || 部.秒 > 59) {
        return false;  // 同理：'2024-01-01 25:00:00' 不能折算成次日
    }
    // 公历日期 → 1970-01-01 起的日数（Howard Hinnant days_from_civil，400 年一纪元）
    const int 年调 = 部.年 - (部.月 <= 2 ? 1 : 0);
    const int 纪 = 年调 / 400;
    const int 纪内 = 年调 - 纪 * 400;  // 0..399
    const int 月调 = 部.月 + (部.月 > 2 ? -3 : 9);
    const int 纪内日 = (153 * 月调 + 2) / 5 + 部.日 - 1;
    const std::int64_t 日数 =
        static_cast<std::int64_t>(纪) * 146097 + 纪内 * 365 + 纪内 / 4 - 纪内 / 100 + 纪内日 - 719468;
    // 旧源 rg_QuShiJianChuo_ShuJuKu（数据转换:7-19）：civilian 文本按**本地时区**折算
    // —— GetTimeDiff(civilian)+11644473600+取时区偶()*60 与"naive 秒 + Bias*60"等价
    //（D-042 已证原版库存 UTC 1601 秒，此处 +Bias*60 即本地零点/本地时刻的 UTC 值）。
    // 库列比较端是 取时间秒()=UTC 1970 秒，两侧同域。
    秒 = 日数 * 86400 + 部.时 * 3600 + 部.分 * 60 + 部.秒 +
         static_cast<std::int64_t>(平台::取时区偏移分钟()) * 60;
    return true;
}

// 旧源 SQL查询:2354-2620：非相关子查询的物化值求值。
// 物化在 SQL执行 侧完成（单线程一次），这里只做只读查找/比较，TBB 并行安全。
// 返回三值逻辑：1=真，0=假，-1=UNKNOWN（子查询结果含 NULL 时）。
int 求值子查询(const 谓词 &条件, const 行取值 &行) {
    if (条件.类型 == 谓词类型::存在子查询) {
        return 条件.子查询存在为真 ? 1 : 0;
    }
    const bool 含空 = 条件.子查询含空值;
    const bool 外部空 = 行.是空值(条件.列);
    auto 定集合 = [&](bool 找到, bool 有非空值) -> int {
        const bool 有记录 = 有非空值 || 含空;
        if (外部空) return 有记录 ? -1 : (条件.子查询否定 ? 1 : 0);
        if (找到) return 条件.子查询否定 ? 0 : 1;
        if (含空) return -1;
        return 条件.子查询否定 ? 1 : 0;
    };
    auto 定量化 = [&](bool 有非空值, bool 任意为真, bool 全部为真) -> int {
        if (!有非空值) return 含空 ? -1 : (条件.子查询ALL ? 1 : 0);
        if (外部空) return -1;
        if (条件.子查询ALL) return 全部为真 ? (含空 ? -1 : 1) : 0;
        return 任意为真 ? 1 : (含空 ? -1 : 0);
    };
    if (条件.子查询目标为文本) {
        auto 含文本 = [&](std::string_view 值) {
            const auto 末 = 条件.子查询文本集.end();
            const auto 位 = std::lower_bound(
                条件.子查询文本集.begin(), 末, 值,
                [](const std::string &甲, std::string_view 乙) { return 甲.compare(乙) < 0; });
            return 位 != 末 && 位->compare(值) == 0;
        };
        const std::string_view 外部 = 行.取文本(条件.列);
        if (条件.类型 == 谓词类型::集合子查询) {
            return 定集合(含文本(外部), !条件.子查询文本集.empty());
        }
        // ANY / ALL：集合有序，单调比较只需与极值比，不必逐值遍历。
        // 旧源逐值循环语义等价；这里把 4.7M 值集上的 ANY/ALL 从 O(集合) 降到 O(1)。
        const bool 有非空值 = !条件.子查询文本集.empty();
        bool 任意为真 = false;
        bool 全部为真 = false;
        if (有非空值) {
            const std::string &首 = 条件.子查询文本集.front();
            const std::string &末 = 条件.子查询文本集.back();
            switch (条件.运算) {
                case 比较运算::等于: {
                    const bool 相等 = 含文本(外部);
                    任意为真 = 相等;
                    全部为真 = 首 == 末 && 相等;
                    break;
                }
                case 比较运算::不等于: {
                    const bool 相等 = 含文本(外部);
                    任意为真 = !(首 == 末 && 相等);
                    全部为真 = !相等;
                    break;
                }
                case 比较运算::小于:
                    任意为真 = 外部.compare(末) < 0;
                    全部为真 = 外部.compare(首) < 0;
                    break;
                case 比较运算::小于等于:
                    任意为真 = 外部.compare(末) <= 0;
                    全部为真 = 外部.compare(首) <= 0;
                    break;
                case 比较运算::大于:
                    任意为真 = 外部.compare(首) > 0;
                    全部为真 = 外部.compare(末) > 0;
                    break;
                case 比较运算::大于等于:
                    任意为真 = 外部.compare(首) >= 0;
                    全部为真 = 外部.compare(末) >= 0;
                    break;
                default:
                    break;
            }
        }
        return 定量化(有非空值, 任意为真, 全部为真);
    }
    // 目标列为单/双精度：按双精度集查找/比较，外部整数提升为 double。
    if (条件.子查询目标为浮点) {
        const auto &集 = 条件.子查询浮点集;
        const double 外部 = 是否浮点列(条件.列) ? 行.取浮点(条件.列)
                                                 : static_cast<double>(行.取整数(条件.列));
        const bool 有非空值 = !集.empty();
        auto 含浮点 = [&]() {
            if (std::isnan(外部)) return false;
            return std::binary_search(集.begin(), 集.end(), 外部);
        };
        if (条件.类型 == 谓词类型::集合子查询) {
            return 定集合(含浮点(), 有非空值);
        }
        if (std::isnan(外部)) return 含空 ? -1 : 0;
        bool 任意为真 = false;
        bool 全部为真 = false;
        if (有非空值) {
            const double 首 = 集.front();
            const double 末 = 集.back();
            auto 判 = [&](int 比) { return 判运算(比, 条件.运算); };
            const bool 相等 = 含浮点();
            switch (条件.运算) {
                case 比较运算::等于:
                    任意为真 = 相等;
                    全部为真 = 首 == 末 && 判(比较双精度值(外部, 首));
                    break;
                case 比较运算::不等于:
                    任意为真 = !(首 == 末 && 首 == 外部);
                    全部为真 = !相等;
                    break;
                case 比较运算::小于:
                    任意为真 = 判(比较双精度值(外部, 末));
                    全部为真 = 判(比较双精度值(外部, 首));
                    break;
                case 比较运算::小于等于:
                    任意为真 = 判(比较双精度值(外部, 末));
                    全部为真 = 判(比较双精度值(外部, 首));
                    break;
                case 比较运算::大于:
                    任意为真 = 判(比较双精度值(外部, 首));
                    全部为真 = 判(比较双精度值(外部, 末));
                    break;
                case 比较运算::大于等于:
                    任意为真 = 判(比较双精度值(外部, 首));
                    全部为真 = 判(比较双精度值(外部, 末));
                    break;
                default:
                    break;
            }
        }
        return 定量化(有非空值, 任意为真, 全部为真);
    }
    // 目标列为整数、外部列是浮点：不能把外部小数截断成整数再查整数集。
    if (是否浮点列(条件.列)) {
        const auto &集 = 条件.子查询整数集;
        const double 外部 = 行.取浮点(条件.列);
        const bool 有非空值 = !集.empty();
        const bool 可转整数 = std::isfinite(外部) && 外部 == std::floor(外部) &&
                              外部 >= -9223372036854775808.0 && 外部 < 9223372036854775808.0;
        auto 含整数 = [&]() {
            if (!可转整数) return false;
            return std::binary_search(集.begin(), 集.end(), static_cast<std::int64_t>(外部));
        };
        if (条件.类型 == 谓词类型::集合子查询) {
            return 定集合(含整数(), 有非空值);
        }
        if (std::isnan(外部)) return 含空 ? -1 : 0;
        bool 任意为真 = false;
        bool 全部为真 = false;
        if (有非空值) {
            const std::int64_t 首 = 集.front();
            const std::int64_t 末 = 集.back();
            auto 判 = [&](int 比) { return 判运算(比, 条件.运算); };
            const bool 相等 = 含整数();
            switch (条件.运算) {
                case 比较运算::等于:
                    任意为真 = 相等;
                    全部为真 = 首 == 末 && 相等;
                    break;
                case 比较运算::不等于:
                    任意为真 = !(首 == 末 && 相等);
                    全部为真 = !相等;
                    break;
                case 比较运算::小于:
                    任意为真 = 判(比较双精度与整数(外部, 末));
                    全部为真 = 判(比较双精度与整数(外部, 首));
                    break;
                case 比较运算::小于等于:
                    任意为真 = 判(比较双精度与整数(外部, 末));
                    全部为真 = 判(比较双精度与整数(外部, 首));
                    break;
                case 比较运算::大于:
                    任意为真 = 判(比较双精度与整数(外部, 首));
                    全部为真 = 判(比较双精度与整数(外部, 末));
                    break;
                case 比较运算::大于等于:
                    任意为真 = 判(比较双精度与整数(外部, 首));
                    全部为真 = 判(比较双精度与整数(外部, 末));
                    break;
                default:
                    break;
            }
        }
        return 定量化(有非空值, 任意为真, 全部为真);
    }
    // 整数集：子查询集物化按原始 1601 秒（SQL执行 取时间原始秒；取整数 对时间列同返 1601），
    // 比较端必须同域：用 取时间秒(1970) 会恒差 11644473600 致时间列 IN 子查询永不匹配。
    const std::int64_t 外部 = 行.取整数(条件.列);
    const bool 有非空值 = !条件.子查询整数集.empty();
    auto 含整数值 = [&](std::int64_t 值) {
        return std::binary_search(条件.子查询整数集.begin(), 条件.子查询整数集.end(), 值);
    };
    if (条件.类型 == 谓词类型::集合子查询) {
        return 定集合(含整数值(外部), 有非空值);
    }
    // ANY / ALL：集合有序，单调比较只需与极值比，不必逐值遍历。
    // 旧源逐值循环语义等价；这里把 4.7M 值集上的 ANY/ALL 从 O(集合) 降到 O(1)。
    bool 任意为真 = false;
    bool 全部为真 = false;
    if (有非空值) {
        const std::int64_t 首 = 条件.子查询整数集.front();
        const std::int64_t 末 = 条件.子查询整数集.back();
        const bool 相等 = 含整数值(外部);
        switch (条件.运算) {
            case 比较运算::等于:
                任意为真 = 相等;
                全部为真 = 首 == 末 && 相等;
                break;
            case 比较运算::不等于:
                任意为真 = !(首 == 末 && 相等);
                全部为真 = !相等;
                break;
            case 比较运算::小于:
                任意为真 = 外部 < 末;
                全部为真 = 外部 < 首;
                break;
            case 比较运算::小于等于:
                任意为真 = 外部 <= 末;
                全部为真 = 外部 <= 首;
                break;
            case 比较运算::大于:
                任意为真 = 外部 > 首;
                全部为真 = 外部 > 末;
                break;
            case 比较运算::大于等于:
                任意为真 = 外部 >= 首;
                全部为真 = 外部 >= 末;
                break;
            default:
                break;
        }
    }
    return 定量化(有非空值, 任意为真, 全部为真);
}

// SQL 三值逻辑：1=真，0=假，-1=UNKNOWN（自定义字段无值即 NULL）。
// WHERE/HAVING 只把 1 当命中；NOT UNKNOWN 仍是 UNKNOWN，OR 里真可压过 UNKNOWN。
int 求值三值(const 谓词 &条件, const 行取值 &行,
             const std::vector<聚合累加器> *组累加器) {
    // FileContent 内容条件叶子：先问“即将读取文件内容”回调；1=不命中，3=无条件命中（都不读盘）。
    // 与/或/非交给递归组合，SQL 的 NOT/OR 逻辑保持原义；聚合 HAVING 不触发。
    if (条件.类型 != 谓词类型::与 && 条件.类型 != 谓词类型::或 &&
        条件.类型 != 谓词类型::非 && !条件.是聚合 && !条件.右是聚合 &&
        (条件.列 == 列类型::文件内容 ||
         (条件.右列有效 && 条件.右列 == 列类型::文件内容) ||
         (条件.参数列有效 && 条件.参数列 == 列类型::文件内容) ||
         (条件.子查询目标列 == 列类型::文件内容))) {
        const int 动作 = 行.文件内容读取动作();
        if (动作 == 3) return 1;
        if (动作 == 1) return 0;
    }
    switch (条件.类型) {
        case 谓词类型::恒真:
            return 1;
        case 谓词类型::恒假:
            return 0;
        case 谓词类型::与: {
            bool 有未知 = false;
            for (const 谓词 &子 : 条件.子) {
                const int 值 = 求值三值(子, 行, 组累加器);
                if (值 == 0) return 0;
                if (值 < 0) 有未知 = true;
            }
            return 有未知 ? -1 : 1;
        }
        case 谓词类型::或: {
            bool 有未知 = false;
            for (const 谓词 &子 : 条件.子) {
                const int 值 = 求值三值(子, 行, 组累加器);
                if (值 == 1) return 1;
                if (值 < 0) 有未知 = true;
            }
            return 有未知 ? -1 : 0;
        }
        case 谓词类型::非: {
            if (条件.子.empty()) return 0;
            const int 值 = 求值三值(条件.子.front(), 行, 组累加器);
            return 值 < 0 ? -1 : (值 == 0 ? 1 : 0);
        }
        case 谓词类型::比较: {
            if (条件.是聚合 || 条件.右是聚合) {
                if (聚合比较含空结果(条件, 组累加器)) return -1;
                // 聚合一侧的空结果已判；另一侧若是普通列，同样必须按 NULL 传播为
                // UNKNOWN，否则 NOT / OR 组合会把 NULL 行误当真/假。
                if (!条件.是聚合 && 条件.列 != 列类型::未知 && 行.是空值(条件.列)) return -1;
                if (条件.右列有效 && 行.是空值(条件.右列)) return -1;
            } else {
                if (条件.右列有效) {
                    if (行.是空值(条件.列) || 行.是空值(条件.右列)) return -1;
                } else if (条件.列 != 列类型::未知 && 行.是空值(条件.列)) {
                    if (条件.函数 == 谓词标量函数::无) return -1;
                    if (条件.函数 == 谓词标量函数::合并空) {
                        // COALESCE(空列, 常量) 有非空回退值可比较；回退列也空才是 UNKNOWN。
                        if (条件.参数列有效 && 行.是空值(条件.参数列)) return -1;
                    } else if (条件.函数 != 谓词标量函数::条件) {
                        return -1;  // LOWER/SUBSTRING/CAST/NULLIF 等遇 NULL 结果为 NULL
                    }
                }
            }
            return 求值比较(条件, 行, 组累加器) ? 1 : 0;
        }
        case 谓词类型::范围: {
            if (条件.常量列表.size() < 2) return 0;
            if (行.是空值(条件.列)) return -1;
            const std::int64_t 值 =
                (条件.列是时间 && !是自定义时间列(条件.列)) ? 行.取时间秒(条件.列)
                                                             : 行.取整数(条件.列);
            if (条件.范围有下界) {
                const std::int64_t 下 = 条件.常量列表[0].整数;
                if (值 < 下 || (!条件.范围含下界 && 值 == 下)) return 0;
            }
            if (条件.范围有上界) {
                const std::int64_t 上 = 条件.常量列表[1].整数;
                if (值 > 上 || (!条件.范围含上界 && 值 == 上)) return 0;
            }
            return 1;
        }
        case 谓词类型::空测试: {
            const bool 空 = 是自定义列(条件.列)
                                ? 行.是空值(条件.列)
                                : (是否文本列(条件.列) ? 行.取文本(条件.列).empty() : false);
            return (条件.空测试类型为空 == 空) ? 1 : 0;
        }
        case 谓词类型::集合: {
            if (行.是空值(条件.列)) return -1;
            if (求值集合(条件, 行)) return 1;
            for (const 常量值 &常量 : 条件.常量列表) {
                if (常量.是空值) return -1;
            }
            return 0;
        }
        case 谓词类型::存在子查询:
        case 谓词类型::集合子查询:
        case 谓词类型::任意子查询:
            return 求值子查询(条件, 行);
    }
    return 0;
}

bool 求值(const 谓词 &条件, const 行取值 &行,
          const std::vector<聚合累加器> *组累加器) {
    return 求值三值(条件, 行, 组累加器) == 1;
}

}  // namespace 迅捷搜::SQL
