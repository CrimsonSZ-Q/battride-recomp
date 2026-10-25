# Project Status - Kamen Rider: Battride War (BLJS10219) PC Native Recompilation

## Status Saat Ini
- **Fase Aktif**: Fase 3 (Lift PPU) **SELESAI**
- **Menunggu**: Konfirmasi pengguna untuk melangkah ke **Fase 4 (Lift SPU)**
- **Target Executable**: Update Patch v1.02 (`EBOOT_102.ELF`) terdekripsi resmi dari Sony PKG
- **Toolkit**: `ps3recomp` (commit `a6d76c8`)

## Status Milestone
- [x] **Fase 0: Persiapan Lingkungan & Repositori**
  - Toolchain: Python 3.10 (.venv aktif dengan capstone, pycryptodome, construct, dll.), CMake 4.4, Ninja 1.11, MSVC 2022 (v14.39), LLVM clang-cl 23.1.4 di `D:\LLVM\LLVM\bin`.
  - Submodule `ps3recomp` di commit `a6d76c8`.
  - `.gitignore` terkonfigurasi.
- [x] **Fase 1: Siapkan Binary**
  - Base disc v1.00 didekripsi dari clean ISO -> `elf/EBOOT_100.ELF` (7.304.216 B).
  - Update v1.02 diekstrak dari official PKG -> didekripsi -> `elf/EBOOT_102.ELF` (7.371.896 B).
  - Dipastikan 100% clean, original Japanese (tidak terkontaminasi modifikasi patch bahasa Inggris).
- [x] **Fase 2: Analisis & PPU Loader**
  - `ppu_loader.py` sukses dijalankan pada `EBOOT_102.ELF`.
  - OPD Table: `0x006D4BD0` - `0x006EB658` (11.601 descriptors, 8.966 unique functions).
  - `find_functions.py` memetakan **15.324** total fungsi PPU.
  - 270 import firmware di 20 modul sistem berhasil dipetakan 100%.
  - 2 embedded SPU images berhasil diekstrak (106.464 B).
  - Batas kode (`--code-end`) ditentukan di `0x00622000`.
- [x] **Fase 3: Lift PPU**
  - `ppu_lifter.py` dijalankan dengan flag:
    `--functions out\functions.json --hle-stubs out\EBOOT_102.imports.json --code-end 0x00622000 --chunks 16 -o recompiled\`
  - Hasil: 16 file chunk C++ (`ppu_recomp_000.cpp` s.d. `ppu_recomp_015.cpp`), `ppu_recomp_table.cpp`, dan `ppu_recomp.h` (~220 MB C++ total).
  - 24.403 fungsi PPU terangkat (termasuk tail-entry wrappers dan jump table handling).
  - HLE NID table digenerate via `gen_hle_nids.py --all --out recompiled\ppu_hle_nids.cpp` (1.201 handler dari 93 modul).
- [ ] **Fase 4: Lift SPU** (Tahap berikutnya)
- [ ] **Fase 5: Build CMake & Link (M1)**
- [ ] **Fase 6: Boot Bertahap (M2 - M5)**
- [ ] **Fase 7: Penyempurnaan (M6)**
