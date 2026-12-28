<div align="center">

# xunjieso (迅捷搜引擎)

**A local file indexing and query engine for Windows, Linux, and macOS** — one shared codebase, a pure C ABI, and licensed under MIT + NO CLAUDE (MITNC-1.0).

[简体中文](README.md) | **English**

[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-2f81f7)](#build)
[![C++](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](#build)
[![C ABI](https://img.shields.io/badge/API-C%20ABI-6c757d)](#integration)
[![License](https://img.shields.io/badge/license-MITNC--1.0-red)](LICENSE)
[![Release](https://img.shields.io/github/v/release/Winlpl/xunjieso?color=3fb950)](https://github.com/Winlpl/xunjieso/releases/latest)
[![Discussions](https://img.shields.io/badge/Discussions-Join-2f81f7?logo=github)](https://github.com/Winlpl/xunjieso/discussions)
[![Contributing](https://img.shields.io/badge/Contributing-welcome-3fb950)](CONTRIBUTING.md)

[**Desktop app: SnailQuickSearch**](https://github.com/Winlpl/SnailQuickSearch) · [Website](https://www.xunjieso.com/)

![xunjieso — local file indexing and query engine](assets/social-preview.png)

</div>

---

This repository contains only the engine: index construction, storage, and query execution. The cross-platform desktop search application built on top of it — with the UI, plugins, and previews — lives at [Winlpl/SnailQuickSearch](https://github.com/Winlpl/SnailQuickSearch).

## Highlights

- **One codebase, three platforms** — Windows, Linux, and macOS each compile from the same business logic.
- **Full-disk indexing** — on Windows, the engine reads the NTFS Master File Table (MFT) directly and keeps the index current through the USN change journal. Removable drives, USB disks, and non-NTFS volumes automatically fall back to directory traversal.
- **Multiple query modes** — wildcard (with pinyin initials/full pinyin, Simplified/Traditional Chinese, homophones, full/half-width characters, and abbreviations), regex (file names and file contents), SQL (PostgreSQL syntax, read-only `SELECT`), and Lua (filtering and execution).
- **Document text extraction** — searches and content reads automatically extract text from `docx` / `xlsx` / `pptx` (OOXML) and legacy binary `doc` / `xls` / `ppt` (OLE2/CFB) files, with no dependency on platform APIs or Office. `FileContent`, `LIKE` / regex, and `MD5(FileContent)` share the same extracted text. The default per-file read limit is 5 MB, and the default whitelist includes 18 Office extensions (`doc` / `dot` / `docx` / `docm` / `dotx` / `dotm`, `xls` / `xlt` / `xlsx` / `xlsm` / `xltx` / `xltm`, `ppt` / `pot` / `pptx` / `pptm` / `potx` / `potm`).
- **Read-only by design** — SQL only permits `SELECT`; saving the database is the only operation that writes an index file. Lua filters run inside a retrieval sandbox with dangerous functions removed.
- **Compact storage** — the four mandatory fields take 17 bytes per row; optional fields add columns only when enabled, up to 42 bytes per row with everything enabled. About 3.85 million files fit in roughly 188 MB.
- **Pure C ABI** — 272 exported functions. Consumers only need the header, import library, and shared library; no C++ compiler is required.

## Who it is for

- **Desktop tool developers** who want a ready-made index format, NTFS MFT parsing, and incremental synchronization instead of building them from scratch.
- **Internal, offline, or air-gapped environments** that need to search millions of local documents without sending data off the machine.
- **IT and operations teams** inventorying disks, finding large files, or querying duplicate files with SQL.
- **Batch-processing workflows** that select files by rule and hand them to a script for deduplication, archiving, transcoding, or backup.
- **Python, C#, Go, Rust, and Delphi developers** who can call the C API directly.
- **Rule authors** who want Lua-based filtering while staying inside the read-only index sandbox.

## What you can build

- A custom file search tool or launcher — pick Qt, WPF, Electron, or anything else for the UI and let the engine handle indexing and queries.
- A document or knowledge management system with project/client/year organization, search, icons, and custom previews.
- Disk-space analyzers and cleanup tools with directory usage, largest-file rankings, duplicate detection, and grouped statistics.
- Batch file pipelines driven by extension, timestamp, size, or path queries.
- Offline internal search clients where one index file lives entirely on the local machine.
- A "instant search" module for an existing toolbox, notes app, or industry plugin.
- File inventories exported through SQL to CSV for Excel or BI reporting.

## What the engine provides

- **Indexing** — NTFS MFT reads plus USN journal incremental updates on Windows; POSIX directory traversal on Linux and macOS.
- **Queries** — wildcard (pinyin initials/full pinyin, Simplified/Traditional Chinese, homophones, full/half-width characters, abbreviations), regex (file name and contents), SQL (PostgreSQL 18.4 syntax, read-only `SELECT`), and Lua filtering/execution.
- **Result sets** — 26 sort fields, type filters, aliases, ratings, grouped statistics (by month, parent directory, or content MD5), and JSON readback for SQL results.
- **Events and callbacks** — synchronization changes, result creation/completion/failure, and search progress; content search supports `BEFORE_READ_CONTENT` (return 0 = default, 1 = deny/do not read, 2 = bypass whitelist/blacklist, 3 = unconditional hit) and `AFTER_READ_CONTENT` (status, extracted text bytes, elapsed time, and file path); database `LOAD_START` (fired before both synchronous and asynchronous loading) and partition enumeration `ENUM_PARTITION` (a drive letter on Windows, the root UTF-8 path on Linux/macOS) also have dedicated callbacks. See `xunjieso.h` for registration and threading/locking rules.
- **Icons** — Windows Shell icons and Freedesktop icon themes on Linux/macOS.
- **Safety boundary** — SQL only allows `SELECT`; saving the index is the only operation that writes to disk; Lua runs inside a retrieval-only sandbox.

## What it is not

- **Not a general-purpose database** — the index is read-only with a single writer, and SQL is query-only. It is not intended as an application database.
- **Not a server** — one database is one local file; there is no network-shared index. Multi-user access requires a wrapper of your own.
- **Windows full-disk indexing needs administrator privileges** — under standard privileges you can recursively scan individual directories (even a whole drive, but slowly) without automatic synchronization.
- **Memory scales with file count** — millions of files use hundreds of megabytes; it is not aimed at embedded or low-memory devices.
- **Maturity varies by platform** — the Windows path is the most thoroughly tested; Linux and macOS support is present and continues to improve.

## Integration

```c
xjs_engine* e = xjs_Create();
const char* drives = "[\"C:\\\\\", \"D:\\\\\"]";  // Drive-letter JSON array (escape backslashes for JSON)
xjs_db_ScanPath(e, drives, TRUE);                 // Third argument TRUE = asynchronous traversal; or call xjs_db_Load to open an existing index
xjs_result* r = xjs_result_Create(e);
xjs_result_Query(r, "*.pdf", XJS_KEYWORD_WILDCARD);  // The query type must be specified explicitly
int n = xjs_result_GetCount(r);
// Before exiting: xjs_sync_AllStop -> xjs_db_Save -> xjs_Destroy
```

The `xunjieso.h` header documents the 27-column `alltable` schema, which is enough to write your first SQL query. All 272 exports use the C ABI; functions returning strings never return a null pointer and provide a readable error message plus an error code on failure.

## Benchmarks

> Measured on 2026-12-28. Query timings come from a standalone process that loaded `xunjieso.dll` and a real index file, excluding UI rendering; times are the engine's internal `xjs_result_GetElapsed`, while external wall time typically adds 7–15 ms for thread scheduling and API synchronization, with about 1–3 ms run-to-run jitter. First-time indexing, incremental sync, full path output, and idle CPU use external wall-clock or process CPU time.

### Test environment

| Item | Configuration |
|---|---|
| CPU | **AMD Ryzen 7 7700 8-Core Processor** (8 cores / 16 threads) |
| Memory | 32 GB |
| OS | Windows 11 Enterprise 64-bit |
| Index file | **168.32 MiB** (176,499,671 bytes) |
| Index load time | about **0.82–1.08 s** |

### Benchmark summary

| Metric | Result | Notes |
|---|---:|---|
| **First-time indexing** | **5.81 s / 2,598,901 entries** (about **447k entries/s**) | Administrator NTFS MFT full scan of drive D; in-memory index build only, excluding saving |
| **Index load** | **about 0.82–1.08 s** | 168.32 MiB index, 6,413,892 records; single-load runs about 0.82–0.90 s |
| **Resident memory** | Engine-reported **409.90 MiB**; process private **426.50 MiB**; working set **432.48 MiB** | 6.41 million records, idle |
| **Exact filename search** | `README.md` (whole-name wildcard) **19 ms / 6,517 hits**; SQL `FName='SnailQuickSearch.exe'` **6 ms / 9 hits** | Wildcard matches the whole filename (ASCII case-insensitive); SQL `=` is case-sensitive |
| **Middle fuzzy match** | `*报告*` **8 ms / 183 hits**; `报告` **9 ms / 183 hits** | Wildcard substring match |
| **Regular expression** | `\.exe$` **27 ms / 25,920 hits**; `^setup.*\.exe$` **22 ms / 135 hits** | PCRE2 filename regex |
| **Pinyin search** | Full pinyin `baogao` **18 ms / 184 hits**; initials `bg` **17 ms / 13,731 hits** | Built-in offline pinyin tables |
| **Full result output** | Wildcard `*` returns **6,413,892 rows**: query **47 ms**, copy all IDs **3.3 ms**, read every path **2.31 s** (about **2.78M rows/s**) | Full result-set query and readout |
| **Incremental sync** | New file visible in DB in **15–124 ms**, searchable in **14–234 ms** (3 runs) | Administrator + NTFS USN real-time updates; cold run 124 / 234 ms, warm runs 15–16 / 14–15 ms |
| **Idle CPU** | About **0.02%–0.03% of the whole machine** (0.3%–0.5% of one core) | Loaded engine idling for 20 s; 31–47 ms CPU per 10 s window on 16 logical CPUs |

> First-time indexing is measured with administrator privileges via direct NTFS MFT reads; standard privileges fall back to recursive directory traversal, which is much slower (see "What it is not"). Incremental sync was measured on the real 6.41M-record index by creating a new file; idle CPU is the engine loaded with no queries and no UI rendering.

### Data scale and memory usage

| Item | Value |
|---|---:|
| Total records | **6,413,892** |
| File records | **5,654,300** |
| Directory records | **759,592** |
| Database slots | 6,414,068 (176 free) |
| Unique names in the name pool | **3,176,550** |
| Engine-reported memory (idle) | **409.90 MiB** (429,813,817 bytes) |
| Process private memory | **426.50 MiB** |
| Process working set | **432.48 MiB** |
| Peak working set after load | **479.48 MiB** |
| Process private / working set after destroy | 15.6 MiB / 25.2 MiB |

Engine-reported memory breakdown:

| Region | Usage |
|---|---:|
| Data table | 183.59 MB |
| Name pool total | 156.27 MB |
| ├ File-name blobs and related data | 95.60 MB |
| ├ File-name slot table | 24.27 MB |
| ├ File-name feature table | 24.27 MB |
| └ File-name sort table | 12.13 MB |
| Parent-child links + IDs + root index | 38.37 MB |
| Default query order | 30.58 MB |
| Aliases | 1.06 MB |
| Other fields/config/engine structures | about 0.04 MB |

### First-time indexing, loading, incremental sync, and idle usage

| Item | Measured |
|---|---:|
| First-time indexing (full drive D, NTFS MFT, administrator) | **5.81 s**, 2,598,901 entries (files + directories), about **447,443 entries/s** |
| Index load (168.32 MiB / 6,413,892 records, single run) | 0.82–0.90 s (0.82–1.08 s across repeated runs) |
| Incremental sync (USN, new file → in DB) | 15–124 ms (cold 124 ms, warm 15–16 ms) |
| Incremental sync (new file → searchable) | 14–234 ms (cold 234 ms, warm 14–15 ms) |
| Idle CPU (16 logical CPUs, whole machine) | about **0.02%–0.03%** (0.3%–0.5% of one core) |

### Exact filename and pinyin search

| Query | Hits | Engine time | Notes |
|---|---:|---:|---|
| `README.md` (whole-name wildcard) | 6,517 | 19 ms | Matches the complete filename, ASCII case-insensitive |
| `SnailQuickSearch.exe` (whole-name wildcard) | 67 | 15 ms | Matches the complete filename, ASCII case-insensitive |
| `baogao` (full pinyin) | 184 | 18 ms | Full pinyin |
| `bg` (initials) | 13,731 | 17 ms | Pinyin initials |
| `wendang` (full pinyin) | 175 | 18 ms | Full pinyin |
| SQL `FName='README.md'` (`COUNT(*)`) | 5,763 | 7 ms | Exact equality, case-sensitive |
| SQL `FName='SnailQuickSearch.exe'` (`COUNT(*)`) | 9 | 6 ms | Exact equality, case-sensitive |

### Full result output

| Stage | Measured |
|---|---:|
| Wildcard `*` full query | **47 ms**, 6,413,892 hits |
| Copy all file IDs (`xjs_result_CopyAllFileId`) | **3.3 ms** (6,413,892 IDs) |
| Read every result path (`xjs_db_GetPath`) | **2.31 s** (about 2.78M rows/s) |

### Wildcard queries

Wildcards are case-insensitive by default and tolerate full-width/half-width variants: `。` and `.` match each other, while `。` and `．` do not.

| Query | Hits | Engine time |
|---|---:|---:|
| `*.exe` | 25,920 | 8 ms |
| `*。exe` | 25,920 | 20 ms |
| `*.pdf` | 245 | 9 ms |
| `*.tar.gz` | 144 | 8 ms |
| `*报告*` | 183 | 8 ms |
| `你好` | 1 | 7 ms |
| `文档*` | 25 | 8 ms |
| `你好*` | 0 | 7 ms |

### Regular-expression queries

Regular expressions match file names and are case-insensitive for ASCII letters by default.

| Query | Hits | Engine time |
|---|---:|---:|
| `\.exe$` | 25,920 | 27 ms |
| `\.(pdf\|docx)$` | 427 | 25 ms |
| `^setup.*\.exe$` | 135 | 22 ms |
| `(安装\|setup\|install).*\.exe$` | 718 | 30 ms |
| `^Snail.*` | 387 | 21 ms |
| `^[0-9]+$` | 94,508 | 20 ms |
| `20[0-9]{2}.*\.(pdf\|docx)$` | 29 | 22 ms |
| `\.(xlsx\|xls)$` | 147 | 23 ms |

### SQL queries

SQL queries use the `alltable` table (read-only PostgreSQL syntax):

| SQL | Result | Engine time |
|---|---:|---:|
| `SELECT COUNT(*) AS cnt FROM alltable` | 6,413,892 | 0 ms |
| `SELECT COUNT(*) AS files FROM alltable WHERE IsDir=0` | 5,654,300 | 48 ms |
| `SELECT COUNT(*) AS dirs FROM alltable WHERE IsDir=1` | 759,592 | 24 ms |
| `SELECT COUNT(*) AS exe_lower FROM alltable WHERE IsDir=0 AND Ext='exe'` | 25,609 | 71 ms |
| `SELECT COUNT(*) AS exe_ci FROM alltable WHERE IsDir=0 AND Ext ILIKE 'exe'` | 25,914 | 87 ms |
| `SELECT COUNT(*) AS large FROM alltable WHERE IsDir=0 AND Size >= 100000000` | 5,347 | 35 ms |
| `SELECT COUNT(*) AS report_files FROM alltable WHERE IsDir=0 AND FName LIKE '%报告%'` | 179 | 66 ms |
| `SELECT Path, Size FROM alltable WHERE IsDir=0 ORDER BY Size DESC LIMIT 5` | 5 rows | 63 ms |
| `SELECT FName, Size FROM alltable WHERE IsDir=0 AND Ext='exe' ORDER BY Size DESC LIMIT 5` | 5 rows | 91 ms |
| `SELECT Ext, COUNT(*) AS cnt FROM alltable WHERE IsDir=0 AND Ext <> '' GROUP BY Ext ORDER BY cnt DESC LIMIT 8` | 8 groups | 689 ms |

`Ext='exe'` is case-sensitive and counts lowercase extensions only (25,609); `Ext ILIKE 'exe'` is case-insensitive (25,914 files). Adding the 6 directories named with a `.exe` suffix gives exactly the 25,920 hits returned by wildcard `*.exe` and regex `\.exe$`.

Top 8 extensions by file count (`GROUP BY Ext`):

| Extension | Files |
|---|---:|
| `dat` | 1,711,528 |
| `png` | 515,548 |
| `go` | 230,680 |
| `js` | 210,274 |
| `xml` | 179,579 |
| `dll` | 160,602 |
| `txt` | 158,486 |
| `h` | 126,242 |

The three largest files are 68.46 GB, 48.27 GB, and 22.85 GB; the three largest `.exe` files are 2.64 GB, 2.40 GB, and 1.65 GB.

### Accuracy notes

- `*.exe`, `*。exe`, `\.exe$`, and SQL `FName ILIKE '%.exe'` all return **25,920** hits;
- full-width `。` (U+3002) matches `.` but not `．`, consistently across prefiltering and final matching;
- all core and regression tests pass, and differential checks between the condition matcher and the wildcard kernel cover 80,160 cases with 0 differences.

## Build

- CMake 3.24+, C++20. MSVC on Windows; GCC or Clang on Linux/macOS.
- Third-party dependencies (oneTBB, PCRE2, Lua 5.4.7, libpg_query): Lua 5.4.7 and the pre-extracted libpg_query sources ship in `依赖/`. On Linux/macOS, install TBB and PCRE2 from system packages (`libtbb-dev libpcre2-dev` on Debian/Ubuntu; `brew install tbb pcre2` on macOS); building libpg_query needs no network (only `make extract_source` downloads the PostgreSQL 18.4 sources). On Windows, the prebuilt static `.lib` files under `依赖/` are not tracked in git — provide them locally or build them from the official sources as in `.github/workflows/ci.yml`.
- Tests use `ctest` and are enabled by default with the build.

```bash
cmake -S . -B build
cmake --build build --config Release
```

Outputs: `xunjieso.dll` on Windows, and the corresponding `.so` / `.dylib` on Linux/macOS.

## Community

- Questions, integration help, and ideas: join [Discussions](https://github.com/Winlpl/xunjieso/discussions).
- Reproducible bugs and feature requests: open an [Issue](https://github.com/Winlpl/xunjieso/issues) and include your OS version, engine version, and steps to reproduce.
- Want to contribute: please read [CONTRIBUTING.md](CONTRIBUTING.md) first; participation means agreeing to follow the [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).
- More help channels are listed in [SUPPORT.md](SUPPORT.md). For security issues, report privately as described in [SECURITY.md](SECURITY.md) instead of opening a public issue.

## Technical FAQ

### Why does the source use Chinese identifiers?

The project started from a Chinese-language codebase and was ported to C++ step by step so the author could keep reading and maintaining it directly. Chinese identifiers also convey the same meaning in fewer characters. The public C ABI uses ASCII names, so calling code is unaffected.

### Why C++ instead of Rust?

The port stays close to the original implementation, where classes, raw pointers, and explicit memory management map directly to C++. Qt 6 and the Windows system APIs (MFT, USN, Shell icons) are also native C/C++ territory. The custom allocator overrides global `new`/`delete` so `std::vector` and `std::string` can use the engine's own slot allocator — something stable Rust containers cannot do with a custom allocator in the same way. Rust offers stronger safety guarantees, but the priority here was completing the port, keeping it readable, and shipping on all three platforms.

### Why a custom storage format instead of an existing database or index library?

General-purpose databases optimize for transactions, concurrent writes, and random updates. This workload is different: build an index once, then perform almost entirely full scans from a single writer. Storing columns separately and scanning rows in ID order turns queries into sequential memory reads. The cost is maintaining a custom format and explicitly rejecting old database versions after a format change, which is an accepted trade-off.

### Why is the engine fast?

Threading is only part of it; the layout of the database matters more. Each column is stored as its own array (timestamps, sizes, parent indices, and names), so scanning in ID order is sequential memory access. The rating order only affects presentation order, not scan order. Matching rows are collected at the end with a bitmap, avoiding sorting and random seeks. Reading columns in rating order instead causes a cache miss per row and slows down badly on large indexes.

### How do millions of files fit in memory?

Every byte is accounted for. The four mandatory fields take 17 bytes per row; optional fields such as rating, size, and timestamp add columns only when enabled, reaching 42 bytes per row with everything enabled. File names live in a separate name pool with prefix compression and reference counting; attributes are packed into 16 bits, timestamps use 5-byte deltas, and sizes use 1–6 variable-length bytes. A custom allocator recycles small objects up to 512 bytes in 16-byte slots. About 3.85 million files fit in roughly 188 MB.

### What does "reading the MFT directly" mean on Windows? Does it wear out the disk?

The MFT is NTFS's own master catalog of files. With administrator privileges the engine can read it directly, which is orders of magnitude faster than walking directory trees. The operation is strictly read-only. USB drives, removable disks, and non-NTFS volumes automatically fall back to normal directory traversal. After the initial build, the USN change journal is used for incremental updates: creates, renames, and deletes are replayed instead of rescanning the whole disk.

### Is SQL mode real SQL or just something that looks like it?

It is real SQL. The PostgreSQL 18.4 parser (`libpg_query`) parses statements into a syntax tree, which is then compiled into predicates evaluated over the index. Quoting, parentheses, date literals, `BETWEEN`, and `LIKE` follow PostgreSQL semantics rather than ad-hoc regex matching. Only `SELECT` is permitted, and saving the index is the sole write path. Column names accept both Chinese and English, and `WHERE 文件类型='视频'` is equivalent to `WHERE FileType='视频'`.

### Do pinyin, Simplified/Traditional Chinese, and homophone matching work offline?

Yes — all tables are compiled into the library. Pinyin and Simplified/Traditional mappings are offline data compiled into 50,000+ lines of C++ tables; no network access or cloud service is involved. Before matching, a 64-bit text-feature prefilter compares a fingerprint of the file name against the query, skipping unrelated rows entirely. Candidates then go through initials, full pinyin, Simplified/Traditional, homophone, full/half-width, and abbreviation matching.

### How does one DLL keep its ABI stable across Windows, Linux, and macOS?

Everything goes through the C ABI: header, import library, and shared library are enough to integrate. String-returning functions never return null and provide readable messages plus error codes. Returned strings are owned by the engine and overwritten on the next call, so copy them immediately if needed. While scanning disks or loading a database, the engine holds a write lock; queries return a clear "scanning/loading" status instead of blocking the caller's UI. Platform differences are isolated in one layer: Windows uses MFT, USN, and Shell icons while Linux and macOS use POSIX directory traversal and Freedesktop icon themes. The same business logic compiles on all three platforms; the Linux test suite passes and macOS build/VM testing continues.

### Why does upgrading the engine reject old index files?

The index consists of nine segments concatenated in a fixed order inside one file. Opening it is a memory-mapped read, so warm starts need no parsing or rebuilding. The format version only moves forward: structural changes bump both version numbers together and old indexes are rejected with a prompt to rebuild, avoiding a pile of legacy-format branches that are difficult to test and easy to get wrong.

### What is the engine not suitable for?

It is not a general-purpose database and not a server: the index is read-only with a single writer, and one database is one local file. It is suitable as a search core for desktop tools, offline internal retrieval, disk inventory, and batch filtering.

## Acknowledgements

Thanks to Doubao for providing free tokens used during development.

## License

Licensed under the MIT + NO CLAUDE License (MITNC-1.0) — an MIT-style source-available license, not an OSI-approved open-source license. See [LICENSE](LICENSE). Copyright (c) 2026 龙鹏林 (Winlpl).