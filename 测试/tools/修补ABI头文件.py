# -*- coding: utf-8 -*-
"""
修补ABI头文件.py —— 对 CPP/xunjieso.h 施加提示词附录/第四节允许的缺陷修复。

允许的改动（且仅这些）：
  1. 4 个 Meta 导出补 XJS_CALL（旧头遗漏，32 位下会退化成 cdecl，与其余 stdcall 不一致）；
  2. 结构版本注释 "当前1.38" -> 1.44（实际结构版本）；
  3. 调用约定宏：为非 Windows 构建补一条空展开分支（导出签名不变，仅让跨平台可编译）；
  4. 导出宏：非 Windows 下改用 visibility 属性（导出签名不变）；
  5. windef.h 条件包含：非 Windows 下用最小等价 typedef 顶替（仅类型名占位）。

任何一处命中次数不等于 1 都直接失败，不写文件——避免"以为修了其实没修"。

用法：python 测试/tools/修补ABI头文件.py [--check]
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

工程根 = Path(__file__).resolve().parents[2]
头文件 = 工程根 / "xunjieso.h"

# (说明, 正则, 替换文本, 幂等探针, 探针期望, 命中期望)
修补 = [
    (
        "Meta 四函数补 XJS_CALL（附录缺陷1）",
        r"XJS_API\s+(BOOL|const char\*)\s+(xjs_db_(?:SetMetaText|GetMetaText|DelMeta|HasMeta))\s*\(",
        lambda m: f"XJS_API {m.group(1)} XJS_CALL {m.group(2)}(",
        lambda s: len(re.findall(r"XJS_API\s+(?:BOOL|const char\*)\s+XJS_CALL\s+xjs_db_\w*Meta", s)),
        4,
        4,
    ),
    (
        "结构版本注释 1.38 -> 1.44（附录缺陷2）",
        r"当前1\.38;",
        lambda m: "当前1.44;",
        lambda s: s.count("当前1.44;"),
        1,
        1,
    ),
    (
        "调用约定宏补非 Windows 分支（跨平台编译）",
        r"#if defined\(_WIN64\) \|\| defined\(__x86_64__\)(?P<body>.*?)#endif",
        None,
        lambda s: s.count("#elif defined(_WIN32)"),
        2,  # 两处：XJS_CALL 的约定分支 + XJS_API 的导出分支（XJS_BUILD_DEF_EXPORTS 之后）
        1,
    ),
    (
        "导出宏补非 Windows 分支（跨平台编译）",
        r"#ifdef XJS_EXPORTS(?P<body>.*?)#endif",
        None,
        lambda s: s.count('__attribute__((visibility("default")))'),
        1,
        1,
    ),
    (
        "windef.h -> windows.h，且非 Windows 补 TRUE/FALSE（跨平台编译）",
        r"#include <windef\.h> // BOOL",
        lambda m: (
            "#if defined(_WIN32)\r\n"
            "// 说明：旧头只包含 windef.h，但 MSVC 下 windef.h 单独包含会因 winnt.h 缺少目标架构宏\r\n"
            "// 而报 \"No Target Architecture\"；这里改用 windows.h（BOOL/LONG 由此可得，签名一字未改）。\r\n"
            "#include <windows.h>\r\n"
            "#else\r\n"
            "// 非 Windows 构建的最小等价类型（只满足 ABI 契约的类型名，不改变任何导出签名）\r\n"
            "#ifndef XJS_BASE_TYPES_DEFINED\r\n"
            "#define XJS_BASE_TYPES_DEFINED\r\n"
            "typedef int BOOL;\r\n"
            "typedef long LONG;\r\n"
            "#ifndef TRUE\r\n"
            "#define TRUE 1\r\n"
            "#endif\r\n"
            "#ifndef FALSE\r\n"
            "#define FALSE 0\r\n"
            "#endif\r\n"
            "#endif\r\n"
            "#endif"
        ),
        lambda s: (1 if "#include <windows.h>" in s else 0) + (1 if "#ifndef FALSE" in s else 0),
        2,
        1,
    ),
]

新约定块 = """#if defined(_WIN64) || defined(__x86_64__)
    // 64位下只有一种调用约定，无需指定
    #define XJS_CALL 
#elif defined(_WIN32)
    // 32位 Windows
    #define XJS_CALL __stdcall
#else
    // 非 Windows：无 stdcall 概念（仅为跨平台编译；导出签名以 ABI 文档为准）
    #define XJS_CALL
#endif"""

新导出块 = """#if defined(_WIN32)
    #ifdef XJS_EXPORTS
        #define XJS_API __declspec(dllexport)
    #else
        #define XJS_API __declspec(dllimport)
    #endif
#else
    // 非 Windows：显式可见性，等价 dllexport 语义
    #define XJS_API __attribute__((visibility("default")))
#endif"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="只检查是否已修复，不改文件")
    args = ap.parse_args()

    with open(头文件, "r", encoding="utf-8-sig", newline="") as f:
        s = f.read()

    if args.check:
        全部通过 = True
        for 说明, _, _, 探针, 期望, _ in 修补:
            实际 = 探针(s)
            状态 = "OK" if 实际 == 期望 else f"FAIL(实际 {实际}, 期望 {期望})"
            print(f"{状态}: {说明}")
            if 实际 != 期望:
                全部通过 = False
        print("已全部修复" if 全部通过 else "仍有未修复项")
        return 0 if 全部通过 else 1

    for 说明, 正则, 替换, 探针, 期望, 命中期望 in 修补:
        if 探针(s) == 期望:
            print(f"跳过（已修复）：{说明}")
            continue
        次数 = len(re.findall(正则, s, flags=re.S))
        if 次数 != 命中期望:
            print(f"失败：{说明} 命中 {次数} 次（期望 {命中期望}），未写文件", file=sys.stderr)
            return 1
        if 替换 is None:
            if "调用约定宏" in 说明:
                s = re.sub(正则, 新约定块, s, flags=re.S)
            else:
                s = re.sub(正则, 新导出块, s, flags=re.S)
        else:
            s = re.sub(正则, 替换, s, flags=re.S)
        print(f"已修改：{说明}")

    with open(头文件, "w", encoding="utf-8-sig", newline="") as f:
        f.write(s)
    print("已写回 CPP/xunjieso.h（UTF-8 BOM，换行原样保留）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
