// 测试/tools/差库比对.cpp
// 阶段 3-8：两份 .db 镜像逐槽 / 逐字节 / 名字池比对（跨平台，可跑 Linux）
//
// 用法：xjs_diff_db <A.db> <B.db>
// 口径（数据库格式.md 二章注）：新旧实现各自建库后比"库内容"而非互读旧字节；
// 本工具用于 ① 同实现重复建库的稳定性回归 ② 两份同格式库的逐字段差异定位。
#include "../../存储/数据库镜像.h"
#include "../../存储/名字池.h"
#include "../../平台/平台.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

bool 读文件(const char* 路径, std::vector<std::uint8_t>& 输出) {
    std::ifstream 文件(路径, std::ios::binary);
    if (!文件) {
        return false;
    }
    输出.assign(std::istreambuf_iterator<char>(文件), std::istreambuf_iterator<char>());
    return true;
}

// D-232：镜像行区平铺后按 行宽 界定读取边界
std::uint64_t 读字段值(const std::uint8_t* 行, std::size_t 行宽, std::size_t 偏移, std::size_t 字节数) {
    std::uint64_t 值 = 0;
    for (std::size_t i = 0; i < 字节数 && 偏移 + i < 行宽; ++i) {
        值 |= static_cast<std::uint64_t>(行[偏移 + i]) << (8 * i);
    }
    return 值;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("用法：xjs_diff_db <A.db> <B.db>\n");
        return 2;
    }
    std::vector<std::uint8_t> 字节A;
    std::vector<std::uint8_t> 字节B;
    if (!读文件(argv[1], 字节A)) {
        std::printf("读不到 A：%s\n", argv[1]);
        return 3;
    }
    if (!读文件(argv[2], 字节B)) {
        std::printf("读不到 B：%s\n", argv[2]);
        return 3;
    }

    迅捷搜::存储::数据库镜像 甲;
    迅捷搜::存储::数据库镜像 乙;
    std::string 原因;
    const std::string 本机硬件码 = 迅捷搜::平台::取机器标识();
    if (迅捷搜::存储::加载镜像(字节A, 本机硬件码, 甲, &原因) != 迅捷搜::存储::加载状态::成功) {
        std::printf("A 加载失败：%s\n", 原因.c_str());
        return 4;
    }
    if (迅捷搜::存储::加载镜像(字节B, 本机硬件码, 乙, &原因) != 迅捷搜::存储::加载状态::成功) {
        std::printf("B 加载失败：%s\n", 原因.c_str());
        return 4;
    }

    std::printf("A：槽=%zu 名字=%zu 行宽=%u\n", 甲.行总数(), 甲.名字.成员数(), 甲.字段.行宽());
    std::printf("B：槽=%zu 名字=%zu 行宽=%u\n", 乙.行总数(), 乙.名字.成员数(), 乙.字段.行宽());

    std::size_t 差异槽 = 0;
    std::size_t 空行差异 = 0;
    std::size_t 样本 = 0;
    const std::size_t 槽数 = 甲.行总数() < 乙.行总数() ? 甲.行总数() : 乙.行总数();
    for (std::size_t ID = 0; ID < 槽数; ++ID) {
        const bool 空甲 = ID < 甲.行空.size() && 甲.行空[ID] != 0;
        const bool 空乙 = ID < 乙.行空.size() && 乙.行空[ID] != 0;
        if (空甲 != 空乙) {
            ++空行差异;
            ++差异槽;
            continue;
        }
        if (空甲) {
            continue;
        }
        const std::uint8_t* 行甲 = 甲.行数据(ID);
        const std::uint8_t* 行乙 = 乙.行数据(ID);
        const std::size_t 行宽 = 甲.行宽字节();
        bool 同 = 行宽 == 乙.行宽字节();
        if (同) {
            for (std::size_t i = 0; i < 行宽; ++i) {
                if (行甲[i] != 行乙[i]) {
                    同 = false;
                    break;
                }
            }
        }
        if (!同) {
            ++差异槽;
            if (样本 < 10) {
                std::printf("  槽 %zu 差异：文件编号 %llu/%llu 父索引 %llu/%llu 类型 %llu/%llu 大小 %llu/%llu\n",
                            ID, static_cast<unsigned long long>(读字段值(行甲, 行宽, 9, 8)),
                            static_cast<unsigned long long>(读字段值(行乙, 行宽, 9, 8)),
                            static_cast<unsigned long long>(读字段值(行甲, 行宽, 5, 4)),
                            static_cast<unsigned long long>(读字段值(行乙, 行宽, 5, 4)),
                            static_cast<unsigned long long>(读字段值(行甲, 行宽, 4, 1)),
                            static_cast<unsigned long long>(读字段值(行乙, 行宽, 4, 1)),
                            static_cast<unsigned long long>(读字段值(行甲, 行宽, 19, 6)),
                            static_cast<unsigned long long>(读字段值(行乙, 行宽, 19, 6)));
                ++样本;
            }
        }
    }

    std::size_t 名字差异 = 0;
    const std::size_t 名字数 = 甲.名字.成员数() < 乙.名字.成员数() ? 甲.名字.成员数() : 乙.名字.成员数();
    for (std::size_t i = 0; i < 名字数; ++i) {
        if (甲.名字.取文本(i) != 乙.名字.取文本(i)) {
            ++名字差异;
        }
    }

    std::printf("差异槽=%zu（含空行差异 %zu） 名字差异=%zu 槽数差=%zd\n", 差异槽, 空行差异, 名字差异,
                static_cast<std::ptrdiff_t>(甲.行总数()) - static_cast<std::ptrdiff_t>(乙.行总数()));

    // 字段完整性抽检：A 的前 5 个有效行（偏移按 10 字段 42 字节表：名索引0/类型4/父5/编号9/评分17/大小19/创建27）
    std::size_t 打印 = 0;
    for (std::size_t ID = 0; ID < 甲.行总数() && 打印 < 5; ++ID) {
        if (ID < 甲.行空.size() && 甲.行空[ID] != 0) {
            continue;
        }
        const std::uint8_t* 行 = 甲.行数据(ID);
        const std::size_t 行宽 = 甲.行宽字节();
        std::printf("样本槽 %zu：名索引=%llu 类型=%llu 父=%llu 编号=%llu 评分=%llu 大小=%llu 创建=%llu\n", ID,
                    static_cast<unsigned long long>(读字段值(行, 行宽, 0, 4)),
                    static_cast<unsigned long long>(读字段值(行, 行宽, 4, 1)),
                    static_cast<unsigned long long>(读字段值(行, 行宽, 5, 4)),
                    static_cast<unsigned long long>(读字段值(行, 行宽, 9, 8)),
                    static_cast<unsigned long long>(读字段值(行, 行宽, 17, 2)),
                    static_cast<unsigned long long>(读字段值(行, 行宽, 19, 6)),
                    static_cast<unsigned long long>(读字段值(行, 行宽, 27, 5)));
        ++打印;
    }

    return (差异槽 == 0 && 名字差异 == 0 && 甲.行总数() == 乙.行总数()) ? 0 : 1;
}
