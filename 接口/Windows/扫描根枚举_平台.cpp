// 接口/Windows/扫描根枚举_平台.cpp
// Windows 卷根枚举：NTFS 固定盘走 $MFT 直读，其余固定/可移动盘走 U 盘自顶向下枚举；
// 失败（非提权/非 NTFS/枚举失败）返回 false，由调用方回退 std::filesystem 递归。
#include "../扫描根平台.h"
#include "../实现_数据库_内部.h"

#include "../../xunjieso.h"

#include <cctype>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>

#include "../../索引/文件路径索引.h"
#include "../../平台/平台.h"
#include "../../平台/Windows/盘符枚举_Windows.h"
#include "../../工具/时间戳.h"
#include "../../工具/性能统计.h"
#include "../../引擎/引擎对象.h"

namespace 迅捷搜::接口::数据库内部 {
namespace {

// 旧源 xunjieso.h:158-172 的枚举事件签名；回调由宿主在 ScanPath 前注册。
using 枚举分区回调 = void(XJS_CALL*)(void*, xjs_engine*, const char*);

// 只在 Windows 的盘符枚举路径触发。
void 触发枚举分区(xjs_engine* 引擎, char 盘符) {
    const auto 回调 = reinterpret_cast<枚举分区回调>(const_cast<void*>(引擎->回调函数[XJS_EVENT_ENUM_PARTITION]));
    if (回调 == nullptr) return;
    char 文本[2] = {盘符, '\0'};
    回调(引擎->回调用户数据[XJS_EVENT_ENUM_PARTITION], 引擎, 文本);
}

}  // namespace

bool 尝试平台扫描根(xjs_engine* 引擎, const std::filesystem::path& 根) {
    const std::string 根文本 = 根.string();
    const char 根盘符 = 根文本.empty() ? '?' : static_cast<char>(
        std::toupper(static_cast<unsigned char>(根文本[0])));
    引擎->当前枚举盘符.store(根盘符, std::memory_order_relaxed);
    引擎->当前枚举总数.store(0, std::memory_order_relaxed);
    引擎->当前枚举已处理.store(0, std::memory_order_relaxed);
    触发枚举分区(引擎, 根盘符);
    const bool 是卷根 = 是卷根路径(根);
    引擎->本次遍历有卷根 = 引擎->本次遍历有卷根 || 是卷根;
    引擎->本次遍历有非卷根 = 引擎->本次遍历有非卷根 || !是卷根;
    if (是卷根) {
        const char 盘符 = static_cast<char>(std::toupper(static_cast<unsigned char>(根文本[0])));
        const int 类型 = 迅捷搜::平台::取盘符卷类型(盘符);
        const std::int64_t 当前时间 =
            static_cast<std::int64_t>(std::time(nullptr)) + 迅捷搜::工具::秒数_1601到1970;
        const auto 是否停止 = [引擎]() { return 引擎->停止遍历请求.load(std::memory_order_relaxed); };
        if (类型 == static_cast<int>(迅捷搜::平台::卷类型::固定) && 迅捷搜::平台::卷是NTFS(盘符)) {
            迅捷搜::索引::盘符枚举结果 结果;
            std::string 错误;
            // 旧源 遍历统计表 的「枚举_NTFS」根阶段：此前只登记了名称没有计时器，
            // 宿主取遍历性能文本时全 0。这里按实际 MFT 枚举作用域累计。
            // 唯一根节点占索引 0，枚举_NTFS 的稳定索引必须用引擎登记值，不能写死 0。
            迅捷搜::工具::性能统计::计时 枚举计时(引擎->遍历统计表, 引擎->遍历统计_枚举NTFS,
                                                     引擎->遍历统计开关);
            // 进度必须无条件更新：宿主既可能注册 ENUM_PROGRESS 回调，也可能用
            // GetScanProgress 轮询；后者不注册回调时原实现进度恒 0（用户实测“没有进度”）。
            // 每 4096 条才写一次 atomic，热路径开销可忽略。
            迅捷搜::索引::盘符枚举器::枚举进度 进度函数 =
                [引擎](std::size_t 已枚举, std::size_t 总数) {
                    引擎->当前枚举总数.store(
                        static_cast<int>(总数), std::memory_order_relaxed);
                    引擎->当前枚举已处理.store(
                        static_cast<int>(已枚举), std::memory_order_relaxed);
                    if ((已枚举 & 4095u) == 0u || 已枚举 + 1 == 总数) {
                        const double 百分比 = 总数 == 0
                                                   ? 0.0
                                                   : static_cast<double>(已枚举 + 1) * 100.0 /
                                                         static_cast<double>(总数);
                        引擎->遍历进度.store(百分比, std::memory_order_relaxed);
                    }
                };
            if (迅捷搜::平台::Windows::枚举分区_NTFS(*引擎->数据库, 引擎->文件名池, *引擎->索引,
                                                       std::string(1, 盘符), 是否停止, 当前时间, 结果, 错误,
                                                       进度函数,
                                                       引擎->扫描MFT流缓冲字节.load(std::memory_order_relaxed),
                                                       引擎->扫描MFT在飞读取数.load(std::memory_order_relaxed))) {
                引擎->本次遍历用MFT = true;   // 只有真正走成 $MFT 才算 MFT 来源
                return true;
            }
            if (结果.已停止) return true;
        } else if (类型 == static_cast<int>(迅捷搜::平台::卷类型::固定) ||
                   类型 == static_cast<int>(迅捷搜::平台::卷类型::可移动)) {
            迅捷搜::索引::U盘枚举结果 结果;
            std::string 错误;
            // P2-17 / U盘枚举:155-158：已遍历/100 封顶 99，成功收尾置 100。
            // A-10：原版是**整数除法**百分比（8192 条 → 81，不是 81.92），纯显示层口径。
            auto 进度函数 = [引擎](std::size_t 已枚举) {
                const double 百分比 = static_cast<double>(
                    static_cast<long long>(已枚举) / 100 > 99 ? 99 : static_cast<long long>(已枚举) / 100);
                引擎->遍历进度.store(百分比, std::memory_order_relaxed);
            };
            if (迅捷搜::平台::Windows::枚举分区_U盘(*引擎->数据库, 引擎->文件名池, *引擎->索引,
                                                     盘符, 是否停止, 当前时间, 结果, 错误,
                                                     进度函数)) {
                引擎->遍历进度.store(100.0, std::memory_order_relaxed);
                return true;
            }
            if (结果.已停止) return true;
        }
    }
    return false;
}

}  // namespace 迅捷搜::接口::数据库内部