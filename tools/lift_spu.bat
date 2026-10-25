@echo off
setlocal
cd /d "%~dp0.."

if not exist ".venv\Scripts\python.exe" (
    echo Python venv not found at .venv. Please create it first.
    exit /b 1
)

echo Lifting SPU images for Kamen Rider: Battride War...
.venv\Scripts\python.exe ps3recomp\tools\build_spu_workloads.py ^
    --images spu\images ^
    --lifted spu ^
    --out spu\spu_workloads.c ^
    --register-fn krbw_spu_register_all ^
    --constructor ^
    --title krbw %*

if %ERRORLEVEL% neq 0 (
    echo Failed to lift SPU workloads!
    exit /b 1
)

echo SPU lift complete.
