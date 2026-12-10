@echo off
setlocal enabledelayedexpansion

set "VER=v0.1.0"
if not "%~1"=="" set "VER=%~1"

set "ROOT=%~dp0.."
pushd "%ROOT%"

echo [release] Building krbw.exe and krbw_setup.exe...
call tools\build_win.bat build
if errorlevel 1 (
    echo [ERROR] Build failed.
    popd
    exit /b 1
)

set "STAGE=%ROOT%\release\Windows-BattrideRecomp"
set "ZIP=%ROOT%\release\Windows-BattrideRecomp-%VER%.zip"

if exist "%STAGE%" rmdir /s /q "%STAGE%"
if exist "%ZIP%" del /f /q "%ZIP%"
mkdir "%STAGE%\licenses"

echo [release] Copying runtime binaries...
copy /y "build\krbw.exe"       "%STAGE%\krbw.exe"       >nul
copy /y "build\krbw_setup.exe" "%STAGE%\krbw_setup.exe" >nul
if exist "build\dxcompiler.dll" copy /y "build\dxcompiler.dll" "%STAGE%\dxcompiler.dll" >nul
if exist "build\dxil.dll"       copy /y "build\dxil.dll"       "%STAGE%\dxil.dll"       >nul

if exist "ps3recomp\LICENSE"                copy /y "ps3recomp\LICENSE"                "%STAGE%\licenses\PS3RECOMP-LICENSE.txt" >nul
if exist "third_party\dxc\LICENSE-MS.txt"   copy /y "third_party\dxc\LICENSE-MS.txt"   "%STAGE%\licenses\DXC-LICENSE-MS.txt"    >nul
if exist "third_party\dxc\LICENSE-LLVM.txt" copy /y "third_party\dxc\LICENSE-LLVM.txt" "%STAGE%\licenses\DXC-LICENSE-LLVM.txt"  >nul

(
echo ====================================================================
echo   Kamen Rider: Battride War - Premium TV Sound Edition ^(PC Port^)
echo   Release %VER% ^(Windows x64 - Direct3D 12 ^& Vulkan 1.0^)
echo ====================================================================
echo.
echo [HOW TO INSTALL]
echo   1. Extract this entire ZIP into a folder ^(e.g. C:\Games\BattrideWar^).
echo   2. Run krbw_setup.exe:
echo      - Select your decrypted PS3 Game ISO ^(BLJS10219^) or PS3_GAME folder.
echo      - Select your PS3 Update v1.02 .pkg ^(BLJS10219^).
echo      - Select your decrypted v1.02 EBOOT_102.ELF ^(decrypted via RPCS3^).
echo      - ^(Optional^) Select your PS3 dev_flash folder for PS3 system fonts.
echo      - Click "Install".
echo   3. Run krbw.exe to play!
echo.
echo [CONTROLS ^& SETTINGS]
echo   - Press F1 in-game to open the Settings overlay:
echo     * Switch Renderer API ^(Direct3D 12 / Vulkan 1.0^)
echo     * Toggle Shader Cache, VSync, Borderless Fullscreen, Resolution, FPS Limit
echo     * Configure XInput ^(Xbox^), DualShock 4 / DualSense ^(USB/BT^), or custom Keyboard binds
echo     * Restart Game or Exit Game directly from the Game tab
echo   - Press Alt+Enter anytime to toggle Borderless Fullscreen.
echo.
echo [LEGAL]
echo   No copyrighted game assets are included in this release.
echo   You must provide your own legal copy of BLJS10219 + Update v1.02.
) > "%STAGE%\README.txt"

echo [release] Creating %ZIP%...
pushd "%ROOT%\release"
tar -a -c -f "Windows-BattrideRecomp-%VER%.zip" "Windows-BattrideRecomp"
set "TAR_RC=%ERRORLEVEL%"
popd
if not "%TAR_RC%"=="0" (
    echo [ERROR] Failed to create release ZIP.
    popd
    exit /b 1
)

echo.
echo [release] SUCCESS! Upload this file to GitHub Releases:
echo           %ZIP%
popd
exit /b 0
