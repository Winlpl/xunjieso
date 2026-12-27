<div align="center">

# 迅捷搜引擎（xunjieso）

**简体中文** | [English](README_EN.md)

**本地文件索引与查询引擎** —— Windows / Linux / macOS 同一套代码，纯 C 接口，MIT + NO CLAUDE (MITNC-1.0) 许可。

[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-2f81f7)](#构建)
[![C++](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](#构建)
[![C ABI](https://img.shields.io/badge/API-C%20ABI-6c757d)](#接入)
[![License](https://img.shields.io/badge/license-MITNC--1.0-red)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Winlpl/xunjieso?color=3fb950)](https://github.com/Winlpl/xunjieso/releases/latest)
[![Discussions](https://img.shields.io/badge/Discussions-参与讨论-2f81f7?logo=github)](https://github.com/Winlpl/xunjieso/discussions)
[![Contributing](https://img.shields.io/badge/Contributing-welcome-3fb950)](CONTRIBUTING.md)

[**配套应用：蜗牛快搜 SnailQuickSearch**](https://github.com/Winlpl/SnailQuickSearch) · [官网](https://www.xunjieso.com/)

![迅捷搜引擎 xunjieso：本地文件索引与查询引擎](assets/social-preview.png)

</div>

---

本目录只放引擎：索引怎么建、库怎么存、查询怎么跑。配套的跨平台搜索程序（宿主、界面、插件系统）见 [Winlpl/SnailQuickSearch](https://github.com/Winlpl/SnailQuickSearch)。

## 特点



* **三端一套代码**：Windows、Linux、macOS 各自编译，业务代码只有一份。

* **全盘索引**：Windows 直读 NTFS 的 MFT，之后靠 USN 日志做增量；U 盘、移动硬盘、非 NTFS 的盘自动退回普通遍历。

* **多种查询**：通配符（含拼音首拼、全拼、简繁、同音、全半角、缩写）、正则（文件名与正文）、SQL（PostgreSQL 语法，只读 SELECT）、Lua（过滤与执行）。

* **只读安全**：SQL 只放行 SELECT，整个库唯一能写盘的地方是保存接口；Lua 是纯检索沙箱，危险函数已移除。

* **紧凑存储**：四个必建字段一行 17 字节，可选字段开了才加列，全开一行 42 字节；385 万文件约 188 MB。

* **纯 C 接口**：272 个导出，头文件 + 导入库 + DLL 三件套，调用方不需要 C++ 编译器。

## 适合谁



* 做桌面工具的独立开发者：不想从零造索引格式、解析 MFT、维护增量同步，直接接一个 DLL。

* 企业内部、离线或涉密环境：数据不能出本机，又要在几百万份资料里秒查。

* IT 运维、网管：盘点磁盘、找大文件、查重复文件，用 SQL 出清单。

* 做批量处理的人：按规则筛出文件，交给脚本去重、归档、转码、备份。

* 非 C++ 开发者：Python、C#、Go、Rust、Delphi 都能通过 C 接口接进来。

* 爱写规则的人：Lua 过滤模式，在检索沙箱里写条件，只能查索引。

## 能开发什么



* 自己的文件搜索器 / 启动器：UI 随便选 Qt、WPF、Electron，索引和查询交给引擎。

* 文档 / 资料管理系统：按项目、客户、年份归档，搜索 + 图标 + 自己的预览。

* 磁盘空间分析与清理工具：目录占用、大文件排行、重复文件，分组统计直接出数。

* 批量文件流水线：按后缀、时间、大小、路径筛出目标，脚本批量处理。

* 离线资料检索客户端：内网部署，一个库一个本机文件，数据不出机器。

* 给现有软件加 "秒搜"：工具箱、笔记软件、行业插件，缺搜索模块就接它。

* 文件台账：SQL 导出 CSV，丢给 Excel 或 BI 做报表。

## 引擎提供什么



* **索引**：Windows 走 NTFS MFT 直读 + USN 日志增量；Linux / macOS 走 POSIX 目录遍历。

* **查询**：通配符（拼音首拼、全拼、简繁、同音、全半角、缩写）、正则（文件名与正文）、SQL（PostgreSQL 18.4 语法，只读 SELECT）、Lua 过滤与执行。

* **结果集**：26 个排序字段、类型筛选、别名、评分、分组统计（按月 / 父目录 / 内容 MD5）、SQL JSON 读回。

* **事件**：同步变化、结果创建 / 完成 / 失败、搜索进度。

* **图标**：Windows Shell 图标，Linux / macOS Freedesktop 图标主题。

* **安全边界**：SQL 只放行 SELECT，整个库唯一能写盘的地方是保存接口；Lua 是纯检索沙箱。

## 不适合什么



* 不是通用数据库：索引只读、单个写者、SQL 只能查，不能当业务库用。

* 不是服务端：一个库就是一个本机文件，没有网络共享索引，多人用要自己包一层。

* Windows 全盘索引要管理员权限；标准权限下只能逐目录递归遍历（整盘也能加，但慢），不会自动同步。

* 内存随文件数涨，几百万文件是几百 MB 级，不适合嵌入式和小内存设备。

* Windows 打磨最透；Linux / macOS 代码和测试都在，成熟度还差一截。

## 接入



```
xjs_engine* e = xjs_Create();
const char* drives = "[\"C:\\\\\", \"D:\\\\\"]";  // 盘符 JSON 数组（路径分隔符在 JSON 里写两个反斜杠）
xjs_db_ScanPath(e, drives, TRUE);                 // 第三参 TRUE = 异步遍历；也可以改调 xjs_db_Load 加载已有库
xjs_result* r = xjs_result_Create(e);
xjs_result_Query(r, "*.pdf", XJS_KEYWORD_WILDCARD);  // 类型必须显式指定
int n = xjs_result_GetCount(r);
// 退出前：xjs_sync_AllStop → xjs_db_Save → xjs_Destroy
```

头文件 `xunjieso.h` 里有一张 27 列的 `alltable` 表结构说明，看完就能写第一条 SQL。272 个导出全走 C ABI，返回字符串的接口永远不会返回空指针，失败也给可读文本加错误码。

## 性能实测

> 实测日期：2026-12-28。测试进程独立加载 `xunjieso.dll` 和真实索引库，不包含界面绘制与磁盘遍历；耗时为引擎内部 `xjs_result_GetElapsed`，外部耗时受线程调度和 API 等待影响通常再加 7～15 ms。多次运行存在约 1～3 ms 抖动。

### 测试环境

| 项目 | 配置 |
|---|---|
| CPU | **AMD Ryzen 7 7700 8-Core Processor**（8 核 16 线程） |
| 内存 | 32 GB |
| 操作系统 | Windows 11 企业版 64 位 |
| 索引库文件 | 167.93 MiB（176,091,689 字节） |
| 索引加载耗时 | 约 0.84～0.99 秒 |

### 数据规模与内存占用

| 项目 | 数值 |
|---|---:|
| 总记录数 | **6,401,397** |
| 文件记录 | **5,642,026** |
| 目录记录 | **759,371** |
| 数据库槽位 | 6,401,400（空槽 3） |
| 唯一文件名池成员 | **3,169,529** |
| 空闲时引擎自报内存 | **409.87 MiB**（429,777,907 字节） |
| 进程专用内存 | **423.52 MiB** |
| 进程工作集 | **429.34 MiB** |
| 峰值工作集 | **501.94 MiB** |
| 销毁引擎后进程专用/工作集 | 8.6 MiB / 17.0 MiB |

引擎自报内存明细：

| 内存区域 | 占用 |
|---|---:|
| 数据表 | 183.27 MB |
| 文件名池合计 | 155.91 MB |
| ├ 文件名 Blob 等内容 | 95.38 MB |
| ├ 文件名槽表 | 24.21 MB |
| ├ 文件名特征表 | 24.21 MB |
| └ 文件名排序表 | 12.11 MB |
| 父目录子链 + 编号 + 根表索引 | 39.07 MB |
| 默认查询顺序 | 30.52 MB |
| 别名占用 | 1.06 MB |
| 其它字段/配置/引擎结构 | 约 0.04 MB |

### 通配符查询

通配符默认忽略大小写，带全半角容错：`。` 与 `.` 互认，`。` 与 `．` 不互认。

| 查询 | 命中数 | 引擎耗时 |
|---|---:|---:|
| `*.exe` | 25,814 | 8 ms |
| `*。exe` | 25,814 | 19 ms |
| `*.pdf` | 245 | 9 ms |
| `*.tar.gz` | 137 | 8 ms |
| `*报告*` | 182 | 8 ms |
| `你好` | 1 | 7 ms |
| `文档*` | 18 | 8 ms |
| `你好*` | 0 | 7 ms |

### 正则查询

正则按文件名匹配，默认对 ASCII 字母忽略大小写。

| 查询 | 命中数 | 引擎耗时 |
|---|---:|---:|
| `\.exe$` | 25,814 | 22 ms |
| `\.(pdf\|docx)$` | 421 | 21 ms |
| `^setup.*\.exe$` | 129 | 20 ms |
| `(安装\|setup\|install).*\.exe$` | 690 | 26 ms |
| `^Snail.*` | 363 | 19 ms |
| `^[0-9]+$` | 94,469 | 19 ms |
| `20[0-9]{2}.*\.(pdf\|docx)$` | 29 | 23 ms |
| `\.(xlsx\|xls)$` | 141 | 21 ms |

### SQL 查询

SQL 使用 `alltable` 表（PostgreSQL 只读语法）：

| SQL | 结果 | 引擎耗时 |
|---|---:|---:|
| `SELECT COUNT(*) AS cnt FROM alltable` | 6,401,397 | 0 ms |
| `SELECT COUNT(*) AS files FROM alltable WHERE IsDir=0` | 5,642,026 | 43 ms |
| `SELECT COUNT(*) AS dirs FROM alltable WHERE IsDir=1` | 759,371 | 21 ms |
| `SELECT COUNT(*) AS exe_lower FROM alltable WHERE IsDir=0 AND Ext='exe'` | 25,503 | 63 ms |
| `SELECT COUNT(*) AS exe_ci FROM alltable WHERE IsDir=0 AND Ext ILIKE 'exe'` | 25,808 | 67 ms |
| `SELECT COUNT(*) AS large FROM alltable WHERE IsDir=0 AND Size >= 100000000` | 5,350 | 31 ms |
| `SELECT COUNT(*) AS report_files FROM alltable WHERE IsDir=0 AND FName LIKE '%报告%'` | 178 | 53 ms |
| `SELECT Path, Size FROM alltable WHERE IsDir=0 ORDER BY Size DESC LIMIT 5` | 5 行 | 54 ms |
| `SELECT FName, Size FROM alltable WHERE IsDir=0 AND Ext='exe' ORDER BY Size DESC LIMIT 5` | 5 行 | 68 ms |
| `SELECT Ext, COUNT(*) AS cnt FROM alltable WHERE IsDir=0 AND Ext <> '' GROUP BY Ext ORDER BY cnt DESC LIMIT 8` | 8 组 | 551 ms |

`Ext='exe'` 区分大小写，只统计小写扩展名（25,503）；`Ext ILIKE 'exe'` 忽略大小写（25,808 个文件）；再加上 6 个以 `.exe` 命名的目录，正好等于通配符 `*.exe` / 正则 `\.exe$` 的 25,814。

文件数最多的 8 个扩展名（`GROUP BY Ext` 实测）：

| 扩展名 | 文件数 |
|---|---:|
| `dat` | 1,711,299 |
| `png` | 515,215 |
| `go` | 230,680 |
| `js` | 207,742 |
| `xml` | 179,453 |
| `dll` | 159,254 |
| `txt` | 158,185 |
| `h` | 126,224 |

按大小排序的前三大文件为 68.46 GB、48.27 GB、22.85 GB；`Ext='exe'` 中最大的三个为 2.64 GB、2.40 GB、1.65 GB。

### 准确性说明

- `*.exe`、`*。exe`、`\.exe$` 与 SQL `FName ILIKE '%.exe'` 均命中 **25,814** 条，口径一致；
- 全角句号 `。`（U+3002）与 `.` 互认、与 `．` 不互认，通配符预筛和匹配语义保持一致；
- 核心与回归测试全部通过，条件匹配器与通配内核差分校验 80,160 组、差异 0。

## 构建



* CMake 3.24+，C++20。Windows 用 MSVC，Linux / macOS 用 GCC 或 Clang。

* 第三方依赖（oneTBB、PCRE2、Lua 5.4.7、libpg\_query）：Lua 5.4.7 与已抽取的 libpg\_query 源码随仓库放在 `依赖/` 下，Linux / macOS 编译 libpg\_query 不联网（仅 `make extract_source` 才会下载 PostgreSQL 18.4 源码）。oneTBB / PCRE2 在 Linux、macOS 走系统包（Debian/Ubuntu：`libtbb-dev libpcre2-dev`；macOS：`brew install tbb pcre2`）；Windows 的预编译 `.lib`（`依赖/**/*.lib`）不入库，需本机自备或按 `.github/workflows/ci.yml` 从官方源码构建。

* 测试用 ctest，默认随构建开启。



```
cmake -S . -B build
cmake --build build --config Release
```

产物：Windows 为 `xunjieso.dll`，Linux / macOS 为对应的 `.so` / `.dylib`。

## 参与社区

- 使用问题、接入讨论与想法：欢迎到 [Discussions](https://github.com/Winlpl/xunjieso/discussions) 交流。
- 遇到可复现的 Bug 或有功能建议：请到 [Issues](https://github.com/Winlpl/xunjieso/issues) 提交，并附上系统版本、引擎版本与复现步骤。
- 想参与改进：请先阅读 [CONTRIBUTING.md](CONTRIBUTING.md)，参与社区即表示同意遵守 [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)。
- 更多帮助入口见 [SUPPORT.md](SUPPORT.md)；安全漏洞请按 [SECURITY.md](SECURITY.md) 私密报告，不要公开提交 Issue。

## 常见问答

### 为什么 C++ 代码全是中文命名？

本人文化水平不高，初中文化，看不懂英文。老版本是用易语言纯手工写的，后来为了跨平台，用豆包和 DeepSeek 帮忙搬成 C++。为了自己读得懂、也为了搬得快，中文命名就保留下来了。再一个，中文信息密度高，同样的意思字数少，能省点 Token。

### 为什么选 C++ 而不是 Rust？

三个原因。第一，这套东西的底子是易语言写的，移植是照着老代码一对一搬，C++ 的写法跟它最接近，类、裸指针、手动管理内存都能对上；Rust 的所有权规则要求把结构重新设计一遍，那就不叫移植，叫重写。第二，宿主是 Qt6，Windows 上还要直接调 MFT、USN、Shell 图标这些系统接口，全是 C/C++ 的地盘，C++ 过去零成本；Rust 得一层层包 FFI。第三，内存这块我自己写了分配层，全局重载 new/delete，让 vector、string 也走段内切槽，C++ 天然支持；Rust 稳定版的容器还用不上自定义分配器。Rust 当然更安全，但我这里求的是能搬完、能看懂、能三端编，不是语言考试。

### 为什么不用现成的数据库或索引库，自己写存储格式？

通用数据库解决的是通用问题：事务、并发写、随机更新。我们这边是另一种负载：一次建库，之后几乎只读，全量扫描，单个写者。用通用库反而多一层 B 树寻道和页缓存；自己按列存、按行号顺序扫，行宽能抠到字节，内存映射打开就能读。代价是格式得自己维护，升级还得拒载旧库，这个我认。

### 引擎快在哪？是不是就是多开了几个线程？

多线程只是表面，真正决定速度的是怎么读库。索引按列存，一行记录拆成修改时间、文件大小、父索引、文件名几列数组，顺着 ID 从小到大扫，就是顺序读内存，一行一两个纳秒。评分顺序只决定先显示谁，不决定扫描顺序；到最后一步才用位图把命中的行按顺序捡出来，不排序、不随机跳。反过来按评分序去读列，每行一次缓存未命中，库一大就卡成秒级，这个坑我真踩过。

### 几百万个文件，内存怎么装得下？

一个字节一个字节抠出来的。四个必建字段一行 17 字节；评分、大小、时间这些可选字段，开了才加列，全开一行 42 字节。文件名不放在行里，单独进名字池，前缀压缩加引用计数；文件属性压成 16 位，时间差分存 5 个字节，大小 1 到 6 个字节变长。上面再叠一层自己写的分配器，512 字节以下的小对象按 16 字节一档切槽复用。385 万文件大约 188 MB。

### Windows 上 "直读 MFT" 是什么意思？会不会伤硬盘？

MFT 是 NTFS 自己的文件总目录，管理员权限下可以直接读，比一层层目录去列文件快几个数量级。全程只读，不写盘。U 盘、移动硬盘、非 NTFS 的盘自动退回普通遍历。建完库之后靠 USN 日志做增量：新建、改名、删除，日志里都记着，照着改就行，不用每次全盘重扫。

### SQL 模式是真的 SQL，还是做了个长得像的？

真的。用 PostgreSQL 18.4 的解析器 libpg\_query 先把语句解析成语法树，再编译成自己的谓词，在索引上跑。引号、括号、日期字面量、BETWEEN、LIKE 这些跟 PostgreSQL 一个口径，不是拿正则硬凑的。安全上只放行 SELECT，整个库唯一能写盘的地方只有保存接口；列名中英文都能写，`WHERE 文件类型='视频'` 和 `WHERE FileType='视频'` 是同一条。

### 拼音、简繁、同音字，断网还能用吗？

能，全在 DLL 里。拼音表和简繁对照表是离线数据，生成成五万多行 C++ 码表一起编译进去，不联网、不调云。匹配前先过一道 "文本特征 64" 预筛：把文件名算成 64 位指纹跟搜索词比，不沾边的行连逐字比较都省了；过了预筛再走首拼、全拼、简繁、同音、全半角、缩写。

### 一个 DLL 要在 Windows、Linux、macOS 三端跑，接口怎么保证不崩？

全走 C 接口，头文件、导入库、DLL 三件套就能接；所有返回字符串的接口永远不返回空指针，失败也给一段能读的文本，再配错误码；返回的内存归引擎管，下次调用就覆盖，所以拿到要第一时间拷走。扫描磁盘、加载库的时候引擎握着写锁，这时候来查询不傻等，直接返回 "正在遍历 / 正在加载"，免得调用方界面假死。还有一条：回调里不许写库。平台差异抽成了一层，Windows 走 MFT、USN、Shell 图标，Linux 和 macOS 走 POSIX 目录遍历和 Freedesktop 图标主题；同一份业务代码三端各编一份，Linux 全套测试已经跑绿，macOS 的构建与虚拟机实测在推进。

### 为什么索引只有一个文件，升级后旧库还直接不认？

九个段按固定顺序拼成一个文件，打开就是内存映射，热启动不用解析、不用重建，直接读。格式版本只升不降：改结构就两个版本号一起升，旧库明确拒载，提示重建一次索引。这样代码里不用留一堆 "如果是老格式就怎么办" 的分支，分支越多，越容易在某个边界上读错，出了怪问题也难查。

### 这个引擎适合谁？不适合谁？

适合做桌面工具的人拿它当搜索内核，企业内网拿它做离线检索，运维拿它盘点磁盘，批量处理的人拿它筛文件，非 C++ 开发者拿 C 接口接进自己的语言。不适合当通用数据库，也不适合当服务端：索引只读、单个写者、一个库就是一个本机文件，这两条要先说在前面。

## 致谢

感谢豆包免费提供的 token。

## 许可

本项目采用 MIT + NO CLAUDE License (MITNC-1.0)（基于 MIT 的源代码可用许可，非 OSI 开源许可证），见 [LICENSE](LICENSE)。Copyright (c) 2026 龙鹏林 (Winlpl)。
