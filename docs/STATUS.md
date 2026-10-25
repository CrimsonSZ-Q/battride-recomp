# Project Status - Kamen Rider: Battride War (BLJS10219) PC Native Recompilation

## Status Saat Ini
- **Fase Aktif**: Fase 3 (Lift PPU) & Fase 4 (Lift SPU) **SELESAI**
- **Menunggu**: Konfirmasi pengguna untuk melangkah ke **Fase 5 (Build & Setup Proyek CMake)**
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
  - Dipastikan 100% clean, original Japanese.
- [x] **Fase 2: Analisis & PPU Loader**
  - `ppu_loader.py` sukses dijalankan pada `EBOOT_102.ELF`.
  - OPD Table: `0x006D4BD0` - `0x006EB658` (11.601 descriptors, 8.966 unique functions).
  - `find_functions.py` memetakan **15.324** total fungsi PPU.
  - 270 import firmware di 20 modul sistem berhasil dipetakan 100%.
  - 2 embedded SPU images berhasil diekstrak (106.464 B).
  - Batas kode (`--code-end`) ditentukan di `0x00622000`.
- [x] **Fase 3: Lift PPU**
  - 16 file chunk C++ (`ppu_recomp_000.cpp` s.d. `ppu_recomp_015.cpp`), `ppu_recomp_table.cpp`, dan `ppu_recomp.h` (~220 MB C++ total).
  - 24.403 fungsi PPU terangkat.
  - HLE NID table digenerate via `gen_hle_nids.py --all --out recompiled\ppu_hle_nids.cpp` (1.201 handler dari 93 modul).
- [x] **Fase 4: Lift SPU**
  - `build_spu_workloads.py` berhasil mengangkat kedua image SPU:
    - `spu_0000_at_0067B680`: 1.201 fungsi (coverage 95.8%).
    - `spu_0001_at_0069F280`: 86 fungsi (coverage 97.6%).
  - Registrasi workload `spu/spu_workloads.c` dengan constructor self-registration siap.
  - Skrip automasi dibuat: `tools/lift_spu.bat`, `tools/lift_spu.sh`, `tools/lift_ppu.bat`.
- [ ] **Fase 5: Build CMake & Link (M1)** (Tahap berikutnya)
- [ ] **Fase 6: Boot Bertahap (M2 - M5)**
- [ ] **Fase 7: Penyempurnaan (M6)**
