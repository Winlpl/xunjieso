// 查询/内容谓词过滤.cpp
// 旧源：src/文件搜索:2306-2360 `内容谓词过滤一段` + :2362-2416 `内容谓词过滤`。
#include "内容谓词过滤.h"

#include "SQL执行公共.h"
#include "内容片段.h"
#include "../索引/路径拼接.h"
#include "../存储/文件内容读取.h"

#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>

namespace 迅捷搜::查询 {

bool 内容谓词过滤一段(const 存储::数据库内存 &库, const 存储::名字池 &名字池,
                     const 存储::文件读取限制 &读取限制, 平台::线程池 &池, 平台::任务组 &组,
                     const 并行搜索参数 &查询参数, const std::vector<std::int32_t> &ID数组,
                     std::size_t 段首, std::size_t 段尾, std::vector<std::int32_t> &槽数组,
                     const 结果::搜索结果集 *结果对象, std::int32_t 搜索指纹) {
    // 旧源 :2316 槽数组重置为段长个 -1（未命中）
    槽数组.assign(段尾 - 段首, -1);
    if (段尾 <= 段首) {
        return true;
    }

    std::atomic<bool> 已取消{false};
    平台::并行循环(池, 组, 段首, 段尾, [&](std::size_t 序) {
        // 旧源 :2335 一行=读一个文件，每行查一次放弃标志足够（读盘本身就是毫秒级）
        if (查询参数.任务是否被放弃()) {
            已取消.store(true, std::memory_order_relaxed);
            return;
        }
        const std::int32_t ID = ID数组[序];
        if (ID < 0) {
            return;
        }
        const bool 有前回调 =
            结果对象 != nullptr && 结果对象->有即将读取文件内容回调();
        const bool 有后回调 =
            结果对象 != nullptr && 结果对象->有读取文件内容后回调();
        std::string 完整路径;
        if (有前回调 || 有后回调) {
            (void)索引::取完整路径(库, 名字池, ID, 完整路径);
        }
        int 读取动作 = 0;
        if (有前回调) {
            读取动作 = 触发即将读取文件内容回调(
                结果对象, 搜索指纹, ID, 完整路径, 库.取文件大小(ID));
        }
        if (读取动作 == 3) {
            槽数组[序 - 段首] = ID;  // 无条件命中：不读盘、不出片段
            return;
        }
        if (读取动作 == 1) {
            return;  // 禁止读取搜索：判不命中
        }
        // 正文缓冲按线程复用：读盘本身每行一份内容，clear 只清长度不释放容量
        thread_local std::string 内容;
        const auto 取消 = [&]() { return 查询参数.任务是否被放弃(); };
        const auto 开始 =
            有后回调 ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        存储::内容读取状态 状态 = 存储::内容读取状态::成功;
        const bool 读取成功 = 存储::取文件内容(
            库, 名字池, 读取限制, ID, 内容, 取消, 读取动作 == 2, &状态);
        if (有后回调) {
            const auto 耗时 = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - 开始)
                                   .count();
            结果对象->事件_读取文件内容后(
                搜索指纹, ID, 完整路径, static_cast<int>(状态),
                读取成功 ? static_cast<std::int64_t>(内容.size()) : 0,
                static_cast<std::int64_t>(耗时));
        }
        if (!读取成功) {
            return;  // 视图为空/读盘途中被取消 → 判未命中
        }

        // 每线程私有 match_data 槽（旧源 :2333 取线程索引 → m_正则搜索结果数组 取成员）
        const int 线程序号 = tbb::this_task_arena::current_thread_index();
        匹配::正则搜索结果 局部槽;
        匹配::正则搜索结果* 槽 = nullptr;
        if (线程序号 >= 0 &&
            static_cast<std::size_t>(线程序号) < 查询参数.m_正则搜索结果数组.size()) {
            槽 = &查询参数.m_正则搜索结果数组[static_cast<std::size_t>(线程序号)];
        }
        const bool 用局部槽 = (槽 == nullptr || !槽->是否已创建());
        if (用局部槽) {
            局部槽.创建(查询参数.m_内容谓词正则.原生());
            槽 = &局部槽;
        }

        const int 匹配结果 = 查询参数.m_内容谓词正则.匹配(内容, 0, 匹配::正则匹配选项_禁用UTF检查, 槽);
        if (匹配结果 < 0) {
            return;  // PCRE2_ERROR_NOMATCH / 引擎错误码：均判未命中
        }
        槽数组[序 - 段首] = ID;

        // 旧源 :2351 片段必须在释放正文之前采集
        const std::size_t 起始 = 槽->取开始位置(0);
        const std::size_t 结束 = 槽->取结束位置(0);
        constexpr std::size_t 未设置 = std::numeric_limits<std::size_t>::max();  // PCRE2_UNSET
        if (起始 != 未设置 && 结束 > 起始 && 结果对象 != nullptr) {
            推送内容片段(const_cast<结果::搜索结果集 &>(*结果对象), 搜索指纹, ID, 内容,
                       static_cast<std::int64_t>(起始), static_cast<std::int64_t>(结束));
        }
    });
    return !已取消.load(std::memory_order_relaxed);
}

void 内容谓词过滤(const 存储::数据库内存 &库, const 存储::名字池 &名字池,
                 const 存储::文件读取限制 &读取限制, 平台::线程池 &池, 平台::任务组 &组,
                 const 并行搜索参数 &查询参数, 结果::搜索结果集 &结果对象,
                 std::vector<std::int32_t> &ID数组, std::int32_t 搜索指纹) {
    const std::size_t 成员数 = ID数组.size();
    if (成员数 == 0) {
        return;  // 旧源 :2381
    }

    std::vector<std::int32_t> 槽数组;
    std::vector<std::int32_t> 段命中数组;
    std::vector<std::int32_t> 保留数组;
    保留数组.reserve(std::min<std::size_t>(成员数, 内容过滤段长 * 4));
    段命中数组.reserve(内容过滤段长);

    for (std::size_t 段首 = 0; 段首 < 成员数; 段首 += 内容过滤段长) {
        const std::size_t 段尾 = (段首 + 内容过滤段长 < 成员数) ? (段首 + 内容过滤段长) : 成员数;
        if (!内容谓词过滤一段(库, 名字池, 读取限制, 池, 组, 查询参数, ID数组, 段首, 段尾,
                          槽数组, &结果对象, 搜索指纹)) {
            break;  // 期间任务被放弃：停止推进
        }
        段命中数组.clear();
        for (const std::int32_t 槽值 : 槽数组) {
            if (槽值 != -1) {
                段命中数组.push_back(槽值);
            }
        }
        保留数组.insert(保留数组.end(), 段命中数组.begin(), 段命中数组.end());
        // 旧源 :2409 段末用 追加部分结果 有序提交：组合搜索同样能边过滤边出行
        if (!结果对象.追加部分结果(段命中数组, 搜索指纹, static_cast<std::int32_t>(段尾),
                               static_cast<std::int32_t>(成员数))) {
            break;  // 已被新一轮搜索取代 / 对象失效：剩下的交给新搜索
        }
    }
    ID数组.swap(保留数组);
}

}  // namespace 迅捷搜::查询
