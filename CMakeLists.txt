# xunjieso/CMakeLists.txt
# 迅捷搜（xunjieso.dll）C++ 跨平台重构工程。
# 纪律：构建脚本与目标名保持 ASCII（target: xunjieso，产物 xunjieso.dll）；
#       业务源文件用中文名，与旧源同名对照；构建产物目录一律进 .gitignore。
cmake_minimum_required(VERSION 3.24)

project(xunjieso
    VERSION 2026.8.27.1
    DESCRIPTION "迅捷搜文件搜索引擎 DLL（C++20 跨平台重构）"
    LANGUAGES CXX)

# ============================================================================
# 全局
# ============================================================================
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# 非 Windows 下默认隐藏符号，导出只靠 XJS_API 的 visibility 属性
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

option(XJS_BUILD_TESTS "构建阶段验收测试（冒烟/契约）" ON)
option(XJS_ENABLE_SANITIZERS "启用 ASan/UBSan（GCC/Clang）" OFF)

# Sanitizer 必须目录级生效：只挂在 xjs_biz 上的 PRIVATE 选项既不会传给消费者
# （静态库的 PRIVATE 链接选项不传递），也不覆盖测试/工具目标，结果是测试可执行文件
# 不带 -fsanitize、链接时缺 __asan_*/__ubsan_* 而整套测试编不出来。
# 放在 option() 之后、任何 target 之前，本目录及子目录后续创建的 target 全覆盖。
if (XJS_ENABLE_SANITIZERS AND NOT WIN32)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

set(XJS_ROOT ${CMAKE_CURRENT_SOURCE_DIR})

# ============================================================================
# 源文件
#   说明：用 GLOB_RECURSE + CONFIGURE_DEPENDS 收集中文目录下的业务源文件，
#   避免每加一个 .cpp 都要手改构建脚本；目录结构由 文档/复刻对照表.md 约束。
#   （决策记录见 文档/决策日志.md：大工程迭代期优先可维护性）
# ============================================================================
if (MSVC)
    # Lua 文件表用 sscanf 解析时间文本：仅对这几个源文件放开 CRT 安全告警，不全局屏蔽。
    set_source_files_properties(
        "${XJS_ROOT}/Lua/Lua文件表.cpp"
        "${XJS_ROOT}/Lua/Lua结果表.cpp"
        "${XJS_ROOT}/Lua/Lua宿主.cpp"
        "${XJS_ROOT}/Lua/Lua宿主公共.cpp"
        PROPERTIES COMPILE_DEFINITIONS "_CRT_SECURE_NO_WARNINGS")
endif()

file(GLOB_RECURSE XJS_BIZ_SOURCES CONFIGURE_DEPENDS
    "${XJS_ROOT}/公共/*.cpp"
    "${XJS_ROOT}/工具/*.cpp"
    "${XJS_ROOT}/算法/*.cpp"
    "${XJS_ROOT}/存储/*.cpp"
    "${XJS_ROOT}/索引/*.cpp"
    "${XJS_ROOT}/同步/*.cpp"
    "${XJS_ROOT}/匹配/*.cpp"
    "${XJS_ROOT}/评分/*.cpp"
    "${XJS_ROOT}/查询/*.cpp"
    "${XJS_ROOT}/SQL/*.cpp"
    "${XJS_ROOT}/Lua/*.cpp"
    "${XJS_ROOT}/结果/*.cpp"
    "${XJS_ROOT}/别名/*.cpp"
    "${XJS_ROOT}/筛选器/*.cpp"
    "${XJS_ROOT}/图标/*.cpp"
    "${XJS_ROOT}/平台/线程池.cpp"
    "${XJS_ROOT}/平台/盘变化.cpp"
    "${XJS_ROOT}/平台/内存.cpp")   # D-325 统一内存分配层（全平台同一实现，含全局 operator new）
# 接口层（xjs_* 导出实现）只进 DLL，不进业务静态库：单测链接 xjs_biz 即可，不背导出面
# 接口目录只收顶层通用文件；平台分派后端（接口/Windows|Unix）按目标平台条件追加。
file(GLOB XJS_IFACE_COMMON_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/接口/*.cpp")
if (WIN32)
    file(GLOB XJS_IFACE_PLATFORM_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/接口/Windows/*.cpp")
else()
    file(GLOB XJS_IFACE_PLATFORM_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/接口/Unix/*.cpp")
endif()
set(XJS_IFACE_SOURCES ${XJS_IFACE_COMMON_SOURCES} ${XJS_IFACE_PLATFORM_SOURCES})
file(GLOB XJS_ENTRY_SOURCES "${XJS_ROOT}/入口/*.cpp")

# 引擎目录只收顶层（通用业务），平台监听后端按目标平台条件追加：
# 引擎/Windows 只进 Windows 构建，引擎/Unix 只进 POSIX 构建。
file(GLOB XJS_ENGINE_COMMON_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/引擎/*.cpp")
list(APPEND XJS_BIZ_SOURCES ${XJS_ENGINE_COMMON_SOURCES})
if (WIN32)
    file(GLOB XJS_ENGINE_PLATFORM_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/引擎/Windows/*.cpp")
else()
    file(GLOB XJS_ENGINE_PLATFORM_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/引擎/Unix/*.cpp")
endif()
list(APPEND XJS_BIZ_SOURCES ${XJS_ENGINE_PLATFORM_SOURCES})

if (WIN32)
    # 内存原语与 平台/内存.cpp 同属一层：直接进业务库（所有链接 xjs_biz 的测试与 DLL 自动带上）。
    # 不放进 平台/Windows 与 平台/Unix：那两处按目录 glob，会与业务库重复定义。
    list(APPEND XJS_BIZ_SOURCES "${XJS_ROOT}/平台/内存_Windows.cpp")
    file(GLOB_RECURSE XJS_PLATFORM_SOURCES CONFIGURE_DEPENDS "${XJS_ROOT}/平台/Windows/*.cpp")
elseif (APPLE)
    list(APPEND XJS_BIZ_SOURCES "${XJS_ROOT}/平台/内存_POSIX.cpp")
    file(GLOB_RECURSE XJS_PLATFORM_SOURCES CONFIGURE_DEPENDS
        "${XJS_ROOT}/平台/Unix/*.cpp"
        "${XJS_ROOT}/平台/macOS/*.cpp")
else()
    list(APPEND XJS_BIZ_SOURCES "${XJS_ROOT}/平台/内存_POSIX.cpp")
    file(GLOB_RECURSE XJS_PLATFORM_SOURCES CONFIGURE_DEPENDS
        "${XJS_ROOT}/平台/Unix/*.cpp"
        "${XJS_ROOT}/平台/Linux/*.cpp")
endif()

set(XJS_DLL_ENTRY_SOURCES "")
if (WIN32)
    # MFT 遍历模块（平台/Windows/MFT原版/mft遍历.*）只编译中文版；
    # mft_enum.cpp 保留作对照，不进构建，避免同一实现编译两份。
    list(REMOVE_ITEM XJS_PLATFORM_SOURCES "${XJS_ROOT}/平台/Windows/MFT原版/mft_enum.cpp")
    # DllMain 必须由 DLL 自己直接编译：静态库里没被引用的目标文件不会被链接进来。
    list(REMOVE_ITEM XJS_PLATFORM_SOURCES "${XJS_ROOT}/平台/Windows/入口_Windows.cpp")
    set(XJS_DLL_ENTRY_SOURCES "${XJS_ROOT}/平台/Windows/入口_Windows.cpp")
    # 仅关闭两条只与其源码风格有关的 /W4 警告（未引用形参 / 内部链接未引用函数），
    # 其余告警照常检查，保证本项目零警告纪律。
    set_source_files_properties("${XJS_ROOT}/平台/Windows/MFT原版/mft遍历.cpp" PROPERTIES
        COMPILE_OPTIONS "/wd4100;/wd4505")
endif()
# PAL 平台实现源进业务静态库：一处编译一次，DLL 与所有测试统一链接，
# 不再由每个测试 target 各自重复编译同一批平台文件。
list(APPEND XJS_BIZ_SOURCES ${XJS_PLATFORM_SOURCES})

# ============================================================================
# 第三方：libpg_query 18.4（PostgreSQL 语法解析器）
#   原样复用、不改其源码；放在 依赖/ 下，**不进主库 GLOB**，避免其 C 源码被
#   本项目的 /W4 与 C++20 规则误伤，也避免 62 MB 依赖拖慢主库增量编译。
#   旧源：搜索查询:578-675 强制 SQL 分支走 PG 解析；封装见 SQL/PG解析.h
# ============================================================================
set(XJS_PG_ROOT "${XJS_ROOT}/依赖/libpg_query")
set(XJS_PG_TARGETS "")
if (WIN32)
    if (CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(XJS_PG_ARCH_DIR "${XJS_PG_ROOT}/x64")
    else()
        set(XJS_PG_ARCH_DIR "${XJS_PG_ROOT}/win32")
    endif()
    add_library(xjs_pg_query STATIC IMPORTED)
    set_target_properties(xjs_pg_query PROPERTIES
        IMPORTED_LOCATION "${XJS_PG_ARCH_DIR}/pg_query.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${XJS_PG_ARCH_DIR}")
    list(APPEND XJS_PG_TARGETS xjs_pg_query)
    message(STATUS "libpg_query: 预编译静态库 ${XJS_PG_ARCH_DIR}/pg_query.lib")
else()
    # 非 Windows（Linux / macOS）：上游 Makefile 是唯一权威构建路径——
    # 已抽取的 src/*.c + src/postgres/*.c + protobuf 等源码随仓库入仓（无需联网），
    # 这里只调 `make build` 编出 libpg_query.a（不连带编 examples / test）。
    # 注意：只有 `extract_source` 目标才会下载 PostgreSQL 18.4 源码并打 12 个补丁，正常构建不触发。
    set(XJS_PG_SRC_DIR "${XJS_PG_ROOT}/源码")
    set(XJS_PG_LIB "${XJS_PG_SRC_DIR}/libpg_query.a")
    if (NOT EXISTS "${XJS_PG_LIB}")
        find_program(XJS_PG_MAKE NAMES gmake make REQUIRED)
        add_custom_command(
            OUTPUT "${XJS_PG_LIB}"
            COMMAND ${XJS_PG_MAKE} -j build
            WORKING_DIRECTORY "${XJS_PG_SRC_DIR}"
            COMMENT "构建 libpg_query（仓库自带已抽取源码，耗时数分钟）"
            VERBATIM)
        add_custom_target(xjs_pg_query_build DEPENDS "${XJS_PG_LIB}")
        message(STATUS "libpg_query: 二进制缺失 → 触发 make（${XJS_PG_SRC_DIR}）")
    else()
        message(STATUS "libpg_query: 复用已有 ${XJS_PG_LIB}")
    endif()
    add_library(xjs_pg_query STATIC IMPORTED)
    set_target_properties(xjs_pg_query PROPERTIES
        IMPORTED_LOCATION "${XJS_PG_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${XJS_PG_SRC_DIR}")
    list(APPEND XJS_PG_TARGETS xjs_pg_query)
endif()

# ============================================================================
# oneTBB：依赖/TBB 由 蜗牛模块\TBB\x64 原样拷入（144 头文件 + tbb12.lib）
# 用途：复刻旧源的 TBB线程池(task_arena) / TBB任务组(task_group_context)，
#      供搜索主循环与排序并行（旧源 搜索结果:5512 开始并行循环 / :5521 并行排序）。
# ============================================================================
if (WIN32)
    set(XJS_TBB_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/依赖/TBB")
    add_library(xjs_tbb INTERFACE)
    target_include_directories(xjs_tbb INTERFACE "${XJS_TBB_ROOT}/include")
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_link_libraries(xjs_tbb INTERFACE "${XJS_TBB_ROOT}/debug/lib/tbb12_debug.lib")
    else ()
        target_link_libraries(xjs_tbb INTERFACE "${XJS_TBB_ROOT}/lib/tbb12.lib")
    endif ()
else ()
    # Linux/macOS：用系统包（Debian/Ubuntu: apt install libtbb-dev；macOS: brew install tbb）
    find_package(TBB REQUIRED)
    add_library(xjs_tbb INTERFACE)
    target_link_libraries(xjs_tbb INTERFACE TBB::tbb)
endif ()

# ============================================================================
# PCRE2 10.47：依赖/pcre2 由 蜗牛模块\pcre2-10.47 原样拷入（pcre2.h + 8/16 位静态库）
# 用途：正则搜索分支 / 内容谓词 / SQL ~/~* / Lua db.match（8 位 UTF-8）+ UTF-16 高亮（16 位）。
# Windows 链接预编译静态库（PCRE2_STATIC 关闭 dllimport）；非 Windows 用系统 libpcre2-8，
# 头文件走系统安装（版本族一致），记入决策日志。
# ============================================================================
if (WIN32)
    set(XJS_PCRE2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/依赖/pcre2")
    add_library(xjs_pcre2 INTERFACE)
    target_include_directories(xjs_pcre2 INTERFACE "${XJS_PCRE2_ROOT}")
    target_compile_definitions(xjs_pcre2 INTERFACE PCRE2_STATIC XJS_PCRE2_VENDORED)
    if (CMAKE_SIZEOF_VOID_P EQUAL 8)
        target_link_libraries(xjs_pcre2 INTERFACE "${XJS_PCRE2_ROOT}/lib/x64/pcre2-8-static.lib")
    else ()
        target_link_libraries(xjs_pcre2 INTERFACE "${XJS_PCRE2_ROOT}/lib/win32/pcre2-8-static.lib")
    endif ()
else ()
    find_path(XJS_PCRE2_INC pcre2.h)
    find_library(XJS_PCRE2_LIB NAMES pcre2-8)
    if (NOT XJS_PCRE2_INC OR NOT XJS_PCRE2_LIB)
        message(FATAL_ERROR "非 Windows 需要 libpcre2-8（Debian/Ubuntu: apt install libpcre2-dev）")
    endif ()
    add_library(xjs_pcre2 INTERFACE)
    target_include_directories(xjs_pcre2 INTERFACE "${XJS_PCRE2_INC}")
    target_compile_definitions(xjs_pcre2 INTERFACE PCRE2_STATIC)
    target_link_libraries(xjs_pcre2 INTERFACE "${XJS_PCRE2_LIB}")
endif ()

# ============================================================================
# 第三方：Lua 5.4.7（依赖/lua/src 官方源码原样入仓，未改一行；仅加 LUA_UCID 编译开关开中文标识符）
#   旧源：Lua搜索 6734 行，Lua 侧五表 API 见 Lua脚本示例/Lua_API手册.md。
#
#   为什么不 enable_language(C)：本机 CMake（3.30.2 与 VS 自带 3.31.6 均复现）
#   在启用第二种编译语言时，CMakeFindBinUtils 里给 CMAKE_LINKER 赋值会抛
#   「cmake_policy PUSH without matching POP」并以 0xE06D7363 退出——
#   最小复现是 project(LANGUAGES C CXX) 的空工程，纯环境缺陷，不是本工程脚本问题
#   （证据与结论见 文档/决策日志.md D-095）。Lua 官方支持按 C++ 编译
#   （luaconf.h 有 __cplusplus 分支：错误传播改用 throw/catch，反而对 C++ 栈更安全），
#   因此这里把 Lua 的 .c 以 LANGUAGE CXX 编成独立静态库 xjs_lua，源码零改动。
# ============================================================================
set(XJS_LUA_ROOT "${XJS_ROOT}/依赖/lua/src")
file(GLOB XJS_LUA_SOURCES "${XJS_LUA_ROOT}/*.c")
# lua.c 是命令行解释器 main、luac.c 是编译器 main，两者不进库（与官方 Makefile 一致）
list(REMOVE_ITEM XJS_LUA_SOURCES "${XJS_LUA_ROOT}/lua.c" "${XJS_LUA_ROOT}/luac.c")
set_source_files_properties(${XJS_LUA_SOURCES} PROPERTIES LANGUAGE CXX)

add_library(xjs_lua STATIC ${XJS_LUA_SOURCES})
target_include_directories(xjs_lua PUBLIC "${XJS_LUA_ROOT}")
# 中文标识符：Lua 官方 lctype.c 预留 LUA_UCID 开关（等价把 NONA 的 0x00 改成 0x01 一个字节），
# 非 ASCII 字节一律按字母处理；旧引擎手册示例（local k数量 / local 标签）依赖它。
# 仍不改第三方源码，只在编译期定义；只影响标识符词法，不改字符串/注释内容。
target_compile_definitions(xjs_lua PRIVATE LUA_UCID)

if (WIN32)
    # 运行时库与主库一致（/MT），否则跨 CRT 的 malloc/free 是未定义行为
    set_property(TARGET xjs_lua PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    # 第三方源码不改、只在本库侧关告警：Lua 为 C 写就，按 C++ 编会报隐式转换/有符号无符号比较
    target_compile_options(xjs_lua PRIVATE /utf-8 /W3 /wd4244 /wd4267 /wd4245 /wd4018 /wd4996)
else()
    target_compile_options(xjs_lua PRIVATE -w)
endif()

message(STATUS "Lua: ${XJS_LUA_SOURCES}")

# ============================================================================
# 业务静态库 xjs_biz：全部业务源一处编一次，DLL 与所有测试统一链接。
#   （根因修复：此前的「每个测试 target 手写源列表」已经 5 次漏同步底层新增依赖而断链
#    —— 见 决策日志 D-087 与本轮 build_db/diff_db/query_tests 再断链。）
# ============================================================================
add_library(xjs_biz STATIC ${XJS_BIZ_SOURCES})
target_include_directories(xjs_biz PUBLIC ${XJS_ROOT})
target_link_libraries(xjs_biz PUBLIC xjs_tbb xjs_pcre2 xjs_lua ${XJS_PG_TARGETS})
if (APPLE)
    # 平台/Unix/平台_POSIX.cpp 的 FSEvents 用到 CoreServices/CoreFoundation；
    # 平台/Unix/盘变化_POSIX.cpp 的 DiskArbitration 用到 DiskArbitration.framework；
    # 静态库用 PUBLIC，DLL 与所有测试都自动带上。
    target_link_libraries(xjs_biz PUBLIC "-framework CoreServices" "-framework CoreFoundation"
        "-framework DiskArbitration")
endif()

# ----------------------------------------------------------------------------
# 分配器：无第三方分配器（原 mimalloc 已按用户要求整体剥离，D-325）。
# 全局 operator new/delete 由 平台/内存.cpp 转发到统一内存层（Windows=UCRT malloc，
# Linux/macOS=malloc），页粒度大块走 VirtualAlloc/mmap，全部经同一套原子计数。
# ----------------------------------------------------------------------------

# 非 Windows 下 libpg_query.a 由 custom command 生成，链接前必须先产出
if (TARGET xjs_pg_query_build)
    add_dependencies(xjs_biz xjs_pg_query_build)
endif()

if (WIN32)
    # libpg_query 以 /MT（静态 CRT）编译（依赖/libpg_query/build_x64.bat: CFLAGS=/c /O2 /MT）。
    # 链接它的 target 必须同样 /MT：pg_query_parse 内部分配内存、pg_query_free_parse_result
    # 内部释放，跨 CRT 堆的 malloc/free 是未定义行为（D-062）。
    set_property(TARGET xjs_biz PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    # PAL 平台源已进 xjs_biz；其 Shell/注册表/COM 依赖随静态库一起传给消费者（DLL 与所有测试）。
    target_link_libraries(xjs_biz PRIVATE
        advapi32 shell32 shlwapi ole32 oleaut32 user32 gdi32 gdiplus version uuid)

    target_compile_options(xjs_biz PRIVATE
        /utf-8            # 中文标识符/中文注释源文件
        /W4               # 与 -Wall -Wextra 对齐的告警级别
        /permissive-      # 标准一致性
        /Zc:__cplusplus   # __cplusplus 取真实值（C++20）
        /Zc:preprocessor  # 标准预处理器
        /EHsc)
    target_compile_definitions(xjs_biz PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
else()
    target_compile_options(xjs_biz PRIVATE -Wall -Wextra)
    # sanitizer 选项见文件顶部：目录级 add_compile_options/add_link_options，覆盖本 target
    # 以及 xunjieso、全部测试与工具目标（只挂本 target 会让测试链不到 sanitizer 运行库）。
endif()

add_library(xunjieso SHARED ${XJS_IFACE_SOURCES} ${XJS_ENTRY_SOURCES} ${XJS_DLL_ENTRY_SOURCES})

target_link_libraries(xunjieso PRIVATE xjs_biz)

# 非 Windows：全局 operator new/delete 由 平台/内存.cpp 接管，但 libstdc++/libc++ 的 <new>
# 声明带 default 可见性，-fvisibility=hidden 压不住 → 必须用链接器导出白名单把替换过的
# new/delete 锁在库内，只导出 C ABI 的 xjs_*，否则加载到宿主进程后会抢占其全局分配符号。
if (APPLE)
    target_link_options(xunjieso PRIVATE
        "LINKER:-exported_symbols_list,${XJS_ROOT}/xunjieso_exports.symbols")
elseif (UNIX)
    target_link_options(xunjieso PRIVATE
        "LINKER:--version-script=${XJS_ROOT}/xunjieso_exports.map")
endif()

if (TARGET xjs_pg_query_build)
    add_dependencies(xunjieso xjs_pg_query_build)
endif()

if (WIN32)
    set_property(TARGET xunjieso PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

target_include_directories(xunjieso PRIVATE ${XJS_ROOT})
set_target_properties(xunjieso PROPERTIES
    OUTPUT_NAME xunjieso
    PREFIX ""
    DEBUG_POSTFIX "")

# 诊断用（D-326）：Release 也保留 PDB，附加采样工具才能把宿主里 DLL 的调用栈还原成函数名。
# 只加调试信息，不改优化级别/运行行为。
# 这两个开关是 MSVC 专用，必须按平台加门（非 Windows 传 /Zi 会被当成输入文件，直接编译失败）。
if (WIN32)
    target_compile_options(xunjieso PRIVATE /Zi)
    target_link_options(xunjieso PRIVATE /DEBUG)
endif()

# ============================================================================
# Windows
# ============================================================================
if (WIN32)
    # 导出名由 .def 统一承担：x86 消除 __stdcall 修饰名，且避免 dllexport 重复导出告警
    target_sources(xunjieso PRIVATE "${XJS_ROOT}/xunjieso.def")
    target_compile_definitions(xunjieso PRIVATE XJS_BUILD_DEF_EXPORTS)

    target_compile_options(xunjieso PRIVATE
        /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /EHsc)
    target_compile_definitions(xunjieso PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
else()
    target_compile_options(xunjieso PRIVATE -Wall -Wextra)
endif()

# ============================================================================
# 测试
# ============================================================================
if (XJS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(测试)
endif()

# ============================================================================
# 打印摘要
# ============================================================================
message(STATUS "xunjieso: 业务源 ${CMAKE_CURRENT_SOURCE_DIR}")
message(STATUS "xunjieso: C++${CMAKE_CXX_STANDARD} / 测试=${XJS_BUILD_TESTS} / sanitizers=${XJS_ENABLE_SANITIZERS}")
