// 存储/数据库镜像.cpp
// 数据库镜像的段常量与行区之后的尾段加载（[7] 默认查询 / [8] 索引三段 / [9] 别名）。
// 保存、整段加载、流式加载分别在 数据库镜像_保存.cpp / _加载.cpp / _流式加载.cpp。
#include "数据库镜像内部.h"

#include "数据库内存.h"
#include "../工具/字节序.h"
#include "../工具/变长整数.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace 迅捷搜::存储 {
namespace {

using 工具::字节序::读小端;
using 工具::字节序::读小端8;
using 数据库镜像内部::段魔数XJGR;
using 数据库镜像内部::段魔数XJSL;
using 数据库镜像内部::段魔数XJPX;

}  // namespace

namespace 数据库镜像内部 {

加载状态 加载尾段(std::span<const std::uint8_t> 字节, 数据库镜像& 镜像, 数据库内存* 直接库,
                   std::uint32_t 总槽数, std::string* 原因) {
    std::size_t 偏移 = 0;
    // [7] 默认查询顺序：0 = 未落盘（加载端排序重建）；1 =
    // [4B 字段][1B 方式][4B 数量][8B 负载长][差分 varint 负载]（v2.4）。
    // D7：原版 数据库:1978-1996 结构损坏 → 数据库_加载默认查询顺序 返回 -1 →
    // **重置默认查询顺序且偏移不前移** → 后续 [8] 文件编号索引在错位偏移解析失败 →
    // 兜底重建后别名段同样损坏 → 清库拒载（级联，注释"实测级联"）。
    // 此前的"向后扫描 XJPX 魔数恢复偏移"是重构自加的容错增强，与原版行为不符，撤——
    // 段结构损坏时按原版：重置默认查询段、偏移回到段起点，由后续段的魔数校验自然拒载。
    const std::size_t 默认查询段起点 = 0;
    bool 默认查询段已损坏 = false;
    auto 撤销默认查询段并回退 = [&]() {
        镜像.默认查询段.clear();  // 旧源 数据库_重置默认查询顺序 的加载侧等价
        偏移 = 默认查询段起点;    // 标记字节未消费：后续段在错位偏移解析，按原版级联失败
        默认查询段已损坏 = true;
    };

    // [7] 默认查询顺序段起点
    if (偏移 >= 字节.size()) {
        return 加载状态::行数据损坏;
    }
    const std::uint8_t 默认查询标记 = 字节[偏移];
    偏移 += 1;
    if (默认查询标记 == 1) {
        if (偏移 + 17 > 字节.size()) {
            撤销默认查询段并回退();
        } else {
            const std::uint64_t 负载长 = 读小端8(字节.data() + 偏移 + 9);
            // 先按剩余字节判负载长再算段长：负载长接近 UINT64_MAX 时 `17 + 负载长` 会回绕。
            if (负载长 > 字节.size() - 偏移 - 17) {
                撤销默认查询段并回退();
            } else {
                const std::uint64_t 段长 = 17ull + 负载长;  // 标记后的头长 + 负载
                // 捕获整段（1B 标记 + 17B 头 + 负载）供调用方反序列化回 默认查询顺序。
                镜像.默认查询段.assign(字节.begin() + static_cast<std::ptrdiff_t>(偏移 - 1),
                                       字节.begin() + static_cast<std::ptrdiff_t>(偏移 + 段长));
                偏移 += static_cast<std::size_t>(段长);
            }
        }
    } else if (默认查询标记 == 0) {
        镜像.默认查询段.clear();
    } else {
        撤销默认查询段并回退();
    }

    // [8] 文件编号索引三段（空表也写段头；缺任一段头 = 库损坏）
    // D7 级联：[7] 结构损坏后偏移未前移，[8] 在错位偏移必失败——原版此处走
    // 兜底 文件编号_排序()（无可见副作用）后别名段同样损坏 → 清库+「别名溢出表段损坏」
    //（数据库:2025-2031），因此本层 [8] 失败在 [7] 已损坏时按原版终态报 别名表段损坏。
    const auto 索引段失败状态 = [&]() {
        return 默认查询段已损坏 ? 加载状态::别名表段损坏 : 加载状态::行数据损坏;
    };
    if (偏移 + 16 > 字节.size()) {
        return 索引段失败状态();
    }
    const std::size_t 索引起点 = 偏移;
    if (读小端(字节.data() + 偏移, 4) != 段魔数XJPX) {
        return 索引段失败状态();
    }
    const std::uint32_t 目录数 = 读小端(字节.data() + 偏移 + 4, 4);
    const std::uint64_t 目录负载长 = 读小端8(字节.data() + 偏移 + 8);
    if (目录数 > 目录负载长 || 目录负载长 > 字节.size() - 偏移 - 16) {
        return 索引段失败状态();
    }
    偏移 += 16 + static_cast<std::size_t>(目录负载长);

    if (偏移 + 12 > 字节.size() || 读小端(字节.data() + 偏移, 4) != 段魔数XJSL) {
        return 索引段失败状态();
    }
    const std::uint32_t 位图字节 = 读小端(字节.data() + 偏移 + 4, 4);
    if (8ull + 位图字节 + 4ull > 字节.size() - 偏移) {
        return 索引段失败状态();
    }
    const std::size_t 位图尾 = 偏移 + 8 + 位图字节;
    const std::uint32_t 块数 = 读小端(字节.data() + 位图尾, 4);
    std::size_t 槽起 = 位图尾 + 4;
    std::uint64_t 槽总 = 0;
    // v2.4：块槽长是 LEB128 序列（1~2B/项），先逐项解出，再定槽数据起点。
    for (std::uint32_t b = 0; b < 块数; ++b) {
        std::uint64_t 槽长 = 0;
        std::size_t 消费 = 0;
        if (!工具::读取无符号变长整数(字节.data() + 槽起, 字节.size() - 槽起, 槽长, 消费)) {
            return 索引段失败状态();
        }
        if (槽长 > 512) {
            return 索引段失败状态();
        }
        槽总 += 槽长;
        槽起 += 消费;
    }
    std::size_t 槽数据尾 = 槽起;
    // v2.4：槽值 0=-1、其余=子 ID+1，均为 LEB128；按槽总数逐个跨过。
    for (std::uint64_t i = 0; i < 槽总; ++i) {
        std::uint64_t 槽码 = 0;
        std::size_t 消费 = 0;
        if (!工具::读取无符号变长整数(字节.data() + 槽数据尾, 字节.size() - 槽数据尾,
                                       槽码, 消费)) {
            return 索引段失败状态();
        }
        槽数据尾 += 消费;
    }
    if (槽数据尾 + 12 > 字节.size()) {
        return 索引段失败状态();
    }
    const std::uint32_t 下一数 = 读小端(字节.data() + 槽数据尾, 4);
    const std::uint64_t 下一负载长 = 读小端8(字节.data() + 槽数据尾 + 4);
    if (下一数 > 下一负载长 || 下一负载长 > 字节.size() - 槽数据尾 - 12) {
        return 索引段失败状态();
    }
    偏移 = 槽数据尾 + 12 + static_cast<std::size_t>(下一负载长);

    if (偏移 + 16 > 字节.size() || 读小端(字节.data() + 偏移, 4) != 段魔数XJGR) {
        return 索引段失败状态();
    }
    const std::uint32_t 根数 = 读小端(字节.data() + 偏移 + 4, 4);
    const std::uint64_t 根负载长 = 读小端8(字节.data() + 偏移 + 8);
    if (根数 > 根负载长 || 根负载长 > 字节.size() - 偏移 - 16) {
        return 索引段失败状态();
    }
    偏移 += 16 + static_cast<std::size_t>(根负载长);
    镜像.索引段.assign(字节.begin() + static_cast<std::ptrdiff_t>(索引起点),
                     字节.begin() + static_cast<std::ptrdiff_t>(偏移));

    // P0-2：旧源上界是「数据库行槽数」，不是名字池成员数。
    // D8：有效谓词对齐原版 数据库:4973 三重——ID 在槽数内 + 行有效 +
    // **别名槽(名字池槽位)有效**；不查行内名槽（行内名槽损坏的行原版保留表项，
    // 别名槽指向池空洞的表项原版剔除——两者都与重构旧谓词相反）。
    auto 别名项有效 = [&](std::int32_t 编号, std::int32_t 别名槽) -> bool {
        if (编号 < 0 || static_cast<std::size_t>(编号) >= 总槽数) return false;
        if (别名槽 < 0 || static_cast<std::size_t>(别名槽) >= 镜像.名字.成员数() ||
            !镜像.名字.是否有效(static_cast<std::size_t>(别名槽))) {
            return false;
        }
        if (直接库 != nullptr) {
            return 直接库->取有效行地址(编号) != nullptr;
        }
        return 编号 < static_cast<std::int32_t>(镜像.行空.size()) && 镜像.行空[编号] == 0;
    };
    别名导入结果 别名结果 =
        镜像.别名.导入(字节.data() + 偏移, 字节.size() - 偏移, 总槽数, 别名项有效);
    if (别名结果.消费字节 < 0) {
        return 加载状态::别名表段损坏;
    }
    const std::size_t 别名终点 = 偏移 + static_cast<std::size_t>(别名结果.消费字节);
    if (别名终点 + 4 <= 字节.size() &&
        读小端(字节.data() + 别名终点, 4) != 段魔数XJSF) {
        // 别名段被截短时，导入按声明数量会把紧随其后的 XJSF 段头前几个字节误当表项吃掉；
        // 若在别名终点之前的小窗口内能找到 XJSF 魔数，归因别名段损坏而非自定义字段段损坏。
        const std::size_t 回退下限 = 别名终点 > 16 ? 别名终点 - 16 : 0;
        for (std::size_t 位置 = 回退下限; 位置 < 别名终点; ++位置) {
            if (位置 + 4 <= 字节.size() && 读小端(字节.data() + 位置, 4) == 段魔数XJSF) {
                if (原因 != nullptr) *原因 = "别名表段被截断";
                return 加载状态::别名表段损坏;
            }
        }
    }
    偏移 = 别名终点;
    // [10] 自定义字段段（必选末段）：无字段定义也写 XJSF 段头；缺失/截断/版本不符一律拒载。
    if (偏移 >= 字节.size()) {
        if (原因 != nullptr) *原因 = "自定义字段段缺失";
        return 加载状态::行数据损坏;
    }
    if (!镜像.自定义字段.反序列化(字节.data() + 偏移, 字节.size() - 偏移)) {
        if (原因 != nullptr) *原因 = "自定义字段段损坏或版本不匹配";
        return 加载状态::行数据损坏;
    }
    偏移 = 字节.size();
    (void)原因;
    return 加载状态::成功;
}

}  // namespace 数据库镜像内部
}  // namespace 迅捷搜::存储
