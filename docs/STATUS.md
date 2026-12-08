# Project Status - Kamen Rider: Battride War (BLJS10219) PC Native Recompilation

## Status Saat Ini
- **Fase Aktif**: Fase 6 (Boot Bertahap) & Fase 7 (Penyempurnaan Audio/Visual) **MILESTONE 2 & TAHAP LANJUTAN M3 TERCAPAI**
- **Target Executable**: Update Patch v1.02 (`EBOOT_102.ELF`) terdekripsi resmi dari Sony PKG
- **Binary Hasil Build**: `build/krbw.exe` (~100 MB)
- **Toolkit**: `ps3recomp` (commit `a6d76c8`)

## Status Milestone
- [x] **Fase 0: Persiapan Lingkungan & Repositori**
- [x] **Fase 1: Siapkan Binary**
- [x] **Fase 2: Analisis & PPU Loader**
- [x] **Fase 3: Lift PPU**
- [x] **Fase 4: Lift SPU**
- [x] **Fase 5: Build CMake & Link (Milestone 1 TERCAPAI)**
- [x] **Fase 6: Boot Bertahap (M2 & Sebagian Besar M3/M5 TERCAPAI)**
  - [x] **Stage 1 (Boot main game)**: CRT, TLS, engine threads (`elResourceManager`, `elFileManager`, `elStreamManager`, `updateMSThread`) aktif.
  - [x] **Stage 2 (RSX / D3D12 render - Milestone 2)**: Window D3D12 1280x720 tampil, Render-to-texture offscreen RT 0, 1, 2, 3 aktif, shader pipeline fragment/vertex terkompilasi, ribuan draw arrays dieksekusi secara real-time.
  - [x] **Stage 3 (Input Pad)**: `cellPad` terinisialisasi 4 port dengan dukungan XInput controller, `PAD_SCRIPT`, dan keyboard fallback (`Arrows`, `Enter=Start`, `Tab=Select`, `Z=Cross`, `X=Circle`, `A=Square`, `S=Triangle`).
  - [x] **Stage 4 (Audio Output)**: `cellAudio` aktif dengan mixing thread di port 0 & port 1 (8 channel, 8 block). Spurious wakeup 20ms di `sys_cond.c` dan dual-word `read_idx_addr` di `cellAudio.c` berhasil membuka deadlock Sony `libsurmixer` (`_cellsurMixerMain` / `_sys_MixerChStripMain` / `_sys_mixerSurBusReq`).
  - [x] **Stage 5 (Video Cutscenes)**: Modul `cellPamf` & `cellSail` aktif. NID stub `cellSailSoundAdapterGetFrame`, `cellSailSoundAdapterGetFormat`, dan `cellSailPlayerSetParameter` telah diimplementasikan (unresolved NID = 0).
  - [x] **Stage 6 (Instalasi Game Data & Verifikasi Konten)**: 21.206 file Game Data (1.76 GB) terpasang di `game/hdd0/game/BLJS10219DATA/`, trophy context aktif, DLC check lulus, dan save data auto-load (`BLJS102200000`) berhasil dimuat.
  - [x] **Stage 7 (Pemuatan Aset Menu Utama)**: Seluruh package menu (`MainMenu.fpk`, `BriefingMenu.fpk`, `CharacterSelect2.fpk`, `ChronicleMenu.fpk`, `TitleBG_CO.dds`) berhasil dimuat ke memori.
  - [x] **Stage 8 (Eliminasi Total Blackscreen & Artefak Kedip 60 Hz)**:
    - **Akar Masalah Blackscreen**: `SCREEN_AS_TEX` sebelumnya membajak tekstur berukuran layar (1280x720) dan mengikat `s_screen_copy` (kosong/hitam) alih-alih offscreen render target asli (`0x00AE0000`). Akibatnya, full-screen resolve pass (`op008`/`op010`) selalu menggambar hitam ke backbuffer.
    - **Solusi**: Memprioritaskan `off_rt_find(dr->tex[_u].raw)` sebelum pengecekan `s_screen_copy`, dan menonaktifkan default `SCREEN_AS_TEX`. Backbuffer kini menampilkan splash screen (`mean=36.86`) dan logo Bandai Namco (`mean=247.49`) secara jernih dan konsisten.
    - **Eliminasi Kedip (Flickering)**: Menghapus panggilan ganda presentasi dan menghapus `rsx_d3d12_composite_from_offscreen(2)` yang sebelumnya menimpa frame backbuffer dengan render target intermediate secara bergantian tiap 16ms (terbukti dengan 5 frame berturut-turut pixel diff = 0.0000).
- [ ] **Fase 7: Penyempurnaan (M6)**
