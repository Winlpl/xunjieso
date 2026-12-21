// 平台/Windows/卷MFT_Windows.h
// 旧源：枚举文件:181（MFT分区遍历类.开始遍历 的平台实现）
//
// NTFS 卷 $MFT 枚举（仅 Windows）：底层直接使用 xunjieso/平台/Windows/MFT原版/mft遍历.*
// （MFT 遍历模块：多线程在飞读 / $BITMAP 空闲段整段跳过 / 批量 USA fixup /
//   属性列表与扩展记录合并 / 流式与整卷两种加载策略），本文件只做两件事：
//   1) 打开卷时用 FSCTL_GET_NTFS_VOLUME_DATA 取簇字节/记录字节/记录容量；
//   2) 把 MFT遍历::记录信息 映射成 索引::MFT记录 后交给上层回调。
#pragma once

#include "../../索引/MFT记录.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace MFT遍历 {
struct 记录信息;
}

namespace 迅捷搜::平台::Windows {

// 把 MFT 遍历结果映射成索引层的 MFT记录。
// 生产枚举（MFT卷::枚举）与 Windows 单测共用同一实现，避免测试只覆盖解析器、
// 生产适配层却仍折低 48 位。
void 转换记录(const MFT遍历::记录信息& 信息, 索引::MFT记录& 记录);

class MFT卷 {
public:
    MFT卷() = default;
    ~MFT卷();
    MFT卷(const MFT卷&) = delete;
    MFT卷& operator=(const MFT卷&) = delete;

    // 盘符可给 "C" / "C:" / "C:\"；失败返回 false 并在 错误() 留原因
    bool 打开(std::wstring_view 盘符);
    void 关闭();
    bool 是否打开() const noexcept { return m_卷句柄 != nullptr; }

    // 回调返回 false 立即停止；返回 true 表示跑完（或被停止），false 表示读盘失败
    bool 枚举(const std::function<bool(const 索引::MFT记录&, std::size_t, std::size_t)>& 回调);

    std::size_t 记录总数() const noexcept { return m_记录总数; }
    std::uint32_t 记录字节() const noexcept { return m_记录字节; }
    std::uint32_t 簇字节() const noexcept { return m_簇字节; }
    const std::string& 错误() const noexcept { return m_错误; }

    // 仅供测试/对照：true=基记录回调前合并扩展记录文件名（历史口径）；
    // false=文件扩展名交给索引层顺序归并，目录仍在 MFT 层合并。
    void 设置合并文件扩展名(bool 值) noexcept { m_合并文件扩展名 = 值; }

    // 仅供测试/对照：true=目录没有可用主名时也由 MFT 层补扩展名；
    // false=目录扩展名交给索引层补建。
    void 设置合并目录扩展名(bool 值) noexcept { m_合并目录扩展名 = 值; }

    // 仅供测试/对照：true=基记录回调前补齐扩展记录里的匿名 $DATA 大小（历史口径）；
    // false=扩展记录大小交给索引层顺序归并。
    void 设置合并扩展数据大小(bool 值) noexcept { m_合并扩展数据大小 = 值; }

    // 遍历参数覆盖（0 = 生产默认：流缓冲 16MB 选项值 / 在飞 4 路）；下次 枚举() 生效。
    // 遍历层还会把流缓冲钳制到 [32MB, 512MB]、在飞路数钳制到 [1, 64]。
    void 设置流缓冲字节(std::uint32_t 字节) noexcept { m_流缓冲字节 = 字节; }
    void 设置在飞读取数(int 路数) noexcept { m_在飞读取数 = 路数; }

private:
    void* m_卷句柄 = nullptr;
    wchar_t m_盘符字母 = 0;
    std::uint32_t m_簇字节 = 0;
    std::uint32_t m_记录字节 = 0;
    std::size_t m_记录总数 = 0;
    // 生产默认 false：文件扩展名与大小都由索引层在顺序扫描时归并，避免 MFT 遍历内
    // 逐条随机回读 $FILE_NAME / $DATA 扩展记录；目录名仍在 MFT 层合并。
    bool m_合并文件扩展名 = false;
    bool m_合并目录扩展名 = false;
    bool m_合并扩展数据大小 = false;
    std::uint32_t m_流缓冲字节 = 0;  // 0 = 生产默认（见 设置流缓冲字节）
    int m_在飞读取数 = 0;             // 0 = 生产默认（见 设置在飞读取数）
    std::string m_错误;
};

}  // namespace 迅捷搜::平台::Windows
