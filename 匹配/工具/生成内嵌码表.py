from pathlib import Path

# 生成器必须随源码跟踪：CPP/匹配/工具/生成内嵌码表.py
# 数据源：CPP/匹配/数据/拼音索引表.txt、OpenCC.txt（均已在版本库）。
# 用法：python CPP/匹配/工具/生成内嵌码表.py
root = Path(__file__).resolve().parents[1]
py = (root / "数据" / "拼音索引表.txt").read_bytes()
oc = (root / "数据" / "OpenCC.txt").read_bytes()


def arr(name, data):
    lines = [f"alignas(64) const std::uint8_t {name}[] = {{"]
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        lines.append("    " + ", ".join("0x%02X" % b for b in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


header = """#pragma once
#include <cstddef>
#include <cstdint>
namespace 迅捷搜::匹配 {
extern const std::uint8_t 内嵌拼音索引表[];
extern const std::size_t 内嵌拼音索引表大小;
extern const std::uint8_t 内嵌简繁表[];
extern const std::size_t 内嵌简繁表大小;
}  // namespace 迅捷搜::匹配
"""
(root / "内嵌码表.h").write_text(header, encoding="utf-8", newline="\n")

source = (
    '#include "内嵌码表.h"\n'
    "namespace 迅捷搜::匹配 {\n"
    + arr("内嵌拼音索引表", py)
    + "\nconst std::size_t 内嵌拼音索引表大小 = sizeof(内嵌拼音索引表);\n"
    + arr("内嵌简繁表", oc)
    + "\nconst std::size_t 内嵌简繁表大小 = sizeof(内嵌简繁表);\n"
    + "}\n"
)
(root / "内嵌码表.cpp").write_text(source, encoding="utf-8", newline="\n")
print("py", len(py), "oc", len(oc), "src", len(source))
