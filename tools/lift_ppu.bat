@echo off
setlocal
cd /d "%~dp0.."

if not exist ".venv\Scripts\python.exe" (
    echo Python venv not found at .venv. Please create it first.
    exit /b 1
)

if not exist "elf\EBOOT_102.ELF" (
    echo elf\EBOOT_102.ELF not found!
    exit /b 1
)

echo Step 1: Running PPU Loader...
.venv\Scripts\python.exe ps3recomp\tools\ppu_loader.py elf\EBOOT_102.ELF -o out\

echo Step 2: Running Function Boundary Detector...
.venv\Scripts\python.exe ps3recomp\tools\find_functions.py elf\EBOOT_102.ELF ^
    --seed-json out\EBOOT_102.functions.json ^
    --output out\functions.json

echo Step 3: Lifting PPU code into 16 chunks...
.venv\Scripts\python.exe ps3recomp\tools\ppu_lifter.py elf\EBOOT_102.ELF ^
    --functions out\functions.json ^
    --hle-stubs out\EBOOT_102.imports.json ^
    --code-end 0x00622000 ^
    --chunks 16 ^
    -o recompiled\

echo Step 4: Generating HLE NID table...
.venv\Scripts\python.exe ps3recomp\tools\gen_hle_nids.py --all --out recompiled\ppu_hle_nids.cpp

echo Step 5: Applying Game Fixes & Patches...
.venv\Scripts\python.exe tools\patch_recomp.py

echo PPU lift complete.
