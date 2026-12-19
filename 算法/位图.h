// 算法/位图.h
// 旧源：蜗牛模块\算法:5116 `类 比特数组类`
//   注释原文：「用来代替 逻辑型数组类」「也可以用来做布隆过滤器」「它不能多线程写,但是可以多线程读」
//   :5193 `查找首成员` 注释：「极致优化: 根据编译位数自动选择32/64位块扫描 + 完美边界掩码」
//
// 与旧源的三处差异（都是用户明确要求）：
//   1. 旧源按 _WIN64 / 32 位分两套指针代码，本类统一按 64 位字（std::uint64_t）存储，
//      位扫描用 C++20 <bit> 的 std::countr_zero —— MSVC 展开 _BitScanForward64，
//      GCC/Clang 展开 __builtin_ctzll，不需要写条件编译分支，Windows / Linux / macOS 同一份代码。
//   2. 旧源 m_数组 是字节数组（按 8 位寻址），本类直接存 64 位字，省掉每次的 >>3 / &7 换算。
//   3. 热路径全部 inline 在头文件（取位 / 置位 / 取字 / 或字 / 遍历置位），.cpp 只留分配与重置。
//
// 线程约定（沿用旧源）：写操作非线程安全；读操作可多线程并发。
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace 迅捷搜::算法 {

// 一次判 64 个位的粒度（旧源 查找首成员 的 64 位块）
inline constexpr std::size_t 位图字位数 = 64;
inline constexpr std::size_t 位图字移位 = 6;  // 2^6 = 64
inline constexpr std::uint64_t 位图字掩码 = 63;

// 最低置位序号（字必须非 0，调用方先判空）
// 跨平台：std::countr_zero 在 MSVC / GCC / Clang 都是单条指令（BSF / TZCNT）
[[nodiscard]] inline std::size_t 最低置位序(std::uint64_t 字) noexcept {
    return static_cast<std::size_t>(std::countr_zero(字));
}

// 旧源 比特数组类。按 64 位字存位，成员数按 bit 计。
class 位图 {
public:
    位图() = default;
    explicit 位图(std::size_t 成员数, bool 初始值 = false) { 重置(成员数, 初始值); }

    // 非线程安全（旧源同口径）。保留原始数据（旧源 :5124 同参数）用于扩容：
    // 已有字原样保留，只有新增的字填 初始值 —— 避免每次扩容都重建整张位图。
    void 重置(std::size_t 成员数, bool 初始值 = false, bool 保留原始数据 = false);
    void 清空() noexcept;

    [[nodiscard]] std::size_t 成员数() const noexcept { return m_成员数; }
    [[nodiscard]] std::size_t 字数() const noexcept { return m_字.size(); }
    [[nodiscard]] bool 索引有效(std::size_t 索引) const noexcept { return 索引 < m_成员数; }

    // ---- 热路径（inline）----

    [[nodiscard]] inline bool 取位(std::size_t 索引) const noexcept {
        return ((m_字[索引 >> 位图字移位] >> (索引 & 位图字掩码)) & 1u) != 0;
    }

    inline void 置位(std::size_t 索引, bool 值 = true) noexcept {
        std::uint64_t &字 = m_字[索引 >> 位图字移位];
        const std::uint64_t 掩码 = 1ull << (索引 & 位图字掩码);
        if (值) {
            字 |= 掩码;
        } else {
            字 &= ~掩码;
        }
    }

    // 在指定位置插入/删除一位（稀疏 bool 值位图随有序 ID 数组同步增删）。
    // 插入位置之后的位整体左移/右移一位；保持未使用的高位为 0。
    void 插入位(std::size_t 索引, bool 值 = false);
    void 删除位(std::size_t 索引) noexcept;

    // 整字读写：一次处理 64 个位（旧源 查找首成员 的块语义）
    [[nodiscard]] inline std::uint64_t 取字(std::size_t 字第) const noexcept { return m_字[字第]; }
    inline void 或字(std::size_t 字第, std::uint64_t 值) noexcept { m_字[字第] |= 值; }

    // 逐置位遍历 [首字, 末字]：对每个置 1 的位调用 访问(位索引)。
    // 整字为 0 直接跳过 64 个位；有成员时取最低置位再清位，循环数等于实际成员数。
    // 返回访问次数。位索引 >= 成员数 的尾巴位不会回调（重置时已清，这里再兜一次）。
    template <class 访问函数>
    std::size_t 遍历置位(std::size_t 首字, std::size_t 末字, 访问函数 &&访问) const {
        if (m_字.empty() || 首字 > 末字 || 首字 >= m_字.size()) {
            return 0;
        }
        const std::size_t 实际末字 = (末字 < m_字.size()) ? 末字 : (m_字.size() - 1);
        std::size_t 次数 = 0;
        for (std::size_t 字第 = 首字; 字第 <= 实际末字; ++字第) {
            std::uint64_t 位 = m_字[字第];
            if (位 == 0) {
                continue;  // 整字 64 槽全无 —— 一次判掉
            }
            const std::size_t 字基 = 字第 << 位图字移位;
            do {
                const std::size_t 索引 = 字基 + 最低置位序(位);
                位 &= 位 - 1u;  // 清最低置位
                if (索引 >= m_成员数) {
                    continue;  // 尾巴位（成员数不是 64 整数倍时）
                }
                if (!访问(索引)) {
                    return 次数;
                }
                ++次数;
            } while (位 != 0);
        }
        return 次数;
    }

    // 按 [首位, 末位] 的位区间遍历（内部换算成字区间，末字尾巴位由 成员数 兜住）
    template <class 访问函数>
    std::size_t 遍历置位区间(std::size_t 首位, std::size_t 末位, 访问函数 &&访问) const {
        if (首位 > 末位) {
            return 0;
        }
        return 遍历置位(首位 >> 位图字移位, 末位 >> 位图字移位, static_cast<访问函数 &&>(访问));
    }

    // 统计置位数（旧源 统计置位数 口径：按字 popcount 再累加）
    [[nodiscard]] std::size_t 统计置位() const noexcept;

    // 粗算常驻内存（只读诊断用）：按 vector 容量计，含扩容后尚未使用的字。
    [[nodiscard]] std::size_t 内存占用字节() const noexcept {
        return m_字.capacity() * sizeof(std::uint64_t);
    }

private:
    std::vector<std::uint64_t> m_字;
    std::size_t m_成员数 = 0;
};

}  // namespace 迅捷搜::算法
