# Project Status - Kamen Rider: Battride War (BLJS10219) PC Native Recompilation

## Status Saat Ini
- **Fase Aktif**: Fase 0 (Persiapan Lingkungan & Repositori) & Fase 1 (Siapkan Binary)
- **Target Executable**: Update Patch v1.02 (`JP0700-BLJS10219_00-PE01000000000000-A0102-V0100-PE.pkg`)
- **Toolkit**: `ps3recomp` (commit `a6d76c8`)

## Status Komponen
- [x] Toolchain dasar (Python 3.10 + .venv, CMake 4.4, Ninja 1.11, MSVC 2022 v14.39)
- [/] LLVM / clang-cl (proses instalasi via winget)
- [x] Submodule ps3recomp (commit `a6d76c8`)
- [x] `.gitignore` proteksi aset & artefak game
- [ ] Fase 1: Akuisisi & verifikasi `EBOOT.ELF` v1.02
- [ ] Fase 2: PPU Loader & NID import analysis
- [ ] Fase 3: PPU Static Lifter
- [ ] Fase 4: SPU Lifter
- [ ] Fase 5: CMake build & link executable pertama
- [ ] Fase 6: Boot bertahap (Main -> RSX -> Input -> Audio -> Video -> In-game)

## Blocker / Isu
- Menunggu selesainya instalasi LLVM untuk compiler `clang-cl`.
