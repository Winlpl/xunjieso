// 匹配/通配内核.h
// 旧源：API:381-413（xjs_util_WildcardMatch / xjs_util_WildcardMatchEX 的判定与高亮约定）
//       API:389 的掩码语义：模式不含 * ? 时要求**整条文本相等**（"pdf" 只命中恰为 pdf）
//
// 本层只做「单条文本 vs 单条模式」的码点级通配（* / ? / ASCII 大小写 / 全半角），
// 拼音、简繁、同音、英文缩写、或/且/加星预处理由上层（5-2 起）组合，避免内核膨胀。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace 迅捷搜::匹配 {

// 字节偏移（相对被匹配文本），供 xjs_util_WildcardMatchEX 抽高亮片段
struct 匹配区间 {
    std::size_t 起点 = 0;
    std::size_t 长度 = 0;
};

struct 通配结果 {
    bool 命中 = false;
    // 命中时：模式里每个「字面/问号连续段」在文本中的实际区间（按出现顺序）
    std::vector<匹配区间> 片段;
    // 命中时：匹配度 0.0~100.0（旧源 文本操作:12438 写出匹配度口径）
    float 匹配度 = 0.0f;
};

// 单条判定（纯计算、无锁、任意线程可调）；文本/模式为空串（非 nullptr）参与匹配
bool 通配是否匹配(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码);

// 同上，命中时把匹配度写入 *匹配度（匹配度为 nullptr 时不写出，与旧源 返回匹配度=0 同义）
bool 通配是否匹配EX(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码,
                    float* 匹配度);

// 只取匹配度：不命中返回 0.0
float 通配匹配度(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码);

// 带片段收集（比 bool 版多一趟贪心定位；命中才收集）
通配结果 通配匹配(std::string_view 文本, std::string_view 模式, std::uint32_t 掩码);

// ── 字面快路径的 ASCII 折小写比较（旧源 w_文本指针_是否完全相同A / 是否包含文本A /
//    是否以文本开头A 的字节口径：只折 'A'~'Z'，多字节序列原样比对）──
inline bool 通配内核_整串相同忽略大小写(std::string_view 甲, std::string_view 乙) noexcept {
    if (甲.size() != 乙.size()) return false;
    for (std::size_t i = 0; i < 甲.size(); ++i) {
        unsigned char x = static_cast<unsigned char>(甲[i]);
        unsigned char y = static_cast<unsigned char>(乙[i]);
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return true;
}

inline bool 通配内核_前缀相同忽略大小写(std::string_view 文本, std::string_view 前缀) noexcept {
    if (前缀.size() > 文本.size()) return false;
    return 通配内核_整串相同忽略大小写(文本.substr(0, 前缀.size()), 前缀);
}

inline bool 通配内核_包含忽略大小写(std::string_view 文本, std::string_view 子串) noexcept {
    if (子串.empty()) return true;
    if (子串.size() > 文本.size()) return false;
    for (std::size_t i = 0; i + 子串.size() <= 文本.size(); ++i) {
        if (通配内核_整串相同忽略大小写(文本.substr(i, 子串.size()), 子串)) return true;
    }
    return false;
}

}  // namespace 迅捷搜::匹配
