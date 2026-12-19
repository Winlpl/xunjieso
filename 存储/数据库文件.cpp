// 存储/数据库文件.cpp
#include "数据库文件.h"

#include <bit>
#include <cstdio>

namespace 迅捷搜::存储 {
namespace {

double 读小数(std::span<const std::uint8_t> 字节) {
    std::uint64_t 位 = 0;
    for (int i = 0; i < 8; ++i) {
        位 |= static_cast<std::uint64_t>(字节[static_cast<std::size_t>(i)]) << (8 * i);
    }
    return std::bit_cast<double>(位);
}

void 写小数(std::vector<std::uint8_t>& 出, double 值) {
    const std::uint64_t 位 = std::bit_cast<std::uint64_t>(值);
    for (int i = 0; i < 8; ++i) {
        出.push_back(static_cast<std::uint8_t>((位 >> (8 * i)) & 0xFFu));
    }
}

std::string 小数文本(double 值) {
    // 版本号只用于报错文案；2.2 的最短往返表示即可，避免 locale 差异。
    char 缓冲[32] = {};
    std::snprintf(缓冲, sizeof(缓冲), "%.17g", 值);
    return std::string(缓冲);
}

}  // namespace

const char* 加载状态文本(加载状态 状态) noexcept {
    switch (状态) {
        case 加载状态::成功: return "成功";
        case 加载状态::引擎句柄无效: return "引擎句柄无效";
        case 加载状态::路径为空: return "路径为空";
        case 加载状态::文件不存在: return "文件不存在";
        case 加载状态::正在遍历或加载中: return "正在遍历或加载中";
        case 加载状态::数据库正忙: return "数据库正忙";
        case 加载状态::写锁获取失败: return "写锁获取失败";
        case 加载状态::文件打开失败: return "文件打开失败";
        case 加载状态::格式版本不匹配: return "格式版本不匹配";
        case 加载状态::硬件码不匹配: return "硬件码不匹配";
        case 加载状态::字段表损坏: return "字段表损坏";
        case 加载状态::行数据损坏: return "行数据损坏";
        case 加载状态::文件名段损坏: return "文件名段损坏";
        case 加载状态::别名表段损坏: return "别名表段损坏";
        case 加载状态::同步恢复失败: return "同步恢复失败";
    }
    return "未知状态";
}

头部解析结果 解析头部(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码) {
    头部解析结果 结果;
    // 旧实现：版本号(8) + 附加段/字段表头都放不下 → 直接拒载，防头部越界读。
    if (字节.size() < 16) {
        结果.状态 = 加载状态::行数据损坏;
        结果.失败原因 = "数据库文件过短(" + std::to_string(字节.size()) + "字节), 无法解析, 请重新建立索引!";
        return 结果;
    }
    结果.文件版本 = 读小数(字节.first(8));
    if (结果.文件版本 != 数据库版本) {
        结果.状态 = 加载状态::格式版本不匹配;
        结果.失败原因 = "数据库格式版本不匹配(文件:" + 小数文本(结果.文件版本) +
                        ", 程序:" + 小数文本(数据库版本) + "), 请重新建立索引!";
        return 结果;
    }
    std::size_t 消费 = 0;
    if (!结果.附加数据.反序列化(字节.subspan(8), 消费)) {
        // 旧实现此处取不到硬件码，落到硬件码比对失败；保持同一状态码，原因写清。
        结果.附加数据不完整 = true;
        结果.状态 = 加载状态::硬件码不匹配;
        结果.失败原因 = "附加数据段无法解析, 无法校验硬件码, 请重新建立索引!";
        return 结果;
    }
    结果.消费字节 = 8 + 消费;
    const std::string 硬件码 = 结果.附加数据.取文本("硬件码");
    // 严格旧源口径：存储硬件码必须与本机码完全相等，任何占位值（含 "?"）都不放行。
    if (硬件码 != std::string(本机硬件码)) {
        结果.状态 = 加载状态::硬件码不匹配;
        结果.失败原因 = "此数据库文件是在别的电脑上生成的, 不属于当前电脑, 无法加载!\r\n请重新建立索引!";
        return 结果;
    }
    结果.状态 = 加载状态::成功;
    return 结果;
}

std::vector<std::uint8_t> 序列化头部(const 属性表& 附加数据) {
    std::vector<std::uint8_t> 出;
    写小数(出, 数据库版本);
    const std::vector<std::uint8_t> 段 = 附加数据.序列化();
    出.insert(出.end(), 段.begin(), 段.end());
    return 出;
}

}  // namespace 迅捷搜::存储
