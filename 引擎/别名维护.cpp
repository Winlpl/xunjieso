// 引擎/别名维护.cpp
// 从 接口/实现_数据库.cpp 拆出（2026-12-03）：别名的设置/移除/按 desktop.ini 刷新规则只此一处。
// 三个入口（应用别名来源 / 修复未解析别名 / 刷新同步别名）都要求调用方已持引擎写锁。
#include "别名维护.h"

#include "引擎对象.h"
#include "../xunjieso.h"
#include "../索引/路径拼接.h"
#include "../平台/平台.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace 迅捷搜::引擎 {
namespace {

bool 路径别名已命中(xjs_engine* 引擎, std::int32_t ID) {
    return 引擎 != nullptr && 引擎->数据库 != nullptr &&
           引擎->路径别名匹配器.是否命中(*引擎->数据库, 引擎->文件名池, ID);
}

void 移除行别名(xjs_engine* 引擎, std::int32_t ID) {
    if (引擎 == nullptr || ID < 0) return;
    std::int32_t 别名槽 = -1;
    if (引擎->别名索引.取(ID, 别名槽) && 别名槽 >= 0) {
        引擎->文件名池.删除引用(static_cast<std::size_t>(别名槽));  // P0-9：别名槽引用必须退
    }
    引擎->别名表.erase(ID);
    引擎->别名索引.移除(ID);
}

// 覆盖=false：只补无别名行，保留已有用户/路径别名（新建普通文件的路径）。
// 覆盖=true：desktop.ini 新建/修改时按原版“先删后写”刷新；路径别名配置命中的行仍跳过。
void 设置行别名(xjs_engine* 引擎, std::int32_t ID, std::string_view 别名文本, bool 覆盖) {
    if (引擎 == nullptr || ID < 0) return;
    if (覆盖) {
        if (路径别名已命中(引擎, ID)) return;
    } else if (引擎->别名表.find(ID) != 引擎->别名表.end()) {
        return;
    }
    if (别名文本.empty()) {
        if (覆盖) 移除行别名(引擎, ID);
        return;
    }
    if (覆盖) {
        auto 已有 = 引擎->别名表.find(ID);
        if (已有 != 引擎->别名表.end() && 已有->second == 别名文本) return;
        移除行别名(引擎, ID);
    }
    const std::int32_t 别名槽 = 引擎->文件名池.新建(别名文本);  // P0-5：查重共享槽（string_view 已带长度，别再建临时 string）
    if (别名槽 < 0 || !引擎->别名索引.设置(ID, 别名槽)) return;
    引擎->别名表[ID] = std::string(别名文本);
}

void 增加别名评分(xjs_engine* 引擎, std::int32_t ID) {
    std::int64_t 评分 = 引擎->数据库->取文件评分(ID) + 5;
    if (评分 > XJS_RATING_MAX) 评分 = XJS_RATING_MAX;
    引擎->数据库->置文件评分(ID, 评分);
}

// 路径别名专用写入：调用方已确认命中；覆盖=true 时先退旧槽再写，覆盖=false 只补空行。
// 返回是否真的改写了行（同一别名已存在不算改写，避免每次启动重复 +5）。
bool 写入路径别名(xjs_engine* 引擎, std::int32_t ID, std::string_view 别名文本,
                   bool 覆盖) {
    if (引擎 == nullptr || ID < 0 || 别名文本.empty()) return false;
    const auto 已有 = 引擎->别名表.find(ID);
    if (已有 != 引擎->别名表.end()) {
        if (已有->second == 别名文本) return false;
        if (!覆盖) return false;
        移除行别名(引擎, ID);
    }
    const std::int32_t 别名槽 = 引擎->文件名池.新建(别名文本);
    if (别名槽 < 0 || !引擎->别名索引.设置(ID, 别名槽)) return false;
    引擎->别名表[ID] = std::string(别名文本);
    增加别名评分(引擎, ID);
    return true;
}

bool 应用路径别名到行(xjs_engine* 引擎, std::int32_t ID, bool 覆盖) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr) return false;
    std::string_view 别名;
    if (!引擎->路径别名匹配器.取别名(*引擎->数据库, 引擎->文件名池, ID, 别名)) return false;
    return 写入路径别名(引擎, ID, 别名, 覆盖);
}

// 以 desktop.ini 为单位刷新：目录自身 LocalizedResourceName + 全部直接子项 LocalizedFileNames。
void 刷新目录内别名(xjs_engine* 引擎, std::int32_t 目录ID, std::string_view ini路径,
                      迅捷搜::平台::别名来源& 来源, bool 覆盖) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr || 目录ID < 0) return;
    if (引擎->数据库->取有效行地址(目录ID) == nullptr || !引擎->数据库->是否目录(目录ID)) return;
    std::string 目录路径;
    if (迅捷搜::索引::取完整路径(*引擎->数据库, 引擎->文件名池, 目录ID, 目录路径)) {
        设置行别名(引擎, 目录ID, 来源.取目录别名(ini路径), 覆盖);
    }
    if (引擎->索引 == nullptr) return;
    for (std::int32_t 子 = 引擎->索引->子链().取首子ID(目录ID); 子 >= 0;
         子 = 引擎->索引->子链().取下一兄弟(子)) {
        if (引擎->数据库->取有效行地址(子) == nullptr) continue;
        std::string 子路径;
        if (!迅捷搜::索引::取完整路径(*引擎->数据库, 引擎->文件名池, 子, 子路径)) continue;
        const auto 候选 = 来源.取别名(子路径);
        设置行别名(引擎, 子, 候选.empty() ? std::string_view() : std::string_view(候选.front()), 覆盖);
    }
}

std::string_view 取路径文件名(std::string_view 路径) {
    const std::size_t 斜杠 = 迅捷搜::平台::最后一个路径分隔符(路径);
    return 斜杠 == std::string_view::npos ? 路径 : 路径.substr(斜杠 + 1);
}

bool 是DesktopIni名(std::string_view 名) {
    constexpr std::string_view 目标 = "desktop.ini";
    if (名.size() != 目标.size()) return false;
    for (std::size_t i = 0; i < 目标.size(); ++i) {
        char c = 名[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != 目标[i]) return false;
    }
    return true;
}

/* ASCII 忽略大小写比较；UTF-8 非 ASCII 字节按原样比较。 */
bool 同ASCII(std::string_view 左, std::string_view 右) {
    if (左.size() != 右.size()) return false;
    for (std::size_t i = 0; i < 左.size(); ++i) {
        char a = 左[i];
        char b = 右[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

/* 旧索引里 .app/.desktop 的自动别名只写过一次：早期版本取的是英文名（Safari），
   新版本地化别名（Safari浏览器）只在“无别名”时补，永远不会覆盖旧值。
   这里只认“别名 = 文件名或去扩展名”的自动值，用户自定义别名不碰。 */
bool 是自动应用别名(std::string_view 文件名, std::string_view 别名) {
    std::string_view 基名 = 文件名;
    if (基名.size() > 4 && 同ASCII(基名.substr(基名.size() - 4), ".app")) {
        基名.remove_suffix(4);
    } else if (基名.size() > 8 && 同ASCII(基名.substr(基名.size() - 8), ".desktop")) {
        基名.remove_suffix(8);
    }
    return 同ASCII(别名, 文件名) || 同ASCII(别名, 基名);
}


/* 扫描收尾与加载刷新共用：无别名就补，已有别名只在“自动值”时覆盖；
   用户别名、路径别名都不动。 */
void 刷新应用别名行(xjs_engine* 引擎, std::int32_t ID,
                    迅捷搜::平台::别名来源& 来源) {
    const auto 已有 = 引擎->别名表.find(ID);
    if (已有 != 引擎->别名表.end()) {
        const std::int32_t 名槽 = 引擎->数据库->取文件名索引(ID);
        if (名槽 < 0) return;
        const std::string_view 名称 =
            引擎->文件名池.取文本(static_cast<std::size_t>(名槽));
        if (!是自动应用别名(名称, 已有->second)) return;
    }
    std::string 路径;
    if (!迅捷搜::索引::取完整路径(*引擎->数据库, 引擎->文件名池, ID, 路径)) return;
    const auto 候选 = 来源.取别名(路径);
    if (候选.empty() || 候选.front().empty()) return;
    if (已有 != 引擎->别名表.end()) {
        设置行别名(引擎, ID, 候选.front(), true);
        return;
    }
    if (引擎->别名表.find(ID) != 引擎->别名表.end()) return;
    const std::int32_t 别名槽 = 引擎->文件名池.新建(候选.front());
    if (别名槽 < 0 || !引擎->别名索引.设置(ID, 别名槽)) return;
    引擎->别名表[ID] = 候选.front();
}

}  // namespace

void 应用别名来源(xjs_engine* 引擎) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr || !引擎->别名字段开启) return;
    auto 来源 = 迅捷搜::平台::创建别名来源();
    if (!来源) return;
    // macOS 没有 desktop.ini，但 .app 的 Finder/启动台显示名来自 CFBundle/LaunchServices；
    // Linux 的 .desktop 用 Name/Name[lang] 提供启动器显示名，等价于 Windows .lnk。
    // 只补这两类行；普通文件不在扫描收尾逐行解析，避免拖慢建库。
    std::vector<std::int32_t> 应用行;
    const std::size_t 槽数 = 引擎->数据库->槽数();
    // 别名只可能来自 desktop.ini 所在目录：先扫一遍库内 desktop.ini 行，
    // 标记其父目录，后续只对这些目录的子项拼路径并查别名。
    // 避免对每个目录调用 std::filesystem::exists（C 盘 348 万行别名阶段 13.3s 的主因）。
    std::unordered_set<std::int32_t> 有ini父目录;
    // desktop.ini 行 ID → 其父目录 ID：文件夹别名 [.ShellClassInfo] LocalizedResourceName
    // 要写给 desktop.ini 所在目录自身（旧源 枚举文件:1488-1510），不能只给子项。
    std::vector<std::pair<std::int32_t, std::int32_t>> ini行;
    auto 是desktopini = [](std::string_view 名) {
        constexpr std::string_view 目标 = "desktop.ini";
        if (名.size() != 目标.size()) return false;
        for (std::size_t i = 0; i < 目标.size(); ++i) {
            char a = 名[i];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (a != 目标[i]) return false;
        }
        return true;
    };
    for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
        const std::int32_t ID = static_cast<std::int32_t>(序号);
        if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
        const std::int32_t 名槽 = 引擎->数据库->取文件名索引(ID);
        if (名槽 < 0) continue;
        const std::string_view 名称 = 引擎->文件名池.取文本(static_cast<std::size_t>(名槽));
        if constexpr (迅捷搜::平台::平台有应用别名刷新()) {
            if (迅捷搜::平台::是应用文件名(名称)) {
                应用行.push_back(ID);
            }
        }
        if (!是desktopini(名称)) continue;
        // 旧源 枚举文件:864：desktop.ini > 1MB 直接跳过，不解析（防止异常超大 ini 拖慢后处理）。
        if (引擎->数据库->取文件大小(ID) > 1024 * 1024) continue;
        const std::int32_t 父 = 引擎->数据库->取父索引(ID);
        if (父 >= 0 && 父 != ID) {
            有ini父目录.insert(父);
            ini行.emplace_back(ID, 父);
        }
    }
    if constexpr (迅捷搜::平台::平台有应用别名刷新()) {
        if (!应用行.empty()) {
            for (const std::int32_t ID : 应用行) {
                刷新应用别名行(引擎, ID, *来源);
            }
        }
    }
    if (有ini父目录.empty()) return;
    std::string 路径;
    // 1) 先按原版 Desktop 段顺序写文件夹别名；路径别名管理器已命中则跳过，保持路径优先。
    for (const auto& [iniID, 父] : ini行) {
        if (引擎->数据库->取有效行地址(父) == nullptr || !引擎->数据库->是否目录(父)) continue;
        if (引擎->别名表.find(父) != 引擎->别名表.end()) continue;
        if (!迅捷搜::索引::取完整路径(*引擎->数据库, 引擎->文件名池, iniID, 路径)) continue;
        const std::string 目录别名 = 来源->取目录别名(路径);
        if (目录别名.empty()) continue;
        const std::int32_t 别名槽 = 引擎->文件名池.新建(目录别名);  // P0-5：别名查重共享槽
        if (别名槽 < 0 || !引擎->别名索引.设置(父, 别名槽)) continue;
        引擎->别名表[父] = 目录别名;
    }
    // 2) 再给 desktop.ini 所在目录的直接子项写文件别名（只补无别名行）。
    for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
        const std::int32_t ID = static_cast<std::int32_t>(序号);
        if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
        if (引擎->别名表.find(ID) != 引擎->别名表.end()) continue;
        const std::int32_t 父 = 引擎->数据库->取父索引(ID);
        if (父 < 0 || 父 == ID || 有ini父目录.find(父) == 有ini父目录.end()) continue;
        if (!迅捷搜::索引::取完整路径(*引擎->数据库, 引擎->文件名池, ID, 路径)) continue;
        const auto 候选 = 来源->取别名(路径);
        if (候选.empty() || 候选.front().empty()) continue;
        const std::int32_t 别名槽 = 引擎->文件名池.新建(候选.front());  // P0-5：别名查重共享槽
        if (别名槽 < 0 || !引擎->别名索引.设置(ID, 别名槽)) continue;
        引擎->别名表[ID] = 候选.front();
    }
}

int 应用路径别名(xjs_engine* 引擎, bool 覆盖) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr || !引擎->别名字段开启) return 0;
    if (引擎->路径别名匹配器.为空()) return 0;

    int 改写数 = 0;
    const std::size_t 槽数 = 引擎->数据库->槽数();
    for (std::size_t 序号 = 0; 序号 < 槽数; ++序号) {
        const std::int32_t ID = static_cast<std::int32_t>(序号);
        if (引擎->数据库->取有效行地址(ID) == nullptr) continue;
        if (!覆盖 && 引擎->别名表.find(ID) != 引擎->别名表.end()) continue;

        std::string_view 别名;
        if (!引擎->路径别名匹配器.取别名(*引擎->数据库, 引擎->文件名池, ID, 别名)) continue;
        if (写入路径别名(引擎, ID, 别名, 覆盖)) ++改写数;
    }
    return 改写数;
}

int 同步应用路径别名到现有库(xjs_engine* 引擎) {
    return 应用路径别名(引擎, false);
}

void 刷新应用别名(xjs_engine* 引擎) {
    if constexpr (!迅捷搜::平台::平台有应用别名刷新()) {
        (void)引擎;   /* Windows 没有 .app/.desktop；别让每次加载白扫一遍别名表 */
        return;
    } else {
        if (引擎 == nullptr || 引擎->数据库 == nullptr || !引擎->别名字段开启) return;
        std::vector<std::int32_t> 待刷新;
        for (const auto& 项 : 引擎->别名表) {
            if (项.second.empty()) continue;
            const std::int32_t 名槽 = 引擎->数据库->取文件名索引(项.first);
            if (名槽 < 0) continue;
            const std::string_view 名称 =
                引擎->文件名池.取文本(static_cast<std::size_t>(名槽));
            if (!迅捷搜::平台::是应用文件名(名称) || !是自动应用别名(名称, 项.second)) continue;
            待刷新.push_back(项.first);
        }
        if (待刷新.empty()) return;
        auto 来源 = 迅捷搜::平台::创建别名来源();
        if (!来源) return;
        for (const std::int32_t ID : 待刷新) {
            刷新应用别名行(引擎, ID, *来源);
        }
    }
}

// 旧库/旧克隆库的 @... 原始资源引用别名清理与重算（加载后调用；写锁内）。
// 清理完（或没有未解析别名）后统一走 刷新应用别名，处理旧版英文自动别名。
void 修复未解析别名(xjs_engine* 引擎) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr || !引擎->别名字段开启) return;
    std::vector<std::int32_t> 未解析ID;
    未解析ID.reserve(引擎->别名表.size());
    for (const auto& 项 : 引擎->别名表) {
        if (!项.second.empty() && 项.second.front() == '@') {
            未解析ID.push_back(项.first);
        }
    }
    if (!未解析ID.empty()) {
        for (const std::int32_t ID : 未解析ID) {
            std::int32_t 别名槽 = -1;
            if (引擎->别名索引.取(ID, 别名槽) && 别名槽 >= 0) {
                引擎->文件名池.删除引用(static_cast<std::size_t>(别名槽));
            }
            引擎->别名表.erase(ID);
            引擎->别名索引.移除(ID);
        }
        应用别名来源(引擎);
    }
    /* 旧库的 .app/.desktop 自动别名可能还是英文（Safari），而别名维护只在“无别名”时补；
       每次加载都只检查别名等于文件名/去扩展名的应用行，命中才重新解析。 */
    刷新应用别名(引擎);
}

void 刷新同步别名(xjs_engine* 引擎, std::int32_t 文件ID) {
    if (引擎 == nullptr || 引擎->数据库 == nullptr || !引擎->别名字段开启) return;
    if (文件ID < 0 || 引擎->数据库->取有效行地址(文件ID) == nullptr) return;
    std::string 路径;
    if (!迅捷搜::索引::取完整路径(*引擎->数据库, 引擎->文件名池, 文件ID, 路径)) return;
    thread_local std::unique_ptr<迅捷搜::平台::别名来源> 来源;
    if (!来源) 来源 = 迅捷搜::平台::创建别名来源();
    if (!来源) return;

    const std::string_view 文件名 = 取路径文件名(路径);
    const std::int32_t 父ID = 引擎->数据库->取父索引(文件ID);
    const bool 是Ini = 是DesktopIni名(文件名);
    const bool 是目录 = 引擎->数据库->是否目录(文件ID);
    // 只有 desktop.ini 自身变化（或目录整体复制/移入）才需要丢弃按目录缓存的旧内容。
    // 旧实现每条事件都清空缓存 → 普通文件的别名查询每次都重读 desktop.ini（磁盘 I/O），
    // 补录/批量新建时把同步吞吐压到几百条/秒（实测 ~338 条/秒，读取侧 10 万条/秒）。
    if (是Ini || 是目录) {
        来源->清空缓存();
    }
    if (是Ini) {
        if (父ID >= 0 && 父ID != 文件ID) {
            // desktop.ini 新建/修改：目录别名给父目录，文件别名给父目录全部直接子项。
            刷新目录内别名(引擎, 父ID, 路径, *来源, true);
        }
        // 旧源 枚举文件:1595-1603：desktop.ini 自身也参与路径别名覆盖。
        应用路径别名到行(引擎, 文件ID, true);
        return;
    }

    if (是目录) {
        // 整目录复制/移入：目录自带 desktop.ini 已落盘时，刷新自身文件夹别名与子项。
        const char 分隔 = 迅捷搜::平台::路径分隔符();
        const std::string 自身ini = 路径 + (路径.empty() || 路径.back() == 分隔 ? "" : std::string(1, 分隔)) + "desktop.ini";
        迅捷搜::平台::基础文件信息 信息{};
        if (迅捷搜::平台::读取基础文件信息(自身ini, 信息) && 信息.是目录 == false) {
            刷新目录内别名(引擎, 文件ID, 自身ini, *来源, true);
        }
    }
    // 普通新行/目录：父目录 desktop.ini 若定义了自身文件名，则补文件别名（只补空，不覆盖）。
    if (父ID >= 0 && 父ID != 文件ID) {
        const auto 候选 = 来源->取别名(路径);
        if (!候选.empty()) 设置行别名(引擎, 文件ID, 候选.front(), false);
    }
    // 路径别名优先：旧源 同步应用别名 第 2 段，覆盖 desktop.ini 等来源并 +5。
    应用路径别名到行(引擎, 文件ID, true);
}

}  // namespace 迅捷搜::引擎

