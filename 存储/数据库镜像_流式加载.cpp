// 存储/数据库镜像_流式加载.cpp
// 大库生产加载：文件顺序读一遍，8MB 行窗口逐行解码，行区解完立即丢弃。
#include "数据库镜像.h"
#include "数据库镜像内部.h"

#include "数据库内存.h"
#include "行编码.h"
#include "../工具/字节序.h"
#include "../工具/性能统计.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace 迅捷搜::存储 {

using 工具::字节序::读小端;
using 工具::字节序::读小端8;

namespace {

加载状态 流式加载实现(const std::filesystem::path& 文件路径, std::string_view 本机硬件码,
                    数据库镜像& 镜像, std::unique_ptr<数据库内存>& 数据库, std::string* 原因,
                    const 加载计时点& 计时) {
    auto 失败 = [&](加载状态 状态, const char* 文本) {
        数据库.reset();
        if (原因 != nullptr) *原因 = 文本;
        return 状态;
    };
    // 旧源 数据库 加载_文件载入：打开文件 + 头部/字段表/行区解码 + 尾段读入。
    std::optional<迅捷搜::工具::性能统计::计时> 载入计时;
    if (计时.表 != nullptr && 计时.文件载入 >= 0) {
        载入计时.emplace(*计时.表, 计时.文件载入, 计时.开启);
    }

    std::ifstream 测长(文件路径, std::ios::binary | std::ios::ate);
    if (!测长) return 失败(加载状态::文件不存在, "打开文件失败");
    const std::streamoff 文件长 = 测长.tellg();
    if (文件长 <= 0) return 失败(加载状态::行数据损坏, "数据库文件为空");
    const std::size_t 总文件字节 = static_cast<std::size_t>(文件长);

    // D-418：头部/附加数据/字段表都在文件最前面。正常库 8MB 足够；旧实现硬截 8MB，
    // 附加数据段一旦超过 8MB 就会被误判为“头部损坏”。这里按 8MB 起读，解析
    // 不完整时倍增扩读，最多 64MB；正常库仍只驻留 8MB，不把整个大库读进内存。
    constexpr std::size_t 前缀初始字节 = 8u << 20;
    constexpr std::size_t 前缀上限字节 = 64u << 20;
    const std::size_t 前缀上限 = 总文件字节 < 前缀上限字节 ? 总文件字节 : 前缀上限字节;
    std::size_t 前缀长 = 总文件字节 < 前缀初始字节 ? 总文件字节 : 前缀初始字节;
    std::vector<std::uint8_t> 前缀(前缀长);
    测长.seekg(0, std::ios::beg);
    测长.read(reinterpret_cast<char*>(前缀.data()), static_cast<std::streamsize>(前缀长));
    if (测长.gcount() != static_cast<std::streamsize>(前缀长)) {
        return 失败(加载状态::文件不存在, "读取数据库头部失败");
    }

    镜像 = 数据库镜像{};
    头部解析结果 头部;
    std::size_t 字段消费 = 0;
    std::uint32_t 总槽数 = 0;
    std::size_t 行区起点 = 0;
    for (;;) {
        镜像 = 数据库镜像{};
        头部 = 解析头部(前缀, 本机硬件码);
        bool 需要更多 = false;
        if (头部.状态 != 加载状态::成功) {
            需要更多 = 头部.附加数据不完整;
        } else {
            镜像.附加 = std::move(头部.附加数据);
            const std::size_t 偏移 = 头部.消费字节;
            if (偏移 > 前缀.size()) {
                需要更多 = true;
            } else {
                字段消费 = 0;
                if (!镜像.字段.反序列化(
                        std::span<const std::uint8_t>(前缀).subspan(偏移), 字段消费, 原因)) {
                    需要更多 = true;  // 字段表可能被前缀截断；扩读后再判是否真损坏
                } else if (字段消费 > 前缀.size() - 偏移 ||
                           前缀.size() - 偏移 - 字段消费 < 4) {
                    需要更多 = true;
                } else {
                    总槽数 = 读小端(前缀.data() + 偏移 + 字段消费, 4);
                    行区起点 = 偏移 + 字段消费 + 4;
                }
            }
        }
        if (!需要更多) {
            break;
        }
        if (前缀长 >= 前缀上限) {
            if (头部.状态 != 加载状态::成功) {
                if (原因 != nullptr) *原因 = 头部.失败原因;
                return 失败(头部.状态, "数据库头部解析失败");
            }
            return 失败(加载状态::字段表损坏, "字段表损坏");
        }
        const std::size_t 旧前缀长 = 前缀长;
        const std::size_t 新前缀长 = std::min(前缀上限, 前缀长 * 2);
        前缀.resize(新前缀长);
        测长.seekg(static_cast<std::streamoff>(旧前缀长), std::ios::beg);
        测长.read(reinterpret_cast<char*>(前缀.data() + 旧前缀长),
                  static_cast<std::streamsize>(新前缀长 - 旧前缀长));
        if (测长.gcount() != static_cast<std::streamsize>(新前缀长 - 旧前缀长)) {
            return 失败(加载状态::文件不存在, "读取数据库头部失败");
        }
        前缀长 = 新前缀长;
    }
    if (头部.状态 != 加载状态::成功) {
        if (原因 != nullptr) *原因 = 头部.失败原因;
        return 失败(头部.状态, "数据库头部解析失败");
    }
    if (原因 != nullptr) *原因 = 头部.失败原因;
    if (行区起点 > 总文件字节) return 失败(加载状态::行数据损坏, "行区偏移越过文件尾");
    if (!数据库镜像内部::校验总槽数(总槽数, 行区起点, 总文件字节, 原因)) {
        return 失败(加载状态::行数据损坏, "库头总槽数非法");
    }
    if (!镜像.字段.校验核心字段(原因)) {
        const std::string 具体原因 =
            (原因 != nullptr && !原因->empty()) ? *原因 : std::string("核心字段缺失");
        return 失败(加载状态::字段表损坏, 具体原因.c_str());
    }

    // 头部/附加数据/字段表都已解析完，前缀缓冲不再需要；在预建行区与 8MB 行窗口之前
    // 先归还，避免这 8MB 在整段加载期常驻。
    前缀.clear();
    前缀.shrink_to_fit();

    // 字段表已是唯一规范布局；不存在旧库扩宽。

    // v2.4 评分字典位于总槽数之后、行掩码列之前。
    std::vector<std::uint16_t> 评分字典;
    {
        std::ifstream 字典输入(文件路径, std::ios::binary);
        if (!字典输入) return 失败(加载状态::文件不存在, "打开评分字典失败");
        字典输入.seekg(static_cast<std::streamoff>(行区起点), std::ios::beg);
        std::uint8_t 字典头[2] = {};
        字典输入.read(reinterpret_cast<char*>(字典头), 2);
        if (字典输入.gcount() != 2) return 失败(加载状态::行数据损坏, "评分字典损坏");
        const std::uint32_t 字典数 = 读小端(字典头, 2);
        if (字典数 > 255 || 行区起点 + 2 + 2 * 字典数 > 总文件字节) {
            return 失败(加载状态::行数据损坏, "评分字典损坏");
        }
        评分字典.resize(字典数);
        for (std::size_t i = 0; i < 字典数; ++i) {
            std::uint8_t 项[2] = {};
            字典输入.read(reinterpret_cast<char*>(项), 2);
            if (字典输入.gcount() != 2) return 失败(加载状态::行数据损坏, "评分字典损坏");
            评分字典[i] = static_cast<std::uint16_t>(读小端(项, 2));
        }
        行区起点 += 2 + 2 * static_cast<std::size_t>(字典数);
    }

    // v2.4 掩码列：先读 [8B 负载长][RLE 掩码流] 并预检——确认掩码流恰好描述 总槽数 个槽、
    // 且非空行数不超过剩余字节之后，才按槽数预建行区。坏库/伪造库不得先把行区分配出去。
    std::vector<std::uint8_t> 掩码流;
    std::size_t 掩码段长 = 0;
    {
        std::ifstream 掩码输入(文件路径, std::ios::binary);
        if (!掩码输入) return 失败(加载状态::文件不存在, "打开行掩码段失败");
        掩码输入.seekg(static_cast<std::streamoff>(行区起点), std::ios::beg);
        std::uint8_t 掩码头[8] = {};
        掩码输入.read(reinterpret_cast<char*>(掩码头), 8);
        if (掩码输入.gcount() != 8) return 失败(加载状态::行数据损坏, "行掩码段读取失败");
        const std::uint64_t 掩码流长 = 读小端8(掩码头);
        if (掩码流长 > 总文件字节 - 行区起点 - 8) {
            return 失败(加载状态::行数据损坏, "行掩码段越界");
        }
        掩码流.resize(static_cast<std::size_t>(掩码流长));
        if (!掩码流.empty()) {
            掩码输入.read(reinterpret_cast<char*>(掩码流.data()),
                       static_cast<std::streamsize>(掩码流.size()));
            if (掩码输入.gcount() != static_cast<std::streamsize>(掩码流.size())) {
                return 失败(加载状态::行数据损坏, "行掩码流读取不完整");
            }
        }
        掩码段长 = 8 + static_cast<std::size_t>(掩码流长);
        std::size_t 非空行数 = 0;
        if (!数据库镜像内部::预检掩码流(掩码流.data(), 掩码流.size(), 总槽数, &非空行数, 原因)) {
            return 失败(加载状态::行数据损坏, "行掩码流损坏");
        }
        const std::size_t 行载荷起点 = 行区起点 + 掩码段长;
        if (行载荷起点 > 总文件字节 || 非空行数 > 总文件字节 - 行载荷起点) {
            return 失败(加载状态::行数据损坏, "行区字节不足: 非空行数超过剩余字节");
        }
    }

    数据库 = std::make_unique<数据库内存>(镜像.字段);
    if (!数据库->预建区块(总槽数, false)) {
        return 失败(加载状态::行数据损坏, "行区块预建失败");
    }

    行解码器 解码器(镜像.字段);
    if (!解码器.有效()) return 失败(加载状态::字段表损坏, "行解码器初始化失败");
    解码器.设置评分字典(评分字典);

    // 前瞻必须覆盖「最宽的一行」：变长字段按 12B/字段保守，其余按字段宽度。
    std::size_t 最大行字节 = 1 + 8;
    const auto& 内存字段 = 镜像.字段.字段列表();
    for (const auto& 项 : 内存字段) {
        const std::uint32_t 盘宽 = 项.长度;
        最大行字节 += (盘宽 > 12 ? 盘宽 : 12) + 2;
    }
    if (最大行字节 < 4096) 最大行字节 = 4096;
    constexpr std::size_t 窗口字节 = 8u << 20;
    std::vector<std::uint8_t> 行缓冲(窗口字节 + 最大行字节);

    std::ifstream 行输入(文件路径, std::ios::binary);
    if (!行输入) return 失败(加载状态::文件不存在, "打开行区失败");

    // 预检已过，这里按 总槽数 展开掩码列（解析掩码流会按槽数预留两个向量）。
    std::vector<std::uint8_t> 掩码列;
    std::vector<std::uint8_t> 空列;
    if (!数据库镜像内部::解析掩码流(掩码流.data(), 掩码流.size(), 总槽数, 掩码列, 空列, 原因)) {
        return 失败(加载状态::行数据损坏, "行掩码流损坏");
    }
    行输入.seekg(static_cast<std::streamoff>(行区起点 + 掩码段长), std::ios::beg);
    std::size_t 缓冲有效 = 0;
    std::size_t 读取游标 = 0;
    std::size_t 行区已消费 = 掩码段长;

    // 只搬运未消费尾部；窗口不足时补读，EOF 后保留剩余不足一行前瞻的字节。
    auto 补足前瞻 = [&]() -> bool {
        if (缓冲有效 - 读取游标 >= 最大行字节) return true;
        const std::size_t 剩余 = 缓冲有效 - 读取游标;
        if (剩余 != 0) {
            std::memmove(行缓冲.data(), 行缓冲.data() + 读取游标, 剩余);
        }
        缓冲有效 = 剩余;
        读取游标 = 0;
        while (缓冲有效 < 最大行字节) {
            const std::size_t 可读 = 行缓冲.size() - 缓冲有效;
            行输入.read(reinterpret_cast<char*>(行缓冲.data() + 缓冲有效),
                       static_cast<std::streamsize>(可读));
            const std::size_t 实读 = static_cast<std::size_t>(行输入.gcount());
            缓冲有效 += 实读;
            if (实读 == 0) break;
        }
        return 缓冲有效 != 0;
    };

    for (std::size_t i = 0; i < 总槽数; ++i) {
        const std::uint8_t 掩码 = 掩码列[i];
        const bool 空 = 空列[i] != 0;
        if (!空 && !补足前瞻()) {
            return 失败(加载状态::行数据损坏, "行区提前结束");
        }
        std::size_t 消费 = 0;
        std::uint8_t* 目标行 = 数据库->取行地址(static_cast<std::int32_t>(i));
        const std::size_t 可用 = 缓冲有效 - 读取游标;
        if (目标行 == nullptr ||
            !解码器.读行载荷(空 ? nullptr : 行缓冲.data() + 读取游标, 可用, 消费,
                            目标行, 掩码, 空)) {
            return 失败(加载状态::行数据损坏, "行解码失败");
        }
        读取游标 += 消费;
        行区已消费 += 消费;
        if (空) 数据库->释放ID(static_cast<std::int32_t>(i));
    }

    行输入.close();
    const std::size_t 尾段起点 = 行区起点 + 行区已消费;
    if (尾段起点 > 总文件字节) return 失败(加载状态::行数据损坏, "尾段偏移越界");

    // 行窗口已无用，先释放它再读尾段，避免两段临时缓冲叠加。
    行缓冲.clear();
    行缓冲.shrink_to_fit();

    const std::size_t 尾段长 = 总文件字节 - 尾段起点;
    if (尾段长 == 0) return 失败(加载状态::文件名段损坏, "文件名段损坏");

    // 名字段自带长度：段首 8B = 数据长度 + 成员数，段尾跟 8B 魔数/成员数复核与
    // 3B×成员数 引用计数。先只读这一段、导入后立刻释放，再读索引/别名余段，
    // 峰值从「名字段 + 余段同时驻留」降为「两段取大」；大库加载少一份尾部临时内存。
    std::size_t 名字段长 = 0;
    {
        std::uint8_t 名字头[8] = {};
        std::ifstream 头输入(文件路径, std::ios::binary);
        if (!头输入) return 失败(加载状态::文件不存在, "打开名字段失败");
        头输入.seekg(static_cast<std::streamoff>(尾段起点), std::ios::beg);
        头输入.read(reinterpret_cast<char*>(名字头), static_cast<std::streamsize>(sizeof(名字头)));
        if (头输入.gcount() != static_cast<std::streamsize>(sizeof(名字头))) {
            return 失败(加载状态::文件名段损坏, "文件名段损坏");
        }
        const std::uint32_t 名字数据长 = 读小端(名字头, 4);
        const std::uint32_t 名字成员数 = 读小端(名字头 + 4, 4);
        if (名字数据长 < 8 + 名字长度直方图字节 ||
            static_cast<std::uint64_t>(名字数据长) + 名字引用头字节 > 尾段长) {
            return 失败(加载状态::文件名段损坏, "文件名段损坏");
        }
        std::uint8_t 引用头[名字引用头字节] = {};
        头输入.seekg(static_cast<std::streamoff>(尾段起点 + 名字数据长), std::ios::beg);
        头输入.read(reinterpret_cast<char*>(引用头), static_cast<std::streamsize>(sizeof(引用头)));
        if (头输入.gcount() != static_cast<std::streamsize>(sizeof(引用头)) ||
            读小端(引用头, 4) != 名字引用计数魔数 ||
            读小端(引用头 + 4, 4) != 名字成员数) {
            return 失败(加载状态::文件名段损坏, "文件名段损坏");
        }
        const std::uint64_t 引用负载长 = 读小端8(引用头 + 8);
        if (引用负载长 > 尾段长 - 名字数据长 - 名字引用头字节) {
            return 失败(加载状态::文件名段损坏, "文件名段损坏");
        }
        名字段长 = static_cast<std::size_t>(static_cast<std::uint64_t>(名字数据长) +
                                            名字引用头字节 + 引用负载长);
    }

    std::vector<std::uint8_t> 名字段(名字段长);
    {
        std::ifstream 名字输入(文件路径, std::ios::binary);
        if (!名字输入) return 失败(加载状态::文件不存在, "打开名字段失败");
        名字输入.seekg(static_cast<std::streamoff>(尾段起点), std::ios::beg);
        名字输入.read(reinterpret_cast<char*>(名字段.data()), static_cast<std::streamsize>(名字段长));
        if (名字输入.gcount() != static_cast<std::streamsize>(名字段长)) {
            return 失败(加载状态::行数据损坏, "名字段读取不完整");
        }
    }

    载入计时.reset();
    // 旧源 数据库 加载_导入文件名：名字池 blob 解析 + 排序映射建立。
    std::optional<迅捷搜::工具::性能统计::计时> 导入计时;
    if (计时.表 != nullptr && 计时.导入文件名 >= 0) {
        导入计时.emplace(*计时.表, 计时.导入文件名, 计时.开启);
    }
    const std::int64_t 名字消费 =
        镜像.名字.导入(名字段.data(), 名字段.size());
    if (名字消费 < 0 || static_cast<std::size_t>(名字消费) != 名字段长) {
        return 失败(加载状态::文件名段损坏, "文件名段损坏");
    }
    导入计时.reset();
    名字段.clear();
    名字段.shrink_to_fit();

    const std::size_t 余段起点 = 尾段起点 + 名字段长;
    const std::size_t 余段长 = 尾段长 - 名字段长;
    std::vector<std::uint8_t> 余段(余段长);
    if (余段长 != 0) {
        std::ifstream 尾输入(文件路径, std::ios::binary);
        if (!尾输入) return 失败(加载状态::文件不存在, "打开尾段失败");
        尾输入.seekg(static_cast<std::streamoff>(余段起点), std::ios::beg);
        尾输入.read(reinterpret_cast<char*>(余段.data()), static_cast<std::streamsize>(余段长));
        if (尾输入.gcount() != static_cast<std::streamsize>(余段长)) {
            return 失败(加载状态::行数据损坏, "尾段读取不完整");
        }
    }

    const 加载状态 尾状态 =
        数据库镜像内部::加载尾段(余段, 镜像, 数据库.get(), 总槽数, 原因);
    if (尾状态 != 加载状态::成功) {
        数据库.reset();
        return 尾状态;
    }
    return 加载状态::成功;
}

}  // namespace

加载状态 加载镜像到数据库从文件(const std::filesystem::path& 文件路径,
                                std::string_view 本机硬件码, 数据库镜像& 镜像,
                                std::unique_ptr<数据库内存>& 数据库, std::string* 原因,
                                const 加载计时点& 计时) {
    try {
        return 流式加载实现(文件路径, 本机硬件码, 镜像, 数据库, 原因, 计时);
    } catch (const std::bad_alloc&) {
        // 掩码流预检已挡掉坏库；这里只兜「伪造库声称海量槽位」把分配器打爆的情况，
        // 转成加载失败，不让异常穿过 C 接口把宿主进程带走。
        数据库.reset();
        if (原因 != nullptr) *原因 = "内存不足: 行区或名字池分配失败";
        return 加载状态::行数据损坏;
    }
}

}  // namespace 迅捷搜::存储
