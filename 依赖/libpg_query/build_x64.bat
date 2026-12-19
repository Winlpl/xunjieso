@echo off
setlocal EnableDelayedExpansion

chcp 65001 >nul 2>&1

echo ============================================
echo  libpg_query Static Library Build
echo ============================================
echo.
echo   [1] x64 (64-bit)
echo   [2] x86 (32-bit)
echo.
set /p ARCH_CHOICE="Select architecture (1/2): "
if "%ARCH_CHOICE%"=="1" (
    set ARCH=x64
    set VCVARS_BAT=vcvars64.bat
) else if "%ARCH_CHOICE%"=="2" (
    set ARCH=x86
    set VCVARS_BAT=vcvars32.bat
) else (
    echo [ERROR] Invalid choice!
    exit /b 1
)
echo.
echo [INFO] Target: !ARCH!
echo.

where cl >nul 2>&1
if %errorlevel% equ 0 goto :env_ok

echo [INFO] cl.exe not found, searching VS environment...

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"

set VCVARS=
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -property installationPath`) do (
        set "VS_PATH=%%i"
    )
    if defined VS_PATH (
        if exist "!VS_PATH!\VC\Auxiliary\Build\!VCVARS_BAT!" (
            set "VCVARS=!VS_PATH!\VC\Auxiliary\Build\!VCVARS_BAT!"
        )
    )
)

if not defined VCVARS (
    for %%e in (Community Professional Enterprise BuildTools) do (
        for %%v in (2022 2019) do (
            if not defined VCVARS (
                if exist "C:\Program Files\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\!VCVARS_BAT!" (
                    set "VCVARS=C:\Program Files\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\!VCVARS_BAT!"
                )
                if exist "C:\Program Files (x86)\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\!VCVARS_BAT!" (
                    set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\!VCVARS_BAT!"
                )
            )
        )
    )
)

if not defined VCVARS (
    echo [ERROR] Visual Studio not found! Please install VS 2019/2022.
    exit /b 1
)

echo [INFO] Using: !VCVARS!
call "!VCVARS!" !ARCH!
if %errorlevel% neq 0 (
    echo [ERROR] Failed to initialize VS environment.
    exit /b 1
)

echo [INFO] VS environment loaded.

:env_ok

set LIB_NAME=pg_query
set OUT_DIR=build_!ARCH!
set OBJ_DIR=%OUT_DIR%\obj

if exist %OUT_DIR% rmdir /s /q %OUT_DIR%
mkdir %OBJ_DIR%

echo [1/3] Compiling source files...

set CFLAGS=/c /O2 /MT /utf-8 /DNOMINMAX /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS
set INCLUDES=/I. /Ivendor /Isrc /Isrc\postgres\include /Isrc\include /Isrc\postgres\include\port\win32 /Isrc\postgres\include\port\win32_msvc

set PG_SRC=
for %%f in (src\postgres\*.c) do call set PG_SRC=%%PG_SRC%% %%f

set MAIN_SRC=src\pg_query.c src\pg_query_parse.c src\pg_query_scan.c src\pg_query_normalize.c src\pg_query_fingerprint.c src\pg_query_split.c src\pg_query_parse_plpgsql.c src\pg_query_deparse.c src\pg_query_outfuncs_json.c src\pg_query_outfuncs_protobuf.c src\pg_query_readfuncs_protobuf.c src\pg_query_is_utility_stmt.c src\pg_query_summary.c src\pg_query_summary_statement_type.c src\pg_query_summary_truncate.c src\pg_query_raw_tree_walker_supports.c

set VENDOR_SRC=vendor\protobuf-c\protobuf-c.c vendor\xxhash\xxhash.c

set PB_SRC=protobuf\pg_query.pb-c.c

cl %CFLAGS% %INCLUDES% /Fo%OBJ_DIR%\\ %MAIN_SRC% %PG_SRC% %VENDOR_SRC% %PB_SRC%
if %errorlevel% neq 0 (
    echo [ERROR] Compile failed!
    exit /b 1
)

echo [2/3] Creating static library %LIB_NAME%.lib ...
lib /OUT:%OUT_DIR%\%LIB_NAME%.lib %OBJ_DIR%\*.obj
if %errorlevel% neq 0 (
    echo [ERROR] Failed to create static library!
    exit /b 1
)

echo [3/3] Copying headers...
copy /y pg_query.h %OUT_DIR%\ >nul
copy /y postgres_deparse.h %OUT_DIR%\ >nul

for %%f in (%OUT_DIR%\%LIB_NAME%.lib) do echo.
echo ============================================
echo  Build SUCCESS!
echo  Library: %%~ff
echo  Size: %%~zf bytes
echo ============================================

endlocal