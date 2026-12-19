// 引擎审查复现测试（2026-12-07，第二版：修复后转绿）
// 每一项都是「可复现 + 不依赖外部数据」的用例；修复前它们以异常输出证明缺陷，
// 修复后应当全部通过（返回码 0）。
//   R1 字段表列数上限：第 12 列必须被显式拒绝（原来写行静默丢列），11 列读写往返无损；
//   R2 SUM/AVG int64 溢出：必须报 SQL 错误（原来回绕成负数）；
//   R3 多重搜索通配符阶段：匹配目标=主文件名 必须真的按主文件名切片（原来恒按完整文件名）；
//   R4 Linux inotify 递归深度：70 层目录内建文件必须收到事件（原来深度硬上限 64 静默漏）；
//   R5 Linux 创建时间：chmod 不得改变创建时间（原来读 st_ctim）。
// 编译：cmake --build build/windows-x64 --config Release --target xjs_audit_repro
// 运行：build\windows-x64\测试\Release\xjs_audit_repro.exe
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "../SQL/SQL输出.h"
#include "../查询/SQL执行.h"
#include "../查询/多重搜索执行.h"
#include "../查询/文件名搜索.h"
#include "../查询/搜索参数.h"
#include "../结果/搜索结果集.h"
#include "../存储/数据库内存.h"
#include "../存储/字段表.h"
#include "../存储/名字池.h"
#include "../存储/行编码.h"
#include "../平台/平台.h"
#include "../平台/线程池.h"

using namespace 迅捷搜;
using namespace 迅捷搜::查询;

namespace {

int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    if (!条件) {
        std::printf("[失败] %s\n", 说明);
        ++g_失败;
    }
}

// ── R1：列数上限（4 必建 + 7 可选 = 11）与读写往返 ───────────────────────
void 测试列数上限() {
    std::printf("\n=== R1 字段表列数上限 ===\n");
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件编号", 存储::字段数据类型::长整数, 8);
    for (int i = 0; i < 7; ++i) {
        断言(表.添加("可选" + std::to_string(i), 存储::字段数据类型::整数, 4),
             "前 7 个可选列应可添加");
    }
    std::printf("[R1] 字段数=%zu 行宽=%u 上限=%u\n", 表.字段数(), 表.行宽(),
                存储::最大字段数);
    断言(表.字段数() == 11, "4 必建 + 7 可选 = 11 列");
    断言(表.校验核心字段(nullptr), "11 列字段表应通过核心字段校验");
    断言(表.校验字段数(nullptr), "11 列应在列数上限内");

    // 第 12 列（可选第 8 个）必须被拒绝，而不是「加进去然后写行静默丢列」。
    const bool 第12列 = 表.添加("可选7", 存储::字段数据类型::整数, 4);
    std::printf("[R1] 添加第 12 列=%d（期望 0=拒绝）\n", 第12列 ? 1 : 0);
    断言(!第12列, "第 12 列必须被字段表拒绝（可选掩码只有 7 位）");
    断言(表.字段数() == 11, "被拒绝的列不得进表");

    // 11 列读写往返：7 个可选位全在，7 个可选列值全部读回。
    存储::行编码器 编码(表);
    存储::行解码器 解码(表);
    断言(编码.有效() && 解码.有效(), "行编解码器有效");
    if (!编码.有效() || !解码.有效()) return;

    std::vector<std::uint8_t> 行(表.行宽(), 0);
    存储::写行字段(行.data(), 表.取偏移("文件名索引"), 4, 1);
    存储::写行字段(行.data(), 表.取偏移("文件类型"), 1, 1);
    存储::写行字段(行.data(), 表.取偏移("父索引"), 4, 0);
    存储::写行字段(行.data(), 表.取偏移("文件编号"), 8, 1);
    for (int i = 0; i < 7; ++i) {
        存储::写行字段(行.data(), 表.取偏移("可选" + std::to_string(i)), 4, 1000 + i);
    }
    std::vector<std::uint8_t> 字节;
    断言(编码.写行(字节, 行.data(), 0x7F, false), "写行成功");
    std::vector<std::uint8_t> 读回(表.行宽(), 0);
    std::uint8_t 掩码 = 0;
    std::size_t 消费 = 0;
    bool 空行 = false;
    断言(解码.读行(字节.data(), 字节.size(), 消费, 读回.data(), 掩码, 空行), "读行成功");
    const 存储::字段 *末列 = 表.取("可选6");
    const std::int64_t 末列值 = 末列 != nullptr ? 存储::读行字段(读回.data(), 末列->偏移, 末列->长度) : -1;
    std::printf("[R1] 写行字节=%zu 读回掩码=0x%02X 末列=%lld（期望 0x7F / 1006）\n", 字节.size(),
                掩码, static_cast<long long>(末列值));
    断言(掩码 == 0x7F, "7 个可选位应全部保留");
    断言(末列值 == 1006, "第 11 列应读回 1006");

    // 加载侧：12 列的落盘段必须拒载并给原因（不能加载后再静默丢列）。
    std::vector<std::uint8_t> 十二列段;
    auto 追加4 = [&十二列段](std::uint32_t 值) {
        for (int i = 0; i < 4; ++i) {
            十二列段.push_back(static_cast<std::uint8_t>((值 >> (8 * i)) & 0xFFu));
        }
    };
    auto 追加2 = [&十二列段](std::uint16_t 值) {
        十二列段.push_back(static_cast<std::uint8_t>(值 & 0xFFu));
        十二列段.push_back(static_cast<std::uint8_t>((值 >> 8) & 0xFFu));
    };
    追加4(12);
    for (int i = 0; i < 12; ++i) {
        const std::string 名称 = "列" + std::to_string(i);
        十二列段.push_back(static_cast<std::uint8_t>(存储::字段数据类型::整数));
        追加2(static_cast<std::uint16_t>(名称.size()));
        十二列段.insert(十二列段.end(), 名称.begin(), 名称.end());
        追加4(4);
    }
    存储::字段表 加载表;
    std::size_t 加载消费 = 0;
    std::string 原因;
    const bool 加载成功 = 加载表.反序列化(十二列段, 加载消费, &原因);
    std::printf("[R1] 加载 12 列段=%d 原因=%s\n", 加载成功 ? 1 : 0, 原因.c_str());
    断言(!加载成功, "12 列的字段表段必须拒载");
    断言(原因.find("上限") != std::string::npos, "拒载原因应说明列数上限");
}

// ── R2：SUM 溢出必须报错 ────────────────────────────────────────────────
struct 执行结果 {
    bool 成功 = false;
    std::size_t 行数 = 0;
    std::vector<std::int64_t> 整数列;
    std::string 错误;
};

执行结果 执行SQL(存储::数据库内存 &内存, 存储::名字池 &名字,
                 const std::vector<std::int32_t> &候选, const std::string &SQL文本) {
    执行结果 出;
    搜索设置 设置;
    SQL执行环境 环境;
    环境.库 = &内存;
    环境.名字池 = &名字;
    并行搜索参数 参数;
    初始化输入 装配输入;
    装配输入.搜索内容 = SQL文本;
    装配输入.设置 = &设置;
    装配输入.指定类型 = 搜索类型::SQL语句;
    if (!参数.初始化(装配输入, 出.错误)) return 出;
    std::vector<std::int32_t> 返回;
    SQL::SQL输出列表 输出;
    出.成功 = 查询SQL语句(参数, 环境, 候选, 返回, 输出, 出.错误);
    if (!出.成功) return 出;
    if (!输出.字段值数组.empty()) {
        const auto &列 = 输出.字段值数组[0];
        出.行数 = 列.size();
        for (const auto &项 : 列) {
            if (const auto *整数 = std::get_if<std::int64_t>(&项)) {
                出.整数列.push_back(*整数);
            }
        }
    }
    if (出.整数列.empty() && !输出.分组数组.empty()) {
        for (const auto &组 : 输出.分组数组) 出.整数列.push_back(组.求和值);
    }
    return 出;
}

void 测试SUM溢出报错() {
    std::printf("\n=== R2 SUM 整数和溢出 ===\n");
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件编号", 存储::字段数据类型::长整数, 8);
    表.添加("文件大小", 存储::字段数据类型::整数, 6);
    存储::数据库内存 内存(表);
    内存.预建区块(32769);
    存储::名字池 名字;
    名字.新建("root");
    名字.新建("x.bin");
    std::vector<std::int32_t> 候选;
    候选.reserve(32769);
    constexpr std::int64_t 单值 = 281474976710655ll;  // 2^48-1，6 字节字段可存的最大值
    for (int i = 0; i < 32769; ++i) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, 1);
        内存.写字段(ID, "文件大小", 单值);
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    const 执行结果 出 = 执行SQL(内存, 名字, 候选, "SELECT SUM(Size) FROM alltable");
    std::printf("[R2] 执行成功=%d 错误=%s\n", 出.成功 ? 1 : 0, 出.错误.c_str());
    断言(!出.成功, "SUM 溢出必须让查询失败（不得返回回绕/饱和值）");
    断言(出.错误.find("溢出") != std::string::npos, "错误信息应说明溢出");

    // 不溢出的正常 SUM 仍必须正确（回归护栏）。
    存储::数据库内存 小库(表);
    小库.预建区块(3);
    std::vector<std::int32_t> 小候选;
    for (int i = 0; i < 3; ++i) {
        const std::int32_t ID = 小库.分配ID();
        小库.置文件名索引(ID, 1);
        小库.写字段(ID, "文件大小", 100);
        小库.写字段(ID, "父索引", -1);
        小候选.push_back(ID);
    }
    const 执行结果 正常 = 执行SQL(小库, 名字, 小候选, "SELECT SUM(Size) FROM alltable");
    std::printf("[R2] 正常 SUM 成功=%d 值=%lld（期望 300）\n", 正常.成功 ? 1 : 0,
                正常.整数列.empty() ? -1LL : static_cast<long long>(正常.整数列[0]));
    断言(正常.成功, "不溢出的 SUM 必须成功");
    断言(!正常.整数列.empty() && 正常.整数列[0] == 300, "不溢出的 SUM 必须等于 300");
}

// ── R3：多重搜索通配符阶段的 匹配目标 ───────────────────────────────────
void 测试多重搜索匹配目标() {
    std::printf("\n=== R3 多重搜索通配符目标 ===\n");
    存储::字段表 表;
    表.添加("文件名索引", 存储::字段数据类型::整数, 4);
    表.添加("文件类型", 存储::字段数据类型::字节, 1);
    表.添加("父索引", 存储::字段数据类型::整数, 4);
    表.添加("文件编号", 存储::字段数据类型::长整数, 8);
    存储::数据库内存 内存(表);
    内存.预建区块(4);
    存储::名字池 名字;
    const std::int32_t 根槽 = 名字.新建("root");
    const std::int32_t 文本槽 = 名字.新建("abc.txt");
    const std::int32_t 文档槽 = 名字.新建("readme.md");
    std::vector<std::int32_t> 候选;
    for (const std::int32_t 槽 : {文本槽, 文档槽}) {
        const std::int32_t ID = 内存.分配ID();
        内存.置文件名索引(ID, 槽);
        内存.写字段(ID, "父索引", -1);
        候选.push_back(ID);
    }
    (void)根槽;

    struct 顺序行源 : 存储::默认排序行源 {
        const 存储::数据库内存 *库;
        explicit 顺序行源(const 存储::数据库内存 *k) : 库(k) {}
        std::size_t 槽数() const override { return 库->槽数(); }
        bool 行有效(std::int32_t ID) const override {
            return ID >= 0 && 库->取有效行地址(ID) != nullptr;
        }
        bool 有评分字段() const override { return false; }
        std::int32_t 取评分(std::int32_t) const override { return 0; }
        bool 是目录(std::int32_t) const override { return false; }
        std::int64_t 文件名排序序号(std::int32_t ID) const override { return ID; }
    } 顺序源(&内存);
    存储::默认查询顺序 默认对象(&顺序源);
    默认对象.取数组();  // 测试显式构建分段

    auto 跑 = [&](const std::string &JSON) -> std::size_t {
        平台::线程池 工作池;
        平台::任务组 组;
        工作池.启动();
        结果::搜索结果集 结果集;
        多重搜索环境 环境;
        环境.库 = &内存;
        环境.名字池 = &名字;
        环境.默认查询序对象 = &默认对象;
        搜索设置 设置;
        环境.设置 = &设置;
        环境.结果 = &结果集;
        环境.池 = &工作池;
        环境.组 = &组;
        环境.线程数 = 1;
        // 宿主流程：先写内容拿到本次搜索指纹，再发起搜索（指纹不一致时结果集按"任务已丢弃"处理）
        const std::int32_t 指纹 = 结果集.m_用户输入.写内容(JSON, 搜索类型::多重搜索, "");
        断言(指纹 > 0, "写内容应返回有效搜索指纹");
        const bool 完成 = 多重搜索函数(环境, JSON, 指纹);
        const std::size_t 数量 = 结果集.取结果数量();
        std::printf("[R3] JSON=%s 完成=%d 结果数=%zu\n", JSON.c_str(), 完成 ? 1 : 0, 数量);
        断言(完成, "多重搜索应正常完成");
        return 数量;
    };

    // 底层直调护栏：确认这批行/名字在 文件名搜索 层确实可命中（排除用例自身搭错）。
    {
        平台::线程池 工作池;
        平台::任务组 组;
        工作池.启动();
        文件名搜索参数 参;
        参.模式 = "*.txt";
        参.目标 = 匹配目标类型::完整文件名;
        std::vector<std::int32_t> 返回;
        const std::size_t 命中 = 文件名搜索(内存, 名字, 工作池, 组, 候选, 返回, 参);
        std::printf("[R3] 底层直调 *.txt/完整文件名 命中=%zu（期望 1）\n", 命中);
        断言(命中 == 1, "底层 文件名搜索 应命中 abc.txt");
    }

    // 声明 主文件名：*.txt 对主文件名 "abc" 不应命中 → 0 条。
    const std::size_t 主文件名结果 = 跑(
        R"([{"搜索模式":"通配符","搜索词":"*.txt","匹配目标":"主文件名"}])");
    断言(主文件名结果 == 0, "匹配目标=主文件名 时 *.txt 不应命中 abc.txt（主文件名 abc）");

    // 声明 完整文件名：*.txt 应命中 abc.txt → 1 条（回归护栏）。
    const std::size_t 完整文件名结果 = 跑(
        R"([{"搜索模式":"通配符","搜索词":"*.txt","匹配目标":"完整文件名"}])");
    断言(完整文件名结果 == 1, "匹配目标=完整文件名 时 *.txt 应命中 abc.txt");

    // 声明 扩展名：txt 应命中 abc.txt → 1 条。
    const std::size_t 扩展名结果 = 跑(
        R"([{"搜索模式":"通配符","搜索词":"txt","匹配目标":"扩展名"}])");
    断言(扩展名结果 == 1, "匹配目标=扩展名 时 txt 应命中 abc.txt");
}

#if !defined(_WIN32)
// R4：Linux/macOS 递归监视必须覆盖深层目录（原来深度硬上限 64）。
void 测试递归监视深度() {
    namespace fs = std::filesystem;
    const fs::path 根 = fs::temp_directory_path() / "xjs_r4_deep";
    fs::remove_all(根);

    fs::path 深 = 根;
    for (int 层 = 1; 层 <= 70; ++层) {
        深 /= ("L" + std::to_string(层));
    }
    fs::create_directories(深);

    std::atomic<int> 末层事件{0};
    std::atomic<int> 任意事件{0};
    auto 监视 = 平台::创建变更监听器();
    断言(监视 != nullptr, "创建变更监听器失败");
    if (监视 == nullptr) return;
    std::string 错误;
    const bool 启动 = 监视->启动路径(根.string(), {}, [&](const 平台::变更事件 &事件) {
        ++任意事件;
        if (事件.名称.rfind(深.string(), 0) == 0) {
            ++末层事件;
        }
        return true;
    }, &错误);
    std::printf("[R4] 启动=%d 错误=%s\n", 启动 ? 1 : 0, 错误.c_str());
    断言(启动, "递归监视启动失败");

    const fs::path 末层文件 = 深 / "deep.txt";
    { std::ofstream 流(末层文件); 流 << "x"; }
    for (int 等 = 0; 等 < 40 && 末层事件.load() == 0; ++等) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::printf("[R4] 第70层创建文件，收到事件=%d（期望 >=1），任意事件=%d\n",
                末层事件.load(), 任意事件.load());
    断言(末层事件.load() > 0, "第 70 层目录变化必须派发事件");
    监视->停止();
    fs::remove_all(根);
}

// R5：chmod 不得改变创建时间（Linux 用 statx btime；不支持时恒 0）。
void 测试Linux创建时间稳定() {
    namespace fs = std::filesystem;
    const fs::path 文件 = fs::temp_directory_path() / "xjs_r5_ctime.txt";
    { std::ofstream 流(文件); 流 << "x"; }

    平台::基础文件信息 前;
    平台::基础文件信息 后;
    断言(平台::读取基础文件信息(文件.string(), 前), "读取 chmod 前信息");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ::chmod(文件.string().c_str(), 0600);
    断言(平台::读取基础文件信息(文件.string(), 后), "读取 chmod 后信息");

    std::printf("[R5] chmod 前创建时间=%lld 后=%lld（应不变）\n",
                static_cast<long long>(前.创建时间), static_cast<long long>(后.创建时间));
    断言(前.创建时间 == 后.创建时间, "chmod 不应改变文件创建时间");
    fs::remove(文件);
}
#endif

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // 崩溃时不丢已打印的行
    std::printf("=== 引擎审查复现测试 ===\n");
    测试列数上限();
    测试SUM溢出报错();
    测试多重搜索匹配目标();
#if !defined(_WIN32)
    测试递归监视深度();
    测试Linux创建时间稳定();
#endif
    std::printf(g_失败 == 0 ? "\n全部通过\n" : "\n失败 %d 项\n", g_失败);
    return g_失败 == 0 ? 0 : 1;
}
