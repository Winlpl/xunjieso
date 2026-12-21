# CPP/测试/CMakeLists.txt
# 阶段0 用自研冒烟（不依赖 gtest）；阶段1 引入 GoogleTest 后单测在此目录并行增加。
# 注意：CMake target 名必须 ASCII（中文只用于源文件/目录/测试名）。
#
# 结构（D-088 根因修复）：单测统一链接 xjs_biz 业务静态库（此前每个 target 手写源列表，
# 已 5+ 次漏同步底层新增依赖而断链）；唯一需要按 target 手补的是 PAL 平台源（随平台走）
# 与 Windows-only 工具的 Windows 平台件（USN 监听/卷 MFT 等，不在 xjs_biz 内）。

# 平台工厂源（PAL 实现入口，业务库只带接口）
if (WIN32)
    # 平台_Windows*.cpp 按前缀自动收集：图标/活动/崩溃等子实现拆文件后不必逐个登记。
    file(GLOB XJS_WIN_PLATFORM_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/平台/Windows/平台_Windows*.cpp")
endif()
function(xjs_add_platform_sources tgt)
    if (WIN32)
        target_sources(${tgt} PRIVATE
            ${XJS_WIN_PLATFORM_SOURCES}
            ${CMAKE_SOURCE_DIR}/平台/Windows/文件属性_Windows.cpp
            ${CMAKE_SOURCE_DIR}/平台/Windows/文件属性查询_Windows.cpp
            ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
            ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
            ${CMAKE_SOURCE_DIR}/平台/Windows/评分规则_Windows.cpp
            ${CMAKE_SOURCE_DIR}/平台/Windows/盘变化_Windows.cpp)
        target_include_directories(${tgt} PRIVATE
            ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版)
        # 平台_Windows.cpp 里的 SHLoadIndirectString（别名资源解析）需要 shlwapi；
        # DLL 目标已在主 CMakeLists 链接，测试/工具目标必须在这里补齐，否则 LNK2019。
        target_link_libraries(${tgt} PRIVATE shlwapi)
    elseif (APPLE)
        # 评分规则按“扩展名 / 前缀 / 路径”拆成多个 TU；测试目标必须收全，否则链接期缺符号。
        file(GLOB XJS_MACOS_SCORING_SOURCES "${CMAKE_SOURCE_DIR}/平台/macOS/评分规则_macOS*.cpp")
        # POSIX 平台层也已按功能拆成多个 TU（文件与时间 / 卷与路径 / 图标 / 活动 / 监听），
        # 这里统一收全；非目标平台的监听文件由 #if 编成空 TU。
        file(GLOB XJS_POSIX_PLATFORM_SOURCES "${CMAKE_SOURCE_DIR}/平台/Unix/平台_POSIX*.cpp")
        target_sources(${tgt} PRIVATE
            ${XJS_POSIX_PLATFORM_SOURCES}
            ${CMAKE_SOURCE_DIR}/平台/Unix/文件属性_POSIX.cpp
            ${CMAKE_SOURCE_DIR}/平台/Unix/盘符枚举_POSIX.cpp
            ${CMAKE_SOURCE_DIR}/平台/Unix/盘变化_POSIX.cpp
            ${CMAKE_SOURCE_DIR}/平台/macOS/平台_macOS.cpp
            ${XJS_MACOS_SCORING_SOURCES})
    else ()
        # 同上：Linux 评分规则与 POSIX 平台层都已拆分，测试目标不能只收主文件。
        file(GLOB XJS_LINUX_SCORING_SOURCES "${CMAKE_SOURCE_DIR}/平台/Linux/评分规则_Linux*.cpp")
        file(GLOB XJS_POSIX_PLATFORM_SOURCES "${CMAKE_SOURCE_DIR}/平台/Unix/平台_POSIX*.cpp")
        file(GLOB XJS_LINUX_PLATFORM_SOURCES "${CMAKE_SOURCE_DIR}/平台/Linux/平台_Linux*.cpp")
        target_sources(${tgt} PRIVATE
            ${XJS_POSIX_PLATFORM_SOURCES}
            ${CMAKE_SOURCE_DIR}/平台/Unix/文件属性_POSIX.cpp
            ${CMAKE_SOURCE_DIR}/平台/Unix/盘符枚举_POSIX.cpp
            ${CMAKE_SOURCE_DIR}/平台/Unix/盘变化_POSIX.cpp
            ${XJS_LINUX_PLATFORM_SOURCES}
            ${XJS_LINUX_SCORING_SOURCES})
    endif ()
endfunction()

# 单测公共配置：链接业务库 + 平台源 + 编译选项/运行时库对齐（libpg_query 是 /MT，D-062）
function(xjs_test_common tgt)
    target_link_libraries(${tgt} PRIVATE xjs_biz)
    xjs_add_platform_sources(${tgt})
    if (MSVC)
        set_property(TARGET ${tgt} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(${tgt} PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
        target_compile_definitions(${tgt} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
            _CRT_SECURE_NO_WARNINGS _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
    else ()
        target_compile_options(${tgt} PRIVATE -Wall -Wextra)
    endif ()
endfunction()

# 接口层公共件：直接编 ../接口/实现_*.cpp 的目标（导出测试与诊断工具）必须一并带上，
# 否则 接口::置文本 / 公共::JSON转义 这类公共符号在链接期缺失（D-087 同类断链）。
# 2026-12-07：这三组源列表与平台无关，原先写在 if (WIN32) 里，导致 Linux/macOS 上
# xjs_result_export_tests（声明在 WIN32 块外）拿到空列表、链接期 undefined reference
# （实测 Linux：undefined reference to 迅捷搜::接口::置文本）。这里提到块外，三端共用。
set(XJS_IFACE_COMMON_SOURCES ../接口/接口公共.cpp)
# 数据库导出面按域拆成多个 TU（2026-12-03 起）：主/加载保存/扫描/内部内核/元数据/内存，
# 直接编接口源的目标必须整组带上，漏一个就是 LNK2001。按文件名前缀自动收集，新增域文件免登记。
file(GLOB XJS_IFACE_DB_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/接口/实现_数据库*.cpp")
# 扫描根的卷根枚举按平台分文件（接口/Windows|Unix），直接编接口源的测试目标必须同步带上。
if (WIN32)
    list(APPEND XJS_IFACE_DB_SOURCES "${CMAKE_SOURCE_DIR}/接口/Windows/扫描根枚举_平台.cpp")
else()
    list(APPEND XJS_IFACE_DB_SOURCES "${CMAKE_SOURCE_DIR}/接口/Unix/扫描根枚举_平台.cpp")
endif()
# 结果导出面（2026-12-03）：主 TU 只留查询/行数据，生命周期与 Lua、图标、SQL、设置各一个 TU，
# 共用 结果_内部.h 的 结果可用；直接编接口源的目标必须整组带上，按文件名前缀自动收集。
file(GLOB XJS_IFACE_RESULT_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/接口/实现_结果*.cpp")
list(APPEND XJS_IFACE_RESULT_SOURCES ../接口/结果_内部.cpp)

if (WIN32)

# ---------------------------------------------------------------------------
# 阶段0：216 导出冒烟（加载 DLL 实调，不链业务库）
# ---------------------------------------------------------------------------
add_executable(xjs_export_smoke 导出冒烟.cpp)
target_include_directories(xjs_export_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(xjs_export_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(xjs_export_smoke PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
add_test(NAME 导出冒烟 COMMAND xjs_export_smoke $<TARGET_FILE:xunjieso>)

# ---------------------------------------------------------------------------
# 公开 API 契约：直接加载 DLL，验证 ClearLastError / LOAD_FAILED
# ---------------------------------------------------------------------------
add_executable(xjs_api_contract_tests 公开API契约测试.cpp)
target_include_directories(xjs_api_contract_tests PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_definitions(xjs_api_contract_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(xjs_api_contract_tests PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
add_test(NAME 公开API契约测试 COMMAND xjs_api_contract_tests $<TARGET_FILE:xunjieso>)

# ---------------------------------------------------------------------------
# 阶段3：真盘 MFT 冒烟（需管理员；卷 MFT + mft遍历 是 Windows 平台件）
# ---------------------------------------------------------------------------
add_executable(xjs_mft_smoke 真盘MFT冒烟.cpp
    ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
    ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
)
target_link_libraries(xjs_mft_smoke PRIVATE xjs_biz)
target_include_directories(xjs_mft_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/索引)
target_compile_definitions(xjs_mft_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
# mft遍历 的两条源码风格警告在本 target 内重复关闭（D-047；父目录的源文件属性不跨子目录传播）
target_compile_options(xjs_mft_smoke PRIVATE
    /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /wd4100 /wd4505)
set_property(TARGET xjs_mft_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")

# ---------------------------------------------------------------------------
# MFT 遍历速度基线（独立工具；直接调 mft遍历，回调空实现，不链业务库）
# 需要管理员：清单写 requireAdministrator，避免普通权限下逐个卷 Access denied。
# ---------------------------------------------------------------------------
add_executable(xjs_mft_bench tools/MFT遍历基准.cpp
    ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
)
target_include_directories(xjs_mft_bench PRIVATE ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版)
target_compile_definitions(xjs_mft_bench PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(xjs_mft_bench PRIVATE
    /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /wd4100 /wd4505)
target_link_libraries(xjs_mft_bench PRIVATE psapi)
set_property(TARGET xjs_mft_bench PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
if (MSVC)
    target_link_options(xjs_mft_bench PRIVATE "/MANIFESTUAC:level='requireAdministrator'")
endif ()

# ---------------------------------------------------------------------------
# MFT 遍历对照（外部 MIT 实现的 MftReader，与 xjs_mft_bench 同口径）
# 只读卷；4 MB 块、4 路重叠 I/O、跳空闲；单线程串行。
# ---------------------------------------------------------------------------
add_executable(xjs_mft_compare_bench tools/MFT对照基准.cpp
    tools/MFT对照实现/Ntfs.cpp
)
target_include_directories(xjs_mft_compare_bench PRIVATE tools/MFT对照实现)
target_compile_definitions(xjs_mft_compare_bench PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(xjs_mft_compare_bench PRIVATE
    /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
target_link_libraries(xjs_mft_compare_bench PRIVATE psapi)
set_property(TARGET xjs_mft_compare_bench PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
if (MSVC)
    target_link_options(xjs_mft_compare_bench PRIVATE "/MANIFESTUAC:level='requireAdministrator'")
endif ()

# ---------------------------------------------------------------------------
# MFT 扩展名合并核对（只读真盘；比较合并/不合并文件扩展名的逻辑名称与大小）
# ---------------------------------------------------------------------------
add_executable(xjs_mft_name_check tools/MFT扩展名合并核对.cpp
    ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
)
target_include_directories(xjs_mft_name_check PRIVATE ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版)
target_compile_definitions(xjs_mft_name_check PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(xjs_mft_name_check PRIVATE
    /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /wd4100 /wd4505)
set_property(TARGET xjs_mft_name_check PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
if (MSVC)
    target_link_options(xjs_mft_name_check PRIVATE "/MANIFESTUAC:level='requireAdministrator'")
endif ()

endif ()  # WIN32（真盘 MFT 冒烟）

if (NOT WIN32)
# ---------------------------------------------------------------------------
# POSIX：216 导出冒烟（dlopen/dlsym 逐一命中，不链业务库）
# ---------------------------------------------------------------------------
add_executable(xjs_export_smoke 导出冒烟_Linux.cpp)
target_include_directories(xjs_export_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xjs_export_smoke PRIVATE ${CMAKE_DL_LIBS})
add_test(NAME 导出冒烟 COMMAND xjs_export_smoke $<TARGET_FILE:xunjieso>)
endif ()

# ---------------------------------------------------------------------------
# 导出契约一致性：xunjieso.h / .def / 导出清单 / 测试名单 四处必须一致
# ---------------------------------------------------------------------------
find_package(Python3 COMPONENTS Interpreter QUIET)
if (Python3_Interpreter_FOUND)
    add_test(NAME 导出契约一致性
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/检查导出契约.py)
    set_tests_properties(导出契约一致性 PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
else ()
    message(STATUS "未找到 Python3，跳过导出契约一致性测试")
endif ()

# ---------------------------------------------------------------------------
# 阶段1 起：工具层单测（跨平台）
# ---------------------------------------------------------------------------
add_executable(xjs_tool_tests 工具层测试.cpp)
xjs_test_common(xjs_tool_tests)
add_test(NAME 工具层测试 COMMAND xjs_tool_tests)

# ---------------------------------------------------------------------------
# 阶段4：同步层单测
# ---------------------------------------------------------------------------
add_executable(xjs_sync_tests 同步层测试.cpp)
xjs_test_common(xjs_sync_tests)
add_test(NAME 同步层测试 COMMAND xjs_sync_tests)

# 盘变化监视：纯函数对账 + 注入假信号源/假卷提供器（不依赖真实插拔）
add_executable(xjs_drivewatch_tests 盘变化测试.cpp)
xjs_test_common(xjs_drivewatch_tests)
add_test(NAME 盘变化测试 COMMAND xjs_drivewatch_tests)
set_tests_properties(盘变化测试 PROPERTIES TIMEOUT 30)

# ---------------------------------------------------------------------------
# 阶段2 起：存储层单测（属性表 / 文件头 / 版本 / 硬件码）
# ---------------------------------------------------------------------------
add_executable(xjs_store_tests 存储层测试.cpp)
xjs_test_common(xjs_store_tests)
add_test(NAME 存储层测试 COMMAND xjs_store_tests)

# D-335 名字池延迟回收：随机操作 + 参考模型（槽位/引用/名次/整理/导入往返）
add_executable(xjs_namepool_tests 名字池一致性测试.cpp)
xjs_test_common(xjs_namepool_tests)
add_test(NAME 名字池一致性测试 COMMAND xjs_namepool_tests)

# 默认查询顺序：延迟插入/删除缓冲 + 通用归并 + 压实 的重复 ID/幽灵 ID 回归
add_executable(xjs_defaultorder_tests 默认序一致性测试.cpp)
xjs_test_common(xjs_defaultorder_tests)
add_test(NAME 默认序一致性测试 COMMAND xjs_defaultorder_tests)

# ---------------------------------------------------------------------------
# 阶段3 起：索引层单测（目录编号索引 / 父目录子链 / 根 ID 表 / 路径拼接 / 评分器）
# ---------------------------------------------------------------------------
add_executable(xjs_index_tests 索引层测试.cpp)
xjs_test_common(xjs_index_tests)
add_test(NAME 索引层测试 COMMAND xjs_index_tests)

# ---------------------------------------------------------------------------
# 阶段3-8：差库比对（跨平台）与真盘建库（仅 Windows）
# ---------------------------------------------------------------------------
add_executable(xjs_diff_db tools/差库比对.cpp)
xjs_test_common(xjs_diff_db)

if (WIN32)
    add_executable(xjs_build_db tools/建库真盘.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
    )
    target_link_libraries(xjs_build_db PRIVATE xjs_biz)
    xjs_add_platform_sources(xjs_build_db)
    target_include_directories(xjs_build_db PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/索引 ${CMAKE_SOURCE_DIR}/存储)
    target_compile_definitions(xjs_build_db PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_compile_options(xjs_build_db PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /wd4100 /wd4505)
    set_property(TARGET xjs_build_db PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")

    # 4-4 冒烟：USN 监听（真盘，需管理员）
    add_executable(xjs_usn_smoke tools/USN冒烟.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN监听_Windows.cpp)
    target_link_libraries(xjs_usn_smoke PRIVATE xjs_biz)
    target_include_directories(xjs_usn_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/同步 ${CMAKE_SOURCE_DIR}/平台/Windows)
    target_compile_definitions(xjs_usn_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_compile_options(xjs_usn_smoke PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
    set_property(TARGET xjs_usn_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")

    # 4-9 冒烟：USN 读数线程 → 分派器 → 队列（真盘，需管理员）
    add_executable(xjs_usn_thread_smoke tools/USN线程冒烟.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN监听_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN读数线程_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/API监听_Windows.cpp)
    target_link_libraries(xjs_usn_thread_smoke PRIVATE xjs_biz)
    target_include_directories(xjs_usn_thread_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/同步 ${CMAKE_SOURCE_DIR}/存储 ${CMAKE_SOURCE_DIR}/索引
        ${CMAKE_SOURCE_DIR}/平台/Windows)
    if (MSVC)
        set_property(TARGET xjs_usn_thread_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(xjs_usn_thread_smoke PRIVATE /utf-8)
    endif ()

    # 4-10 冒烟：API 监听（ReadDirectoryChangesW → 队列）
    add_executable(xjs_api_smoke tools/API监听冒烟.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/API监听_Windows.cpp)
    target_link_libraries(xjs_api_smoke PRIVATE xjs_biz)
    target_include_directories(xjs_api_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/同步 ${CMAKE_SOURCE_DIR}/平台/Windows)
    if (MSVC)
        set_property(TARGET xjs_api_smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(xjs_api_smoke PRIVATE /utf-8)
    endif ()
endif ()

# ---------------------------------------------------------------------------
# 阶段5: 匹配层测试（通配内核 / 码表 / 缩写 / 匹配度 / 条件匹配器 / 子串搜索 / 正则引擎）
# ---------------------------------------------------------------------------
add_executable(xjs_match_tests 匹配层测试.cpp)
xjs_test_common(xjs_match_tests)
# 码表目录编译期注入：Windows/Linux 的构建目录层级不同，运行时相对路径不可靠（D-065）
target_compile_definitions(xjs_match_tests PRIVATE XJS_DATA_DIR="${CMAKE_SOURCE_DIR}/匹配/数据")
add_test(NAME 匹配层测试 COMMAND xjs_match_tests)

# 匹配基准（性能基线防回归：*.txt 76.9ns / 纯星号 12.9ns）
add_executable(xjs_match_bench tools/匹配基准.cpp)
xjs_test_common(xjs_match_bench)
target_compile_definitions(xjs_match_bench PRIVATE XJS_DATA_DIR="${CMAKE_SOURCE_DIR}/匹配/数据")

# 存储基准（区块直寻热路径 vs 原始连续行区；4 必建 vs 全字段常驻字节）
add_executable(xjs_store_bench tools/存储基准.cpp)
xjs_test_common(xjs_store_bench)

# ---------------------------------------------------------------------------
# 性能门槛测试（CTest 常规门槛）：通配匹配内核 / 同步队列 10 万规模 / 大目录子链摘除。
# 阈值刻意放宽（只拦 O(N²) 等退化级回归），基准数字仍看 tools/*基准。
# ---------------------------------------------------------------------------
add_executable(xjs_perf_guard_tests 性能门槛测试.cpp)
xjs_test_common(xjs_perf_guard_tests)
target_compile_definitions(xjs_perf_guard_tests PRIVATE XJS_DATA_DIR="${CMAKE_SOURCE_DIR}/匹配/数据")
add_test(NAME 性能门槛测试 COMMAND xjs_perf_guard_tests)
set_tests_properties(性能门槛测试 PROPERTIES TIMEOUT 120)

# ---------------------------------------------------------------------------
# 阶段5: 查询参数层（JSON 读取 + 多重搜索解析；搜索执行见 xjs_search_tests）
# ---------------------------------------------------------------------------
add_executable(xjs_query_tests 查询参数测试.cpp)
xjs_test_common(xjs_query_tests)
add_test(NAME 查询层测试 COMMAND xjs_query_tests)

# ---------------------------------------------------------------------------
# 阶段5: 结果层（26 排序字段 / 排序顺序 / 批量并行排序）
# ---------------------------------------------------------------------------
add_executable(xjs_result_tests 结果层测试.cpp)
xjs_test_common(xjs_result_tests)
add_test(NAME 结果层测试 COMMAND xjs_result_tests)

# 默认查询序归并基准（同步风暴期写锁内唯一 O(N) 步骤；不进 ctest）
add_executable(xjs_default_order_bench tools/默认序基准.cpp)
xjs_test_common(xjs_default_order_bench)

# 删除路径 A/B 基准：走公开 DLL API，在真实库副本上测单文件 / 小目录整树删除
if (WIN32)
    add_executable(xjs_delete_path_bench tools/删除路径基准.cpp)
    target_include_directories(xjs_delete_path_bench PRIVATE ${CMAKE_SOURCE_DIR})
    target_compile_definitions(xjs_delete_path_bench PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_compile_options(xjs_delete_path_bench PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
    set_property(TARGET xjs_delete_path_bench PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_link_libraries(xjs_delete_path_bench PRIVATE xunjieso)
    add_custom_command(TARGET xjs_delete_path_bench POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:xunjieso>
            $<TARGET_FILE_DIR:xjs_delete_path_bench>)
endif()

# ---------------------------------------------------------------------------
# D-227 诊断: 空闲 CPU 自旋定位（加载真实库 + 起同步线程后采样自身线程 RIP）
#   用法：xjs_idle_cpu_probe <db路径> [秒数]
# ---------------------------------------------------------------------------
if (WIN32)
    add_executable(xjs_idle_cpu_probe tools/空闲CPU诊断.cpp
        ${XJS_IFACE_RESULT_SOURCES} ../接口/实现_引擎.cpp ../接口/实现_筛选器.cpp
        ${XJS_IFACE_DB_SOURCES}
        ../接口/实现_工具.cpp ../接口/实现_图标.cpp
        ../接口/实现_同步.cpp ../入口/入口_main.cpp ${XJS_IFACE_COMMON_SOURCES}
        ${XJS_RESULT_EXPORT_SYNC_SOURCES})
    target_sources(xjs_idle_cpu_probe PRIVATE
        ${CMAKE_SOURCE_DIR}/平台/Windows/盘符枚举_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN监听_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN读数线程_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/API监听_Windows.cpp)
    set_source_files_properties("${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp" PROPERTIES
        COMPILE_OPTIONS "/wd4100;/wd4505")
    target_compile_definitions(xjs_idle_cpu_probe PRIVATE XJS_EXPORTS)  # 与 DLL 同口径直连实现
    xjs_test_common(xjs_idle_cpu_probe)
    target_compile_options(xjs_idle_cpu_probe PRIVATE /Zi)          # 诊断工具需要 PDB 还原热点符号
    target_link_options(xjs_idle_cpu_probe PRIVATE /DEBUG /OPT:REF)
    target_link_libraries(xjs_idle_cpu_probe PRIVATE dbghelp psapi)

    # D-326 端到端: 新建文件 → 进库 → 搜索 的同步时效验收（需管理员）
    #   用法：xjs_sync_latency <db路径> <目标目录> [文件名]
    add_executable(xjs_sync_latency tools/同步时效.cpp
        ${XJS_IFACE_RESULT_SOURCES} ../接口/实现_引擎.cpp ../接口/实现_筛选器.cpp
        ${XJS_IFACE_DB_SOURCES}
        ../接口/实现_工具.cpp ../接口/实现_图标.cpp
        ../接口/实现_同步.cpp ../入口/入口_main.cpp ${XJS_IFACE_COMMON_SOURCES}
        ${XJS_RESULT_EXPORT_SYNC_SOURCES})
    target_sources(xjs_sync_latency PRIVATE
        ${CMAKE_SOURCE_DIR}/平台/Windows/盘符枚举_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN监听_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN读数线程_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/API监听_Windows.cpp)
    target_compile_definitions(xjs_sync_latency PRIVATE XJS_EXPORTS)
    xjs_test_common(xjs_sync_latency)

    # D-330 真实文件 A/B：纯重命名是否仍 OpenFileById 查属性（不需管理员）
    #   用法：xjs_rename_bench [文件数] [--force-attr]
    add_executable(xjs_rename_bench tools/重命名属性基准.cpp)
    xjs_test_common(xjs_rename_bench)

    # D-326 启动卡顿: 附加到宿主进程，对指定线程做栈采样（不改宿主）
    add_executable(xjs_attach_sample tools/附加采样.cpp)
    target_compile_definitions(xjs_attach_sample PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_compile_options(xjs_attach_sample PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
    target_link_libraries(xjs_attach_sample PRIVATE dbghelp psapi)
endif ()

# ---------------------------------------------------------------------------
# 同步队列热路径 A/B 基准（不依赖数据库，跨平台）
#   用法：xjs_sync_queue_bench [记录数] [去重风暴推送数]
#   输出：解析压入/去重合并/弹出的吞吐 + 平台分配次数增量 + 队列常驻内存
# ---------------------------------------------------------------------------
add_executable(xjs_sync_queue_bench tools/同步队列基准.cpp)
xjs_test_common(xjs_sync_queue_bench)

# ---------------------------------------------------------------------------
# 大目录子链 A/B 基准（不依赖数据库，跨平台）
#   用法：xjs_child_chain_bench [子项数] [删除次数]
#   输出：建链 ns/项、随机摘除 us/次、子链内存 B/项、链长核对
# ---------------------------------------------------------------------------
add_executable(xjs_child_chain_bench tools/大目录子链基准.cpp)
xjs_test_common(xjs_child_chain_bench)

# ---------------------------------------------------------------------------
# D-223 回归: 结果集锁序（引擎读写锁 → 结果集 m_互斥锁 单向）
#   旧码 选中_复制ID/选中_全选 在结果集锁内调直读默认回调（内部 加读锁(0)），
#   与同步线程「引擎写锁内 批量移除文件ID 取结果集锁」构成 ABBA 死锁 → 宿主无响应
# ---------------------------------------------------------------------------
add_executable(xjs_lock_order_tests 并发锁序测试.cpp)
xjs_test_common(xjs_lock_order_tests)
add_test(NAME 并发锁序测试 COMMAND xjs_lock_order_tests)
set_tests_properties(并发锁序测试 PROPERTIES TIMEOUT 30)

# ---------------------------------------------------------------------------
# 阶段5/收官第1步: 搜索执行（稀疏直查/位图回填/文件名扫描/条件匹配器装配）
# ---------------------------------------------------------------------------
add_executable(xjs_search_tests 查询层测试.cpp)
xjs_test_common(xjs_search_tests)
target_compile_definitions(xjs_search_tests PRIVATE XJS_DATA_DIR="${CMAKE_SOURCE_DIR}/匹配/数据")
add_test(NAME 搜索执行测试 COMMAND xjs_search_tests)

# ---------------------------------------------------------------------------
# 收官第 1 步: 搜索装配/流水线（查询参数_初始化 / 正则分支 / SQL 端到端 / 多重链 /
#           内容谓词 / 动态排序 / 结果集联动——各包测试追加到 搜索装配测试.cpp）
# ---------------------------------------------------------------------------
add_executable(xjs_pipeline_tests 搜索装配测试.cpp)
xjs_test_common(xjs_pipeline_tests)
target_compile_definitions(xjs_pipeline_tests PRIVATE XJS_DATA_DIR="${CMAKE_SOURCE_DIR}/匹配/数据")
add_test(NAME 搜索装配测试 COMMAND xjs_pipeline_tests)

# ---------------------------------------------------------------------------
# 阶段7: Lua 子系统（虚拟机底座 / 沙箱白名单 / 指令与时间双闸 / 五表 API）
#   Lua 源码按 C++ 编进 xjs_lua 静态库，xjs_biz 已 PUBLIC 链接，这里只需链接 xjs_biz
# ---------------------------------------------------------------------------
add_executable(xjs_lua_tests Lua测试.cpp)
xjs_test_common(xjs_lua_tests)
add_test(NAME Lua层测试 COMMAND xjs_lua_tests)

# 阶段7-2/7-3: Lua 宿主五表 + -3 过滤 / -4 执行（内存库夹具，不碰真盘）
add_executable(xjs_lua_search_tests Lua搜索测试.cpp)
xjs_test_common(xjs_lua_search_tests)
add_test(NAME Lua搜索测试 COMMAND xjs_lua_search_tests)

# 阶段7-4: 用户 C 函数注册/挂载 + xjs_lua_* 栈辅助（JSON 双向、深度、整数精度）
add_executable(xjs_lua_func_tests Lua用户函数测试.cpp ../接口/实现_Lua.cpp)
target_compile_definitions(xjs_lua_func_tests PRIVATE XJS_EXPORTS)
xjs_test_common(xjs_lua_func_tests)
add_test(NAME Lua用户函数测试 COMMAND xjs_lua_func_tests)

# 阶段7-5: 内嵌提示词资源（xjs_Query_GetPrompt 0/1/2/3 全文与长度）
add_executable(xjs_prompt_tests Lua提示词测试.cpp ../接口/实现_提示词.cpp)
target_compile_definitions(xjs_prompt_tests PRIVATE XJS_EXPORTS)
xjs_test_common(xjs_prompt_tests)
add_test(NAME Lua提示词测试 COMMAND xjs_prompt_tests)

# 8-B result 组第一批: xjs_result 句柄 + 结果级 Lua 注册 + output 统计列展示出口
# D-130：引擎同步线程组直接引用 Windows USN 读数线程，Windows 下补两份平台源。
set(XJS_RESULT_EXPORT_SYNC_SOURCES)
if (WIN32)
    list(APPEND XJS_RESULT_EXPORT_SYNC_SOURCES
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN监听_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/USN读数线程_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/API监听_Windows.cpp)
endif()
add_executable(xjs_result_export_tests 结果导出测试.cpp ${XJS_IFACE_RESULT_SOURCES} ../接口/实现_引擎.cpp ../接口/实现_筛选器.cpp ${XJS_IFACE_DB_SOURCES} ../接口/实现_工具.cpp ../接口/实现_图标.cpp ../接口/实现_同步.cpp ../入口/入口_main.cpp ${XJS_IFACE_COMMON_SOURCES} ${XJS_RESULT_EXPORT_SYNC_SOURCES})
if (WIN32)
    # D-150：实现_数据库 的盘符根 MFT 接线需要平台枚举器 + 原版 MFT 读取件
    target_sources(xjs_result_export_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/平台/Windows/盘符枚举_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp)
    set_source_files_properties("${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp" PROPERTIES
        COMPILE_OPTIONS "/wd4100;/wd4505")
endif()
target_compile_definitions(xjs_result_export_tests PRIVATE XJS_EXPORTS)
xjs_test_common(xjs_result_export_tests)
add_test(NAME 结果导出测试 COMMAND xjs_result_export_tests)

# 自定义字段公开 API / 二进制落盘 / SQL 动态列端到端回归
add_executable(xjs_custom_field_tests 自定义字段测试.cpp ${XJS_IFACE_RESULT_SOURCES} ../接口/实现_引擎.cpp ../接口/实现_筛选器.cpp ../接口/实现_自定义字段.cpp ${XJS_IFACE_DB_SOURCES} ../接口/实现_工具.cpp ../接口/实现_图标.cpp ../接口/实现_同步.cpp ../入口/入口_main.cpp ${XJS_IFACE_COMMON_SOURCES} ${XJS_RESULT_EXPORT_SYNC_SOURCES})
if (WIN32)
    target_sources(xjs_custom_field_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/平台/Windows/盘符枚举_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp)
    set_source_files_properties("${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp" PROPERTIES
        COMPILE_OPTIONS "/wd4100;/wd4505")
endif()
target_compile_definitions(xjs_custom_field_tests PRIVATE XJS_EXPORTS)
xjs_test_common(xjs_custom_field_tests)
add_test(NAME 自定义字段测试 COMMAND xjs_custom_field_tests)

# ---------------------------------------------------------------------------
# 阶段6: SQL 层（libpg_query 解析 / 谓词 / 计划 / 聚合 / 高亮）——xjs_biz 已带 pg_query
# ---------------------------------------------------------------------------
add_executable(xjs_sql_tests SQL层测试.cpp)
xjs_test_common(xjs_sql_tests)
add_test(NAME SQL层测试 COMMAND xjs_sql_tests)

# 2026-11-28 三条已实测缺陷的回归（GROUP BY 父键丢行 / LIKE 转义 / DISTINCT 键碰撞）
add_executable(xjs_bugfix_regression 引擎缺陷回归测试.cpp)
xjs_test_common(xjs_bugfix_regression)
add_test(NAME 引擎缺陷回归测试 COMMAND xjs_bugfix_regression)

# 2026-12-07 引擎审查复现（R1 第 12 列丢失 / R2 SUM 整数和溢出）
add_executable(xjs_audit_repro 引擎审查复现测试.cpp)
xjs_test_common(xjs_audit_repro)
add_test(NAME 引擎审查复现 COMMAND xjs_audit_repro)

# 2026-12-08 批次 B 并发审查（R6 搜索代次令牌 / R7 结果回调表无锁读写）。
# 需要真实 xjs_result_Query / xjs_result_SetCallback，按 xjs_result_export_tests 同口径直编接口层源。
add_executable(xjs_concurrency_audit 引擎并发审查测试.cpp
    ${XJS_IFACE_RESULT_SOURCES} ../接口/实现_引擎.cpp ../接口/实现_筛选器.cpp
    ${XJS_IFACE_DB_SOURCES} ../接口/实现_工具.cpp ../接口/实现_图标.cpp
    ../接口/实现_同步.cpp ../入口/入口_main.cpp ${XJS_IFACE_COMMON_SOURCES}
    ${XJS_RESULT_EXPORT_SYNC_SOURCES})
if (WIN32)
    target_sources(xjs_concurrency_audit PRIVATE
        ${CMAKE_SOURCE_DIR}/平台/Windows/盘符枚举_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/卷MFT_Windows.cpp
        ${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp)
    set_source_files_properties("${CMAKE_SOURCE_DIR}/平台/Windows/MFT原版/mft遍历.cpp" PROPERTIES
        COMPILE_OPTIONS "/wd4100;/wd4505")
endif()
target_compile_definitions(xjs_concurrency_audit PRIVATE XJS_EXPORTS)
xjs_test_common(xjs_concurrency_audit)
add_test(NAME 引擎并发审查测试 COMMAND xjs_concurrency_audit)

# AST 打印工具（核对字段名/节点形状用，不进 ctest）
add_executable(xjs_pg_dump tools/PG语法排查.cpp)
xjs_test_common(xjs_pg_dump)

# ---------------------------------------------------------------------------
# D-236 实测价值核查（特征分布/兜底开销/背压开销/卸载判定/暂存归还）
# ---------------------------------------------------------------------------
add_executable(xjs_d236_facts tools/D236实测.cpp)
xjs_test_common(xjs_d236_facts)
# 纯 ABI 探针：不链 xjs_biz（进程内只有被测 DLL 一份引擎代码），LoadLibrary 新旧 DLL 对照
# 只对 Windows 有意义（探针源码直接引 windows.h 走 LoadLibrary），非 Windows 平台不构建。
if (WIN32)
add_executable(xjs_d236_ab tools/D236AB.cpp)
target_include_directories(xjs_d236_ab PRIVATE ${CMAKE_SOURCE_DIR})
if (MSVC)
    set_property(TARGET xjs_d236_ab PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_compile_options(xjs_d236_ab PRIVATE /utf-8 /W4)
    target_compile_definitions(xjs_d236_ab PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
endif()

# D-237 实测采纳复核（纯 ABI 探针：Load/Save/Query/Clear/RemovePath/PathId）
add_executable(xjs_d237_ab tools/D237AB.cpp)
target_include_directories(xjs_d237_ab PRIVATE ${CMAKE_SOURCE_DIR})
if (MSVC)
    set_property(TARGET xjs_d237_ab PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_compile_options(xjs_d237_ab PRIVATE /utf-8 /W4)
    target_compile_definitions(xjs_d237_ab PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
endif()
endif()  # WIN32（ABI 探针）

# D-237 内部数据结构对照基准（名字池回收 / 目录编号索引 / 复制全部ID）
add_executable(xjs_d237_bench tools/D237内部基准.cpp)
xjs_test_common(xjs_d237_bench)

# 段规模基准（2026-12-14）：纯内存构造 500 万 / 2000 万 / 1 亿默认序，
# 验证"段容量恒 32768 + 索引宽度自适应 uint8/uint16"在超大规模下的成本。
# 用法：xjs_scale_bench <行数> [追加条数]
add_executable(xjs_scale_bench tools/段规模基准.cpp)
xjs_test_common(xjs_scale_bench)

# ---------------------------------------------------------------------------
# D-238 内存明细对账探针（纯 ABI：Load 实库 → 引擎自报分项 vs 进程专用/工作集）
#   用法：xjs_mem_probe <dll> <db> [SQL]
# ---------------------------------------------------------------------------
if (WIN32)
    add_executable(xjs_mem_probe tools/内存明细探针.cpp)
    target_include_directories(xjs_mem_probe PRIVATE ${CMAKE_SOURCE_DIR})
    if (MSVC)
        set_property(TARGET xjs_mem_probe PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(xjs_mem_probe PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
        target_compile_definitions(xjs_mem_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    endif ()

    # 本轮复核：加载性能探针（Load 计时 + 空闲窗 CPU/同步事件计数，定位宿主"加载很卡"）
    #   用法：xjs_load_probe <dll> <db> [空闲秒]
    add_executable(xjs_load_probe tools/加载性能探针.cpp)
    target_include_directories(xjs_load_probe PRIVATE ${CMAKE_SOURCE_DIR})
    if (MSVC)
        set_property(TARGET xjs_load_probe PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(xjs_load_probe PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
        target_compile_definitions(xjs_load_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    endif ()
    target_link_libraries(xjs_load_probe PRIVATE psapi)

    # D-238 退出保存失败探针（Load 实库 → xjs_db_Save 覆盖同卷目标，复刻宿主退出保存链路）
    #   用法：xjs_save_probe <dll> <源库> <保存目标>
    add_executable(xjs_save_probe tools/保存探针.cpp)
    target_include_directories(xjs_save_probe PRIVATE ${CMAKE_SOURCE_DIR})
    if (MSVC)
        set_property(TARGET xjs_save_probe PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(xjs_save_probe PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
        target_compile_definitions(xjs_save_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    endif ()

    # D-455 后台文件同步空闲占用探针（Load 实库 → 等同步清空 → 按线程量 CPU/上下文切换）
    #   用法：xjs_sync_idle <dll> <db路径> [稳态秒数=30] [--序列]
    #   只加载不保存；线程切换数据走 NtQuerySystemInformation，不依赖引擎内部头。
    add_executable(xjs_sync_idle tools/同步空闲占用.cpp)
    target_include_directories(xjs_sync_idle PRIVATE ${CMAKE_SOURCE_DIR})
    if (MSVC)
        set_property(TARGET xjs_sync_idle PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
        target_compile_options(xjs_sync_idle PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor)
        target_compile_definitions(xjs_sync_idle PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    endif ()
    target_link_libraries(xjs_sync_idle PRIVATE psapi dbghelp)
endif ()
