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
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace 迅捷搜::存储 {
namespace {

using 工具::字节序::读小端;
using 工具::字节序::读小端8;
using 数据库镜像内部::空行掩码;

加载状态 加载镜像公共(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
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

}  // namespace

namespace 数据库镜像内部 {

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
    std::size_t 位置 = 0;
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
        if (重复 >= 总槽数 - 行掩码.size()) {  // 重复次数 = 重复-1 后的块长
            if (原因 != nullptr) *原因 = "行掩码块越过总槽数";
            return false;
        }
        const std::size_t 块长 = static_cast<std::size_t>(重复) + 1;
        const bool 空 = (掩码 & 0x80u) != 0;
        for (std::size_t k = 0; k < 块长; ++k) {
            行掩码.push_back(空 ? 0 : 掩码);
            行空.push_back(空 ? 1 : 0);
        }
    }
    if (行掩码.size() != 总槽数) {
        if (原因 != nullptr) *原因 = "行掩码数量不足";
        return false;
    }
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
    if (总槽数 > 文件字节 - 行区起点) {
        if (原因 != nullptr) *原因 = "库头总槽数非法: 超过行区可用字节";
        return false;
    }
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
