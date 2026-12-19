// 测试/tools/USN冒烟.cpp
// 真盘 USN journal 读取冒烟（需管理员）：打开卷 → 查询 journal → 连续读若干批 → 解析首条记录。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "USN监听_Windows.h"
#include "USN记录.h"

int wmain(int argc, wchar_t** argv) {
    char 盘符 = 'E';
    if (argc > 1 && argv[1] != nullptr && argv[1][0] != L'\0') {
        盘符 = static_cast<char>(argv[1][0]);
    }

    迅捷搜::平台::Windows::USN监听 监听;
    if (!监听.打开(盘符)) {
        std::printf("[失败] 打开 \\\\.\\%c: 失败（需管理员）\n", 盘符);
        return 2;
    }
    std::printf("[打开] %c:\n", 盘符);
    std::printf("  会话=%lld 起点=%lld 终点=%lld 被重建=%d\n",
                static_cast<long long>(监听.取会话编号()), static_cast<long long>(监听.取起点编号()),
                static_cast<long long>(监听.取终点编号()),
                static_cast<int>(监听.USN是否被重建(监听.取会话编号())));

    std::vector<std::uint8_t> 缓冲(迅捷搜::平台::Windows::USN监听::建议缓冲字节());
    std::int64_t 起点 = 0;
    std::uint64_t 总记录 = 0;
    std::uint32_t 批数 = 0;
    for (; 批数 < 5; ++批数) {
        const auto 结果 = 监听.读一批(起点, 缓冲);
        if (!结果.成功) {
            std::printf("[批 %u] 失败 错误码=%u\n", 批数, 结果.错误码);
            break;
        }
        std::printf("[批 %u] 空闲=%d 字节=%zu 记录=%u 下一=%lld\n", 批数, static_cast<int>(结果.空闲),
                   结果.有效字节, 结果.记录数, static_cast<long long>(结果.下一编号));
        总记录 += 结果.记录数;
        if (结果.空闲) {
            break;
        }
        起点 = 结果.下一编号;

        // 解析本批首条记录（缓冲 +8 起）
        if (结果.有效字节 > 8) {
            迅捷搜::同步::USN记录 记录;
            std::size_t 消耗 = 0;
            if (迅捷搜::同步::解析USN记录(缓冲.data() + 8, 结果.有效字节 - 8, 记录, 消耗)) {
                std::printf("  首条: 编号=%lld 父=%lld 名=[%s] 原因=0x%08X 类型=%u\n",
                            static_cast<long long>(记录.文件编号),
                            static_cast<long long>(记录.父目录编号), 记录.文件名.c_str(),
                           记录.原因,
                           static_cast<unsigned>(迅捷搜::同步::原因转变化类型(记录.原因)));
            } else {
                std::printf("  首条: 解析失败（消耗=%zu）\n", 消耗);
            }
        }
    }
    std::printf("[结果] 批数=%u 记录总数=%llu\n", 批数, static_cast<unsigned long long>(总记录));
    return 0;
}
