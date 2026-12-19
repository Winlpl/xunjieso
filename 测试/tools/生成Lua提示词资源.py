#!/usr/bin/env python3
# 生成 Lua/Lua提示词资源.cpp：把仓库根四份提示词 Markdown 原样嵌入（编译期资源）。
# 用法：python CPP/测试/tools/生成Lua提示词资源.py
# 规则：按整行切块（每块 <= 6000 字符，规避 MSVC 单字符串字面量上限），运行时静态拼接；
#       不做换行归一化，末尾换行逐字节保留。
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "CPP" / "Lua" / "Lua提示词资源.cpp"
LIMIT = 6000
DELIM = ")XJSMD\""
FILES = [
    ("搜索过程提示词.md", "过滤"),
    ("ExecuteLua脚本生成提示词.md", "执行"),
    ("Lua提示词合集.md", "合集"),
    ("迅捷搜SQL文件搜索指南.md", "SQL"),
]


def chunk(text: str):
    if DELIM in text:
        raise SystemExit("提示词包含 raw string 结束序列，换一个 DELIM")
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    chunks, current, size = [], [], 0
    for line in lines:
        current.append(line)
        size += len(line) + 1
        if size > LIMIT:
            chunks.append("\n".join(current) + "\n")
            current, size = [], 0
    if current:
        chunks.append("\n".join(current) + "\n")
    return chunks


parts = [
    "// Lua/Lua提示词资源.cpp",
    "// 由 测试/tools/生成Lua提示词资源.py 依据仓库根四份 Markdown 原文生成，请勿手改。",
    "// 旧源 API:465-512（xjs_Query_GetPrompt：0=Lua过滤 / 1=Lua执行 / 2=合集 / 3=SQL）。",
    '#include "Lua提示词资源.h"',
    "",
    "#include <initializer_list>",
    "#include <string>",
    "",
    "namespace 迅捷搜::Lua脚本 {",
    "namespace {",
    "",
    "std::string 拼接(std::initializer_list<const char *> 片段) {",
    "    std::string 文本;",
    "    for (const char *片段指针 : 片段) {",
    "        文本 += 片段指针;",
    "    }",
    "    return 文本;",
    "}",
    "",
]

for name, var in FILES:
    text = (ROOT / name).read_text(encoding="utf-8")
    chunks = chunk(text)
    parts.append(f"// {name}（{len(text)} 字符，{len(chunks)} 块）")
    parts.append(f"const char *取{var}提示词片段(std::size_t 序号) {{")
    parts.append("    static const char *片段[] = {")
    for chunk_text in chunks:
        parts.append(f'        R"XJSMD({chunk_text})XJSMD",')
    parts.append("    };")
    parts.append('    return 序号 < (sizeof(片段) / sizeof(片段[0])) ? 片段[序号] : "";')
    parts.append("}")
    parts.append("")

parts += [
    "}  // namespace",
    "",
    "const char *取提示词(int 类型) {",
]
for _name, var in FILES:
    parts.append(f"    static const std::string {var} = 拼接({{")
    refs = ", ".join(f"取{var}提示词片段({i})" for i in range(10))
    parts.append(f"        {refs},")
    parts.append("    });")
parts += [
    "    switch (类型) {",
    "        case 0: return 过滤.c_str();",
    "        case 1: return 执行.c_str();",
    "        case 2: return 合集.c_str();",
    "        case 3: return SQL.c_str();",
    '        default: return "";',
    "    }",
    "}",
    "",
    "}  // namespace 迅捷搜::Lua脚本",
    "",
]

OUT.write_text("\n".join(parts), encoding="utf-8", newline="")
print(f"written {OUT} ({OUT.stat().st_size} bytes)")
