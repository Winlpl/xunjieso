# -*- coding: utf-8 -*-
"""
生成导出清单.py —— 从 ABI 契约 xunjieso.h 机械提取全部 xjs_* 导出。

用途（阶段0起长期复用）：
  1. 解析 xunjieso.h，得到 (返回类型, 函数名, 参数列表) 三元组全集；
  2. 产出 xunjieso.def（x86 无修饰导出保证）与 接口/导出清单.txt（人工核对用）；
  3. 按域产出 接口/*.cpp 占位实现（阶段0 只保证符号存在，语义由后续阶段逐个替换）。

纪律：
  - 本脚本只读 xunjieso.h，绝不改写它；头文件是唯一权威。
  - 占位实现必须显式标记 "阶段0占位"，不得伪装成已实现语义。

用法：python 测试/tools/生成导出清单.py
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

工程根 = Path(__file__).resolve().parents[2]          # ...\CPP
头文件 = 工程根 / "xunjieso.h"

# ---------------------------------------------------------------- 注释剥离
块注释 = re.compile(r"/\*.*?\*/", re.S)
行注释 = re.compile(r"//[^\n]*")

# ---------------------------------------------------------------- 函数签名
# XJS_API <返回类型> XJS_CALL <名字>(<参数...>);
签名 = re.compile(r"XJS_API\s+(.+?)\s+XJS_CALL\s+(\w+)\s*\((.*?)\)\s*;", re.S)

域表 = {
    "util": "工具",
    "EnableException": "工具",
    "DisableException": "工具",
    "Create": "引擎",
    "Destroy": "引擎",
    "SetDefaultEngine": "引擎",
    "GetDefaultEngine": "引擎",
    "GetVersion": "引擎",
    "GetLastError": "引擎",
    "GetLastErrorMsg": "引擎",
    "ClearLastError": "引擎",
    "SetCallback": "引擎",
    "SetValue": "引擎",
    "GetValue": "引擎",
    "GetUserValue": "引擎",
    "SetUserValue": "引擎",
    "IsReadLock": "引擎",
    "IsWriteLock": "引擎",
    "Lock": "引擎",
    "Unlock": "引擎",
    "ResultIsExist": "引擎",
    "GetCurrentSearchObject": "引擎",
    "GetCurrentThreadType": "引擎",
    "IsScanning": "引擎",
    "IsSearching": "引擎",
    "db": "数据库",
    "sync": "同步",
    "icon": "图标",
    "alias": "别名",
    "filter": "筛选器",
    "field": "自定义字段",
    "lua": "Lua",
    "Query": "提示词",
    "result": "结果",
}


def 取域(函数名: str) -> str:
    段 = 函数名.split("_")
    第二段 = 段[1] if len(段) > 1 else ""
    if 第二段 not in 域表:
        raise SystemExit(f"未知导出域: {函数名} -> 段={第二段!r}")
    return 域表[第二段]


指针返回 = {"xjs_engine*", "xjs_result*", "void*", "const void*"}


def 写文本(路径: Path, 文本: str, *, 带BOM: bool) -> None:
    """按指定换行/BOM 写文件：newline='' 保证 CRLF 不被二次转义成 CRCRLF。"""
    with open(路径, "w", encoding="utf-8-sig" if 带BOM else "utf-8", newline="") as f:
        f.write(文本)


def 默认返回(返回类型: str) -> list[str]:
    类型 = 返回类型.strip()
    if 类型 == "void":
        return []
    if 类型 == "char":
        return ["return '\\0';"]
    if 类型 == "const char*":
        return ["return 空文本;"]
    if 类型 in 指针返回 or 类型.endswith("*"):
        return ["return nullptr;"]
    return ["return 0;"]


def 拆参数(原文: str) -> list[tuple[str, str]]:
    """返回 [(类型, 名字)]；参数表为空返回 []。"""
    原文 = " ".join(原文.split())
    if not 原文 or 原文 == "void":
        return []
    结果 = []
    # 参数里没有嵌套括号/逗号（typedef 函数指针仅作为类型名出现）
    for 项 in 原文.split(","):
        项 = 项.strip()
        if not 项:
            continue
        m = re.match(r"^(.*?)([A-Za-z_]\w*)$", 项)
        if not m:
            raise SystemExit(f"无法解析参数: {项!r}")
        类型 = m.group(1).strip()
        名字 = m.group(2)
        if 类型 in ("struct", "const", "unsigned"):
            raise SystemExit(f"无法解析参数类型: {项!r}")
        结果.append((类型, 名字))
    return 结果


def main() -> int:
    源 = 头文件.read_text(encoding="utf-8")
    源 = 块注释.sub(" ", 源)
    源 = 行注释.sub("", 源)
    # 关键：先剔除全部预处理指令行。XJS_API / XJS_CALL 的 #define 本身也以 XJS_API 开头，
    # 若留在文本里，正则会把宏体当成返回类型起点，跨过整段头文件去吞第一个真签名。
    源 = "\n".join(行 for 行 in 源.splitlines() if not 行.lstrip().startswith("#"))

    清单 = []
    for m in 签名.finditer(源):
        类型, 名字, 参数 = m.group(1).strip(), m.group(2), m.group(3)
        if "#" in 类型 or len(类型) > 40 or '"' in 类型:
            raise SystemExit(f"返回类型异常（疑似跨声明误匹配）: {类型!r} -> {名字}")
        清单.append((类型, 名字, 拆参数(参数)))

    if not 清单:
        print("错误：未解析到任何导出", file=sys.stderr)
        return 1

    重名 = [n for _, n, _ in 清单]
    if len(set(重名)) != len(重名):
        重复 = sorted({n for n in 重名 if 重名.count(n) > 1})
        print(f"错误：导出名重复 {重复}", file=sys.stderr)
        return 1

    # ------------------------------------------------------------ 按域分组
    分组: dict[str, list] = {}
    for 项 in 清单:
        分组.setdefault(取域(项[1]), []).append(项)

    # ------------------------------------------------------------ .def
    行 = ["LIBRARY xunjieso", "EXPORTS"]
    for 类型, 名字, 参数 in 清单:
        行.append(f"    {名字}")
    写文本(工程根 / "xunjieso.def", "\r\n".join(行) + "\r\n", 带BOM=False)

    # ------------------------------------------------------------ 清单文本
    报告 = [
        f"xunjieso.h 导出总数: {len(清单)}",
        "",
        "序号\t域\t返回类型\t函数名\t参数个数",
    ]
    for i, (类型, 名字, 参数) in enumerate(清单, 1):
        报告.append(f"{i}\t{取域(名字)}\t{类型}\t{名字}\t{len(参数)}")
    (工程根 / "接口").mkdir(exist_ok=True)
    写文本(工程根 / "接口" / "导出清单.txt", "\r\n".join(报告) + "\r\n", 带BOM=False)

    # ------------------------------------------------------------ 测试用名单头
    名单 = [
        "// 测试/导出名单.h",
        "// 由 测试/tools/生成导出清单.py 依据 xunjieso.h 自动生成，请勿手改。",
        "#pragma once",
        "",
        "namespace 迅捷搜测试 {",
        "inline constexpr const char* 导出名单[] = {",
    ]
    for _, 名字, _ in 清单:
        名单.append(f'    "{名字}",')
    名单.append("};")
    名单.append(f"inline constexpr int 导出名单数量 = {len(清单)};")
    名单.append("}  // namespace 迅捷搜测试")
    写文本(工程根 / "测试" / "导出名单.h", "\r\n".join(名单) + "\r\n", 带BOM=True)

    # ------------------------------------------------------------ 占位实现
    # 已手写的导出登记在 接口/已实现.txt（每行一个函数名）：生成器跳过它们，
    # 手写实现放 接口/实现_<域>.cpp，这样"占位文件 + 实现文件"可长期共存迭代。
    已实现文件 = 工程根 / "接口" / "已实现.txt"
    已实现 = set()
    if 已实现文件.exists():
        已实现 = {行.strip() for 行 in 已实现文件.read_text(encoding="utf-8-sig").splitlines() if 行.strip()}

    文件头 = """// {文件名}
// 由 测试/tools/生成导出清单.py 依据 xunjieso.h 机械生成；阶段0占位实现。
// 纪律：本文件只保证 ABI 符号存在与可调用，语义由后续阶段逐个替换；
//       替换时在 接口/已实现.txt 登记函数名并删除此处占位，不得留下双实现。
#include "../xunjieso.h"
#include "../公共/空文本.h"
using 迅捷搜::公共::空文本;

"""
    跳过数 = 0
    占位文件数 = 0
    占位数 = 0
    for 域, 项表 in 分组.items():
        名 = f"占位_{域}.cpp"
        待写 = [项 for 项 in 项表 if 项[1] not in 已实现]
        跳过数 += len(项表) - len(待写)
        if not 待写:
            # 该域已无占位：不再产出空壳占位文件，并把旧的空壳删掉。
            旧占位 = 工程根 / "接口" / 名
            if 旧占位.exists():
                旧占位.unlink()
            报告.append(f"跳过 接口/{名}: 0 个占位")
            continue
        正文 = [文件头.format(文件名=名)]
        for 类型, 名字, 参数 in 待写:
            正文.append(f"// {名字} —— 阶段0占位（旧文件: API 待定位）")
            正文.append(f"XJS_API {类型} XJS_CALL {名字}({', '.join((t + ' ' + n) for t, n in 参数)})")
            正文.append("{")
            for _, n in 参数:
                正文.append(f"    (void){n};")
            正文.extend("    " + r for r in 默认返回(类型))
            正文.append("}")
            正文.append("")
        写文本(工程根 / "接口" / 名, "\r\n".join(正文), 带BOM=True)
        占位文件数 += 1
        占位数 += len(待写)
        报告.append(f"生成 接口/{名}: {len(待写)} 个")

    print("\n".join(报告[:1]))
    print("按域分布: " + "，".join(f"{k}={len(v)}" for k, v in 分组.items()))
    print(f"已写出 xunjieso.def（{len(清单)} 项）、接口/导出清单.txt、{占位文件数} 个占位实现文件"
          f"（占位 {占位数} 个，已实现跳过 {跳过数} 个）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
