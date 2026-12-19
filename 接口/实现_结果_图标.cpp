// 接口/实现_结果_图标.cpp
// result 导出面的图标子系统：异步队列消费线程 + 默认图标 + GetFileIco 族。
//
// 拆出来的理由：这一段自带一个线程、两把锁、一份 thread_local 返回缓冲，是导出面里
// 唯一有后台并发的域；和生命周期/查询/行数据挤在一个 TU 时，改图标要在 3,500 行里找。
#include "../xunjieso.h"

#include "../公共/空文本.h"
#include "../引擎/引擎对象.h"
#include "../平台/平台.h"
#include "../工具/线程错误码.h"
#include "../工具/线程类型.h"
#include "../结果/结果对象.h"
#include "结果_内部.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::接口::结果可用;

// 旧源 文件图标:286-345 异步图标线程：弹出任务 → 询问 → 取真实图标 → 绘制回调。
using 图标询问回调 = int (XJS_CALL *)(void*, xjs_engine*, xjs_result*, int, int, int, int,
                                      const char*);
using 图标绘制回调 = void (XJS_CALL *)(void*, xjs_engine*, xjs_result*, int, int, int,
                                      const void*, int, const char*);

void 图标线程体(xjs_result* 结果) {
    迅捷搜::工具::线程类型::作用域 线程类型_守卫(XJS_THREAD_ICON);
    while (!结果->图标任务.线程停止.load(std::memory_order_relaxed)) {
        xjs_icon_task 任务;
        bool 有任务 = false;
        {
            std::lock_guard<std::mutex> 锁(结果->图标任务.队列锁);
            if (!结果->图标任务.队列.empty()) {
                // 任务在处理完成前留在队列里：宿主 GetFileIco 之后会立刻调
                // xjs_result_IsIconPending，若这里提前 erase，线程又刚好取完图，
                // 宿主会认为“不再是排队期”而把临时默认图标永久写进它的位图缓存
                // （现象：整屏所有文件都显示同一个 TXT 图标）。完成后再移除。
                xjs_icon_task& 首任务 = 结果->图标任务.队列.front();
                任务.搜索指纹 = 首任务.搜索指纹;
                任务.文件ID = 首任务.文件ID;
                任务.表项索引 = 首任务.表项索引;
                任务.图标大小 = 首任务.图标大小;
                任务.取图大小 = 首任务.取图大小;
                任务.回调信息 = 首任务.回调信息;
                有任务 = true;
            }
        }
        if (!有任务) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        const auto 完成本任务 = [&]() {
            std::lock_guard<std::mutex> 锁(结果->图标任务.队列锁);
            auto 项 = 结果->图标任务.队列.begin();
            while (项 != 结果->图标任务.队列.end()) {
                if (项->搜索指纹 == 任务.搜索指纹 && 项->文件ID == 任务.文件ID &&
                    项->取图大小 == 任务.取图大小) {
                    结果->图标任务.队列.erase(项);
                    if (结果->引擎 != nullptr) {
                        结果->引擎->图标待处理数.fetch_sub(1, std::memory_order_relaxed);
                    }
                    break;
                }
                ++项;
            }
        };
        if (!结果可用(结果) || 结果->引擎 == nullptr) {
            break;
        }
        // 旧源 :217 询问继续获取图标：返回 0 放弃当前图标。
        // B3：裸槽从不可变快照读出（函数与用户数据必然是同一次登记的一对）。
        {
            const auto 回调快照 = 结果->对象.取回调快照();
            const auto& 槽 = 回调快照->裸槽[XJS_RESULT_EVENT_ICON_ASK];
            const auto 函数 = reinterpret_cast<图标询问回调>(const_cast<void*>(槽.函数));
            if (函数 != nullptr && 函数(const_cast<void*>(槽.用户数据), 结果->引擎, 结果,
                                        任务.搜索指纹, 任务.文件ID, 任务.表项索引, 任务.图标大小,
                                        任务.回调信息.c_str()) == 0) {
                完成本任务();
                continue;
            }
        }

        const char* 路径文本 = xjs_db_GetPath(结果->引擎, 任务.文件ID);
        const std::string 路径 = 路径文本 != nullptr ? std::string(路径文本) : std::string();
        if (路径.empty()) {
            完成本任务();
            continue;
        }
        auto 提供器 = 迅捷搜::平台::创建图标提供器();
        std::vector<unsigned char> PNG;
        if (提供器 == nullptr || !提供器->取图标(路径, 任务.取图大小, PNG) || PNG.empty()) {
            完成本任务();
            continue;
        }
        {
            std::lock_guard<std::mutex> 锁(结果->图标任务.结果锁);
            // 锁内复查有效：Destroy 在同锁内扣减+清空+置无效。取图期间若结果已销毁，
            // 这里再入账的字节将永不被扣（删除线程 join 后直接 delete）→ 引擎计数永久虚增。
            if (结果->对象.是否有效.load(std::memory_order_relaxed)) {
                结果->图标任务.结果缓存[图标结果键{任务.搜索指纹, 任务.文件ID, 任务.取图大小}] = PNG;
                结果->图标任务.已就绪未消费.insert({任务.搜索指纹, 任务.文件ID});
                if (结果->引擎 != nullptr) {
                    结果->引擎->图标缓存字节.fetch_add(PNG.size(), std::memory_order_relaxed);
                }
                // 可见行图标数量有限，宿主自身还有 512 张位图缓存；这里超过 256 即清最早一半。
                // 原先 4096 上限 × 128px PNG ≈ 数十 MB，且完全没进引擎内存自报，是宿主
                // “提交大小比原版高几十 MB”的隐藏大头（原版结果图标只是短命的就绪缓存）。
                if (结果->图标任务.结果缓存.size() > 256) {
                    auto 起点 = 结果->图标任务.结果缓存.begin();
                    for (int i = 0; i < 128 && 起点 != 结果->图标任务.结果缓存.end(); ++i) {
                        结果->图标任务.已就绪未消费.erase({起点->first.搜索指纹, 起点->first.文件ID});
                        if (结果->引擎 != nullptr) {
                            结果->引擎->图标缓存字节.fetch_sub(起点->second.size(),
                                                              std::memory_order_relaxed);
                        }
                        起点 = 结果->图标任务.结果缓存.erase(起点);
                    }
                }
            }
        }
        const auto 回调快照 = 结果->对象.取回调快照();
        const auto& 槽 = 回调快照->裸槽[XJS_RESULT_EVENT_DRAW_ICON];
        const auto 函数 = reinterpret_cast<图标绘制回调>(const_cast<void*>(槽.函数));
        if (函数 != nullptr && 结果可用(结果)) {
            函数(const_cast<void*>(槽.用户数据), 结果->引擎, 结果, 任务.搜索指纹, 任务.文件ID,
                 任务.表项索引, PNG.data(), static_cast<int>(PNG.size()), 任务.回调信息.c_str());
        }
        完成本任务();
    }
}

// 旧源 文件图标:74-103 默认图标：目录给目录图标，文件给系统“未知文件”图标（不是 TXT）。
// 这里进一步按扩展名取关联图标，避免 DB 里路径已失效时整屏都是同一种文档图标；
// 结果仍走图标提供器缓存，首帧不会为每个可见行重新查 Shell。
std::vector<unsigned char> 取默认图标(int 边长, bool 是否目录, std::string_view 路径) {
    std::string 默认路径;
    if (是否目录) {
        默认路径 = "__xjs_default_dir__";
    } else {
        默认路径 = "__xjs_default__";
        const std::size_t 斜杠 = 迅捷搜::平台::最后一个路径分隔符(路径);
        const std::size_t 点 = 路径.find_last_of('.');
        if (点 != std::string_view::npos && 点 > (斜杠 == std::string_view::npos ? 0 : 斜杠) &&
            路径.size() - 点 <= 24) {
            bool 合法 = true;
            for (std::size_t i = 点 + 1; i < 路径.size(); ++i) {
                const char 字符 = 路径[i];
                if (!((字符 >= '0' && 字符 <= '9') || (字符 >= 'a' && 字符 <= 'z') ||
                      (字符 >= 'A' && 字符 <= 'Z'))) {
                    合法 = false;
                    break;
                }
            }
            if (合法 && 点 + 1 < 路径.size()) {
                默认路径.append(路径.substr(点));
            }
        }
    }
    auto 提供器 = 迅捷搜::平台::创建图标提供器();
    std::vector<unsigned char> PNG;
    if (提供器 != nullptr) {
        提供器->取图标(默认路径, 边长, PNG);
    }
    return PNG;
}

thread_local std::vector<unsigned char> g_图标线程缓存;

const void* 返回图标数据(std::vector<unsigned char>&& PNG, int* outIconLength) {
    if (outIconLength != nullptr) {
        *outIconLength = static_cast<int>(PNG.size());
    }
    if (PNG.empty()) {
        return nullptr;
    }
    g_图标线程缓存 = std::move(PNG);
    return g_图标线程缓存.data();
}

}  // namespace


// 旧源 API:4690-4727 xjs_result_GetPendingIconCount：只数指定轮次仍在队列、
// 未被异步线程弹出的任务。
XJS_API int XJS_CALL xjs_result_GetPendingIconCount(xjs_result* result, int searchFingerprint) {
    if (!结果可用(result)) {
        return 0;
    }
    if (result->引擎 != nullptr && result->引擎->正在遍历.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_SCANNING);
        return 0;
    }
    std::lock_guard<std::mutex> 锁(result->图标任务.队列锁);
    int 数量 = 0;
    for (const auto& 任务 : result->图标任务.队列) {
        if (任务.搜索指纹 == searchFingerprint) {
            ++数量;
        }
    }
    return 数量;
}

// 旧源 API:4728-4766：真只代表任务尚未被弹出；假也可能未入队/已弹出/结果无效。
XJS_API BOOL XJS_CALL xjs_result_IsIconPending(xjs_result* result, int searchFingerprint,
                                               int fileId) {
    if (!结果可用(result)) {
        return FALSE;
    }
    if (result->引擎 != nullptr && result->引擎->正在遍历.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_SCANNING);
        return FALSE;
    }
    {
        std::lock_guard<std::mutex> 锁(result->图标任务.队列锁);
        for (const auto& 任务 : result->图标任务.队列) {
            if (任务.搜索指纹 == searchFingerprint && 任务.文件ID == fileId) {
                return TRUE;
            }
        }
    }
    {
        std::lock_guard<std::mutex> 锁(result->图标任务.结果锁);
        if (result->图标任务.已就绪未消费.count({searchFingerprint, fileId}) != 0) {
            return TRUE;
        }
    }
    return FALSE;
}

// 旧源 API:4767-4820 xjs_result_GetFileIco → 文件搜索 取文件图标。
// 同步模式直接返回真实 PNG；异步模式入队并返回通用文件图标，真实图标走 DRAW_ICON 回调。
XJS_API const void* XJS_CALL xjs_result_GetFileIco(xjs_result* result, int fileId, int itemIndex,
                                                   int iconSize, int* outIconLength,
                                                   const char* callbackInfo) {
    if (outIconLength != nullptr) {
        *outIconLength = 0;
    }
    if (!结果可用(result) || result->引擎 == nullptr || fileId < 0) {
        return 迅捷搜::公共::空文本;
    }
    if (result->引擎->正在遍历.load(std::memory_order_relaxed)) {
        置错误码(XJS_ERROR_SCANNING);
        return 迅捷搜::公共::空文本;
    }
    if (iconSize <= 0) {
        iconSize = XJS_ICON_SIZE_32;
    }

    const char* 路径文本 = xjs_db_GetPath(result->引擎, fileId);
    const std::string 路径 = 路径文本 != nullptr ? std::string(路径文本) : std::string();
    if (路径.empty()) {
        return 迅捷搜::公共::空文本;
    }

    // 旧源 文件图标:142 起：路径是 "X:\"（驱动器根）时直接同步取真实卷图标，
    // 不走目录默认图标/异步队列。此前异步路径把根目录当普通目录返回黄色文件夹，
    // 宿主拿到默认图后就把 C:/D:/E:/F: 全画成文件夹（用户验收截图）。
    const bool 是驱动器根 = 路径.size() >= 2 && 路径[1] == ':' &&
                             (路径.size() == 2 || (路径.size() == 3 &&
                                                   (路径[2] == '\\' || 路径[2] == '/')));
    if (是驱动器根) {
        auto 提供器 = 迅捷搜::平台::创建图标提供器();
        std::vector<unsigned char> PNG;
        const std::int32_t 目标大小 = iconSize;
        if (提供器 == nullptr || !提供器->取图标(路径, 目标大小, PNG)) {
            return 迅捷搜::公共::空文本;
        }
        return 返回图标数据(std::move(PNG), outIconLength);
    }

    if (itemIndex == XJS_ICON_SYNC_GET) {
        auto 提供器 = 迅捷搜::平台::创建图标提供器();
        std::vector<unsigned char> PNG;
        if (提供器 == nullptr || !提供器->取图标(路径, iconSize, PNG)) {
            return 迅捷搜::公共::空文本;
        }
        return 返回图标数据(std::move(PNG), outIconLength);
    }

    // 严格按宿主请求尺寸取图：列表视图通常 32/48，原版也按请求档返回。
    // 此前 32~96 一律取 128px，单张 PNG 体积约 4 倍，宿主 4096 行缓存会多出几十 MB。
    const std::int32_t 取图大小 = iconSize;

    const std::int32_t 指纹 = result->对象.m_用户输入.取本次搜索指纹();
    {
        std::vector<unsigned char> 已缓存;
        bool 命中 = false;
        {
            std::lock_guard<std::mutex> 锁(result->图标任务.结果锁);
            const auto 项 = result->图标任务.结果缓存.find(图标结果键{指纹, fileId, 取图大小});
            if (项 != result->图标任务.结果缓存.end() && !项->second.empty()) {
                // 宿主已来取走这一份：整块 move 出去并立即从缓存移除。
                // 宿主自身有 512 张位图缓存，引擎再长期保留一份 128px PNG
                // （4.7M 行浏览时可达数十 MB）纯属重复占内存；原版同一份图标
                // 只作为“就绪待取”短暂停留（探针口径 4 个/12KB）。
                已缓存.swap(项->second);
                result->图标任务.结果缓存.erase(项);
                result->图标任务.已就绪未消费.erase({指纹, fileId});
                if (result->引擎 != nullptr) {
                    result->引擎->图标缓存字节.fetch_sub(已缓存.size(),
                                                        std::memory_order_relaxed);
                }
                命中 = true;
            }
        }
        if (命中) {
            return 返回图标数据(std::move(已缓存), outIconLength);
        }
    }

    bool 启动线程 = false;
    {
        std::lock_guard<std::mutex> 锁(result->图标任务.队列锁);
        bool 已存在 = false;
        for (const auto& 任务 : result->图标任务.队列) {
            if (任务.搜索指纹 == 指纹 && 任务.文件ID == fileId) {
                已存在 = true;
                break;
            }
        }
        if (!已存在) {
            xjs_icon_task 任务;
            任务.搜索指纹 = 指纹;
            任务.文件ID = fileId;
            任务.表项索引 = itemIndex;
            任务.图标大小 = iconSize;
            任务.取图大小 = 取图大小;
            任务.回调信息 = callbackInfo != nullptr ? std::string(callbackInfo) : std::string();
            result->图标任务.队列.push_back(std::move(任务));
            if (result->引擎 != nullptr) {
                result->引擎->图标待处理数.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (!result->图标任务.线程.joinable()) {
            result->图标任务.线程停止.store(false, std::memory_order_relaxed);
            result->图标任务.线程 = std::thread(图标线程体, result);
            启动线程 = true;
        }
    }
    (void)启动线程;
    const char* 默认路径文本 = xjs_db_GetPath(result->引擎, fileId);
    const std::string_view 默认路径 = 默认路径文本 != nullptr ? std::string_view(默认路径文本)
                                                              : std::string_view();
    const bool 是否目录 = xjs_db_IsDir(result->引擎, fileId) != FALSE;
    return 返回图标数据(取默认图标(iconSize, 是否目录, 默认路径), outIconLength);
}
