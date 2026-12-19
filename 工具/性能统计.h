// 工具/性能统计.h
// 旧源：蜗牛模块/时间:736-1017（性能统计类）
// 口径：
//   - 表 = 每行 5 列（耗时纳秒 / 调用次数 / 名称 / 层数 / 父索引）；
//   - 构造时先建唯一根节点（索引 0，父索引 -1）；`添加统计名称(名称, -1)` 一律挂到该根，
//     不再产生第二个根；这是“一棵树最开始只有一个节点”的唯一入口；
//   - 添加顺序必须"先父后子"（层数 = 父层数 + 1；根层数 0，顶层阶段层数 1）；
//   - 计时是作用域语义：构造取时，析构累加耗时并次数 + 1（旧 开始计时 的嵌入式展开）；
//   - 自身耗时 = 累计 - 直接子节点累计（负数归 0）；占父 = 累计/父累计*100（根 100）；
//   - 树形输出 ├─ / └─，自动时间单位与四舍五入 3 位（旧 到自动时间）。
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace 迅捷搜::工具 {

class 性能统计 {
public:
    static constexpr const char* 默认模板 =
        "{名称}: {耗时自动} [{调用次数}] 平均:{平均自动} 自身:{自身自动} 占父:{父占比}% "
        "吞吐:{吞吐量}/秒";

    // 根名称只作为树容器显示，不参与计时；空名称按 "总耗时" 处理。
    explicit 性能统计(std::string_view 根名称 = "总耗时");

    // 追加一条统计记录并命名，返回索引；父索引非法（<0 或 >= 成员数）一律挂到唯一根。
    int 添加统计名称(std::string_view 名称, int 父索引);

    int 成员数() const noexcept;
    void 清零();

    int 层数(int 索引) const;
    int 父索引(int 索引) const;
    std::uint64_t 累计耗时纳秒(int 索引) const;
    std::uint64_t 调用次数(int 索引) const;
    bool 有名称(int 索引) const;
    std::string_view 名称(int 索引) const;

    std::string 取耗时树文本(std::string_view 模板 = 默认模板) const;

    // 结构化输出（UTF-8 JSON，紧凑单行）：
    //   {"节点":[{"名称","层数","父索引","调用次数","耗时纳秒","平均纳秒","自身纳秒","父占比","吞吐量",
    //             "耗时","平均","自身","占父","吞吐"},...],"附注":[...]}
    //   - 节点顺序与 取耗时树文本 一致（先父后子、跳过空名）；"父索引"是节点数组下标（根=-1）；
    //   - 数值列给原始量，展示列（耗时/平均/自身/占父/吞吐）与文本默认模板同口径直接可用；
    //   - 附加文本（如同步接口追加的状态/USN 诊断行）按 CRLF/LF 拆成 "附注" 字符串数组。
    std::string 取耗时树JSON(std::string_view 附加文本 = {}) const;

    // 作用域计时器：必须接收为具名变量，否则临时对象立即析构（测不到作用域）。
    class 计时 {
    public:
        计时(性能统计& 表, int 索引, bool 是否统计) noexcept;
        ~计时();
        计时(const 计时&) = delete;
        计时& operator=(const 计时&) = delete;
        计时(计时&&) = delete;
        计时& operator=(计时&&) = delete;

    private:
        性能统计& m_表;
        int m_索引;
        bool m_是否统计;
        std::chrono::steady_clock::time_point m_起点{};
    };

    计时 开始计时(int 索引, bool 是否统计 = true) noexcept {
        return 计时(*this, 索引, 是否统计);
    }

private:
    friend class 计时;
    void 累加(int 索引, std::uint64_t 纳秒);

    // 单节点指标唯一计算口（文本模板替换与 JSON 输出共用，口径不得漂移）。
    struct 行指标 {
        std::uint64_t 累计纳秒 = 0;
        std::uint64_t 次数 = 0;
        std::uint64_t 自身纳秒 = 0;
        double 平均纳秒 = 0.0;
        double 父占比 = 100.0;
        double 吞吐量 = 0.0;
        std::string 耗时自动;
        std::string 平均自动;
        std::string 自身自动;
        std::string 占比文本;
        std::string 吞吐文本;
    };
    行指标 计算行指标(int 索引) const;
    std::string 取耗时行(int 索引, std::string_view 模板) const;
    void 取耗时树文本_递归(int 父索引, const std::string& 前缀, std::string& 结果,
                            std::string_view 模板) const;

    struct 记录 {
        std::uint64_t 耗时纳秒 = 0;
        std::uint64_t 次数 = 0;
        std::string 名称;
        int 层数 = 0;
        int 父索引 = -1;
    };
    std::vector<记录> m_表;
};

}  // namespace 迅捷搜::工具
