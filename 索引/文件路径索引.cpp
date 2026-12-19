// 索引/文件路径索引.cpp
// 旧源：数据库:6026-6170 `数据库_取文件路径ID`、:6210 `数据库_取文件路径ID_忽略大小写`
#include "文件路径索引.h"
#include "路径拼接.h"

#include <string>

#include "../平台/平台.h"
#include <vector>

namespace 迅捷搜::索引 {
namespace {

// ASCII 折大小写后是否同名（高位字节原样比较：UTF-8 中文逐字节相等即同名，不会把两个不同的中文折叠成一个）
bool 段_是否同名折叠(std::string_view 甲, std::string_view 乙) noexcept {
    if (甲.size() != 乙.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 甲.size(); ++i) {
        char 左 = 甲[i];
        char 右 = 乙[i];
        if (左 >= 'A' && 左 <= 'Z') {
            左 = static_cast<char>(左 + 32);
        }
        if (右 >= 'A' && 右 <= 'Z') {
            右 = static_cast<char>(右 + 32);
        }
        if (左 != 右) {
            return false;
        }
    }
    return true;
}

// 拆路径段：分隔符只认平台分隔符（A-5：原版 两个入口都只按 '\\' 分割——Windows 上
// "C:/Windows" 原版 -1、重构旧双分隔符可命中，属超集偏差；POSIX 平台按 '/'）。
// 连续/首尾分隔符产出空段被跳过（旧源 分割文本A(分割符, 真)）
void 拆分路径(std::string_view 路径, std::vector<std::string_view>& 段数组) {
    段数组.clear();
    const char 分隔符 = 平台::路径分隔符();
    std::size_t 起 = 0;
    for (std::size_t i = 0; i <= 路径.size(); ++i) {
        if (i == 路径.size() || 路径[i] == 分隔符) {
            if (i > 起) {
                段数组.push_back(路径.substr(起, i - 起));
            }
            起 = i + 1;
        }
    }
}

// 根ID表里找盘符根入口（名字匹配 + 父索引必须是 -1：行被复用时自愈跳过）
std::int32_t 定位根ID(const 存储::数据库内存& 内存, const 存储::名字池& 名字,
                  const 根ID表& 根表, std::string_view 根名, bool 折叠大小写) {
    for (const std::int32_t 根ID : 根表.数组()) {
        if (根ID < 0 || static_cast<std::size_t>(根ID) >= 内存.槽数()) {
            continue;
        }
        if (内存.取有效行地址(根ID) == nullptr) {
            continue;
        }
        if (内存.取父索引(根ID) != -1) {
            continue;  // 盘符根父索引必须是 -1，不接受自指
        }
        const std::int32_t 名槽 = 内存.取文件名索引(根ID);
        if (名槽 < 0 || !名字.是否有效(static_cast<std::size_t>(名槽))) {
            continue;
        }
        const std::string_view 根文本 = 名字.取文本(static_cast<std::size_t>(名槽));
        const bool 命中 = 折叠大小写 ? 段_是否同名折叠(根文本, 根名) : (根文本 == 根名);
        if (命中) {
            return 根ID;  // 盘符根名唯一（"C:" 等），取第一个命中
        }
    }
    return -1;
}

// 在 父ID 的孩子链里找目标子项。
// 区分大小写档比「文件名索引」（整型比较，旧源 :6152 的加速点）；不区分大小写档逐兄弟折 ASCII 比名字文本。
std::int32_t 定位子项(const 存储::数据库内存& 内存, const 存储::名字池& 名字,
                  const 父目录子链索引& 子链, std::int32_t 父ID, std::int32_t 目标槽,
                  std::string_view 目标, bool 折叠大小写) {
    std::int32_t 子ID = 子链.取首子ID(父ID);
    std::size_t 步数 = 0;
    const std::size_t 走链上限 = 内存.槽数() + 1;  // 防构造库把兄弟链改成环（旧源 :6121 同款）
    while (子ID != -1 && 步数 < 走链上限) {
        ++步数;
        if (内存.取有效行地址(子ID) == nullptr || 内存.取父索引(子ID) != 父ID) {
            子ID = 子链.取下一兄弟(子ID);  // 僵尸链：只跳过不摘（搜索期只持读锁）
            continue;
        }
        const std::int32_t 名槽 = 内存.取文件名索引(子ID);
        if (!折叠大小写) {
            if (名槽 == 目标槽) {
                return 子ID;
            }
        } else {
            if (名槽 < 0 || !名字.是否有效(static_cast<std::size_t>(名槽))) {
                子ID = 子链.取下一兄弟(子ID);
                continue;
            }
            if (段_是否同名折叠(名字.取文本(static_cast<std::size_t>(名槽)), 目标)) {
                return 子ID;
            }
        }
        子ID = 子链.取下一兄弟(子ID);
    }
    return -1;
}

// 两条对外入口共用的主流程
std::int32_t 路径定位主流程(const 存储::数据库内存& 内存, const 存储::名字池& 名字,
                        const 根ID表& 根表, const 父目录子链索引& 子链, std::string_view 完整路径,
                        bool 折叠大小写) {
    std::vector<std::string_view> 段数组;
    拆分路径(完整路径, 段数组);
    // POSIX 绝对路径以 "/" 开头，拆分后段数组不含根 "/"；根入口必须显式取出，
    // 否则 /tmp/a 会被误当成 Windows 盘符根 "tmp"。Windows 仍以首段 "C:" 作根。
    // 根路径 "/" 本身 size 为 1，也必须按绝对路径走到「段为空 → 返回根 ID」这一支。
    const bool POSIX绝对 = !完整路径.empty() && 完整路径.front() == '/' &&
                           平台::路径分隔符() == '/';
    std::string_view 根名;
    std::size_t 起始层 = 0;
    if (POSIX绝对) {
        根名 = "/";
        起始层 = 0;
        if (段数组.empty()) {
            std::int32_t 根ID = 定位根ID(内存, 名字, 根表, 根名, 折叠大小写);
            return 根ID;
        }
    } else {
        if (段数组.empty()) {
            return -1;
        }
        根名 = 段数组[0];
        起始层 = 1;
    }

    // 1. 区分大小写档：先把各层名称转成「文件名索引」，任一层名字不存在即早期退出（旧源 :6048-6060）。
    //    不区分大小写档不能走名字池二分（池里存的是原写法），只能逐层比文本。
    std::vector<std::int32_t> 层名索引;
    if (!折叠大小写) {
        层名索引.reserve(段数组.size());
        for (const std::string_view 段 : 段数组) {
            const std::int32_t 槽 = 名字.查找文本(段);
            if (槽 < 0) {
                return -1;
            }
            层名索引.push_back(槽);
        }
    }

    // 2. 根入口
    std::int32_t 当前ID = 定位根ID(内存, 名字, 根表, 根名, 折叠大小写);
    if (当前ID == -1) {
        return -1;
    }

    // 3. 逐层向下走孩子链
    for (std::size_t 层 = 起始层; 层 < 段数组.size(); ++层) {
        const std::int32_t 目标槽 = 折叠大小写 ? -1 : 层名索引[层];
        const std::int32_t 命中 =
            定位子项(内存, 名字, 子链, 当前ID, 目标槽, 段数组[层], 折叠大小写);
        if (命中 == -1) {
            return -1;
        }
        当前ID = 命中;
    }
    return 当前ID;
}

}  // namespace

std::int32_t 取文件路径ID(const 存储::数据库内存& 内存, const 存储::名字池& 名字,
                       const 根ID表& 根表, const 父目录子链索引& 子链, std::string_view 完整路径) {
    return 路径定位主流程(内存, 名字, 根表, 子链, 完整路径, false);
}

std::int32_t 取文件路径ID_忽略大小写(const 存储::数据库内存& 内存, const 存储::名字池& 名字,
                                 const 根ID表& 根表, const 父目录子链索引& 子链,
                                 std::string_view 完整路径) {
    return 路径定位主流程(内存, 名字, 根表, 子链, 完整路径, true);
}

// 由 ID 拼完整路径：自底向上收名字（近 → 远），再倒序拼接。
// 口径同 数据库行取值.cpp:66 的缓存构建；断链时返回假，但已拼部分照旧输出（旧源 fpath 兜底行为）。
bool 取文件完整路径(const 存储::数据库内存& 内存, const 存储::名字池& 名字, std::int32_t ID,
                 std::string& 输出) {
    输出.clear();
    if (内存.取有效行地址(ID) == nullptr) {
        return false;
    }
    std::string_view 链[512];
    int 深 = 0;
    std::int32_t 当前 = ID;
    bool 完整 = false;
    while (深 < 512) {
        const std::int32_t 槽 = 内存.取文件名索引(当前);
        if (槽 >= 0 && static_cast<std::size_t>(槽) < 名字.成员数() &&
            名字.是否有效(static_cast<std::size_t>(槽))) {
            链[深] = 名字.取文本(static_cast<std::size_t>(槽));
            ++深;
        }
        const std::int32_t 父 = 内存.取父索引(当前);
        if (父 < 0) {
            完整 = true;  // 走到盘符根（根行父索引 = -1）
            break;
        }
        if (内存.取有效行地址(父) == nullptr) {
            break;  // 断链：已收集的近端名字仍可拼出可用路径
        }
        当前 = 父;
    }
    for (int i = 深 - 1; i >= 0; --i) {
        if (链[i].empty()) {
            continue;
        }
        if (!输出.empty()) {
            if (!尾部是路径分隔符(输出.data(), 输出.size())) {
                // 盘符根（"C:"）及其后代保持反斜杠，POSIX 根 "/" 用平台分隔符。
                char 分隔符 = 平台::路径分隔符();
                if (输出.size() >= 2 && 输出[1] == ':' &&
                    ((输出[0] >= 'A' && 输出[0] <= 'Z') || (输出[0] >= 'a' && 输出[0] <= 'z'))) {
                    分隔符 = '\\';
                }
                输出.push_back(分隔符);
            }
        }
        输出 += 链[i];
    }
    return 完整 && !输出.empty();
}

}  // namespace 迅捷搜::索引
