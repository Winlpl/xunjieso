// 查询/评分排序器.h
// 旧源：src/搜索结果:481-850 `类 运行时评分排序器`
//   :488 添加路径 / :502 添加后缀 / :517 是否需要二次排序 / :530 排序
//   :609 开始排序 / :703 _增加目录评分 / :740 _增加扩展名评分 / :813 评分加分
//
// 在搜索完成后做动态评分：路径规则整子树加分（边走边加，不取中间数组），
// 扩展名规则按名字索引缓存「扩展名分数已获取」标记，避免同一后缀反复拆字符串。
// 分数是 int16 且双向钳制（负向也要钳，否则 -32768 + (-1) 回绕成 32767 反成最高分）。
#pragma once

#include "../平台/线程池.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::查询 {

// 旧源 运行时评分字段
struct 评分规则项 {
    std::string 匹配值;  // 完整路径 / 后缀（不含点）
    std::int16_t 增减分数 = 0;
    std::int32_t ID = 0;
};

// 评分排序的数据来源（注入式：排序器不依赖具体引擎对象，便于单测与解耦）
struct 评分来源 {
    virtual ~评分来源() = default;
    virtual std::size_t 取槽数() const = 0;
    // 旧源 :555 字段偏移_文件评分 == -1 → 没开启当前字段，直接不排序
    virtual bool 文件评分字段存在() const = 0;
    virtual std::int16_t 取文件评分(std::int32_t ID) const = 0;
    virtual std::int32_t 取文件名索引(std::int32_t ID) const = 0;
    // 名字槽 → 名字文本（后缀统计要拆扩展名，按槽缓存一次即可）
    virtual std::string_view 取文件名字文本(std::int32_t 文件名索引) const = 0;
    virtual bool 是否目录(std::int32_t ID) const = 0;
    // 名字槽 → 文件名排序序号（旧源 :630 导出映射索引）
    virtual std::int32_t 取文件名排序序号(std::int32_t 文件名索引) const = 0;
    // 排序前单线程预建名次表：取文件名排序序号 的惰性建表会在并行循环里被多 worker
    // 同时触发（并发 assign 同一 vector = UB）。默认空操作（无共享惰性表的实现无需预建）。
    virtual void 预建排序序号() const {}
    virtual std::int32_t 取文件路径ID(std::string_view 路径) const = 0;
    // 子树遍历（旧源 数据库_遍历目录下所有ID：不含目录自身；回调返回 1 停止）
    virtual std::int32_t 遍历子树(std::int32_t 目录ID,
                                  const std::function<std::int32_t(std::int32_t 子ID)>& 回调) const = 0;
};

// 旧源 排序 的守卫条件（从 文件搜索结果 / 查询顺序 抽出来传真，排序器不反向依赖结果对象）
struct 评分排序条件 {
    bool 用户输入是SQL语句 = false;     // 旧源 :539 SQL 语句的排序由 SQL 自己定
    bool Lua列排序 = false;             // 旧源 :547 本轮已由 Lua_按列排序 定序，加分重排不得抹掉
    std::int32_t 当前排序字段 = 0;      // 旧源 :551 不是文件评分(0)就不能二次排序
    bool 从小到大 = false;              // 旧源 :628 m_排序_从小到大（内部方向）
};

class 运行时评分排序器 {
public:
    // 旧源 :488 / :502（返回规则 ID；路径与后缀共用一条递增序号）
    std::int32_t 添加路径(std::string_view 路径, std::int16_t 分数);
    std::int32_t 添加后缀(std::string_view 后缀, std::int16_t 分数);

    // 旧源 :517
    bool 是否需要二次排序() const noexcept;
    std::size_t 路径规则数() const noexcept;
    std::size_t 后缀规则数() const noexcept;
    const std::vector<评分规则项> &路径规则() const noexcept { return m_路径数组; }
    const std::vector<评分规则项> &后缀规则() const noexcept { return m_后缀数组; }

    void 清空();

    // 旧源 :530 排序：真 = 已重排 ID数组；假 = 被守卫条件挡下 / 没有规则命中 / 任务被取消
    bool 排序(const 评分来源 &来源, const 评分排序条件 &条件, std::vector<std::int32_t> &ID数组,
              平台::线程池 &池, 平台::任务组 &组) const;

    // 旧源 :813 评分加分：双向钳制 int16 上下界
    static std::int16_t 评分加分(std::int16_t 当前分数, std::int16_t 增加分数) noexcept {
        const std::int32_t 合计 = static_cast<std::int32_t>(当前分数) + 增加分数;
        if (合计 >= 32767) {
            return 32767;
        }
        if (合计 <= -32768) {
            return -32768;
        }
        return static_cast<std::int16_t>(合计);
    }

private:
    mutable std::mutex m_互斥锁;
    std::vector<评分规则项> m_路径数组;
    std::vector<评分规则项> m_后缀数组;
    std::atomic<std::int32_t> m_ID{0};
};

// 旧源 文本视图A.置文件名后缀：最后一个 '.' 之后的文本（不含点）；无点返回假
bool 取名字后缀(std::string_view 名字, std::string_view &后缀) noexcept;

}  // namespace 迅捷搜::查询
