# 外部 MFT 读取实现（测试对照用）

本目录仅用于 MFT 遍历对比测试，不参与引擎和宿主的正式构建。

- `Ntfs.cpp` / `Ntfs.h`：从外部 MIT 项目的 `src/core` 提取的 `MftReader` 与 `parseFileRecord`，保留原始实现与注释。
- `LICENSE.txt`：原项目 MIT 许可证原文。
- 对应基准入口：`../MFT对照基准.cpp`，CMake 目标 `xjs_mft_compare_bench`。

提取只用于同盘、同口径的串行只读测试；不要把这套读取器直接替换生产枚举层。外部读取器只解析主记录，不跟随 `$ATTRIBUTE_LIST` 随机回读扩展记录；完整的扩展记录名称/大小归并由它的索引层在顺序扫描后完成。

测试结论与原始输出保留在本地基准结果目录（不入库）。
