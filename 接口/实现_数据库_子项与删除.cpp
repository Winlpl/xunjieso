// 接口/实现_数据库_子项与删除.cpp
// 从 实现_数据库.cpp 拆出：子项枚举/遍历、断层判定、单行删除与路径子树删除。
// 接口/实现_数据库.cpp
// 旧源：API:1577-1631（加载/保存性能开关）、:1724-1784（遍历性能开关）、:3706-3761（默认查询落盘开关）。
// D-125 起数据库组占位清零：字段配置/内存/删除/盘符/性能统计全部真实化。
// 2026-12-03 按域拆分：Load/Save → 实现_数据库_加载保存.cpp；ScanPath/根枚举 → 实现_数据库_扫描.cpp；
// 跨 TU 内核 → 实现_数据库_内部.{h,cpp}；别名收尾 → 引擎/别名维护.cpp。本文件只剩行/路径/字段/盘符等查询与删除。
#include "实现_数据库_公共.h"
#include "../xunjieso.h"
#include "../结果/结果对象.h"  // xjs_result 完整定义（内存明细逐结果对象需访问 对象.取内存明细）

#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <exception>
#include <cstring>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cctype>
#include <chrono>
#include <limits>

#include "../存储/数据库镜像.h"
#include "../存储/行编码.h"
#include "../存储/别名表.h"
#include "../存储/文件属性压缩.h"
#include "../工具/时间戳.h"
#include "../工具/内存池.h"
#include "../公共/JSON读取.h"
#include "../平台/平台.h"


#include "../引擎/引擎对象.h"
#include "../索引/路径拼接.h"
#include "../索引/文件路径索引.h"
#include "../同步/重扫根路径.h"  // D-412：扫描根与监听根共用同一份“去尾斜杠”规范化
#include "../同步/排除目录匹配.h"  // 复用同一份“子树边界”判定，避免嵌套扫描根重复建监视
#include "../公共/空文本.h"
#include "../公共/JSON文本.h"
#include "../工具/线程缓冲.h"
#include "../工具/线程错误码.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "数据库行读守卫.h"
#include "../引擎/别名维护.h"


// 跨 TU 内核（路径/闸门/排除目录/字段表/目录大小/子树删除）统一从内部层取用；
// 单一 using-directive 放在文件作用域，保证后面每个匿名块与导出都能看到同一份名字。
using namespace 迅捷搜::接口::数据库内部;

using namespace 迅捷搜::接口::数据库实现;

using 迅捷搜::工具::置错误码;
using 迅捷搜::公共::空文本;
using 迅捷搜::公共::JSON转义;
using 迅捷搜::接口::置文本;


namespace {

// 旧源 API:970-1042 / 数据库 目录子链：递归时按目录深度优先下钻。
// D-232：子项枚举走父目录子链（取首子ID/下一兄弟，零全库扫描）——旧实现每层
// 目录都全库扫父索引（O(目录数×槽数)，删除含上万个目录的子树在写锁内可达分钟级）。
// 子链缺失/校验不过时回退旧的全库扫描。返回遍历到的子项数；接收返回 false 立即停止。
template <typename 接收函数>
int 枚举子项(xjs_engine* 引擎, int 文件夹ID, bool 递归, 接收函数&& 接收) {
    const bool 有子链 = 引擎->索引 != nullptr && 引擎->索引->子链().槽总数() > 0;
    if (有子链) {
        // A-3：原版 数据库:6484-6543 走**父目录子链链序**即时下钻（头插链 =
        // 同层后入库的子项在前；增量期=逆事件序）。旧实现按 ID 升序重排每层子项
        // 是对"全库扫"旧口径的对齐，与当前旧源权威不符——GetChildrenIds/
        // TraverseChildrenIds 的输出顺序改为链序。
        // 显式栈模拟"链序即时递归"：子项按链序产出；目录子项按链序逆序压栈，
        // 弹出顺序 = 先访问链首子项的整棵子树，再访问下一子项（与即时递归同序）。
        std::vector<int> 待访问目录;
        待访问目录.push_back(文件夹ID);
        std::unordered_set<int> 已访问目录;
        int 数量 = 0;
        while (!待访问目录.empty()) {
            const int 当前目录 = 待访问目录.back();
            待访问目录.pop_back();
            if (!已访问目录.insert(当前目录).second) {
                continue;
            }
            std::vector<int> 本轮目录子项;  // 仅目录，按链序收集后逆序压栈
            std::int32_t 子 = 引擎->索引->子链().取首子ID(当前目录);
            const std::size_t 走链上限 = 引擎->数据库->槽数() + 1;
            std::size_t 步数 = 0;
            while (子 != -1 && 步数++ < 走链上限) {
                // 链上僵尸条目（死行/父已改挂）与旧扫描口径一致地跳过
                if (子 >= 0 && 行有效(引擎, 子) &&
                    static_cast<int>(引擎->数据库->取父索引(子)) == 当前目录) {
                    ++数量;
                    if (!接收(子)) {
                        return 数量;
                    }
                    if (递归 && 是目录行(引擎, 子)) {
                        本轮目录子项.push_back(子);
                    }
                }
                子 = 引擎->索引->子链().取下一兄弟(子);
            }
            for (auto 迭代 = 本轮目录子项.rbegin(); 迭代 != 本轮目录子项.rend(); ++迭代) {
                待访问目录.push_back(*迭代);
            }
        }
        return 数量;
    }
    std::vector<int> 待访问目录;
    待访问目录.push_back(文件夹ID);
    std::unordered_set<int> 已访问目录;
    int 数量 = 0;
    while (!待访问目录.empty()) {
        const int 当前目录 = 待访问目录.back();
        待访问目录.pop_back();
        if (!已访问目录.insert(当前目录).second) {
            continue;
        }
        const std::size_t 槽数 = 引擎->数据库->槽数();
        std::vector<int> 本轮子目录;
        for (std::size_t i = 0; i < 槽数; ++i) {
            const int ID = static_cast<int>(i);
            if (ID == 当前目录 || !行有效(引擎, ID)) {
                continue;
            }
            const int 父 = static_cast<int>(引擎->数据库->取父索引(ID));
            if (父 != 当前目录) {
                continue;
            }
            ++数量;
            if (!接收(ID)) {
                return 数量;
            }
            if (递归 && 是目录行(引擎, ID)) {
                本轮子目录.push_back(ID);
            }
        }
        // 逆序压栈，保持按 ID 升序的深度优先顺序。
        for (auto 迭代 = 本轮子目录.rbegin(); 迭代 != 本轮子目录.rend(); ++迭代) {
            待访问目录.push_back(*迭代);
        }
    }
    return 数量;
}

}  // namespace

// 旧源 API:1987-2042：按 ID 升序复制全部有效行；容量满即停，返回实际写入数。
XJS_API int XJS_CALL xjs_db_CopyAllFileId(xjs_engine* engine, int* idArray, int bufferCount) {
    if (engine == nullptr || idArray == nullptr || bufferCount <= 0) {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    int 写入 = 0;
    const std::size_t 槽数 = engine->数据库->槽数();
    for (std::size_t i = 0; i < 槽数 && 写入 < bufferCount; ++i) {
        const int ID = static_cast<int>(i);
        if (行有效(engine, ID)) {
            idArray[写入++] = ID;
        }
    }
    return 写入;
}

// 旧源 API:970-1042：不含自身；容量满即停，返回 min(子项数, bufferSize)。
XJS_API int XJS_CALL xjs_db_GetChildrenIds(xjs_engine* engine, int folderId, BOOL recursive,
                                            int* buffer, int bufferSize) {
    if (engine == nullptr || buffer == nullptr || bufferSize <= 0) {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    int 写入 = 0;
    if (行有效(engine, folderId) && 是目录行(engine, folderId)) {
        if (recursive) {
            枚举子项(engine, folderId, true, [&](int ID) {
                buffer[写入++] = ID;
                return 写入 < bufferSize;
            });
        } else {
            /* 直接子项走父目录子链, 不再全表扫描 (旧实现每次 O(槽数), 4.6M 项库单次约 27ms;
               空间地图三层预载约 20 次调用, 光扫描就占 0.5s)。枚举子项内部仍有全表兜底:
               子链未建时与旧实现同口径。 */
            枚举子项(engine, folderId, false, [&](int ID) {
                buffer[写入++] = ID;
                return 写入 < bufferSize;
            });
        }
    } else if (行有效(engine, folderId)) {
        置错误码(XJS_ERROR_INVALID_ARG);
    }
    return 写入;
}

// 旧源 API:1084-1200：模式 0/1/2 递归子树，3/4 仅直接子项。
XJS_API int XJS_CALL xjs_db_GetChildrenCount(xjs_engine* engine, int folderId, int mode) {
    if (engine == nullptr) return 0;
    if (拦截遍历中(engine)) {
        return 0;
    }
    if (mode < XJS_CHILDREN_TREE_FILES || mode > XJS_CHILDREN_DIRECT_DIRS) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    int 数量 = 0;
    if (行有效(engine, folderId) && 是目录行(engine, folderId)) {
        const bool 递归 = mode <= XJS_CHILDREN_TREE_ALL;
        const bool 仅文件 = mode == XJS_CHILDREN_TREE_FILES || mode == XJS_CHILDREN_DIRECT_FILES;
        const bool 仅目录 = mode == XJS_CHILDREN_TREE_DIRS || mode == XJS_CHILDREN_DIRECT_DIRS;
        枚举子项(engine, folderId, 递归, [&](int ID) {
            const bool 目录 = 是目录行(engine, ID);
            if ((仅文件 && 目录) || (仅目录 && !目录)) return true;
            ++数量;
            return true;
        });
    } else if (行有效(engine, folderId)) {
        置错误码(XJS_ERROR_INVALID_ARG);
    }
    return 数量;
}

// 旧源 API:3388-3435：沿父链上溯，任何空槽/越界都算断层。
// P0-13：原版语义是"不能判断层 → FALSE"（ID 无效/遍历中/锁失败一律返回假），
// 注释原文"外部传入的ID可能无效,必须先验证,否则 数据库_ID是否断层 会拿无效ID去取父目录ID导致越界!"。
XJS_API BOOL XJS_CALL xjs_db_IsFileIdBroken(xjs_engine* engine, int fileId) {
    行读守卫 守卫(engine);
    if (!守卫) {
        return FALSE;
    }
    bool 断层 = false;
    if (!行有效(engine, fileId)) {
        断层 = false;  // 无效 ID：不判定，直接返回假（原版 数据库_ID是否有效 == 假 → 返回假）
    } else {
        int 当前 = fileId;
        // F-13：对齐原版 数据库:2153-2177 数据库_ID是否断层——循环 ID != -1 且 <500 层：
        // 父==-1 → 假（到根）；父越界/父行无效 → 真；**父=-2 孤儿**原版判 真
        //（重构旧做法 `父<0` 一律 break→假，把孤儿父链误判为完好）；500 层走完
        //（父链环/超深）原版全局提示+判 真，重构旧做法判 假。
        for (int 层 = 0; 层 < 500; ++层) {
            const int 父 = static_cast<int>(engine->数据库->取父索引(当前));
            if (父 == -1) {
                断层 = false;
                当前 = -1;
                break;
            }
            // 自引用（父==自身）/环：原版 数据库_ID是否断层 原样上溯，500 层走完判 真
            //（数据库:2153-2177；生产盘符根父索引=-1 不走此分支）。
            if (父 < -1 || static_cast<std::size_t>(父) >= engine->数据库->槽数()) {
                断层 = true;  // 父越界/孤儿(-2)：有断层
                break;
            }
            if (engine->数据库->取有效行地址(父) == nullptr) {
                断层 = true;
                break;
            }
            当前 = 父;
        }
        if (当前 != -1) {
            断层 = true;  // 500 层走完仍未到根：父链环/超深（原版判 真）
        }
    }
    return 断层 ? TRUE : FALSE;
}

// 旧源 API:848-960：流式回调枚举，返回回调调用次数（含触发停止的那一项）。
XJS_API int XJS_CALL xjs_db_TraverseChildrenIds(xjs_engine* engine, int folderId, BOOL recursive,
                                                 xjs_db_TraverseChildrenCallback callback, void* userData,
                                                 void* param2, void* param3) {
    if (engine == nullptr || callback == nullptr) {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    // RAII 守卫：这里在读锁内回调宿主 callback，抛异常时手写配对的 解读锁() 会漏掉。
    行读守卫 守卫(engine);
    if (!守卫) {
        return 0;
    }
    int 数量 = 0;
    if (行有效(engine, folderId) && 是目录行(engine, folderId)) {
        数量 = 枚举子项(engine, folderId, recursive != FALSE, [&](int ID) {
            ++数量;
            return callback(engine, ID, userData, param2, param3) != XJS_TRAVERSE_STOP;
        });
    } else if (行有效(engine, folderId)) {
        置错误码(XJS_ERROR_INVALID_ARG);
    }
    return 数量;
}

// 旧源 API:3656-3705：上级目录大小同步开关。打开/关闭时立即按新口径重算现有库；
// 目录行文件大小字段 = 目录大小（开=全部后代文件，关=直接子文件）。

namespace {

// 删除单行（调用方持引擎写锁）：名字槽/别名槽各退一次引用，别名索引与位图同步清位。
// P0-9：旧源 数据库_删除ID 必须走 rg_BieMing_YiChuBiaoXiang（别名表+别名索引+名字引用），
// 否则 ID 复用时残留别名串号、名字池引用只增不减。
void 删除单行(xjs_engine* 引擎, int ID) {
    const std::int32_t 名槽 = static_cast<std::int32_t>(
        引擎->数据库->取文件名索引(ID));
    if (名槽 >= 0) {
        引擎->文件名池.删除引用(static_cast<std::size_t>(名槽));
    }
    std::int32_t 别名槽 = -1;
    if (引擎->别名索引.取(ID, 别名槽) && 别名槽 >= 0) {
        引擎->文件名池.删除引用(static_cast<std::size_t>(别名槽));
    }
    引擎->别名索引.移除(ID);
    引擎->别名表.erase(ID);
    引擎->数据库->释放ID(ID);
    引擎->自定义字段.删除文件ID(ID);
}

}  // namespace

namespace 迅捷搜::接口::数据库内部 {

// 扫描前给 目录表 预填已存在的祖先行（调用方持引擎写锁）。
int 按路径查ID_无锁(xjs_engine* engine, std::string_view 路径) {
    return 按路径查ID(engine, 路径, true);
}

// 删除某路径的整棵子树（调用方持引擎写锁；不做锁/默认序/目录大小收尾）。
// 旧源 数据库 数据库_删除目录：删目录时全部子项一并删除，并整批通知结果对象。
int 删除路径子树_无锁(xjs_engine* engine, const char* Path, bool 同步结果) {
    if (engine == nullptr || Path == nullptr || *Path == '\0') {
        if (engine != nullptr) 置错误码(XJS_ERROR_INVALID_ARG);
        return 0;
    }
    int 删除数 = 0;
    const int 根ID = 按路径查ID(engine, Path, true);
    if (根ID >= 0 && 行有效(engine, 根ID)) {
        std::vector<int> 待删;
        if (是目录行(engine, 根ID)) {
            枚举子项(engine, 根ID, true, [&](int ID) {
                待删.push_back(ID);
                return true;
            });
        }
        待删.push_back(根ID);
        std::vector<std::int32_t> 已删;
        已删.reserve(待删.size());
        for (const int ID : 待删) {
            if (行有效(engine, ID)) {
                删除单行(engine, ID);
                已删.push_back(ID);
                ++删除数;
            }
        }
        // 旧源 数据库_删除ID数组：整批删除后**一次**通知各搜索结果按 ID 移除并触发变化事件。
        // 位图（原版 BitAyyay 同口径）供结果移除 O(1) 成员判断。
        if (同步结果) {
            std::vector<std::uint64_t> 删除位图((engine->数据库->槽数() + 63) / 64, 0);
            for (const int ID : 已删) {
                if (ID >= 0 && static_cast<std::size_t>(ID) < engine->数据库->槽数()) {
                    删除位图[static_cast<std::size_t>(ID) / 64] |=
                        static_cast<std::uint64_t>(1) << (static_cast<std::uint64_t>(ID) & 63u);
                }
            }
            迅捷搜::引擎::通知结果批量删除(engine, 已删, 删除位图.data(),
                                           删除位图.size() * sizeof(std::uint64_t));
            迅捷搜::引擎::通知结果变化回调(engine);
        }
    } else {
        置错误码(XJS_ERROR_INVALID_ARG);
    }
    engine->索引已重建 = false;
    // 本路径在同步消费者之外删行（宿主线程持写锁执行）：消费线程的批内子项缓存
    // 可能缓存了被删行/被回收的名字索引，全部作废；双方都在写锁内，清缓存无竞态。
    if (engine->同步更新器对象) {
        engine->同步更新器对象->失效批内缓存();
    }
    return 删除数;
}

}  // namespace 迅捷搜::接口::数据库内部
