# Building Instructions - Kamen Rider: Battride War PC Port

## Prasyarat Lingkungan (Windows)
1. **Visual Studio 2022** (Build Tools / Community / Pro / Enterprise) dengan C++ workload & Windows SDK.
2. **LLVM Clang-cl** (versi 16+ atau 23+), contoh: `D:\LLVM\LLVM\bin\clang-cl.exe`.
3. **CMake** 3.20+ dan **Ninja** (pastikan ada di PATH).
4. **Python** 3.10+ dengan virtual environment (`battride-recomp/.venv`) dan dependensi terpasang:
   ```cmd
   pip install capstone pycryptodome construct tabulate tomli tqdm
   ```

## Langkah Build Cepat (Automatis)
Jalankan skrip pembantu yang telah disediakan:
```cmd
tools\build_win.bat
```
Atau langkah manualnya:
```cmd
tools\build_win.bat configure
tools\build_win.bat build
```
Skrip ini secara otomatis:
- Mendeteksi instalasi Visual Studio 2022 dan mengaktifkan `vcvars64.bat`.
- Menggunakan `D:\LLVM\LLVM\bin\clang-cl.exe` sebagai compiler C dan C++.
- Menggunakan generator Ninja dengan alokasi `-j 4` untuk menjaga stabilitas RAM selama kompilasi file C++ besar.
- Menghasilkan binary executable `build\krbw.exe`.

## Langkah Re-lift (Bila Binary Diperbarui)
1. **Lift PPU**:
   ```cmd
   tools\lift_ppu.bat
   ```
   Menghasilkan `recompiled\ppu_recomp_000.cpp` - `015.cpp`, `ppu_recomp_table.cpp`, `ppu_recomp.h`, dan `ppu_hle_nids.cpp`.

2. **Lift SPU**:
   ```cmd
   tools\lift_spu.bat
   ```
   Menghasilkan lifted C untuk `spu_0000_at_0067B680` dan `spu_0001_at_0069F280`, serta `spu\spu_workloads.c`.

## Menjalankan Game
Dari direktori `battride-recomp`:
```cmd
build\krbw.exe elf\EBOOT_102.ELF
```
