// 接口/实现_数据库_内部.h
// 数据库导出层的**跨编译单元**内核（原 实现_数据库.cpp 顶部匿名命名空间的公共部分）。
//
// 背景（2026-12-03 按域拆分）：实现_数据库.cpp 曾 3,900 行，Load/Save/ScanPath 与行查询
// 挤在同一 TU，匿名命名空间里的 行有效/开关可写/路径工具 等被各段共用，导致"想改扫描
// 必须翻完整个文件"。拆分后：
//   实现_数据库.cpp         → 开关/元数据/排除目录/行字段/路径/子项/字段/内存/盘符/删除
//   实现_数据库_加载保存.cpp → Load / Save
//   实现_数据库_扫描.cpp     → ScanPath / 根枚举 / 入库
// 两个以上 TU 共用的内核放这里；只有一个 TU 用的 helper 留在各自文件的匿名命名空间。
//
// 纪律：本头只给"接口层内部"用（接口/*.cpp），不外泄给 引擎/ 或 公共/。
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "线程门禁.h"

struct xjs_engine;

namespace 迅捷搜::接口::数据库内部 {

// ── 路径 ────────────────────────────────────────────────────────────────
// D-154：C++20 的 std::filesystem::u8path 已 deprecated（MSVC C4996），
// 用 u8string 构造 path 保持 UTF-8 语义且零额外转码。
std::filesystem::path 路径从UTF8(std::string_view 文本);
std::string 路径转UTF8(const std::filesystem::path& 路径);

// P2-31 / API:1540-1574：相对库路径按“运行目录”合并；空串保持空。
std::string 合并运行目录(std::string_view 文本);

// 旧源 数据库:3070-3115 数据库_排除目录_规范化路径：
// Windows：去尾部反斜杠；单字符盘符转 "X:"；必须是 "X:" 或 "X:\..."；盘符转大写。
// POSIX：接受以 "/" 开头的绝对路径，去尾部 "/"（根 "/" 自身除外）；拒绝相对路径。
std::string 规范化排除路径(std::string_view 路径);

// 路径等价：平台分隔符归一 + Windows 盘符/整体不分大小写。
bool 路径同一(std::string_view 甲, std::string_view 乙);

// 扫描前给 目录表 预填已存在的祖先行（调用方持引擎写锁）。
// POSIX 子目录根（/mnt/x）若先扫过 /，不预填会把 /、/mnt 再建一遍，造成重复根行。
int 按路径查ID_无锁(xjs_engine* 引擎, std::string_view 路径);

// ── 扫描（ScanPath 参数解析之后） ───────────────────────────────────────
// 目录表键：lexically_normal + 全小写，供递归入库与祖先行预填共用。
std::string 路径键(const std::filesystem::path& 路径);
// 递归一条根路径并按路径入库（平台枚举失败后的回退路径）。
bool 扫描一条根路径(xjs_engine* 引擎, std::unordered_map<std::string, std::int32_t>& 目录表,
                    const std::filesystem::path& 根);
// 一条根的入口：Windows 优先 MFT/U 盘枚举，POSIX 优先目录枚举，失败回退 扫描一条根路径。
bool 扫描根路径(xjs_engine* 引擎, std::unordered_map<std::string, std::int32_t>& 目录表,
                const std::filesystem::path& 根);
// 卷根判定（"C:" / "C:\" / "C:/"）：文件夹根一律不算卷根。
bool 是卷根路径(const std::filesystem::path& 根);

// 设置页可对“已关闭自动同步”的盘单独重扫补洞；补索引不等于重新开启监听。
bool 盘符自动同步已开(xjs_engine* 引擎, const std::string& 键);
// 宿主枚举事件（回调未注册时为空操作）。
void 触发枚举失败(xjs_engine* 引擎);
void 触发枚举完成(xjs_engine* 引擎, int 毫秒);
void 触发枚举终止(xjs_engine* 引擎, int 原因);
// 遍历进度线程：50ms 一拍，扫描结束由 进度结束 置真退出。
std::thread 启动枚举进度线程(xjs_engine* 引擎, std::atomic<bool>& 进度结束);
// ScanPath 的持锁生命周期：暂停/重启同步、建库、遍历、后处理、释放写锁。
bool 扫描路径_执行(xjs_engine* 引擎, const std::vector<std::filesystem::path>& 根列表, bool 异步,
                   bool 清空原有数据);

// ── 字段表 ──────────────────────────────────────────────────────────────
// 字段名事实源（AddField 校验 / GetEnabledFields / 加载后恢复注册集合）。
// 加载端要按"可选字段"过滤镜像里的字段表，用 span 暴露，避免数组长度写死在两个 TU。
std::span<const std::string_view> 必建字段列表();
std::span<const std::string_view> 可选字段列表();
bool 是已知字段(std::string_view 名);
bool 字段已开启(xjs_engine* 引擎, std::string_view 名);

// ── 引擎状态闸门 ────────────────────────────────────────────────────────
// P2-28 / API:934-968：遍历/加载拦截统一口径——LOADING→35，否则 60；
// 当前线程已持写锁（遍历/加载线程自身）不拦截。
bool 拦截遍历中(xjs_engine* 引擎);

// 写操作闸门：成功返回 true 且**已持写锁**，调用方必须在所有返回路径 解写锁()。
// 忽略遍历=true 供遍历/加载线程自身（已持写锁）使用。
bool 开关可写(xjs_engine* 引擎, bool 忽略遍历 = false);

// 公开写入口专用闸门（D-474）：引擎内部线程内直接拒绝并置 XJS_ERROR_THREAD_FORBIDDEN，
// 不再进入 开关可写（0 超时=无限等待的 加写锁 会自锁死）。引擎内部线程自身写库走 开关可写。
// D-475：宿主回调持引擎读/写锁期间同样拒绝（读锁自锁死；宿主线程上的结果变化回调由引擎
// 业务持写锁，回调内再写库重入破坏状态，统一挪到回调之外）。
inline bool 公开写闸(xjs_engine* 引擎, bool 忽略遍历 = false) {
    if (引擎 == nullptr) {
        return false;
    }
    if (线程门禁::拒内部线程()) {
        return false;
    }
    if (线程门禁::拒持引擎锁(引擎)) {
        return false;
    }
    return 开关可写(引擎, 忽略遍历);
}

// 扫描路径公开入口本体（不做线程门禁；xjs_db_ScanPath 与 USN 读数线程的指定盘重扫桥共用）。
bool 扫描路径_入口(xjs_engine* 引擎, const char* pathjson, BOOL 异步);

// ── 排除目录镜像（内存列表 → 属性表） ──────────────────────────────────
// 旧源 数据库:3260-3278 数据库_排除目录_写入属性表（D-030 自洽子表数组）。
void 镜像排除目录(xjs_engine* 引擎);

// 从属性表恢复排除目录（加载后；规范化 + 去重）。
void 从属性表恢复排除目录(xjs_engine* 引擎);

// ── 删除 ────────────────────────────────────────────────────────────────
// 按路径删整棵子树（不含锁；调用方已持写锁）。同步结果=true 时整批通知结果对象。
// 返回删除行数。
int 删除路径子树_无锁(xjs_engine* 引擎, const char* 路径, bool 同步结果 = true);

// ── 目录大小 ────────────────────────────────────────────────────────────
// 旧源 API:3656-3705 / 数据库 目录大小级联口径：
// 开=目录大小为其下所有后代文件大小之和（不含目录自身）；关=只统计直接子文件。
// 调用方必须持引擎写锁；目录行文件大小字段复用为目录大小。
void 重算目录大小(xjs_engine* 引擎, bool 级联);

}  // namespace 迅捷搜::接口::数据库内部
