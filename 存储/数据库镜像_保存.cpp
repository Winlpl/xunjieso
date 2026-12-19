// 存储/数据库镜像_保存.cpp
// 数据库镜像保存：评分字典、掩码流、头部/字段表/行区/名字池/索引段/别名表写出。
#include "数据库镜像.h"
#include "数据库镜像内部.h"

#include "行编码.h"
#include "../工具/字节序.h"
#include "../工具/性能统计.h"
#include "../工具/变长整数.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace 迅捷搜::存储 {
namespace {

using 工具::字节序::追加小端;
using 工具::字节序::追加小端8;
using 数据库镜像内部::空行掩码;
using 数据库镜像内部::段魔数XJGR;
using 数据库镜像内部::段魔数XJSL;
using 数据库镜像内部::段魔数XJPX;

std::vector<std::uint16_t> 构造评分字典(const 数据库镜像& 镜像) {
    const 字段* 评分项 = 镜像.字段.取(字段_文件评分);
    if (评分项 == nullptr || 评分项->长度 != 2) {
        return {};
    }
    std::array<std::uint32_t, 65536> 计数{};
    const std::size_t 行宽 = 镜像.字段.行宽();
    const std::size_t 总槽数 = 镜像.行总数();
    for (std::size_t i = 0; i < 总槽数; ++i) {
        if (i < 镜像.行空.size() && 镜像.行空[i] != 0) continue;
        if ((i + 1) * 行宽 > 镜像.行.size()) break;
        const std::uint8_t* 行 = 镜像.行.data() + i * 行宽;
        std::uint16_t 值 = 0;
        std::memcpy(&值, 行 + 评分项->偏移, 2);
        ++计数[值];
    }
    std::vector<std::pair<std::uint32_t, std::uint16_t>> 候选;
    候选.reserve(1024);
    for (std::size_t v = 0; v < 计数.size(); ++v) {
        if (计数[v] != 0) 候选.emplace_back(计数[v], static_cast<std::uint16_t>(v));
    }
    std::sort(候选.begin(), 候选.end(), [](const auto& A, const auto& B) {
        if (A.first != B.first) return A.first > B.first;
        return A.second < B.second;
    });
    if (候选.size() > 255) 候选.resize(255);
    std::vector<std::uint16_t> 字典;
    字典.reserve(候选.size());
    for (const auto& 项 : 候选) 字典.push_back(项.second);
    return 字典;
}

// v2.4 掩码列：按块用 [1B 掩码][LEB128 重复次数-1] 落盘；5M 行同掩码时只剩
// 1B 掩码 + 约 4B 计数，而不是 5M 个 1B 掩码头。
void 追加掩码流(std::vector<std::uint8_t>& 输出, const std::vector<std::uint8_t>& 行掩码,
                const std::vector<std::uint8_t>& 行空, std::size_t 总槽数) {
    std::size_t i = 0;
    while (i < 总槽数) {
        const std::uint8_t 掩码 = (i < 行空.size() && 行空[i] != 0)
                                       ? 空行掩码
                                       : (i < 行掩码.size() ? 行掩码[i] : 0);
        std::size_t 结束 = i + 1;
        while (结束 < 总槽数) {
            const std::uint8_t 下一 = (结束 < 行空.size() && 行空[结束] != 0)
                                          ? 空行掩码
                                          : (结束 < 行掩码.size() ? 行掩码[结束] : 0);
            if (下一 != 掩码) break;
            ++结束;
        }
        输出.push_back(掩码);
        工具::追加无符号变长整数(输出, static_cast<std::uint64_t>(结束 - i - 1));
        i = 结束;
    }
}

}  // namespace

bool 保存镜像(const 数据库镜像& 镜像, std::string_view 硬件码, double 保存时间,
              std::vector<std::uint8_t>& 输出, std::string* 原因,
              const 保存计时点& 计时) {
    输出.clear();

    属性表 附加 = 镜像.附加;
    附加.置文本("硬件码", 硬件码);
    附加.置小数("保存时间", 保存时间);

    输出 = 序列化头部(附加);
    const std::vector<std::uint8_t> 字段段 = 镜像.字段.序列化();
    输出.insert(输出.end(), 字段段.begin(), 字段段.end());

    const std::uint32_t 行宽 = 镜像.字段.行宽();
    const std::size_t 总槽数 = 镜像.行总数();
    追加小端(输出, static_cast<std::uint32_t>(总槽数), 4);  // 4B 总槽数

    const std::vector<std::uint16_t> 评分字典 = 构造评分字典(镜像);
    追加小端(输出, static_cast<std::uint32_t>(评分字典.size()), 2);
    for (const std::uint16_t 值 : 评分字典) {
        追加小端(输出, 值, 2);
    }

    行编码器 编码器(镜像.字段);
    if (!编码器.有效()) {
        if (原因 != nullptr) {
            *原因 = "字段表核心字段不全";
        }
        return false;
    }
    编码器.设置评分字典(评分字典);
    // v2.4 掩码列：先落 RLE 掩码流，再落不带掩码头的逐行载荷。空行载荷 0 字节。
    std::vector<std::uint8_t> 掩码流;
    追加掩码流(掩码流, 镜像.行掩码, 镜像.行空, 总槽数);
    追加小端8(输出, 掩码流.size());
    输出.insert(输出.end(), 掩码流.begin(), 掩码流.end());

    // 旧源 数据库 保存_行区写出：行区逐槽编码落字节（原版 保存文件 的写行区）。
    std::optional<迅捷搜::工具::性能统计::计时> 行区计时;
    if (计时.表 != nullptr && 计时.行区写出 >= 0) {
        行区计时.emplace(*计时.表, 计时.行区写出, 计时.开启);
    }
    for (std::size_t i = 0; i < 总槽数; ++i) {
        const bool 空 = i < 镜像.行空.size() && 镜像.行空[i] != 0;
        if (空) {
            continue;  // 空行由掩码流标记，行载荷不再写 0x80
        }
        if ((i + 1) * static_cast<std::size_t>(行宽) > 镜像.行.size()) {
            if (原因 != nullptr) {
                *原因 = "行宽不足";
            }
            return false;
        }
        const std::uint8_t 掩码 = i < 镜像.行掩码.size() ? 镜像.行掩码[i] : 0;
        const std::uint8_t* 行指针 = 镜像.行.data() + i * 行宽;
        // D11：原版写侧对任何 6 字节值照写照读（数据库:11517-11532 大小值按有效字节
        // 零扩展落盘，无失败路径）——目录行负统计值原样落盘（读回 2^48-1，原版同款）。
        // 此前的"钳 0 修正"是 P0-7 修复写侧拒绝后的残留补偿，与原版落盘字节不符，撤。
        if (!编码器.写行载荷(输出, 行指针, 掩码, false)) {
            if (原因 != nullptr) {
                *原因 = "行数据写出失败";
            }
            return false;
        }
    }

    行区计时.reset();
    // 旧源 数据库 保存_文件名blob：名字池 blob + 引用计数段。
    std::optional<迅捷搜::工具::性能统计::计时> 名字计时;
    if (计时.表 != nullptr && 计时.文件名blob >= 0) {
        名字计时.emplace(*计时.表, 计时.文件名blob, 计时.开启);
    }
    镜像.名字.导出(输出);
    镜像.名字.导出引用计数(输出);
    名字计时.reset();
    // [7] 默认查询顺序：调用方给段字节则原样落（默认查询顺序::序列化 产物），否则「未落盘」0
    if (!镜像.默认查询段.empty()) {
        输出.insert(输出.end(), 镜像.默认查询段.begin(), 镜像.默认查询段.end());
    } else {
        输出.push_back(0);
    }
    // [8] 文件编号索引三段：调用方给则原样落，否则写空三段段头
    // v2.4：XJPX 16B（魔数+0+8B负载长0）/ XJSL 24B（+8B next负载长0）/ XJGR 16B（+8B 根ID负载长0）。
    if (!镜像.索引段.empty()) {
        输出.insert(输出.end(), 镜像.索引段.begin(), 镜像.索引段.end());
    } else {
        追加小端(输出, 段魔数XJPX, 4);
        追加小端(输出, 0, 4);
        追加小端8(输出, 0);  // v2.4 目录 ID 负载字节数
        追加小端(输出, 段魔数XJSL, 4);
        追加小端(输出, 0, 4);  // 位图有效字节
        追加小端(输出, 0, 4);  // 块数
        追加小端(输出, 0, 4);  // 下一长度
        追加小端8(输出, 0);    // v2.4 next 负载字节数
        追加小端(输出, 段魔数XJGR, 4);
        追加小端(输出, 0, 4);
        追加小端8(输出, 0);    // v2.4 根 ID 负载字节数
    }
    镜像.别名.导出(输出);
    // [10] 自定义字段独立二进制段：始终写出（无字段也写 XJSF 段头），加载端严格按必选末段解析。
    std::vector<std::uint8_t> 自定义字段段;
    if (!镜像.自定义字段.序列化(自定义字段段)) {
        if (原因 != nullptr) *原因 = "自定义字段序列化失败";
        return false;
    }
    输出.insert(输出.end(), 自定义字段段.begin(), 自定义字段段.end());
    return true;
}

}  // namespace 迅捷搜::存储
