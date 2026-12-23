// 测试/文件读取与摘要测试.cpp
// 覆盖 平台/平台.h 的文件内容读取族：取文件大小 / 读取文件内容（上限、二进制、取消、清空目标）
//       与 计算文件MD5（流式大文件、空文件、目录/缺失/取消失败清空摘要）
#include "../平台/平台.h"
#include "../工具/摘要.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char *说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

std::string 转UTF8(const std::filesystem::path &路径) {
    const std::u8string 宽 = 路径.u8string();
    return std::string(宽.begin(), 宽.end());
}

void 写文件(const std::filesystem::path &路径, std::string_view 内容) {
    std::ofstream 流(路径, std::ios::binary | std::ios::trunc);
    流.write(内容.data(), static_cast<std::streamsize>(内容.size()));
    流.close();
}

struct 临时目录守卫 {
    std::filesystem::path 路径;
    ~临时目录守卫() {
        std::error_code 错误;
        std::filesystem::remove_all(路径, 错误);
    }
};

}  // namespace

int main() {
    namespace fs = std::filesystem;
    namespace 平台 = 迅捷搜::平台;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    const auto 时间 = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path 根 = fs::temp_directory_path() /
                        ("xjs_file_io_test_" + std::to_string(static_cast<long long>(时间)));
    fs::create_directories(根);
    临时目录守卫 清理{根};

    const fs::path 空文件 = 根 / "empty.bin";
    const fs::path 小文件 = 根 / "small.bin";
    const fs::path 中文文件 = 根 / fs::path(u8"中文 文件.txt");
    const fs::path abc文件 = 根 / "abc.txt";
    const fs::path 子目录 = 根 / "sub";
    const fs::path 大文件 = 根 / "big.bin";
    const fs::path 缺失文件 = 根 / "missing.bin";

    std::string 小内容("A\0B", 3);
    小内容 += "中文";
    写文件(空文件, "");
    写文件(小文件, 小内容);
    写文件(中文文件, "中文文件内容");
    写文件(abc文件, "abc");
    fs::create_directories(子目录);

    std::string 大内容;
    大内容.resize(static_cast<std::size_t>(2.5 * 1024 * 1024));
    for (std::size_t i = 0; i < 大内容.size(); ++i) {
        大内容[i] = static_cast<char>((i * 37 + 11) & 0xFF);
    }
    写文件(大文件, 大内容);

    // ---- 路径转 UTF-8 ----
    const std::string 小路径 = 转UTF8(小文件);
    const std::string 空路径 = 转UTF8(空文件);
    const std::string 中文路径 = 转UTF8(中文文件);
    const std::string 子目录路径 = 转UTF8(子目录);
    const std::string 大路径 = 转UTF8(大文件);
    const std::string 缺失路径 = 转UTF8(缺失文件);

    // ---- 取文件大小 ----
    std::size_t 大小 = 777;
    断言(平台::取文件大小(小路径, 大小) && 大小 == 小内容.size(), "小文件大小正确");
    断言(平台::取文件大小(空路径, 大小) && 大小 == 0, "空文件大小 0");
    断言(平台::取文件大小(中文路径, 大小) && 大小 == std::string("中文文件内容").size(),
         "中文路径文件大小正确");
    断言(平台::取文件大小(大路径, 大小) && 大小 == 大内容.size(), "大文件大小正确");
    断言(!平台::取文件大小(子目录路径, 大小), "目录不算可读文件");
    断言(!平台::取文件大小(缺失路径, 大小), "缺失文件取大小失败");

    // ---- 读取文件内容：成功路径 ----
    std::string 目标 = "旧内容";
    断言(平台::读取文件内容(小路径, 小内容.size(), 目标) && 目标 == 小内容,
         "按精确上限读取二进制小文件（含 NUL/中文）");
    断言(平台::读取文件内容(小路径, 1024, 目标, [] { return false; }), "取消回调返回 false 正常读完");
    目标 = "旧内容";
    断言(平台::读取文件内容(空路径, 0, 目标) && 目标.empty(), "空文件上限 0 读取成功");

    目标.clear();
    断言(平台::读取文件内容(中文路径, 1024, 目标) && 目标 == "中文文件内容", "UTF-8 中文路径读取成功");

    目标.clear();
    断言(平台::读取文件内容(大路径, 大内容.size(), 目标) && 目标 == 大内容,
         "大文件按精确上限整份读取一致");

    // ---- 读取失败：目标的清空与上限/取消语义 ----
    目标 = "旧内容";
    断言(!平台::读取文件内容(小路径, 小内容.size() - 1, 目标), "超过最大字节时不读取");
    断言(目标.empty(), "超限失败清空目标");

    目标 = "旧内容";
    断言(!平台::读取文件内容(中文路径, 3, 目标), "文件大小大于上限时拒绝");
    断言(目标.empty(), "上限不足失败清空目标");

    目标 = "旧内容";
    断言(!平台::读取文件内容(缺失路径, 1024, 目标), "缺失文件读取失败");
    断言(目标.empty(), "缺失文件失败清空目标");

    目标 = "旧内容";
    断言(!平台::读取文件内容(子目录路径, 1024, 目标), "目录读取失败");
    断言(目标.empty(), "目录失败清空目标");

    目标 = "旧内容";
    断言(!平台::读取文件内容(小路径, 1024, 目标, [] { return true; }), "取消回调 true 读取失败");
    断言(目标.empty(), "取消后目标清空");

    目标 = "旧内容";
    int 取消检查次数 = 0;
    断言(!平台::读取文件内容(大路径, 大内容.size(), 目标, [&] {
        ++取消检查次数;
        return 取消检查次数 >= 2;  // 首块读完后的下一轮取消
    }),
         "大文件读至中途取消失败");
    断言(取消检查次数 >= 2, "大文件读取跨块检查取消回调");
    断言(目标.empty(), "中途取消后目标清空");

    // ---- 计算文件MD5 ----
    std::string 摘要 = "旧摘要";
    断言(平台::计算文件MD5(转UTF8(abc文件), 摘要), "abc 文件 MD5 计算成功");
    断言(摘要 == "900150983CD24FB0D6963F7D28E17F72", "abc 文件 MD5 标准值");

    摘要 = "旧摘要";
    断言(平台::计算文件MD5(空路径, 摘要), "空文件 MD5 计算成功");
    断言(摘要 == "D41D8CD98F00B204E9800998ECF8427E", "空文件 MD5 标准值");

    摘要.clear();
    断言(平台::计算文件MD5(大路径, 摘要), "2.5MB 大文件流式 MD5 成功");
    断言(摘要 == 迅捷搜::工具::计算MD5大写(大内容), "大文件流式 MD5 与内存一次计算一致");

    摘要 = "旧摘要";
    断言(!平台::计算文件MD5(缺失路径, 摘要) && 摘要.empty(), "缺失文件 MD5 失败并清空摘要");
    摘要 = "旧摘要";
    断言(!平台::计算文件MD5(子目录路径, 摘要) && 摘要.empty(), "目录 MD5 失败并清空摘要");
    摘要 = "旧摘要";
    断言(!平台::计算文件MD5(大路径, 摘要, [] { return true; }) && 摘要.empty(),
         "MD5 取消失败并清空摘要");

    std::printf("=== 文件读取与摘要测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}