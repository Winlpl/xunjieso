# -*- coding: utf-8 -*-
"""
提取CRC64表.py —— 从 蜗牛模块/算法 的 w_校验_CRC64 逐项提取 256 项查找表，
生成 工具/校验64表.h，并打印测试向量。

用法：python 提取CRC64表.py <算法源文件>

为什么不用多项式现算：旧表的 tab[1] 与任何"按常规反射多项式推导"的结果都不符，
唯一可靠的做法是从旧源码逐字提取（表是写进旧库文件编号的，错一项即全部文件编号错位）。
"""
from __future__ import annotations

import pathlib
import re
import sys

if len(sys.argv) < 2:
    raise SystemExit("用法: python 提取CRC64表.py <算法源文件>")
旧源 = pathlib.Path(sys.argv[1])
输出 = pathlib.Path(__file__).resolve().parents[2] / "工具" / "校验64表.h"

文本 = 旧源.read_text(encoding="utf-8")
起点 = 文本.index("static const uint64_t crc64_tab[256]")
块 = 文本[起点:]
项 = re.findall(r"0x[0-9A-Fa-f]{16}", 块)
if len(项) < 256:
    raise SystemExit(f"只提取到 {len(项)} 项，期望 256")
项 = 项[:256]

表 = [int(值, 16) for 值 in 项]

正文 = []
正文.append("// 工具/校验64表.h（本文件由 测试/tools/提取CRC64表.py 生成，勿手改）")
正文.append("// 来源：蜗牛模块/算法 的 w_校验_CRC64（static const uint64_t crc64_tab[256]）")
正文.append("// 纪律：表是写进旧库文件编号的，必须与旧实现逐位一致；不要用多项式现算替代。")
正文.append("#pragma once")
正文.append("")
正文.append("#include <cstdint>")
正文.append("")
正文.append("namespace 迅捷搜::工具::细节 {")
正文.append("")
正文.append("inline constexpr std::uint64_t 校验表[256] = {")
for 起始 in range(0, 256, 4):
    片段 = ", ".join(f"0x{表[序号]:016X}ULL" for 序号 in range(起始, 起始 + 4))
    正文.append(f"    {片段},")
正文.append("};")
正文.append("")
正文.append("}  // namespace 迅捷搜::工具::细节")
正文.append("")

输出.parent.mkdir(parents=True, exist_ok=True)
输出.write_text("\n".join(正文), encoding="utf-8-sig", newline="")
print(f"已写出 {输出}（{len(表)} 项）")
print(f"tab[0]={表[0]:#018x} tab[1]={表[1]:#018x} tab[128]={表[128]:#018x} tab[255]={表[255]:#018x}")


def crc64(数据: bytes, 初值: int = 0) -> int:
    值 = 初值
    for 字节 in 数据:
        值 = 表[(值 ^ 字节) & 0xFF] ^ (值 >> 8)
    return 值


print("--- 测试向量（初值 0）---")
for 样本 in [b"123456789", b"", b"C:\\Windows", "中文".encode("utf-8")]:
    print(f"{样本!r}: 0x{crc64(样本):016X}")
print(f"续接(初值 0x1234): 0x{crc64(b'123456789', 0x1234):016X}")