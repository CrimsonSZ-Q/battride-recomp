@echo off
setlocal enabledelayedexpansion

cd /d "%~dp0\.."

set "VCVARS="
if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
)

if "%VCVARS%"=="" (
    echo [ERROR] Could not find vcvars64.bat for Visual Studio 2022.
    exit /b 1
)

echo [env] Setting up MSVC environment: %VCVARS%
call "%VCVARS%" >nul

set "CLANG_CL=D:/LLVM/LLVM/bin/clang-cl.exe"
if not exist "%CLANG_CL%" (
    echo [ERROR] clang-cl not found at %CLANG_CL%!
    exit /b 1
)

set "ACTION=%1"
if "%ACTION%"=="" set "ACTION=all"

if "%ACTION%"=="clean" (
    echo [clean] Removing build directory...
    if exist build rmdir /s /q build
    echo [clean] Done.
    exit /b 0
)

if "%ACTION%"=="configure" goto do_configure
if "%ACTION%"=="build" goto do_build
if "%ACTION%"=="all" (
    if not exist "build\build.ninja" goto do_configure
    goto do_build
)

:do_configure
echo [cmake] Configuring project with clang-cl and Ninja...
cmake -B build -G Ninja ^
    -DCMAKE_C_COMPILER="%CLANG_CL%" ^
    -DCMAKE_CXX_COMPILER="%CLANG_CL%" ^
    -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
    echo [ERROR] CMake configuration failed.
    exit /b 1
)
if "%ACTION%"=="configure" exit /b 0

:do_build
python tools\patch_fixes.py
echo [build] Building krbw.exe and krbw_setup.exe with Ninja (-j 4 for memory safety)...
cmake --build build --target krbw krbw_setup -- -j 4
if errorlevel 1 (
    echo [ERROR] Build failed.
    exit /b 1
)
echo [build] SUCCESS: build\krbw.exe built successfully.
exit /b 0
