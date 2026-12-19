// 匹配/子串搜索.h
// 旧源：匹配查找/匹配算法:1292-1561 `文本查找通用算法类`
// 极致双引擎架构：≤64 字节走经典 SBNDM 左移高位流，>64 走 Two-Way 常数空间线性极速流。
// 固态空间复用：[2~257] 与 [258~513] 自适应存储 SBNDM 位表或 Two-Way 特征元，绝无二次堆分配开销。
//
// 内部索引结构（固定 514 个 uint64_t）：
//   [0]        模式串长度（0 表示无效）
//   [1]        算法标志（1=Two-Way 最优线性流, 2=SBNDM 经典修复版）
//   [2~257]    不区分大小写区：SBNDM 位表 / Two-Way: [2]=cut [3]=period [4]=is_periodic [5]=byteset
//   [258~513]  区分大小写区：   SBNDM 位表 / Two-Way: 同上布局（base+0..base+3）
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace 迅捷搜::匹配 {

class 子串搜索 {
public:
    // 旧源 :1306 清空索引
    void 清空索引() { m_表.clear(); }

    // 旧源 :1312 是否建立索引
    bool 是否建立索引() const { return m_表.size() == 514; }

    // 旧源 :1318 取搜索词长度（未建立索引按 0，不读空表越界）
    int 取搜索词长度() const { return m_表.size() == 514 ? static_cast<int>(m_表[0]) : 0; }

    // 旧源 :1324 取当前算法（1=Two-Way, 2=SBNDM；未建立索引按 0）
    int 取当前算法() const { return m_表.size() == 514 ? static_cast<int>(m_表[1]) : 0; }

    // 旧源 :1330 建立索引（自适应二分驱动建表）。模式串按字节处理（UTF-8 一致口径）。
    bool 建立索引(const char* 模式串, int 模式长度) {
        if (模式长度 <= 0 || 模式串 == nullptr) return false;

        const int 算法 = (模式长度 <= 64) ? 2 : 1;

        m_表.assign(514, 0ULL);
        m_表[0] = static_cast<std::uint64_t>(模式长度);
        m_表[1] = static_cast<std::uint64_t>(算法);

        if (算法 == 1) {
            // ═══════════ Two-Way 临界分解式预处理（双路匹配核心）═══════════
            for (int 模式 = 0; 模式 < 2; ++模式) {
                auto 取字符 = [&](int 序号) -> unsigned char {
                    unsigned char c = static_cast<unsigned char>(模式串[序号]);
                    if (模式 == 0) {
                        c += static_cast<unsigned char>(((static_cast<unsigned>(c - 'A') <= 25u) << 5));
                    }
                    return c;
                };

                // Crochemore-Perrin 标准最大后缀计算（> 偏序）
                int i = 0, j = 1, k = 0, p = 1;
                while (j + k < 模式长度) {
                    unsigned char a = 取字符(i + k);
                    unsigned char b = 取字符(j + k);
                    if (b > a) { i = j; j++; k = 0; p = 1; }
                    else if (b == a) { k++; if (k == p) { j += p; k = 0; } }
                    else { j += k + 1; k = 0; p = j - i; }
                }
                int l1 = i, p1 = p;

                // Crochemore-Perrin 标准最大后缀计算（< 偏序）
                i = 0; j = 1; k = 0; p = 1;
                while (j + k < 模式长度) {
                    unsigned char a = 取字符(i + k);
                    unsigned char b = 取字符(j + k);
                    if (b < a) { i = j; j++; k = 0; p = 1; }
                    else if (b == a) { k++; if (k == p) { j += p; k = 0; } }
                    else { j += k + 1; k = 0; p = j - i; }
                }
                int l2 = i, p2 = p;

                // 标准 0 索引临界分解位置
                const int 切点 = (l1 > l2) ? l1 : l2;
                int 周期 = (l1 > l2) ? p1 : p2;

                bool 是周期性 = true;
                // 防御：理论上 period ≤ len-cut 恒成立，此处兜底防越界
                if (切点 + 周期 > 模式长度) {
                    是周期性 = false;
                } else {
                    for (int x = 0; x < 切点; ++x) {
                        if (取字符(x) != 取字符(x + 周期)) {
                            是周期性 = false;
                            break;
                        }
                    }
                }

                // 经典非周期串周期放大（核心安全跳跃步长）
                if (!是周期性) {
                    周期 = (切点 > 模式长度 - 切点 ? 切点 : 模式长度 - 切点) + 1;
                }

                // glibc 同款 64 位字符集过滤器：供搜索端末字符整窗跳跃
                std::uint64_t 字节集 = 0;
                for (int x = 0; x < 模式长度; ++x) {
                    字节集 |= 1ULL << (取字符(x) & 63);
                }

                const int 基下标 = (模式 == 0) ? 2 : 258;
                m_表[基下标] = static_cast<std::uint64_t>(切点);
                m_表[基下标 + 1] = static_cast<std::uint64_t>(周期);
                m_表[基下标 + 2] = 是周期性 ? 1ULL : 0ULL;
                m_表[基下标 + 3] = 字节集;
            }
        } else {
            // ═══════════ SBNDM 经典位表预处理 ═══════════
            for (int i = 0; i < 模式长度; ++i) {
                unsigned char c = static_cast<unsigned char>(模式串[i]);
                unsigned char 小写c = c + static_cast<unsigned char>(((static_cast<unsigned>(c - 'A') <= 25u) << 5));
                const int 反向序号 = 模式长度 - 1 - i;
                m_表[2 + 小写c] |= (1ULL << 反向序号);
                m_表[258 + c] |= (1ULL << 反向序号);
            }
        }
        return true;
    }

    // 旧源 :1425 单次寻找（纯正双驱动流 + byteset 整窗跳跃）。
    // 返回命中指针（非 0），未命中返回 0。区分大小写默认假（ASCII 折小写）。
    const char* 单次寻找(const char* 模式串, const char* 被搜索文本, int 文本长度,
                        bool 区分大小写 = false, int 起始位置 = 0) const {
        if (被搜索文本 == nullptr || 模式串 == nullptr) return nullptr;
        if (m_表.size() != 514) return nullptr;  // 索引未建立防 UB

        const int 模式长度 = static_cast<int>(m_表[0]);
        const int 算法 = static_cast<int>(m_表[1]);
        if (模式长度 == 0 || 文本长度 < 模式长度 || 起始位置 < 0 || 起始位置 > 文本长度 - 模式长度) return nullptr;

        // 单字符 + 区分大小写 → memchr 直达
        if (模式长度 == 1 && 区分大小写) {
            const void* r = ::memchr(被搜索文本 + 起始位置, static_cast<unsigned char>(模式串[0]),
                                     static_cast<std::size_t>(文本长度 - 起始位置));
            return static_cast<const char*>(r);
        }

        const int 基 = 区分大小写 ? 258 : 2;

        if (算法 == 2) {
            // ═══════════ SBNDM 修复版经典流（经典左移 + 高位判定）═══════════
            const std::uint64_t* 位表 = m_表.data() + 基;
            const std::uint64_t 命中掩码 = 1ULL << (模式长度 - 1);
            int pos = 起始位置;
            while (pos <= 文本长度 - 模式长度) {
                int j = 模式长度 - 1;
                unsigned char c = static_cast<unsigned char>(被搜索文本[pos + j]);
                if (!区分大小写) c += static_cast<unsigned char>(((static_cast<unsigned>(c - 'A') <= 25u) << 5));

                std::uint64_t D = 位表[c];
                if (D != 0) {
                    int 跳步 = 模式长度;
                    while (true) {
                        if (D & 命中掩码) {
                            if (j == 0) return 被搜索文本 + pos;
                            跳步 = j;
                        }
                        j--;
                        if (j < 0) break;

                        c = static_cast<unsigned char>(被搜索文本[pos + j]);
                        if (!区分大小写) c += static_cast<unsigned char>(((static_cast<unsigned>(c - 'A') <= 25u) << 5));

                        D = (D << 1) & 位表[c];
                        if (D == 0) break;
                    }
                    pos += 跳步;
                } else {
                    pos += 模式长度;
                }
            }
            return nullptr;
        }

        // ═══════════ Two-Way 极速流（byteset 跳跃 + 时间最优）═══════════
        const int 切点 = static_cast<int>(m_表[基]);
        const int 周期 = static_cast<int>(m_表[基 + 1]);
        const bool 是周期性 = (m_表[基 + 2] != 0);
        const std::uint64_t 字节集 = m_表[基 + 3];

        int pos = 起始位置;
        int 记忆 = 0;

        while (pos <= 文本长度 - 模式长度) {
            // 末字符 byteset 过滤：不在模式集内 → 整窗 模式长度 跳跃
            unsigned char 末字符 = static_cast<unsigned char>(被搜索文本[pos + 模式长度 - 1]);
            if (!区分大小写) 末字符 += static_cast<unsigned char>(((static_cast<unsigned>(末字符 - 'A') <= 25u) << 5));
            if ((字节集 & (1ULL << (末字符 & 63))) == 0) {
                pos += 模式长度;
                记忆 = 0;
                continue;
            }

            int j = (切点 > 记忆) ? 切点 : 记忆;
            while (j < 模式长度) {
                unsigned char a = static_cast<unsigned char>(模式串[j]);
                unsigned char b = static_cast<unsigned char>(被搜索文本[pos + j]);
                if (!区分大小写) {
                    a += static_cast<unsigned char>(((static_cast<unsigned>(a - 'A') <= 25u) << 5));
                    b += static_cast<unsigned char>(((static_cast<unsigned>(b - 'A') <= 25u) << 5));
                }
                if (a != b) break;
                j++;
            }

            if (j < 模式长度) {
                pos += (j - 切点 + 1);
                记忆 = 0;
            } else {
                j = 切点 - 1;
                while (j >= 记忆) {
                    unsigned char a = static_cast<unsigned char>(模式串[j]);
                    unsigned char b = static_cast<unsigned char>(被搜索文本[pos + j]);
                    if (!区分大小写) {
                        a += static_cast<unsigned char>(((static_cast<unsigned>(a - 'A') <= 25u) << 5));
                        b += static_cast<unsigned char>(((static_cast<unsigned>(b - 'A') <= 25u) << 5));
                    }
                    if (a != b) break;
                    j--;
                }

                if (j < 记忆) {
                    return 被搜索文本 + pos;
                }

                if (是周期性) {
                    pos += 周期;
                    记忆 = 模式长度 - 周期;
                    if (记忆 < 0) 记忆 = 0;
                } else {
                    pos += 周期;
                    记忆 = 0;
                }
            }
        }
        return nullptr;
    }

    // 旧源 :1552 是否包含
    bool 是否包含(const char* 模式串, const char* 被搜索文本, int 文本长度,
                  bool 区分大小写 = false) const {
        return 单次寻找(模式串, 被搜索文本, 文本长度, 区分大小写, 0) != nullptr;
    }

private:
    std::vector<std::uint64_t> m_表;
};

}  // namespace 迅捷搜::匹配
