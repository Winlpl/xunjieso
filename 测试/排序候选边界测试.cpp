// 测试/排序候选边界测试.cpp
// 覆盖优化排序候选（有效行 >= 1000 才进入）与逐项比较口径一致的边界：
//   · 1024/1025 层深链的“层数”截断与“根目录”第 1024 个祖先截断；
//   · 失效父索引（取父索引对无效行返回 0）与自指父链的根/层数计算；
//   · 深链缓存命中后不得把 1024 层以上的真实深度写回结果。
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../引擎/引擎对象.h"
#include "../引擎/排序候选.h"
#include "../结果/排序类型.h"
#include "../存储/字段表.h"
#include "../存储/名字池.h"
#include "../索引/索引集合.h"
#include "../平台/平台.h"

using namespace 迅捷搜;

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

// 全部小写字母名字：自然序与字节序一致，便于直接按字符串比较校验平局顺序。
std::string 编码名(int 序号) {
    std::string 名(5, 'a');
    int 值 = 序号;
    for (int i = 4; i >= 0; --i) {
        名[static_cast<std::size_t>(i)] = static_cast<char>('a' + (值 % 26));
        值 /= 26;
    }
    return 名;
}

struct 夹具 {
    std::unique_ptr<xjs_engine> 引擎{new xjs_engine()};
    std::vector<std::string> 名字;
    std::vector<bool> 目录表;

    std::int32_t 建行(std::string 名, std::int32_t 父, bool 目录) {
        const std::size_t 槽 = 引擎->文件名池.新建_唯一(名);
        return 建行用槽(std::move(名), 槽, 父, 目录);
    }

    std::int32_t 建行用槽(std::string 名, std::size_t 槽, std::int32_t 父, bool 目录) {
        const std::int32_t ID = 引擎->数据库->分配ID();
        引擎->数据库->置文件名索引(ID, static_cast<std::int32_t>(槽));
        引擎->数据库->写字段(ID, "父索引", 父);
        引擎->数据库->写字段(ID, "文件类型", 目录 ? 255 : 0);
        名字.resize(static_cast<std::size_t>(ID) + 1);
        名字[static_cast<std::size_t>(ID)] = std::move(名);
        目录表.resize(static_cast<std::size_t>(ID) + 1, false);
        目录表[static_cast<std::size_t>(ID)] = 目录;
        return ID;
    }

    // 与平局键同序：目录位（升序非目录在前）→ 名字自然序（此处全小写字母=字节序）→ ID。
    bool 平局前(std::int32_t 甲, std::int32_t 乙) const {
        const bool 甲目 = 目录表[static_cast<std::size_t>(甲)];
        const bool 乙目 = 目录表[static_cast<std::size_t>(乙)];
        if (甲目 != 乙目) return !甲目;
        const std::string& 名甲 = 名字[static_cast<std::size_t>(甲)];
        const std::string& 名乙 = 名字[static_cast<std::size_t>(乙)];
        if (名甲 != 名乙) return 名甲 < 名乙;
        return 甲 < 乙;
    }
};

std::int32_t 参层(const 夹具& f, std::int32_t ID) {
    std::int32_t 当前 = ID;
    std::int32_t 深度 = 0;
    for (std::int32_t i = 0; i < 1024; ++i) {
        const std::int32_t 父 = f.引擎->数据库->取父索引(当前);
        if (父 < 0 || 父 == 当前) break;
        当前 = 父;
        ++深度;
    }
    return 深度;
}

std::int32_t 参根(const 夹具& f, std::int32_t ID) {
    std::int32_t 当前 = ID;
    for (std::int32_t i = 0; i < 1024; ++i) {
        const std::int32_t 父 = f.引擎->数据库->取父索引(当前);
        if (父 < 0 || 父 == 当前) return 当前;
        当前 = 父;
    }
    return 当前;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    夹具 f;

    // 深链：ID 0..1024 依次为父子，ID 1025 再深一层（共 1025 条边）。
    const std::int32_t 根 = f.建行(编码名(0) + "root", -1, true);
    std::int32_t 前 = 根;
    for (int i = 1; i <= 1024; ++i) {
        前 = f.建行(编码名(i), 前, i == 1024 ? false : true);
    }
    const std::int32_t 深1024 = 前;
    const std::int32_t 深1025 = f.建行(编码名(1025), 深1024, false);

    // 失效父索引：取父索引(无效行) 返回 0，继续按结点 0 计算。
    const std::int32_t 失效父 = f.建行(编码名(1026), 999999, false);
    // 自指父链与子节点。
    const std::int32_t 自指 = f.建行(编码名(1027), 0, true);
    f.引擎->数据库->写字段(自指, "父索引", 自指);
    const std::int32_t 自指子 = f.建行(编码名(1028), 自指, false);

    const std::size_t 槽数 = f.引擎->数据库->槽数();
    std::vector<std::int32_t> 全ID;
    全ID.reserve(槽数);
    for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(槽数); ++ID) {
        if (f.引擎->数据库->取有效行地址(ID) != nullptr) 全ID.push_back(ID);
    }
    断言(全ID.size() >= 1000, "测试数据达到优化排序入口门槛");

    // 1) 层数升序：与逐项比较同口径（1024 层封顶、失效父走 0、自指为 0）。
    {
        std::vector<std::int32_t> 期望 = 全ID;
        std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
            const std::int32_t 层甲 = 参层(f, 甲);
            const std::int32_t 层乙 = 参层(f, 乙);
            if (层甲 != 层乙) return 层甲 < 层乙;
            return f.平局前(甲, 乙);
        });
        const auto 实际 = 引擎::构建排序候选(f.引擎.get(), 结果::排序字段::层数, true);
        断言(实际 == 期望, "层数排序与逐项比较完全一致（含 1025 层截断/失效父/自指）");
        断言(参层(f, 深1025) == 1024, "参考口径 1025 层节点层数封顶 1024");
        断言(参层(f, 失效父) == 2, "失效父索引经取父索引(无效)=0 后层数为 2");
        断言(参层(f, 自指) == 0 && 参层(f, 自指子) == 1,
             "自指根层数 0，直接子节点层数 1");
    }

    // 2) 根目录升序：1024 层封顶处返回第 1024 个祖先，且根缓存不能把深链节点错存为同一根。
    {
        auto 根名 = [&](std::int32_t ID) -> const std::string& {
            const std::int32_t 根 = 参根(f, ID);
            return f.名字[static_cast<std::size_t>(根)];
        };
        std::vector<std::int32_t> 期望 = 全ID;
        std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
            const std::string& 根甲 = 根名(甲);
            const std::string& 根乙 = 根名(乙);
            if (根甲 != 根乙) return 根甲 < 根乙;
            return f.平局前(甲, 乙);
        });
        const auto 实际 = 引擎::构建排序候选(f.引擎.get(), 结果::排序字段::根目录, true);
        断言(实际 == 期望, "根目录排序与逐项比较完全一致（含 1024 层截断/失效父/自指）");
        断言(参根(f, 深1024) == 根, "1024 层节点根为 0 号根");
        断言(参根(f, 深1025) == 1, "1025 层节点根为第 1024 个祖先（ID 1）");
        断言(参根(f, 失效父) == 根, "失效父索引节点根回到 0 号根");
        断言(参根(f, 自指) == 自指 && 参根(f, 自指子) == 自指,
             "自指父链根为自身，子节点根为自指节点");
    }

    // 索引集合用于子树统计/直接子项排序；重建后子链包含上述深链、自指与失效父节点。
    断言(f.引擎->索引 != nullptr && f.引擎->索引->重建(), "测试夹具重建目录索引");
    const auto 有效表 = [&](std::int32_t ID) {
        return f.引擎->数据库->取有效行地址(ID) != nullptr;
    };
    const auto 父表 = [&](std::int32_t ID) {
        return f.引擎->数据库->取父索引(ID);
    };
    const auto 平局方向 = [&](std::int32_t 甲, std::int32_t 乙, bool 升序) {
        const bool 甲目 = f.目录表[static_cast<std::size_t>(甲)];
        const bool 乙目 = f.目录表[static_cast<std::size_t>(乙)];
        if (甲目 != 乙目) return 升序 ? !甲目 : 甲目;
        const std::string& 名甲 = f.名字[static_cast<std::size_t>(甲)];
        const std::string& 名乙 = f.名字[static_cast<std::size_t>(乙)];
        if (名甲 != 名乙) return 升序 ? (名甲 < 名乙) : (名甲 > 名乙);
        return 甲 < 乙;
    };

    // 3) 子树统计：深度 > 500 截断口径下，祖先递归缓存的截断结果不得污染该节点
    //    作为顶层行（深度 0）的统计值。
    {
        auto 参考子树 = [&](auto&& 自身, std::int32_t 目录ID, int 模式, int 深度) -> std::int64_t {
            if (深度 > 500 || !f.目录表[static_cast<std::size_t>(目录ID)]) return 0;
            std::int64_t 计数 = 0;
            std::size_t 步数 = 0;
            const std::size_t 上限 = 槽数 + 1;
            std::int32_t 子 = f.引擎->索引->子链().取首子ID(目录ID);
            while (子 >= 0 && 步数 < 上限) {
                ++步数;
                if (有效表(子) && 父表(子) == 目录ID) {
                    if (f.目录表[static_cast<std::size_t>(子)]) {
                        if (模式 == 1 || 模式 == 2) ++计数;
                        if (模式 <= 2 && 深度 < 500) {
                            计数 += 自身(自身, 子, 模式, 深度 + 1);
                        }
                    } else if (模式 != 1) {
                        ++计数;
                    }
                }
                子 = f.引擎->索引->子链().取下一兄弟(子);
            }
            return 计数;
        };
        const 结果::排序字段 字段们[3] = {结果::排序字段::子树文件数,
                                          结果::排序字段::子树目录数,
                                          结果::排序字段::子树条目数};
        for (int 模式 = 0; 模式 < 3; ++模式) {
            std::vector<std::int64_t> 键值(槽数, 0);
            for (std::int32_t ID : 全ID) {
                键值[static_cast<std::size_t>(ID)] = 参考子树(参考子树, ID, 模式, 0);
            }
            for (const bool 升序 : {true, false}) {
                std::vector<std::int32_t> 期望 = 全ID;
                std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
                    const std::int64_t a = 键值[static_cast<std::size_t>(甲)];
                    const std::int64_t b = 键值[static_cast<std::size_t>(乙)];
                    if (a != b) return 升序 ? a < b : a > b;
                    return 平局方向(甲, 乙, 升序);
                });
                const auto 实际 = 引擎::构建排序候选(f.引擎.get(), 字段们[模式], 升序);
                断言(实际 == 期望, "子树统计排序与逐项比较一致（含 500 层截断缓存复用）");
            }
        }
    }

    // 4) 路径族：逐项比较器最多收集 1024 个节点（文件路径含自身，父路径不含自身），
    //    深链在第 1024 层边界不能多算祖先。
    {
        constexpr char 分隔 = 迅捷搜::平台::路径分隔符();
        auto 参考路径 = [&](std::int32_t ID, bool 只要父) -> std::string {
            std::int32_t 当前 = 只要父 ? 父表(ID) : ID;
            if (当前 < 0 || (只要父 && 当前 == ID)) return {};
            std::vector<std::string_view> 链;
            for (int i = 0; i < 1024 && 当前 >= 0; ++i) {
                const std::int32_t 槽 = f.引擎->数据库->取文件名索引(当前);
                if (槽 >= 0 &&
                    static_cast<std::size_t>(槽) < f.引擎->文件名池.成员数()) {
                    const std::string_view 名 =
                        f.引擎->文件名池.取文本(static_cast<std::size_t>(槽));
                    if (!名.empty()) 链.push_back(名);
                }
                const std::int32_t 父 = 父表(当前);
                if (父 < 0 || 父 == 当前) break;
                当前 = 父;
            }
            std::string 路径;
            for (auto 迭代 = 链.rbegin(); 迭代 != 链.rend(); ++迭代) {
                if (!路径.empty()) 路径.push_back(分隔);
                路径.append(迭代->data(), 迭代->size());
            }
            return 路径;
        };
        for (const bool 只要父 : {true, false}) {
            std::vector<std::string> 路径表(槽数, std::string{});
            for (std::int32_t ID : 全ID) {
                路径表[static_cast<std::size_t>(ID)] = 参考路径(ID, 只要父);
            }
            const 结果::排序字段 字段 =
                只要父 ? 结果::排序字段::父路径 : 结果::排序字段::文件路径;
            for (const bool 升序 : {true, false}) {
                std::vector<std::int32_t> 期望 = 全ID;
                std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
                    const std::string& a = 路径表[static_cast<std::size_t>(甲)];
                    const std::string& b = 路径表[static_cast<std::size_t>(乙)];
                    if (a != b) return 升序 ? a < b : a > b;
                    return 平局方向(甲, 乙, 升序);
                });
                const auto 实际 = 引擎::构建排序候选(f.引擎.get(), 字段, 升序);
                断言(实际 == 期望, "路径族排序与逐项比较一致（含 1024 节点收集上限）");
            }
        }
    }

    // 5) 空文本槽与无效文件名槽：逐项比较器对两者都取到空名字，按目录位/空名/ID 平局；
    //    优化路径不能把“有效但空文本”的槽映射成比无效槽更大的名字键。
    {
        夹具 e;
        for (int i = 0; i < 1000; ++i) {
            e.建行(编码名(i), -1, false);
        }
        const std::size_t 空槽 = e.引擎->文件名池.新建_唯一("");
        const std::int32_t 空槽ID = e.建行用槽("", 空槽, -1, false);
        const std::int32_t 无效槽ID =
            e.建行用槽("", static_cast<std::size_t>(999999), -1, false);
        断言(空槽ID < 无效槽ID, "空文本槽行 ID 小于无效槽行 ID");
        std::vector<std::int32_t> 全;
        const std::size_t 测试槽数 = e.引擎->数据库->槽数();
        全.reserve(测试槽数);
        for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(测试槽数); ++ID) {
            if (e.引擎->数据库->取有效行地址(ID) != nullptr) 全.push_back(ID);
        }
        断言(全.size() >= 1000, "空文本/无效槽测试数据达到优化排序入口门槛");
        for (const 结果::排序字段 字段 : {结果::排序字段::文件名,
                                          结果::排序字段::根目录}) {
            for (const bool 升序 : {true, false}) {
                std::vector<std::int32_t> 期望 = 全;
                std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
                    const std::string& 名甲 = e.名字[static_cast<std::size_t>(甲)];
                    const std::string& 名乙 = e.名字[static_cast<std::size_t>(乙)];
                    if (名甲 != 名乙) return 升序 ? (名甲 < 名乙) : (名甲 > 名乙);
                    return 甲 < 乙;
                });
                const auto 实际 = 引擎::构建排序候选(e.引擎.get(), 字段, 升序);
                断言(实际 == 期望, "空文本槽与无效槽排序等价于逐项比较");
            }
        }
    }

    // 6) 同名不同文本槽：名字池加载路径可用 新建_唯一 保留重复文本槽；
    //    逐项比较器对同名行落到 ID 平局，优化路径不能把槽的插入名次当平局键。
    {
        夹具 d;
        for (int i = 0; i < 1000; ++i) {
            d.建行(编码名(i), -1, false);
        }
        const std::size_t 槽甲 = d.引擎->文件名池.新建_唯一("dupx");
        const std::size_t 槽乙 = d.引擎->文件名池.新建_唯一("dupx");
        std::vector<std::int32_t> 名次(d.引擎->文件名池.成员数(), -1);
        d.引擎->文件名池.构建名次表(名次);
        const std::int32_t 位甲 = 名次[槽甲];
        const std::int32_t 位乙 = 名次[槽乙];
        断言(位甲 >= 0 && 位乙 >= 0 && 位甲 != 位乙,
             "重复文本的两个名字槽在名次表中各占一位");
        const std::size_t 早槽 = 位甲 < 位乙 ? 槽甲 : 槽乙;
        const std::size_t 晚槽 = 位甲 < 位乙 ? 槽乙 : 槽甲;
        // 小 ID 绑较小名次（旧优化路径会把它排到同文本的大 ID 之后）。
        const std::int32_t 小ID = d.建行用槽("dupx", 早槽, -1, false);
        const std::int32_t 大ID = d.建行用槽("dupx", 晚槽, -1, false);
        断言(小ID < 大ID, "重复文本行 ID 顺序固定");
        std::vector<std::int32_t> 全;
        const std::size_t 重复测试槽数 = d.引擎->数据库->槽数();
        全.reserve(重复测试槽数);
        for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(重复测试槽数); ++ID) {
            if (d.引擎->数据库->取有效行地址(ID) != nullptr) 全.push_back(ID);
        }
        断言(全.size() >= 1000, "重复文本测试数据达到优化排序入口门槛");
        const 结果::排序字段 字段们[4] = {结果::排序字段::文件名, 结果::排序字段::别名,
                                          结果::排序字段::修改时间, 结果::排序字段::根目录};
        for (const 结果::排序字段 字段 : 字段们) {
            for (const bool 升序 : {true, false}) {
                std::vector<std::int32_t> 期望 = 全;
                std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
                    const std::string& 名甲 = d.名字[static_cast<std::size_t>(甲)];
                    const std::string& 名乙 = d.名字[static_cast<std::size_t>(乙)];
                    if (名甲 != 名乙) return 升序 ? (名甲 < 名乙) : (名甲 > 名乙);
                    return 甲 < 乙;
                });
                const auto 实际 = 引擎::构建排序候选(d.引擎.get(), 字段, 升序);
                断言(实际 == 期望, "同名不同槽排序与逐项比较一致（平局按 ID 升序）");
            }
        }
    }

    // 7) 全字段等价：富名称（中文/符号/重复点/空扩展名/大小写）、目录树、负数与重复数值、
    //    别名分组（含空别名槽）下，优化路径必须与逐项比较口径逐行一致。
    {
        夹具 g;
        std::vector<std::int32_t> 目录们;
        for (int i = 0; i < 5; ++i) {
            目录们.push_back(g.建行("目录" + 编码名(i), -1, true));
        }
        目录们.push_back(g.建行("子目录", 目录们[0], true));
        bool 别名设置全成功 = true;
        constexpr int 文件数 = 1080;
        for (int i = 0; i < 文件数; ++i) {
            std::string 名;
            switch (i % 23) {
                case 0: 名 = "alpha."; break;
                case 1: 名 = ".hidden"; break;
                case 2: 名 = "a.b.c"; break;
                case 3: 名 = "中文.文件"; break;
                case 4: 名 = "😀.PNG"; break;
                case 5: 名 = "x..y"; break;
                case 6: 名 = "A.TXT"; break;
                case 7: 名 = "a.txt"; break;
                case 8: 名 = " 空格 .txt"; break;
                default:
                    名 = 编码名(i) + (i % 3 == 0 ? ".txt" : (i % 3 == 1 ? ".tar.gz" : ""));
                    break;
            }
            std::int32_t 父 = (i % 7 == 0)
                                  ? -1
                                  : 目录们[static_cast<std::size_t>(i) % 目录们.size()];
            const bool 目 = (i % 41 == 0);
            const std::int32_t ID = g.建行(名, 父, 目);
            auto* 库 = g.引擎->数据库.get();
            库->写字段(ID, "文件编号", (i % 11) - 3);
            库->写字段(ID, "文件大小", static_cast<std::int64_t>((i % 53) * 1024));
            库->写字段(ID, "修改时间", (i % 31 == 0) ? -1000 - i
                                                      : static_cast<std::int64_t>(i) * 17);
            库->写字段(ID, "创建时间", static_cast<std::int64_t>((i % 19) - 5) * 101);
            库->写字段(ID, "访问时间", static_cast<std::int64_t>(i % 37) * 313);
            库->写字段(ID, "文件评分", i % 7);
            库->写字段(ID, "文件属性", (i % 5) * 0x10);
            if (!目) 库->写字段(ID, "文件类型", i % 9);
            if (i == 50) 库->写字段(ID, "父索引", 999999);
            if (i == 51) 库->写字段(ID, "父索引", ID);
            if (i % 4 == 0) {
                const std::string 别名文本 =
                    (i % 12 == 0) ? std::string{} : ((i % 8 == 0) ? "别名.中文"
                                                                  : "Alias-" + 编码名(i));
                const std::size_t 别名槽 = g.引擎->文件名池.新建_唯一(别名文本);
                if (!g.引擎->别名索引.设置(ID, static_cast<std::int32_t>(别名槽))) {
                    别名设置全成功 = false;
                }
            }
        }
        断言(别名设置全成功, "富夹具别名索引写入成功");
        断言(g.引擎->索引 != nullptr && g.引擎->索引->重建(), "富夹具重建目录索引");

        const auto* 库 = g.引擎->数据库.get();
        const std::size_t 富槽数 = 库->槽数();
        std::vector<std::int32_t> 全;
        全.reserve(富槽数);
        for (std::int32_t ID = 0; ID < static_cast<std::int32_t>(富槽数); ++ID) {
            if (库->取有效行地址(ID) != nullptr) 全.push_back(ID);
        }
        断言(全.size() >= 1000, "富夹具有效行达到优化排序入口门槛");

        const auto 取名字 = [&](std::int32_t ID) -> std::string_view {
            const std::int32_t 槽 = 库->取文件名索引(ID);
            if (槽 < 0 || static_cast<std::size_t>(槽) >= g.引擎->文件名池.成员数()) {
                return {};
            }
            return g.引擎->文件名池.取文本(static_cast<std::size_t>(槽));
        };
        const auto 取父ID = [&](std::int32_t ID) { return 库->取父索引(ID); };
        const auto 取父名 = [&](std::int32_t ID) -> std::string_view {
            const std::int32_t 父 = 取父ID(ID);
            return 父 >= 0 && 父 != ID ? 取名字(父) : std::string_view{};
        };
        const auto 参考层数 = [&](std::int32_t ID) {
            std::int32_t 当前 = ID;
            std::int32_t 深度 = 0;
            for (std::int32_t i = 0; i < 1024; ++i) {
                const std::int32_t 父 = 取父ID(当前);
                if (父 < 0 || 父 == 当前) break;
                当前 = 父;
                ++深度;
            }
            return 深度;
        };
        const auto 取根ID = [&](std::int32_t ID) {
            std::int32_t 当前 = ID;
            for (std::int32_t i = 0; i < 1024; ++i) {
                const std::int32_t 父 = 取父ID(当前);
                if (父 < 0 || 父 == 当前) return 当前;
                当前 = 父;
            }
            return 当前;
        };
        const auto 取扩展名 = [&](std::int32_t ID) -> std::string_view {
            if (库->是否目录(ID)) return {};
            const std::string_view 名 = 取名字(ID);
            const std::size_t 点 = 名.rfind('.');
            return 点 != std::string_view::npos && 点 > 0 && 点 + 1 < 名.size()
                       ? 名.substr(点 + 1)
                       : std::string_view{};
        };
        const auto 取主文件名 = [&](std::int32_t ID) -> std::string_view {
            const std::string_view 名 = 取名字(ID);
            if (库->是否目录(ID)) return 名;
            const std::size_t 点 = 名.rfind('.');
            return 点 != std::string_view::npos ? 名.substr(0, 点) : 名;
        };
        const auto 取别名槽 = [&](std::int32_t ID) {
            std::int32_t 槽 = -1;
            return g.引擎->别名索引.取(ID, 槽) ? 槽 : -1;
        };
        const auto 取别名文本 = [&](std::int32_t ID) -> std::string_view {
            const std::int32_t 槽 = 取别名槽(ID);
            if (槽 >= 0 && static_cast<std::size_t>(槽) < g.引擎->文件名池.成员数()) {
                return g.引擎->文件名池.取文本(static_cast<std::size_t>(槽));
            }
            return 取名字(ID);
        };
        const auto 有别名 = [&](std::int32_t ID) { return g.引擎->别名索引.含(ID); };

        std::vector<std::string> 名字表(富槽数);
        std::vector<std::string> 别名文本表(富槽数);
        std::vector<std::string> 扩展名表(富槽数);
        std::vector<std::string> 主名表(富槽数);
        std::vector<std::string> 父名表(富槽数);
        std::vector<std::string> 根名表(富槽数);
        std::vector<std::uint8_t> 目录表(富槽数, 0);
        std::vector<std::uint8_t> 别名组表(富槽数, 0);
        for (const std::int32_t ID : 全) {
            const std::size_t 位 = static_cast<std::size_t>(ID);
            名字表[位] = std::string(取名字(ID));
            别名文本表[位] = std::string(取别名文本(ID));
            扩展名表[位] = std::string(取扩展名(ID));
            主名表[位] = std::string(取主文件名(ID));
            父名表[位] = std::string(取父名(ID));
            const std::int32_t 根ID = 取根ID(ID);
            根名表[位] = 根ID >= 0 ? std::string(取名字(根ID)) : std::string{};
            目录表[位] = 库->是否目录(ID) ? 1 : 0;
            别名组表[位] = 有别名(ID) ? 0 : 1;
        }

        const auto 参考直接子项 = [&](std::int32_t ID, bool 要目录) -> std::int64_t {
            if (g.引擎->索引 == nullptr || !库->是否目录(ID)) return 0;
            std::int64_t 数 = 0;
            const std::size_t 上限 = 富槽数 + 1;
            std::size_t 步 = 0;
            std::int32_t 子 = g.引擎->索引->子链().取首子ID(ID);
            while (子 >= 0 && 步 < 上限) {
                ++步;
                if (库->取有效行地址(子) != nullptr && 库->取父索引(子) == ID &&
                    库->是否目录(子) == 要目录) {
                    ++数;
                }
                子 = g.引擎->索引->子链().取下一兄弟(子);
            }
            return 数;
        };
        auto 参考子树 = [&](auto&& 自身, std::int32_t 目录ID, int 模式, int 深度) -> std::int64_t {
            if (深度 > 500 || !库->是否目录(目录ID)) return 0;
            std::int64_t 计数 = 0;
            std::size_t 步 = 0;
            const std::size_t 上限 = 富槽数 + 1;
            std::int32_t 子 = g.引擎->索引->子链().取首子ID(目录ID);
            while (子 >= 0 && 步 < 上限) {
                ++步;
                if (库->取有效行地址(子) != nullptr && 库->取父索引(子) == 目录ID) {
                    if (库->是否目录(子)) {
                        if (模式 == 1 || 模式 == 2) ++计数;
                        if (模式 <= 2 && 深度 < 500) {
                            计数 += 自身(自身, 子, 模式, 深度 + 1);
                        }
                    } else if (模式 != 1) {
                        ++计数;
                    }
                }
                子 = g.引擎->索引->子链().取下一兄弟(子);
            }
            return 计数;
        };

        const auto 比文本 = [](const std::string& a, const std::string& b) -> int {
            const int c = a.compare(b);
            return c < 0 ? -1 : (c > 0 ? 1 : 0);
        };
        const auto 自然比较 = [](const std::string& a, const std::string& b) -> int {
            if (a == b) return 0;
            return 存储::名字池::文件名排在前(a, b) ? -1 : 1;
        };

        const 结果::排序字段 字段们[] = {
            结果::排序字段::文件名,
            结果::排序字段::别名,
            结果::排序字段::扩展名,
            结果::排序字段::主文件名,
            结果::排序字段::父名称,
            结果::排序字段::任何父名称,
            结果::排序字段::根目录,
            结果::排序字段::文件评分,
            结果::排序字段::父索引,
            结果::排序字段::创建时间,
            结果::排序字段::修改时间,
            结果::排序字段::访问时间,
            结果::排序字段::文件大小,
            结果::排序字段::文件属性,
            结果::排序字段::文件类型,
            结果::排序字段::编号,
            结果::排序字段::是否为目录,
            结果::排序字段::文件编号,
            结果::排序字段::层数,
            结果::排序字段::直接子文件数,
            结果::排序字段::直接子目录数,
            结果::排序字段::子树文件数,
            结果::排序字段::子树目录数,
            结果::排序字段::子树条目数,
        };
        for (const 结果::排序字段 字段 : 字段们) {
            std::vector<std::int64_t> 数值(富槽数, 0);
            switch (字段) {
                case 结果::排序字段::文件评分:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取文件评分(ID);
                    break;
                case 结果::排序字段::父索引:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取父索引(ID);
                    break;
                case 结果::排序字段::创建时间:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取创建时间(ID);
                    break;
                case 结果::排序字段::修改时间:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取修改时间(ID);
                    break;
                case 结果::排序字段::访问时间:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取访问时间(ID);
                    break;
                case 结果::排序字段::文件大小:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取文件大小(ID);
                    break;
                case 结果::排序字段::文件属性:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取文件属性(ID);
                    break;
                case 结果::排序字段::文件类型:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取文件类型(ID);
                    break;
                case 结果::排序字段::编号:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = ID;
                    break;
                case 结果::排序字段::是否为目录:
                    for (const auto ID : 全) {
                        数值[static_cast<std::size_t>(ID)] = 目录表[static_cast<std::size_t>(ID)];
                    }
                    break;
                case 结果::排序字段::文件编号:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 库->取文件编号(ID);
                    break;
                case 结果::排序字段::层数:
                    for (const auto ID : 全) 数值[static_cast<std::size_t>(ID)] = 参考层数(ID);
                    break;
                case 结果::排序字段::直接子文件数:
                    for (const auto ID : 全) {
                        数值[static_cast<std::size_t>(ID)] = 参考直接子项(ID, false);
                    }
                    break;
                case 结果::排序字段::直接子目录数:
                    for (const auto ID : 全) {
                        数值[static_cast<std::size_t>(ID)] = 参考直接子项(ID, true);
                    }
                    break;
                case 结果::排序字段::子树文件数:
                case 结果::排序字段::子树目录数:
                case 结果::排序字段::子树条目数: {
                    const int 模式 = 字段 == 结果::排序字段::子树文件数
                                          ? 0
                                          : (字段 == 结果::排序字段::子树目录数 ? 1 : 2);
                    for (const auto ID : 全) {
                        数值[static_cast<std::size_t>(ID)] =
                            参考子树(参考子树, ID, 模式, 0);
                    }
                    break;
                }
                default: break;
            }
            const auto 参考主键比较 = [&](std::int32_t 甲, std::int32_t 乙) -> int {
                const std::size_t a = static_cast<std::size_t>(甲);
                const std::size_t b = static_cast<std::size_t>(乙);
                switch (字段) {
                    case 结果::排序字段::文件名:
                    case 结果::排序字段::别名: return 0;
                    case 结果::排序字段::扩展名: return 比文本(扩展名表[a], 扩展名表[b]);
                    case 结果::排序字段::主文件名: return 比文本(主名表[a], 主名表[b]);
                    case 结果::排序字段::父名称:
                    case 结果::排序字段::任何父名称: return 自然比较(父名表[a], 父名表[b]);
                    case 结果::排序字段::根目录: return 自然比较(根名表[a], 根名表[b]);
                    default: {
                        const auto x = 数值[a];
                        const auto y = 数值[b];
                        return (x > y) - (x < y);
                    }
                }
            };
            for (const bool 升序 : {true, false}) {
                std::vector<std::int32_t> 期望 = 全;
                std::sort(期望.begin(), 期望.end(), [&](std::int32_t 甲, std::int32_t 乙) {
                    const std::size_t a = static_cast<std::size_t>(甲);
                    const std::size_t b = static_cast<std::size_t>(乙);
                    if (字段 == 结果::排序字段::别名 && 别名组表[a] != 别名组表[b]) {
                        return 别名组表[a] < 别名组表[b];  // 有别名组（0）恒前
                    }
                    int c = 参考主键比较(甲, 乙);
                    if (!升序) c = -c;
                    if (c != 0) return c < 0;
                    if (目录表[a] != 目录表[b]) {
                        return 升序 ? (目录表[a] < 目录表[b]) : (目录表[a] > 目录表[b]);
                    }
                    const std::string& 名甲 =
                        字段 == 结果::排序字段::别名 ? 别名文本表[a] : 名字表[a];
                    const std::string& 名乙 =
                        字段 == 结果::排序字段::别名 ? 别名文本表[b] : 名字表[b];
                    if (名甲 != 名乙) {
                        const bool 甲前 = 存储::名字池::文件名排在前(名甲, 名乙);
                        return 升序 ? 甲前 : !甲前;
                    }
                    return 甲 < 乙;
                });
                const auto 实际 = 引擎::构建排序候选(g.引擎.get(), 字段, 升序);
                ++g_断言;
                if (实际 != 期望) {
                    ++g_失败;
                    std::printf("  [失败] 富夹具全字段等价：字段=%d 升序=%d\n",
                                static_cast<int>(字段), 升序 ? 1 : 0);
                }
            }
        }
    }

    std::printf("=== 排序候选边界测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}