// 引擎/根指纹记录.cpp
// 附加数据["根目录指纹"]（值类型=子表，键=规范根路径，值=36 位小写 GUID）持久化读写。
// 选附加数据而不选盘符数组/数据表列的原因：
//   1) 盘符数组会被“自动恢复同步”当作监听清单遍历，往里塞纯扫描根会误挂监视；
//   2) 不改数据表 30B 行宽与字段表布局，也不依赖根行文件编号（MFT 根编号固定、路径根编号会变）；
//   3) 附加数据随数据库 Save/Load 原样落盘恢复，且 xjs_db_Clear 已统一清空附加数据。
#include "根指纹记录.h"

#include "../xunjieso.h"
#include "../引擎/引擎对象.h"
#include "../平台/平台.h"
#include "../存储/属性表.h"

#include <chrono>
#include <cctype>
#include <cstdint>
#include <functional>
#include <mutex>
#include <random>
#include <string_view>
#include <thread>
#include <utility>

namespace 迅捷搜::引擎 {

namespace {

constexpr char k根指纹表名[] = "根目录指纹";

迅捷搜::存储::值 造文本值(std::string_view 文本) {
    迅捷搜::存储::值 值;
    值.种类 = 迅捷搜::存储::值类型::文本;
    值.文本值.assign(文本);
    return 值;
}

// RFC 4122 第 4 版随机 UUID（纯 C++ 实现，零平台宏）：xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx
std::string 生成GUID() {
    static thread_local std::mt19937_64 发生器([] {
        std::random_device 随机源;
        std::seed_seq 种子{
            随机源(), 随机源(), 随机源(), 随机源(),
            static_cast<unsigned int>(
                std::chrono::steady_clock::now().time_since_epoch().count()),
            static_cast<unsigned int>(std::hash<std::thread::id>{}(std::this_thread::get_id()))};
        return std::mt19937_64(种子);
    }());
    std::uniform_int_distribution<unsigned int> 字节分布(0, 255);
    std::uint8_t 字节[16];
    for (auto& 位 : 字节) {
        位 = static_cast<std::uint8_t>(字节分布(发生器));
    }
    字节[6] = static_cast<std::uint8_t>((字节[6] & 0x0Fu) | 0x40u);  // version = 4
    字节[8] = static_cast<std::uint8_t>((字节[8] & 0x3Fu) | 0x80u);  // variant = 10xx

    static constexpr char k十六进制[] = "0123456789abcdef";
    std::string 文本;
    文本.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) 文本.push_back('-');
        文本.push_back(k十六进制[字节[i] >> 4]);
        文本.push_back(k十六进制[字节[i] & 0x0Fu]);
    }
    return 文本;
}

}  // namespace

std::string 根指纹规范键(const std::string& 根路径文本) {
    if (根路径文本.empty()) return {};
    std::string 规范;
    if (迅捷搜::平台::规范监控路径(根路径文本.c_str(), 规范)) {
        return 规范;
    }
    // 回退覆盖平台监控键不收的合法扫描根（如 UNC 根）：与上方同口径去尾斜杠。
    if (迅捷搜::平台::平台有盘符()) {
        std::string 文本 = 根路径文本;
        for (char& 字符 : 文本) {
            if (字符 == '/') 字符 = '\\';
        }
        if (文本.size() >= 2 && 文本[1] == ':' &&
            std::isalpha(static_cast<unsigned char>(文本[0]))) {
            文本[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(文本[0])));
        }
        while (文本.size() > 3 && 文本.back() == '\\') 文本.pop_back();
        if (文本.size() == 3 && 文本[1] == ':' && 文本[2] == '\\') 文本.resize(2);
        return 文本;
    }
    if (根路径文本.front() != '/') return {};
    规范 = 根路径文本;
    while (规范.size() > 1 && 规范.back() == '/') 规范.pop_back();
    return 规范;
}

void 根指纹_遍历重写(xjs_engine* 引擎, const std::vector<std::string>& 规范根键列表,
                     bool 清空原有数据) {
    if (引擎 == nullptr) return;
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    迅捷搜::存储::值 表;
    表.种类 = 迅捷搜::存储::值类型::子表;
    if (!清空原有数据) {
        const 迅捷搜::存储::值* 旧表 = 引擎->附加数据.取(k根指纹表名);
        if (旧表 != nullptr && 旧表->种类 == 迅捷搜::存储::值类型::子表) {
            表.子项 = 旧表->子项;
        }
    }
    for (const std::string& 键 : 规范根键列表) {
        if (!键.empty()) 表.子项[键] = 造文本值(生成GUID());
    }
    引擎->附加数据.置子表(k根指纹表名, std::move(表));
}

std::string 根指纹_取(xjs_engine* 引擎, const std::string& 规范根键) {
    if (引擎 == nullptr || 规范根键.empty()) return {};
    std::lock_guard<std::mutex> 锁(引擎->附加数据锁);
    const 迅捷搜::存储::值* 表 = 引擎->附加数据.取(k根指纹表名);
    if (表 == nullptr || 表->种类 != 迅捷搜::存储::值类型::子表) return {};
    const auto 迭代 = 表->子项.find(规范根键);
    if (迭代 == 表->子项.end() || 迭代->second.种类 != 迅捷搜::存储::值类型::文本) return {};
    return 迭代->second.文本值;
}

}  // namespace 迅捷搜::引擎
