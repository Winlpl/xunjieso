// 匹配/正则引擎.h
// 旧源：蜗牛模块 PCRE2 的 PCRE8正则表达式 / PCRE8搜索结果（8 位 UTF-8 轨）
// 搜索引擎用 8 位（数据库 UTF-8 直匹配，热路径零转码）；16 位（高亮提取）留接线时按需补。
//
// 生命周期：创建（编译）→ 启用JIT → 匹配（外部持有 per-thread 搜索结果槽）→ 销毁。
// 每线程搜索结果槽位（m_正则搜索结果数组）由查询参数装配层按竞技场槽数分配——
// 对应旧源 搜索查询:503-528（槽下标 = 取线程索引()，上界 = 竞技场总槽数）。
#pragma once

#if defined(XJS_PCRE2_VENDORED)  // Windows：蜗牛模块 pcre2-10.47 预编译静态库 + 随库头文件
#define PCRE2_CODE_UNIT_WIDTH 8
#include "../依赖/pcre2/pcre2.h"
#undef PCRE2_CODE_UNIT_WIDTH
#else  // 非 Windows：系统 libpcre2-8（apt install libpcre2-dev），头文件同源系统
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#undef PCRE2_CODE_UNIT_WIDTH
#endif

#include <atomic>
#include <cstdint>
#include <string_view>

namespace 迅捷搜::匹配 {

// 旧源 PCRE2表达式创建选项（值 = PCRE2 原生位，只列本项目用到的；其余按位或直通）
enum : std::uint32_t {
    正则选项_默认 = 0u,
    正则选项_忽略大小写 = PCRE2_CASELESS,
    正则选项_多行 = PCRE2_MULTILINE,
    正则选项_点号匹配全部 = PCRE2_DOTALL,
    正则选项_启用UTF模式 = PCRE2_UTF,
    正则选项_强制匹配开头 = PCRE2_ANCHORED,
};

// 旧源 PCRE2匹配选项
enum : std::uint32_t {
    正则匹配选项_默认 = 0u,
    正则匹配选项_禁用UTF检查 = PCRE2_NO_UTF_CHECK,
};

// PCRE2_ERROR_NOMATCH 与 PCRE2_ERROR_PARTIAL 的引擎级返回（匹配 返回值约定见下）
inline constexpr int 正则无匹配 = PCRE2_ERROR_NOMATCH;

// PCRE8搜索结果：pcre2_match_data_8 包装（旧源 :686-774）
class 正则搜索结果 {
public:
    正则搜索结果() = default;
    ~正则搜索结果() { 销毁(); }

    // 移动语义：vector 槽位数组 resize 需要（所有权随指针转移）
    正则搜索结果(正则搜索结果 &&其他) noexcept : m_数据(其他.m_数据) { 其他.m_数据 = nullptr; }
    正则搜索结果 &operator=(正则搜索结果 &&其他) noexcept {
        if (this != &其他) {
            销毁();
            m_数据 = 其他.m_数据;
            其他.m_数据 = nullptr;
        }
        return *this;
    }

    正则搜索结果(const 正则搜索结果&) = delete;
    正则搜索结果& operator=(const 正则搜索结果&) = delete;

    // 旧源 :689 创建（按表达式捕获数建，含整匹配槽 0）
    void 创建(pcre2_code_8* 表达式) {
        销毁();
        m_数据 = pcre2_match_data_create_from_pattern_8(表达式, nullptr);
    }

    // 旧源 :700 创建EX（手动指定捕获组数量上限：子捕获数 + 1，可以多不能少）
    void 创建EX(std::uint32_t 捕获组数量上限) {
        销毁();
        m_数据 = pcre2_match_data_create_8(捕获组数量上限, nullptr);
    }

    bool 是否已创建() const { return m_数据 != nullptr; }

    void 销毁() {
        if (m_数据 != nullptr) {
            pcre2_match_data_free_8(m_数据);
            m_数据 = nullptr;
        }
    }

    pcre2_match_data_8* 原生() const { return m_数据; }

    // 旧源 :157/:164 取开始/结束位置（字节偏移；组 i 未参与时 ovector 槽为 PCRE2_UNSET）
    std::size_t 取开始位置(std::uint32_t 组) const { return pcre2_get_ovector_pointer_8(m_数据)[组 * 2]; }
    std::size_t 取结束位置(std::uint32_t 组) const { return pcre2_get_ovector_pointer_8(m_数据)[组 * 2 + 1]; }
    std::size_t 取捕获槽对数() const { return pcre2_get_ovector_count_8(m_数据); }

private:
    pcre2_match_data_8* m_数据 = nullptr;
};

// PCRE8正则表达式：pcre2_code_8 包装（旧源 :212-466）
class 正则引擎 {
public:
    正则引擎() : m_实例号(下一个实例号()) {}
    ~正则引擎() { 销毁(); }

    // 移动语义：编译产物所有权随指针转移
    正则引擎(正则引擎 &&其他) noexcept
        : m_代码(其他.m_代码), m_实例号(其他.m_实例号) { 其他.m_代码 = nullptr; }
    正则引擎 &operator=(正则引擎 &&其他) noexcept {
        if (this != &其他) {
            销毁();
            m_代码 = 其他.m_代码;
            m_实例号 = 其他.m_实例号;
            其他.m_代码 = nullptr;
        }
        return *this;
    }

    正则引擎(const 正则引擎&) = delete;
    正则引擎& operator=(const 正则引擎&) = delete;

    // 旧源 :220 创建。选项由调用方给（UTF 模式必须带上）；表达式含非 ASCII 字节时
    // 自动补开 UTF 模式（旧源同款兜底，否则含中文的创建可能失败）。
    bool 创建(std::string_view 表达式, std::uint32_t 选项 = 正则选项_默认,
              int* 返回错误码 = nullptr, std::size_t* 返回出错位置 = nullptr) {
        if (m_代码 != nullptr) 销毁();

        std::uint32_t 实际选项 = 选项;
        for (unsigned char c : 表达式) {
            if (c > 0 && c < 0x80) continue;
            if ((实际选项 & 正则选项_启用UTF模式) == 0) {
                实际选项 |= 正则选项_启用UTF模式;  // 没有开启,那么开启一下,否则可能会创建失败~
            }
            break;
        }

        int 错误码 = 0;
        PCRE2_SIZE 出错位置 = 0;
        m_代码 = pcre2_compile_8(reinterpret_cast<PCRE2_SPTR8>(表达式.data()), 表达式.size(),
                                 实际选项, &错误码, &出错位置, nullptr);
        if (返回错误码 != nullptr) *返回错误码 = 错误码;
        if (返回出错位置 != nullptr) *返回出错位置 = 出错位置;
        return m_代码 != nullptr;
    }

    bool 是否已创建() const { return m_代码 != nullptr; }

    pcre2_code_8* 原生() const { return m_代码; }

    // 进程内唯一的实例号（构造时取号）。外部按 code 指针缓存 match_data 时必须连它一起
    // 校验：引擎析构后 pcre2_code 内存可能被新对象复用，单看指针会把旧 match_data
    // 配给新 code（ovector 容量按旧捕获组数分配 → PCRE2 未定义行为）。
    std::uint64_t 取实例号() const noexcept { return m_实例号; }

    // 旧源 :321 启用JIT（不是所有正则都支持；失败不致命，匹配回落解释器）
    bool 启用JIT() const {
        if (m_代码 == nullptr) return false;
        return pcre2_jit_compile_8(m_代码, PCRE2_JIT_COMPLETE) >= 0;
    }

    // 旧源 :308 取子匹配数量（圆括号定义的捕获组数，不含整匹配）
    std::uint32_t 取子匹配数量() const {
        if (m_代码 == nullptr) return 0;
        std::uint32_t 数 = 0;
        if (pcre2_pattern_info_8(m_代码, PCRE2_INFO_CAPTURECOUNT, &数) != 0) return 0;
        return 数;
    }

    // 旧源 :437 匹配。返回 ≥0 = 捕获组数量（含整匹配组 0）；PCRE2_ERROR_NOMATCH(-1) = 无匹配；
    // 其他负数 = PCRE2 错误码。搜索结果槽由调用方按线程预建（可复用，无同步开销）。
    int 匹配(std::string_view 文本, std::size_t 偏移 = 0,
             std::uint32_t 匹配选项 = 正则匹配选项_禁用UTF检查,
             正则搜索结果* 结果 = nullptr) const {
        if (m_代码 == nullptr) return 正则无匹配;
        return static_cast<int>(pcre2_match_8(
            m_代码, reinterpret_cast<PCRE2_SPTR8>(文本.data()), 文本.size(), 偏移, 匹配选项,
            结果 != nullptr ? 结果->原生() : nullptr, nullptr));
    }

    void 销毁() {
        if (m_代码 != nullptr) {
            pcre2_code_free_8(m_代码);
            m_代码 = nullptr;
        }
    }

private:
    static std::uint64_t 下一个实例号() noexcept {
        static std::atomic<std::uint64_t> 计数{0};
        return 计数.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    pcre2_code_8* m_代码 = nullptr;
    std::uint64_t m_实例号 = 0;
};

// 旧源 :1676 PCRE2_取匹配失败原因（中文错误文本；无效错误返回空串）
// 错误码 >= 100 → 编译表第 (错误码-99) 列；错误码 < 0 → 匹配表第 (-错误码) 列（1 基）。
const char* 取匹配失败原因(int 错误码) noexcept;

}  // namespace 迅捷搜::匹配
