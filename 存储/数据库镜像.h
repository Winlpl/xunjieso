#pragma once

#include "别名表.h"
#include "名字池.h"
#include "字段表.h"
#include "数据库文件.h"
#include "属性表.h"
#include "自定义字段.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜 {
namespace 工具 {
class 性能统计;
}
}  // namespace 迅捷搜

namespace 迅捷搜::存储 {

class 数据库内存;

// 存储层分段计时（可选）：接口层把引擎 加载保存统计表 的下标注入，-1 = 该段不统计。
// 只切分「文件载入 / 导入文件名」与「行区写出 / 文件名blob」四个大段；
// 其余阶段（默认查询顺序、文件编号索引、落盘等）由接口层包裹。
struct 加载计时点 {
    迅捷搜::工具::性能统计* 表 = nullptr;
    int 文件载入 = -1;
    int 导入文件名 = -1;
    bool 开启 = true;
};

struct 保存计时点 {
    迅捷搜::工具::性能统计* 表 = nullptr;
    int 行区写出 = -1;
    int 文件名blob = -1;
    bool 开启 = true;
};

// 阶段 3 起覆盖九段全序：[1] 文件头 [2] 附加数据 [3] 字段表 [4] 行数据
// [5] 文件名 blob [6] 引用计数 [7] 默认查询顺序 [8] 文件编号索引三子段 [9] 别名溢出表。
// [7] 阶段 3 恒写「未落盘」标记 0（默认查询顺序在阶段 4 随查询层落地后才构建）。
// [8] 由调用方经 索引集合::导出 提供原始字节；为空时保存段头空表（0 目录 / 空子链 / 空根表），
//     保证九段布局恒定，加载端无需猜边界。
struct 数据库镜像 {
    属性表 附加;
    字段表 字段;
    // D-232：平铺行区 = 总槽数 × 行宽（旧 vector<vector> 在 4.7M 行库上 = 113MB 行对象头
    // + 4.7M 个逐行堆块，保存期整层消失）。行宽来自 字段表，行 ID 寻址用 行数据()。
    std::vector<std::uint8_t> 行;
    std::vector<std::uint8_t> 行掩码;           // 每行可选字段在位掩码（bits0-6）
    std::vector<std::uint8_t> 行空;             // 1 = NULL 行
    名字池 名字;
    别名表 别名;
    自定义字段集 自定义字段;  // [10] 自定义字段独立二进制段
    std::vector<std::uint8_t> 索引段;  // [8] 三段原始字节（XJPX+XJSL+XJGR），空 = 保存段头空表
    // [7] 默认查询顺序完整段字节（含 1B 标记；默认查询顺序::序列化 的产物）。
    // 空 = 保存写「未落盘」标记 0；加载遇 标记 1 时捕获原样字节（D-044 的落盘分支接线）。
    std::vector<std::uint8_t> 默认查询段;

    // 行 ID → 行区指针（要求 字段 已就绪；总槽数 = 行.size() / 行宽）
    std::uint32_t 行宽字节() const { return 字段.行宽(); }
    std::size_t 行总数() const { return 行宽字节() != 0 ? 行.size() / 行宽字节() : 0; }
    std::uint8_t* 行数据(std::size_t 行号) { return 行.data() + 行号 * 行宽字节(); }
    const std::uint8_t* 行数据(std::size_t 行号) const { return 行.data() + 行号 * 行宽字节(); }
};

// 保存：序列化头部（写入 硬件码 / 保存时间）→ 字段表 → 行数据 → 名字 blob → 引用计数 → 别名表
bool 保存镜像(const 数据库镜像& 镜像, std::string_view 硬件码, double 保存时间,
              std::vector<std::uint8_t>& 输出, std::string* 原因 = nullptr,
              const 保存计时点& 计时 = {});

// 加载：头部/版本/硬件码 → 字段表 → 行数据 → 名字池 → 别名表；状态码与旧加载状态一一对应
加载状态 加载镜像(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
                   数据库镜像& 镜像, std::string* 原因 = nullptr);

// 直接下载入数据库行区：不建 镜像.行 的 470 万个 vector，行解码直接写 数据库内存 的预建区块。
// 成功后 数据库 已按文件槽数建好；镜像.行 保持空（名字/别名/默认查询/索引段照常回填）。
加载状态 加载镜像到数据库(std::span<const std::uint8_t> 字节, std::string_view 本机硬件码,
                         数据库镜像& 镜像, std::unique_ptr<数据库内存>& 数据库,
                         std::string* 原因 = nullptr);

// 大库加载：按段顺序流式读文件，行区逐块解码后立即丢弃，不再把整库读进一份堆缓冲。
// 仅用于直接下载入数据库行区（生产路径）；小库/测试仍走上面的整段接口。
加载状态 加载镜像到数据库从文件(const std::filesystem::path& 文件路径,
                                std::string_view 本机硬件码, 数据库镜像& 镜像,
                                std::unique_ptr<数据库内存>& 数据库,
                                std::string* 原因 = nullptr,
                                const 加载计时点& 计时 = {});

}  // namespace 迅捷搜::存储
