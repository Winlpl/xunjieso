# 提取 PCRE2 中文错误表：从 蜗牛模块/PCRE2:1679-1682 的两个常量字符串
# 生成 匹配/正则错误表.h（照 D-027 CRC64 表的提取纪律：脚本逐项提取，禁手抄）
# 用法：python 提取正则错误表.py <PCRE2 源文件> [输出头文件]
import pathlib
import re
import sys

if len(sys.argv) < 2:
    raise SystemExit("用法: python 提取正则错误表.py <PCRE2 源文件> [输出头文件]")
源文件 = pathlib.Path(sys.argv[1])
输出 = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else pathlib.Path(__file__).resolve().parents[2] / "匹配" / "正则错误表.h"

text = 源文件.read_text(encoding="utf-8")

def 提取值(段落起点, 名称):
    # 定位 `常量 名称 <类型 = 文本型` 到 `值 = ...>` 的整段，把所有 "..." 片段拼接
    i = text.find(名称, 段落起点)
    if i < 0:
        raise SystemExit(f"找不到 {名称}")
    # 从该处向后找 值 = " 开始，扫描到该常量声明结束（下一个 \n\n    方法 或 常量）
    j = text.find('值 = "', i)
    if j < 0:
        raise SystemExit(f"找不到 {名称} 的值")
    j += len('值 = ')
    # 逐段读字符串字面量，直到遇到 `>` 且其后是换行+空格+`注释`（声明结束）
    片段 = []
    k = j
    end_limit = min(len(text), j + 200000)
    while k < end_limit:
        c = text[k]
        if c == '"':
            # 读一个字符串字面量
            k += 1
            buf = []
            while k < end_limit:
                ch = text[k]
                if ch == '\\':
                    nxt = text[k + 1]
                    if nxt == 'r':
                        buf.append('\r'); k += 2; continue
                    if nxt == 'n':
                        buf.append('\n'); k += 2; continue
                    if nxt == 't':
                        buf.append('\t'); k += 2; continue
                    if nxt == '\\':
                        buf.append('\\'); k += 2; continue
                    if nxt == '"':
                        buf.append('"'); k += 2; continue
                    buf.append(ch); k += 2; continue
                if ch == '"':
                    k += 1
                    break
                buf.append(ch); k += 1
            片段.append(''.join(buf))
            # 跳过空白与 `+`，看是否还有下一段字符串
            m = re.match(r'\s*\+\s*', text[k:])
            if m:
                k += m.end()
                continue
            break
        k += 1
    return ''.join(片段)

编译错误 = 提取值(0, "常量 编译错误")
匹配或UTF错误 = 提取值(text.find("常量 匹配或UTF错误"), "常量 匹配或UTF错误")

编表 = 编译错误.split("\r\n")
匹表 = 匹配或UTF错误.split("\r\n")
print(f"编译错误 {len(编表)} 条；匹配/UTF 错误 {len(匹表)} 条")
if len(编表) < 100 or len(匹表) < 70:
    print("条数不足，提取有误，退出")
    sys.exit(1)

def 转C字符串(s):
    r = s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n')
    return '"' + r + '"'

with open(输出, "w", encoding="utf-8", newline="") as f:
    f.write("// 匹配/正则错误表.h\n")
    f.write("// 由 测试/tools/提取正则错误表.py 从 蜗牛模块/PCRE2:1679-1691 逐项提取生成，禁手改。\n")
    f.write("// 取匹配失败原因(错误码)：错误码 >= 100 → 编译表[错误码-100]；错误码 < 0 → 匹配表[-错误码]。\n")
    f.write("// 旧源口径：w_文本_取列文本(表, \"\\r\\n\", 序号) 为 1 基列号，编译表列 = 错误码-99，匹配表列 = -错误码。\n")
    f.write("#pragma once\n\n#include <cstddef>\n\nnamespace 迅捷搜::匹配 {\n\n")
    f.write(f"inline constexpr std::size_t 正则编译错误数 = {len(编表)};\n")
    f.write("inline const char* const 正则编译错误表[正则编译错误数] = {\n")
    for s in 编表:
        f.write(f"    {转C字符串(s)},\n")
    f.write("};\n\n")
    f.write(f"inline constexpr std::size_t 正则匹配错误数 = {len(匹表)};\n")
    f.write("inline const char* const 正则匹配错误表[正则匹配错误数] = {\n")
    for s in 匹表:
        f.write(f"    {转C字符串(s)},\n")
    f.write("};\n\n}  // namespace 迅捷搜::匹配\n")
print(f"已写出 {输出}")