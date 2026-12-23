// 测试/筛选器测试.cpp
// 文件筛选器配置层回归（Filter.json 属用户可编辑输入）：
//   · 默认配置名称/后缀/类型映射；
//   · 自定义 JSON 的重复类型先到先得、越界/负数/非对象跳过、保留槽（0/255）不收后缀；
//   · 后缀表大小写不敏感、逗号空项/首尾空白裁剪；
//   · 图标键保留（"图标" 与旧 "icon"）、超长截断 512；
//   · 非法/非数组 JSON 回退默认；空数组合法清空；JSON 往返规范化升序；
//   · 并发读（名称/后缀/遍历）与整体重载交替无数据竞争/崩溃。
#include "../筛选器/文件筛选器.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== 筛选器测试 ===\n");
    using 迅捷搜::筛选器::文件筛选器;

    // 1) 默认配置
    {
        文件筛选器 默认;
        断言(默认.取项目名称索引("文档") == 80 &&
                 默认.取项目名称类型("文档") == 80 &&
                 默认.取项目名称索引("不存在") == -1 &&
                 默认.取项目名称类型("不存在") == 0,
             "默认配置：名称 ↔ 类型（未知名称回退全部）");
        断言(默认.取项目名称类型("文件夹") == 255 && 默认.取项目名称类型("目录") == 255 &&
                 默认.取项目名称类型("全部") == 0,
             "默认配置：文件夹/目录=255，全部=0");
        断言(默认.取后缀类型("txt") == 80 && 默认.取后缀类型("TXT") == 80 &&
                 默认.取后缀类型("Jpg") == 96 && 默认.取后缀类型("mp3") == 98 &&
                 默认.取后缀类型("") == 0 && 默认.取后缀类型("没有这个后缀") == 0,
             "默认配置：后缀表大小写不敏感/空与未知返回全部");
        断言(默认.取类型名称(0) == "全部" && 默认.取类型名称(255) == "文件夹" &&
                 默认.取类型名称(200) == "全部",
             "默认配置：类型名称（空槽 255→目录、其余→全部）");
        const std::string 规范化 = 默认.取JSON();
        文件筛选器 往返;
        断言(往返.从JSON(规范化) && 往返.取JSON() == 规范化 &&
                 往返.取后缀类型("docx") == 79,
             "默认配置：JSON 往返一致（按类型升序规范化）");
    }

    // 2) 自定义配置边界
    const std::string 长图标(600, 'x');
    const std::string 自定义 =
        R"JSON([
          "非对象条目跳过",
          {"名称":"甲","类型":200,"后缀":" a , B ,,a ","图标":"插件:demo/dir"},
          {"名称":"重复乙","类型":200,"后缀":"zzz"},
          {"名称":"越界","类型":256,"后缀":"q"},
          {"名称":"负数","类型":-1,"后缀":"q"},
          {"名称":"全部","类型":0,"后缀":"TXT","图标":"内置:全部"},
          {"名称":"文件夹","类型":255,"后缀":"ABC"},
          {"名称":"乙","类型":201},
          {"名称":"旧键","类型":202,"icon":"内置:OLD"},
          {"名称":"长图标","类型":203,"图标":")JSON" +
        长图标 + R"JSON("}
        ])JSON";
    {
        文件筛选器 自;
        断言(自.从JSON(自定义), "自定义 JSON 解析成功");
        断言(自.取项目名称索引("甲") == 200 && 自.取项目名称索引("重复乙") == -1 &&
                 自.取项目名称索引("越界") == -1 && 自.取项目名称索引("负数") == -1,
             "自定义：重复类型先到先得，越界/负数/非对象条目跳过");
        断言(自.取后缀类型("A") == 200 && 自.取后缀类型("b") == 200 &&
                 自.取后缀类型("ZZZ") == 0 && 自.取后缀类型("TXT") == 0 &&
                 自.取后缀类型("ABC") == 0,
             "自定义：后缀裁剪空白/大小写不敏感/重复后缀先到先得，保留槽 0/255 不收后缀");
        断言(自.取项目名称类型("文件夹") == 255 && 自.取类型名称(0) == "全部" &&
                 自.取类型名称(255) == "文件夹",
             "自定义：保留槽名称回显正常");
        const std::string 自JSON = 自.取JSON();
        断言(自JSON.find("\"图标\":\"插件:demo/dir\"") != std::string::npos &&
                 自JSON.find("\"图标\":\"内置:OLD\"") != std::string::npos,
             "自定义：图标键保留，旧 icon 键兼容读取");
        断言(自JSON.find(长图标) == std::string::npos &&
                 自JSON.find("\"图标\":\"" + std::string(512, 'x') + "\"") != std::string::npos,
             "自定义：超长图标截断到 512");
        const std::size_t 位200 = 自JSON.find("\"类型\":200,");
        const std::size_t 位201 = 自JSON.find("\"类型\":201,");
        const std::size_t 位202 = 自JSON.find("\"类型\":202,");
        const std::size_t 位203 = 自JSON.find("\"类型\":203,");
        断言(位200 != std::string::npos && 位201 != std::string::npos &&
                 位202 != std::string::npos && 位203 != std::string::npos &&
                 位200 < 位201 && 位201 < 位202 && 位202 < 位203,
             "自定义：取JSON 按类型字节升序输出（空槽跳过）");
    }

    // 3) 非法/空配置
    {
        文件筛选器 回退;
        断言(回退.从JSON("not-json") && 回退.取后缀类型("txt") == 80,
             "非法 JSON 回退默认配置");
        断言(回退.从JSON("{\"x\":1}") && 回退.取后缀类型("txt") == 80,
             "非数组 JSON 回退默认配置");
        断言(回退.从JSON("[]") && 回退.取项目名称索引("文档") == -1 &&
                 回退.取后缀类型("txt") == 0,
             "空数组合法清空全部类型（不静默回退默认）");
        断言(回退.从JSON(文件筛选器::默认JSON()) && 回退.取后缀类型("txt") == 80,
             "重新载入默认 JSON 恢复正常");
    }

    // 4) 并发读写：一个写线程反复整体重载，两个读线程同时查后缀/名称/遍历类型
    {
        文件筛选器 并发;
        std::atomic<int> 失败{0};
        std::atomic<bool> 写完{false};
        std::thread 写线程([&] {
            for (int i = 0; i < 300; ++i) {
                const bool 默认 = (i % 2) == 0;
                if (!并发.从JSON(默认 ? 文件筛选器::默认JSON() : 自定义)) {
                    失败.fetch_add(1, std::memory_order_relaxed);
                }
            }
            写完.store(true, std::memory_order_release);
        });
        std::thread 读后缀([&] {
            while (!写完.load(std::memory_order_acquire)) {
                const std::uint8_t 类型 = 并发.取后缀类型("txt");
                if (类型 != 0 && 类型 != 80) 失败.fetch_add(1, std::memory_order_relaxed);
            }
        });
        std::thread 读名称([&] {
            while (!写完.load(std::memory_order_acquire)) {
                const std::uint8_t 类型 = 并发.取项目名称类型("文档");
                if (类型 != 0 && 类型 != 80) 失败.fetch_add(1, std::memory_order_relaxed);
                std::size_t 个数 = 0;
                并发.遍历类型([&](const 迅捷搜::筛选器::类型成员&) { ++个数;  });
                if (个数 == 0) 失败.fetch_add(1, std::memory_order_relaxed);
            }
        });
        写线程.join();
        读后缀.join();
        读名称.join();
        断言(失败.load() == 0, "并发读写：重载与读取交替无错误/无死锁");
    }

    // 5) 修订号单调性 + 类型名称表快照一致性（行缓存依赖这两个契约）
    {
        文件筛选器 快照;
        const std::uint64_t 初版 = 快照.修订号();
        auto 生成版本 = [](const std::string& 前缀) {
            std::string JSON = "[";
            for (int 类型 = 1; 类型 < 255; ++类型) {
                if (类型 > 1) JSON.push_back(',');
                JSON += "{\"名称\":\"";
                JSON += 前缀;
                JSON += std::to_string(类型);
                JSON += "\",\"类型\":";
                JSON += std::to_string(类型);
                JSON += "}";
            }
            JSON.push_back(']');
            return JSON;
        };
        const std::string 甲配置 = 生成版本("甲");
        const std::string 乙配置 = 生成版本("乙");
        快照.从JSON(甲配置);
        const std::uint64_t 甲修订 = 快照.修订号();
        快照.从JSON(乙配置);
        const std::uint64_t 乙修订 = 快照.修订号();
        断言(初版 < 甲修订 && 甲修订 < 乙修订, "修订号：每次整体重载后严格递增");

        std::array<std::string, 文件筛选器::类型数> 表{};
        快照.复制类型名称表(表);
        bool 快照完整 = true;
        for (int 类型 = 1; 类型 < 255; ++类型) {
            if (表[static_cast<std::size_t>(类型)] != "乙" + std::to_string(类型)) {
                快照完整 = false;
            }
        }
        断言(快照完整, "复制类型名称表：稳定状态下 254 个自定义类型名整体一致");

        文件筛选器 空;
        空.从JSON("[]");
        空.复制类型名称表(表);
        断言(表[0] == "全部" && 表[200] == "全部" && 表[255] == "目录",
             "复制类型名称表：空配置回退名称与取类型名称一致");

        // 一个写线程交替切换两代全类型配置；读线程每次复制整张表，
        // 必须看到完整的一代，不能混入上一代的任何类型名称。
        std::atomic<bool> 写完{false};
        std::atomic<int> 混代次数{0};
        std::atomic<int> 读者就绪{0};
        std::thread 写快照([&] {
            while (读者就绪.load(std::memory_order_acquire) < 2) {
                std::this_thread::yield();
            }
            for (int i = 0; i < 240; ++i) {
                const bool 是甲 = (i % 2) == 0;
                if (!快照.从JSON(是甲 ? 甲配置 : 乙配置)) {
                    混代次数.fetch_add(1, std::memory_order_relaxed);
                }
            }
            写完.store(true, std::memory_order_release);
        });
        std::thread 读快照([&] {
            读者就绪.fetch_add(1, std::memory_order_release);
            while (!写完.load(std::memory_order_acquire)) {
                std::array<std::string, 文件筛选器::类型数> 副本{};
                快照.复制类型名称表(副本);
                const bool 甲代 = 副本[1].rfind("甲", 0) == 0;
                for (int 类型 = 1; 类型 < 255; ++类型) {
                    const std::string 期望 =
                        std::string(甲代 ? "甲" : "乙") + std::to_string(类型);
                    if (副本[static_cast<std::size_t>(类型)] != 期望) {
                        混代次数.fetch_add(1, std::memory_order_relaxed);
                        break;
                    }
                }
            }
        });
        std::thread 读热修订([&] {
            读者就绪.fetch_add(1, std::memory_order_release);
            std::uint64_t 上次 = 快照.修订号();
            while (!写完.load(std::memory_order_acquire)) {
                const std::uint64_t 当前 = 快照.修订号();
                if (当前 < 上次) 混代次数.fetch_add(1, std::memory_order_relaxed);
                上次 = 当前;
                const std::string 名 = 快照.取类型名称(80);
                if (名 != "甲80" && 名 != "乙80") {
                    混代次数.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
        写快照.join();
        读快照.join();
        读热修订.join();
        断言(混代次数.load() == 0,
             "并发快照：复制类型名称表不混代、修订号不回退、单类型读取合法");
    }

    std::printf("=== 筛选器测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}