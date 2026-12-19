// 测试/名字池一致性测试.cpp
// 随机操作 + 参考模型对照：新建/新建_唯一/删除引用/压实/未归并名次/整理/导出导入。
// 目的：D-335 延迟回收（删除只记待回收、批末压实）后，验证：
//   1) 槽位/引用计次/存活状态与模型一致；
//   2) 压实后（排序表只剩活槽、尾部未归并）取名次/构建名次表 与全排序名次一致（D1 尾段口径）；
//   3) 排序序列 = 活槽按文件名降序；整理后槽位重排/映射正确；
//   4) 导出→导入往返保持活槽文本/引用计次/空洞/名次。
#include "断言.h"

#include "../存储/名字池.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using 迅捷搜::存储::名字池;

struct 模型槽 {
    std::string 名;
    std::uint32_t 引用 = 0;
    bool 存活 = false;
    bool 记录已释放 = true;  // 空洞/未分配
};

struct 模型 {
    std::vector<模型槽> 槽;

    std::size_t 有效数() const {
        std::size_t 数 = 0;
        for (const auto& 项 : 槽) {
            if (项.存活) ++数;
        }
        return 数;
    }

    // 按池返回的槽号登记新建结果；校验该槽在模型里是“可用槽”（尾插或已释放的空洞）。
    bool 登记新建(std::string_view 名, std::size_t 池槽) {
        if (池槽 == 槽.size()) {
            槽.push_back(模型槽{std::string(名), 1, true, false});
            return true;
        }
        if (池槽 > 槽.size()) return false;
        模型槽& 目标 = 槽[池槽];
        if (目标.存活 || 目标.引用 != 0 || !目标.记录已释放) return false;
        目标 = 模型槽{std::string(名), 1, true, false};
        return true;
    }

    std::int32_t 找活槽(std::string_view 名) const {
        for (std::size_t i = 0; i < 槽.size(); ++i) {
            if (槽[i].存活 && 槽[i].名 == 名) return static_cast<std::int32_t>(i);
        }
        return -1;
    }

    bool 删除引用(std::size_t 槽号, std::uint32_t& 返回引用) {
        if (槽号 >= 槽.size() || !槽[槽号].存活) return false;
        返回引用 = 槽[槽号].引用;
        if (槽[槽号].引用 > 1) {
            --槽[槽号].引用;
        } else {
            槽[槽号].引用 = 0;
            槽[槽号].存活 = false;  // 记录保留到压实时才释放
        }
        return true;
    }

    // 池压实会释放全部 ref=0 的死槽记录（本测试无导入空洞，待回收 = 全部死槽）。
    void 压实() {
        for (auto& 项 : 槽) {
            if (!项.存活 && 项.引用 == 0) {
                项.名.clear();
                项.记录已释放 = true;
            }
        }
    }

    std::size_t 空闲数() const {
        std::size_t 数 = 0;
        for (const auto& 项 : 槽) {
            if (!项.存活 && 项.引用 == 0 && 项.记录已释放) ++数;
        }
        return 数;
    }
};

std::vector<std::size_t> 参考名次(const std::vector<模型槽>& 槽表) {
    std::vector<std::size_t> 活槽;
    for (std::size_t i = 0; i < 槽表.size(); ++i) {
        if (槽表[i].存活) 活槽.push_back(i);
    }
    std::stable_sort(活槽.begin(), 活槽.end(), [&槽表](std::size_t 甲, std::size_t 乙) {
        return 名字池::文件名排在前(槽表[乙].名, 槽表[甲].名);
    });
    std::vector<std::size_t> 名次(槽表.size(), static_cast<std::size_t>(-1));
    for (std::size_t i = 0; i < 活槽.size(); ++i) 名次[活槽[i]] = i;
    return 名次;
}

void 校验状态(const 名字池& 池, const 模型& 模型, const char* 阶段, bool 已压实) {
    ::迅捷搜测试::记录(池.成员数() == 模型.槽.size(), 阶段, __FILE__, __LINE__);
    ::迅捷搜测试::记录(池.有效数() == 模型.有效数(), 阶段, __FILE__, __LINE__);
    ::迅捷搜测试::记录(池.空闲数() == 模型.空闲数(), 阶段, __FILE__, __LINE__);
    for (std::size_t i = 0; i < 模型.槽.size(); ++i) {
        const 模型槽& 期 = 模型.槽[i];
        ::迅捷搜测试::记录(池.是否有效(i) == 期.存活, 阶段, __FILE__, __LINE__);
        if (期.存活) {
            ::迅捷搜测试::记录(池.取引用计次(i) == 期.引用, 阶段, __FILE__, __LINE__);
            ::迅捷搜测试::记录(池.取文本(i) == 期.名, 阶段, __FILE__, __LINE__);
        } else if (已压实 || 期.记录已释放) {
            ::迅捷搜测试::记录(池.取引用计次(i) == 0, 阶段, __FILE__, __LINE__);
            ::迅捷搜测试::记录(池.取文本(i).empty(), 阶段, __FILE__, __LINE__);
        } else {
            // 压实前文本仍保留（空洞只由 2B 0 表示），但已不算有效槽
            ::迅捷搜测试::记录(池.取引用计次(i) == 0, 阶段, __FILE__, __LINE__);
            ::迅捷搜测试::记录(池.取文本(i) == 期.名, 阶段, __FILE__, __LINE__);
        }
    }
}

void 校验名次(const 名字池& 池, const 模型& 模型, const char* 阶段) {
    const auto 期 = 参考名次(模型.槽);
    std::vector<std::int32_t> 表(模型.槽.size(), -1);
    池.构建名次表(表);
    static int 已打印 = 0;
    for (std::size_t i = 0; i < 模型.槽.size(); ++i) {
        if (!模型.槽[i].存活) continue;
        const bool 取名次对 = 池.取名次(i) == static_cast<std::int64_t>(期[i]);
        const bool 表对 = 表[i] == static_cast<std::int32_t>(期[i]);
        if ((!取名次对 || !表对) && 已打印 < 3) {
            ++已打印;
            std::printf("[明细] 阶段=%s 槽=%zu 名=%s 取名次=%lld 表=%d 期望=%zu 序列=[",
                        阶段, i, 模型.槽[i].名.c_str(),
                        static_cast<long long>(池.取名次(i)), 表[i], 期[i]);
            for (const auto 序槽 : 池.排序序列()) {
                const std::string_view 文本 = 池.取文本(序槽);
                std::printf("%u:%.*s ", 序槽, static_cast<int>(文本.size()), 文本.data());
            }
            std::printf("]\n");
        }
        ::迅捷搜测试::记录(取名次对, 阶段, __FILE__, __LINE__);
        ::迅捷搜测试::记录(表对, 阶段, __FILE__, __LINE__);
    }
}

void 校验排序(const 名字池& 池, const 模型& 模型, const char* 阶段) {
    const auto &序列 = 池.排序序列();
    static int 已打印 = 0;
    ::迅捷搜测试::记录(序列.size() == 模型.有效数(), 阶段, __FILE__, __LINE__);
    for (std::size_t i = 1; i < 序列.size(); ++i) {
        // 序列是降序：前一个必须不小于后一个 → 不能出现 (前 < 后)
        const bool 单调 = !名字池::文件名排在前(池.取文本(序列[i - 1]), 池.取文本(序列[i]));
        if (!单调 && 已打印 < 3) {
            ++已打印;
            std::printf("[排序明细] 阶段=%s 位置=%zu 前=%u:%s 后=%u:%s\n", 阶段, i,
                        序列[i - 1], std::string(池.取文本(序列[i - 1])).c_str(),
                        序列[i], std::string(池.取文本(序列[i])).c_str());
        }
        ::迅捷搜测试::记录(单调, 阶段, __FILE__, __LINE__);
    }
    const auto 期 = 参考名次(模型.槽);
    for (std::size_t i = 0; i < 序列.size(); ++i) {
        ::迅捷搜测试::记录(期[序列[i]] == i, 阶段, __FILE__, __LINE__);
    }
}

}  // namespace

int main() {
    // 定点：删除引用(归零)后又被 引用加 复活 → 压实不得释放仍被引用的记录
    {
        名字池 池;
        const std::int32_t 槽 = 池.新建("x");
        ::迅捷搜测试::记录(槽 == 0, "新建 x", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.删除引用(0) == 0, "删除引用归零", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.引用加(0, 1), "复活引用 +1", __FILE__, __LINE__);
        池.压实回收槽();
        ::迅捷搜测试::记录(池.是否有效(0), "复活槽压实后仍有效", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.取文本(0) == "x", "复活槽文本保留", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.取引用计次(0) == 1, "复活槽引用保留", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.有效数() == 1, "复活槽有效数", __FILE__, __LINE__);
    }

    // 定点：复活后再归零 → 同一个槽在待回收里出现两次，压实只能还一次（否则新建拿到同一槽互相覆盖）
    {
        名字池 池;
        ::迅捷搜测试::记录(池.新建("x") == 0, "新建 x=0", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.删除引用(0) == 0, "删除引用归零", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.引用加(0, 1), "复活引用 +1", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.删除引用(0) == 0, "再次删除引用归零", __FILE__, __LINE__);
        池.压实回收槽();
        const std::int32_t 甲 = 池.新建("y");
        const std::int32_t 乙 = 池.新建("z");
        ::迅捷搜测试::记录(甲 == 0 && 乙 != 0, "空闲槽只发放一次（不重复还槽）", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.取文本(0) == "y" && 池.取文本(乙) == "z",
                            "两次新建各自独立记录", __FILE__, __LINE__);
    }

    const std::string 名池[] = {
        "a", "b", "c.txt", "file1.txt", "file2.txt", "file10.txt", "file100.txt",
        "a01b", "a1b", "report.doc", "报告.docx", "x-y", "x_y", "x.z", "zzz",
        "1", "2", "10", "001", "alpha", "alphabeta", "alphabeta2", "A", "B",
    };
    const std::size_t 名数 = sizeof(名池) / sizeof(名池[0]);

    std::mt19937 随机(20261124);
    for (int 轮 = 0; 轮 < 8; ++轮) {
        名字池 池;
        模型 模型;
        for (int 步 = 0; 步 < 900; ++步) {
            const int 动作 = static_cast<int>(随机() % 100);
            if (动作 < 52) {
                const std::string& 名 = 名池[随机() % 名数];
                const std::int32_t 期槽 = 模型.找活槽(名);
                const std::int32_t 槽 = 池.新建(名);
                if (期槽 >= 0) {
                    ::迅捷搜测试::记录(槽 == 期槽, "新建命中已有槽", __FILE__, __LINE__);
                    ++模型.槽[static_cast<std::size_t>(期槽)].引用;
                } else {
                    ::迅捷搜测试::记录(槽 >= 0, "新建成功", __FILE__, __LINE__);
                    if (槽 >= 0) {
                        ::迅捷搜测试::记录(模型.登记新建(名, static_cast<std::size_t>(槽)),
                                            "新建槽号是可用槽", __FILE__, __LINE__);
                    }
                }
                if (槽 >= 0) {
                    校验状态(池, 模型, "新建后", false);
                }
            } else if (动作 < 74) {
                std::size_t 候选数 = 0;
                for (const auto& 项 : 模型.槽) if (项.存活) ++候选数;
                if (候选数 != 0) {
                    std::size_t 选 = 随机() % 候选数;
                    std::size_t 槽 = 0;
                    for (std::size_t i = 0; i < 模型.槽.size(); ++i) {
                        if (模型.槽[i].存活 && 选-- == 0) { 槽 = i; break; }
                    }
                    std::uint32_t 期引用 = 0;
                    ::迅捷搜测试::记录(模型.删除引用(槽, 期引用), "模型可删", __FILE__, __LINE__);
                    const std::int32_t 返回 = 池.删除引用(槽);
                    ::迅捷搜测试::记录(返回 == static_cast<std::int32_t>(期引用 == 1 ? 0 : 期引用 - 1),
                                        "删除引用返回值", __FILE__, __LINE__);
                }
            } else if (动作 < 82) {
                const std::string 名 = "uniq" + std::to_string(随机());
                const std::int32_t 槽 = 池.新建_唯一(名);
                ::迅捷搜测试::记录(槽 >= 0, "新建_唯一成功", __FILE__, __LINE__);
                if (槽 >= 0) {
                    ::迅捷搜测试::记录(模型.登记新建(名, static_cast<std::size_t>(槽)),
                                        "新建_唯一槽号是可用槽", __FILE__, __LINE__);
                }
            } else if (动作 < 94) {
                // 压实后排序表只剩活槽，尾部仍未归并：校验 D1 尾段名次口径
                池.压实回收槽();
                模型.压实();
                校验状态(池, 模型, "压实后", true);
                校验名次(池, 模型, "压实后未归并名次");
            } else {
                池.批末清理回收槽();
            }
            if (步 % 53 == 0) {
                校验状态(池, 模型, "步内状态", false);
            }
            if (步 % 211 == 0) {
                池.压实回收槽();
                模型.压实();
                校验名次(池, 模型, "周期压实名次");
                池.全量归并排序();
                校验排序(池, 模型, "全量归并排序");
            }
        }
        校验状态(池, 模型, "轮末状态", false);

        // 整理：映射/文本/引用/顺序
        池.压实回收槽();
        模型.压实();
        std::vector<std::int32_t> 映射;
        const std::vector<模型槽> 整理前 = 模型.槽;
        池.整理(映射);
        std::vector<std::size_t> 活槽;
        for (std::size_t i = 0; i < 整理前.size(); ++i) if (整理前[i].存活) 活槽.push_back(i);
        std::stable_sort(活槽.begin(), 活槽.end(), [&](std::size_t 甲, std::size_t 乙) {
            return 名字池::文件名排在前(整理前[乙].名, 整理前[甲].名);
        });
        ::迅捷搜测试::记录(池.成员数() == 活槽.size(), "整理后成员数", __FILE__, __LINE__);
        ::迅捷搜测试::记录(池.有效数() == 活槽.size(), "整理后有效数", __FILE__, __LINE__);
        for (std::size_t 新 = 0; 新 < 活槽.size(); ++新) {
            const std::size_t 旧 = 活槽[新];
            ::迅捷搜测试::记录(映射[旧] == static_cast<std::int32_t>(新), "整理映射", __FILE__, __LINE__);
            ::迅捷搜测试::记录(池.取文本(新) == 整理前[旧].名, "整理文本", __FILE__, __LINE__);
            ::迅捷搜测试::记录(池.取引用计次(新) == 整理前[旧].引用, "整理引用计次", __FILE__, __LINE__);
        }
        for (std::size_t i = 0; i < 整理前.size(); ++i) {
            if (!整理前[i].存活) {
                ::迅捷搜测试::记录(映射[i] == -1, "整理空洞映射 -1", __FILE__, __LINE__);
            }
        }

        // 导出→导入往返
        std::vector<std::uint8_t> 段;
        池.导出(段);
        池.导出引用计数(段);
        名字池 读入;
        const std::int64_t 消费 = 读入.导入(段.data(), 段.size());
        ::迅捷搜测试::记录(消费 == static_cast<std::int64_t>(段.size()), "导入消费长度", __FILE__, __LINE__);
        ::迅捷搜测试::记录(读入.成员数() == 池.成员数(), "导入成员数", __FILE__, __LINE__);
        ::迅捷搜测试::记录(读入.有效数() == 池.有效数(), "导入有效数", __FILE__, __LINE__);
        for (std::size_t i = 0; i < 池.成员数(); ++i) {
            ::迅捷搜测试::记录(读入.取引用计次(i) == 池.取引用计次(i), "导入引用计次", __FILE__, __LINE__);
            if (池.是否有效(i)) {
                ::迅捷搜测试::记录(读入.取文本(i) == 池.取文本(i), "导入文本", __FILE__, __LINE__);
            }
        }
        std::vector<std::int32_t> 原表(池.成员数(), -1);
        std::vector<std::int32_t> 读表(池.成员数(), -1);
        池.构建名次表(原表);
        读入.构建名次表(读表);
        for (std::size_t i = 0; i < 池.成员数(); ++i) {
            if (!池.是否有效(i)) continue;
            ::迅捷搜测试::记录(原表[i] == 读表[i], "导入后名次表一致", __FILE__, __LINE__);
            ::迅捷搜测试::记录(读入.取名次(i) == 池.取名次(i), "导入后取名次一致", __FILE__, __LINE__);
        }
    }

    return ::迅捷搜测试::汇总("名字池一致性");
}
