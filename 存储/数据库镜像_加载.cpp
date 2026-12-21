// 存储/数据库镜像_加载.cpp
// 数据库镜像整段加载：头部/字段表/行区/名字池解析，尾段交给 数据库镜像内部。
#include "数据库镜像.h"
#include "数据库镜像内部.h"

#include "数据库内存.h"
#include "行编码.h"
#include "../工具/字节序.h"
#include "../工具/变长整数.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::存储 {
namespace {

using 工具::字节序::读小端;
using 工具::字节序::读小端8;
using 数据库镜像内部::空行掩码;

加载状态 加载镜像公共实现(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
                       数据库镜像& 镜像, std::unique_ptr<数据库内存>* 直接库, std::string* 原因) {
    镜像 = 数据库镜像{};

    头部解析结果 头部 = 解析头部(字节, 本机硬件码);
    if (原因 != nullptr) {
        *原因 = 头部.失败原因;
    }
    if (头部.状态 != 加载状态::成功) {
        return 头部.状态;
    }
    镜像.附加 = std::move(头部.附加数据);

    std::size_t 偏移 = 头部.消费字节;
    if (偏移 > 字节.size()) {
        return 加载状态::字段表损坏;
    }

    std::size_t 字段消费 = 0;
    if (!镜像.字段.反序列化(字节.subspan(偏移), 字段消费, 原因)) {
        return 加载状态::字段表损坏;
    }
    偏移 += 字段消费;
    if (!镜像.字段.校验核心字段(原因)) {
        return 加载状态::字段表损坏;
    }

    if (偏移 + 4 > 字节.size()) {
        return 加载状态::行数据损坏;
    }
    const std::uint32_t 总槽数 = 读小端(字节.data() + 偏移, 4);
    偏移 += 4;
    if (!数据库镜像内部::校验总槽数(总槽数, 偏移, 字节.size(), 原因)) {
        return 加载状态::行数据损坏;
    }
    if (偏移 + 2 > 字节.size()) {
        return 加载状态::行数据损坏;
    }
    const std::uint32_t 评分字典数 = 读小端(字节.data() + 偏移, 2);
    偏移 += 2;
    if (评分字典数 > 255 || 偏移 + 2 * 评分字典数 > 字节.size()) {
        return 加载状态::行数据损坏;
    }
    std::vector<std::uint16_t> 评分字典;
    评分字典.reserve(评分字典数);
    for (std::size_t i = 0; i < 评分字典数; ++i) {
        评分字典.push_back(static_cast<std::uint16_t>(读小端(字节.data() + 偏移 + 2 * i, 2)));
    }
    偏移 += 2 * 评分字典数;
    if (偏移 + 8 > 字节.size()) {
        return 加载状态::行数据损坏;
    }
    const std::uint64_t 掩码流长 = 读小端8(字节.data() + 偏移);
    if (掩码流长 > 字节.size() - 偏移 - 8) {
        return 加载状态::行数据损坏;
    }
    // 先校验再分配：掩码流必须恰好描述 总槽数 个槽，且非空行数不超过剩余字节
    // （空行载荷 0 字节，非空行每行至少 1 字节）。坏库/伪造库在这一步就被拒，
    // 不会先按 总槽数 预留向量或预建行区。
    {
        std::size_t 非空行数 = 0;
        if (!数据库镜像内部::预检掩码流(字节.data() + 偏移 + 8,
                                  static_cast<std::size_t>(掩码流长), 总槽数, &非空行数, 原因)) {
            return 加载状态::行数据损坏;
        }
        const std::size_t 行载荷起点 = 偏移 + 8 + static_cast<std::size_t>(掩码流长);
        if (行载荷起点 > 字节.size() || 非空行数 > 字节.size() - 行载荷起点) {
            if (原因 != nullptr) *原因 = "行区字节不足: 非空行数超过剩余字节";
            return 加载状态::行数据损坏;
        }
    }
    std::vector<std::uint8_t> 掩码列;
    std::vector<std::uint8_t> 空列;
    if (!数据库镜像内部::解析掩码流(字节.data() + 偏移 + 8, static_cast<std::size_t>(掩码流长),
                    总槽数, 掩码列, 空列, 原因)) {
        return 加载状态::行数据损坏;
    }
    偏移 += 8 + static_cast<std::size_t>(掩码流长);

    // 字段表已是唯一规范布局；不存在旧库扩宽。

    const std::uint32_t 行宽 = 镜像.字段.行宽();
    if (直接库 != nullptr) {
        // 直接加载：行区一次性预建，解码逐行写进区块；不产生大量 vector。
        *直接库 = std::make_unique<数据库内存>(镜像.字段);
        if (!(*直接库)->预建区块(总槽数, false)) {
            *直接库 = nullptr;
            return 加载状态::行数据损坏;
        }
    } else {
        镜像.行.assign(static_cast<std::size_t>(总槽数) * 行宽, 0);
        镜像.行掩码 = std::move(掩码列);
        镜像.行空 = std::move(空列);
    }

    行解码器 解码器(镜像.字段);
    if (!解码器.有效()) {
        if (直接库 != nullptr) *直接库 = nullptr;
        return 加载状态::字段表损坏;
    }
    解码器.设置评分字典(评分字典);
    for (std::size_t i = 0; i < 总槽数; ++i) {
        std::size_t 消费 = 0;
        const std::uint8_t 掩码 = (直接库 != nullptr) ? 掩码列[i] : 镜像.行掩码[i];
        const bool 空 = (直接库 != nullptr) ? (空列[i] != 0) : (镜像.行空[i] != 0);
        std::uint8_t* 目标行 = (直接库 != nullptr)
                                   ? (*直接库)->取行地址(static_cast<std::int32_t>(i))
                                   : 镜像.行.data() + i * 行宽;
        if (目标行 == nullptr ||
            !解码器.读行载荷(字节.data() + 偏移, 字节.size() - 偏移, 消费, 目标行, 掩码, 空)) {
            if (直接库 != nullptr) *直接库 = nullptr;
            return 加载状态::行数据损坏;
        }
        偏移 += 消费;
        if (直接库 != nullptr && 空) {
            (*直接库)->释放ID(static_cast<std::int32_t>(i));
        }
    }
    const std::int64_t 名字消费 = 镜像.名字.导入(字节.data() + 偏移, 字节.size() - 偏移);
    if (名字消费 < 0) {
        return 加载状态::文件名段损坏;
    }
    偏移 += static_cast<std::size_t>(名字消费);

    // 尾段统一走 加载尾段：默认查询损坏兜底、索引段恢复、别名表校验与流式加载完全一致。
    return 数据库镜像内部::加载尾段(字节.subspan(偏移), 镜像, 直接库 != nullptr ? 直接库->get() : nullptr,
                    总槽数, 原因);
}

加载状态 加载镜像公共(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
                   数据库镜像& 镜像, std::unique_ptr<数据库内存>* 直接库, std::string* 原因) {
    try {
        return 加载镜像公共实现(字节, 本机硬件码, 镜像, 直接库, 原因);
    } catch (const std::bad_alloc&) {
        // 掩码流预检已挡掉坏库；这里只兜「伪造库声称海量槽位」把分配器打爆的情况，
        // 转成加载失败，不让异常穿过 C 接口把宿主进程带走。
        if (直接库 != nullptr) *直接库 = nullptr;
        if (原因 != nullptr) *原因 = "内存不足: 行区或名字池分配失败";
        return 加载状态::行数据损坏;
    }
}

}  // namespace

namespace 数据库镜像内部 {

namespace {
// 掩码流唯一语义入口：按块吐出 [掩码, 块长, 是否空行]。解析成向量与只做计数预检
// 共用这一份 RLE 规则，避免两处各写一遍、日后改一处漏一处。
template <class 块处理>
bool 遍历掩码流(const std::uint8_t* 数据, std::size_t 长度, std::size_t 总槽数,
                块处理&& 处理, std::string* 原因) {
    if (总槽数 > 0 && 数据 == nullptr) {
        return false;
    }
    std::size_t 位置 = 0;
    std::size_t 已解出 = 0;
    while (位置 < 长度) {
        const std::uint8_t 掩码 = 数据[位置++];
        if ((掩码 & 0x80u) != 0 && 掩码 != 空行掩码) {
            if (原因 != nullptr) *原因 = "行掩码非法";
            return false;
        }
        std::uint64_t 重复 = 0;
        std::size_t 消费 = 0;
        if (!工具::读取无符号变长整数(数据 + 位置, 长度 - 位置, 重复, 消费)) {
            if (原因 != nullptr) *原因 = "行掩码流截断";
            return false;
        }
        位置 += 消费;
        if (重复 >= 总槽数 - 已解出) {  // 重复次数 = 重复-1 后的块长
            if (原因 != nullptr) *原因 = "行掩码块越过总槽数";
            return false;
        }
        const std::size_t 块长 = static_cast<std::size_t>(重复) + 1;
        const bool 空 = (掩码 & 0x80u) != 0;
        处理(掩码, 块长, 空);
        已解出 += 块长;
    }
    if (已解出 != 总槽数) {
        if (原因 != nullptr) *原因 = "行掩码数量不足";
        return false;
    }
    return true;
}
}  // namespace

bool 解析掩码流(const std::uint8_t* 数据, std::size_t 长度, std::size_t 总槽数,
                std::vector<std::uint8_t>& 行掩码, std::vector<std::uint8_t>& 行空,
                std::string* 原因) {
    行掩码.clear();
    行空.clear();
    if (总槽数 > 0 && 数据 == nullptr) {
        return false;
    }
    行掩码.reserve(总槽数);
    行空.reserve(总槽数);
    return 遍历掩码流(
        数据, 长度, 总槽数,
        [&](std::uint8_t 掩码, std::size_t 块长, bool 空) {
            for (std::size_t k = 0; k < 块长; ++k) {
                行掩码.push_back(空 ? 0 : 掩码);
                行空.push_back(空 ? 1 : 0);
            }
        },
        原因);
}

bool 预检掩码流(const std::uint8_t* 数据, std::size_t 长度, std::size_t 总槽数,
                std::size_t* 非空行数, std::string* 原因) {
    std::size_t 非空 = 0;
    if (!遍历掩码流(
            数据, 长度, 总槽数,
            [&](std::uint8_t, std::size_t 块长, bool 空) {
                if (!空) 非空 += 块长;
            },
            原因)) {
        return false;
    }
    if (非空行数 != nullptr) *非空行数 = 非空;
    return true;
}

bool 校验总槽数(std::uint32_t 总槽数, std::size_t 行区起点, std::size_t 文件字节,
                std::string* 原因) {
    if (总槽数 > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())) {
        if (原因 != nullptr) *原因 = "库头总槽数非法: 超过 32 位 ID 上限";
        return false;
    }
    if (行区起点 > 文件字节) {
        if (原因 != nullptr) *原因 = "库头总槽数非法: 行区起点越过文件尾";
        return false;
    }
    // 不再比较「槽数 vs 剩余字节」：空行载荷 0 字节 + RLE 掩码流，合法稀疏库的槽数
    // 可以远大于文件字节（实测 20 万槽 / 2 个有效行的库只有几百字节，旧校验直接拒载）。
    // 槽数是否可信交给 预检掩码流（必须恰好描述 总槽数 个槽）＋「非空行数 ≤ 剩余字节」。
    return true;
}

}  // namespace 数据库镜像内部

加载状态 加载镜像(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
                   数据库镜像& 镜像, std::string* 原因) {
    return 加载镜像公共(字节, 本机硬件码, 镜像, nullptr, 原因);
}
加载状态 加载镜像到数据库(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
                         数据库镜像& 镜像, std::unique_ptr<数据库内存>& 数据库,
                         std::string* 原因) {
    数据库.reset();
    return 加载镜像公共(字节, 本机硬件码, 镜像, &数据库, 原因);
}

}  // namespace 迅捷搜::存储
