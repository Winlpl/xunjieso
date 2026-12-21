# -*- coding: utf-8 -*-
"""检查导出契约一致性.py —— 防止 xunjieso.h / .def / 导出清单 / 测试名单 漂移。

只读四个文件，不写任何文件；任何一处多一个、少一个导出都返回 1。
用法：python 测试/tools/检查导出契约.py
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

# Windows 英文控制台默认代码页（cp1252 等）无法编码中文诊断文本，统一改 UTF-8 输出
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

根 = Path(__file__).resolve().parents[2]
头文件 = 根 / "xunjieso.h"
def文件 = 根 / "xunjieso.def"
清单文件 = 根 / "接口" / "导出清单.txt"
名单文件 = 根 / "测试" / "导出名单.h"


def 解析头文件() -> set[str]:
    源 = 头文件.read_text(encoding="utf-8")
    源 = re.sub(r"/\*.*?\*/", " ", 源, flags=re.S)
    源 = re.sub(r"//[^\n]*", "", 源)
    源 = "\n".join(行 for 行 in 源.splitlines() if not 行.lstrip().startswith("#"))
    签名 = re.compile(r"XJS_API\s+(.+?)\s+XJS_CALL\s+(\w+)\s*\((.*?)\)\s*;", re.S)
    名单 = set()
    for m in 签名.finditer(源):
        类型, 名字 = m.group(1).strip(), m.group(2)
        if "#" in 类型 or len(类型) > 40 or '"' in 类型:
            raise SystemExit(f"返回类型异常（疑似跨声明误匹配）: {类型!r} -> {名字}")
        名单.add(名字)
    return 名单


def 解析def() -> set[str]:
    行 = def文件.read_text(encoding="utf-8-sig").splitlines()
    名单 = set()
    已进导出段 = False
    for 原 in 行:
        行 = 原.strip()
        if not 已进导出段:
            if 行.upper() == "EXPORTS":
                已进导出段 = True
            continue
        if not 行 or 行.startswith(";") or 行.startswith("#"):
            continue
        # .def 允许 "名字 @序号" 或 "名字=别名"；本项目只用裸名字
        名单.add(行.split()[0].split("=")[0])
    return 名单


def 解析清单() -> tuple[set[str], int, int]:
    行 = 清单文件.read_text(encoding="utf-8-sig").splitlines()
    总数 = 0
    if 行 and 行[0].startswith("xunjieso.h 导出总数:"):
        总数 = int(行[0].split(":")[1].strip())
    名单 = set()
    序号 = 0
    for 行 in 行:
        列 = 行.split("\t")
        if len(列) == 5 and 列[0].isdigit():
            序号 = max(序号, int(列[0]))
            名单.add(列[3])
    return 名单, 总数, 序号


def 解析名单头() -> tuple[set[str], int]:
    文本 = 名单文件.read_text(encoding="utf-8-sig")
    名单 = set(re.findall(r'^\s*"([^"]+)",\s*$', 文本, flags=re.M))
    数量 = 0
    m = re.search(r"导出名单数量\s*=\s*(\d+)\s*;", 文本)
    if m:
        数量 = int(m.group(1))
    return 名单, 数量


def 主() -> int:
    头 = 解析头文件()
    defs = 解析def()
    清单, 清单总数, 清单序号 = 解析清单()
    名单, 名单数量 = 解析名单头()

    失败 = False

    def 比对(名称: str, 左: set[str], 右: set[str]) -> None:
        nonlocal 失败
        多 = sorted(左 - 右)
        少 = sorted(右 - 左)
        if 多 or 少:
            失败 = True
            print(f"[不一致] {名称}")
            if 多:
                print(f"  多出 {len(多)} 项: {多}")
            if 少:
                print(f"  缺少 {len(少)} 项: {少}")

    比对("头文件 vs .def", 头, defs)
    比对(".def vs 导出清单", defs, 清单)
    比对("导出清单 vs 测试名单", 清单, 名单)

    if 清单总数 != len(清单):
        失败 = True
        print(f"[不一致] 导出清单总数 = {清单总数}，实际行 = {len(清单)}")
    if 清单序号 != len(清单):
        失败 = True
        print(f"[不一致] 导出清单最大序号 = {清单序号}，实际行 = {len(清单)}")
    if 名单数量 != len(名单):
        失败 = True
        print(f"[不一致] 测试名单数量 = {名单数量}，实际项 = {len(名单)}")

    if 失败:
        return 1
    print(f"通过：头文件/.def/导出清单/测试名单 一致，共 {len(头)} 个导出")
    return 0


if __name__ == "__main__":
    sys.exit(主())
