# Technical Findings - Kamen Rider: Battride War (BLJS10219)

## Game Identity & Metadata
- **Title**: Kamen Rider: Battride War - Premium TV Sound Edition (仮面ライダー バトライド・ウォー プレミアムTVサウンドエディション)
- **Title ID**: BLJS10219 (Save Prefix: `BLJS10220`, Game Data: `BLJS10219DATA`)
- **Region**: Japan (NTSC-J)
- **Developer / Engine**: Eighting Co., Ltd. (Proprietary "el" engine: `elFileManager`, `elResourceManager`, `elStreamManager`, `runTaskMain`)
- **PS3 SDK Version**: 0x00430001 (SDK 4.30)
- **Target Executable**: Update v1.02 (`elf/EBOOT_102.ELF`, 7.371.896 bytes)

## Binary Architecture Details (v1.02)
- **ELF Type / Machine**: `ET_EXEC (0x0002)`, `EM_PPC64 (0x0015)`
- **ELF Endian / ABI**: 64-bit Big-Endian, `OSABI = 0x66 (CELL_LV2)`
- **Entry OPD (`e_entry`)**: `0x006D4BE0`
- **Entry Code Address**: `0x00010230`
- **Primary TOC (`r2`)**: `0x006F38D8` (Single TOC across entire binary)
- **Program Headers (`PT_LOAD`)**:
  - `PT_LOAD[0]`: `vaddr = 0x00010000`, `filesz = 0x00691D68` (R-X, Code + .rodata + .spu_image + PT_PROC_PARAM)
  - `PT_LOAD[1]`: `vaddr = 0x006B0000`, `filesz = 0x00057C78`, `memsz = 0x0015C468` (RW-, Data + .opd + .toc + .bss)
- **Code End Boundary**: `0x00622000`
  - `.text` (.init + main code + .fini): `0x00010200` - `0x0061F910`
  - `.sceStub.text` (270 import trampolines): `0x0061F910` - `0x00621AB0`
  - `.rodata` starts at: `0x00621AD0`
  - Lifter flag `--code-end 0x00622000` prevents lifting `.rodata` and `.spu_image` as PPU instructions.
- **OPD Descriptors**: 11.601 descriptors (8.966 unique function targets) located at `0x006D4BD0` - `0x006EB658`.
- **Static Function Discovery**: 15.324 functions discovered by `find_functions.py`.
- **Embedded SPU Images**: 2 images extracted:
  1. `spu/spu_0000_at_0067B680.elf` (95.636 bytes)
  2. `spu/spu_0001_at_0069F280.elf` (10.828 bytes)

## Middleware & Subsystems
- **Video / FMV**: Sony `cellSail` (Sony Application Interface Layer, 32 imports). No Bink or CRI Sofdec.
- **Audio Output**: Sony `cellAudio` (11 imports) + `cellSail`. No FMOD or Wwise.
- **SPU Compute**: Sony `cellSpurs` (32 imports) + `cellSpursJq` (13 imports) + `cellFiber` (13 imports).
- **Graphics**: Sony `cellGcmSys` (24 imports) driving RSX directly.
- **Font Rendering**: Sony `cellFont` (18 imports) and `cellFontFT` (1 import) + Custom bitmap DDS font (`nativePS/font/FOT-NewRodinPro-DB_*.dds`).
- **Trophies & Network**: Sony `sceNpTrophy` (10 imports), `sceNp` (3 imports), `cellNetCtl` (1 import).
- **Custom BGM (Premium TV Sound Edition)**: `cellMusicUtility` (6 imports) & `cellSearchUtility` (8 imports).

## Runtime Initialization Findings (Fase 5 Verification Run)
- **Memory Allocator**: Alokasi pool virtual `0x60000000` - `0x68000000` dan guest heap `0x10000000` - `0x15500000` berjalan lancar dalam flat 3.5GB VM space.
- **Engine Worker Threads**:
  - TID 2: `[elResourceManager]updateThread` (entry `0x006E48D8`)
  - TID 3: `elFileManager::startWorkerThread` (entry `0x006E48D8`)
  - TID 4: `elStreamManager::startWorkerThread` (entry `0x006E48D8`)
  - TID 5: `updateMSThread` (entry `0x006E48D8`)
  - TID 6: `_SPU_printf_server` (entry `0x006EB6C8`)
  - TID 7: `fiberThreadFunc` (entry `0x006E48D8`)
- **SPURS & SPU Workloads**:
  - SPURS instance `0x12E7C700` terinisialisasi.
  - Taskset `0x007ACA80` dibuat dan mendelegasikan task 0 ke SPU image 1 (`spu_0000_at_0067B680`).
  - SPU thread berhasil di-spawn dan melakukan sinkronisasi signal event flag (`0x007AE400`) dengan PPU thread tanpa crash.
- **Audio & Video**:
  - `cellAudioPortOpen` membuka 8 channel audio buffer pada `bufEA = 0x58000000`.
  - `cellVideoOut` mengkonfigurasi resolusi 1280x720, format aspect ratio 16:9.
  - `cellGcmSys` menginisialisasi context GCM (`ioAddr = 0x15200000`), menetapkan 5 tile display buffer (ukuran 0x3A0000 each) dan Zcull.
- **File System (VFS)**:
  - Game memeriksa `/dev_bdvd/PS3_GAME/` dan `/dev_hdd0/game/BLJS10219DATA`.
  - Folder game telah ditata rapi di `game/disc/PS3_GAME/USRDIR` dan `game/hdd0/game/BLJS10219DATA/`.

## Fase 6 Findings & Critical Fixes
1. **Game Data Installation (cellFsReadWithOffset)**:
   - Game Data installer memerlukan syscall `cellFsReadWithOffset` (NID `0x0D5B4A14`) untuk membaca paket instalasi tanpa menggeser file pointer persisten.
   - Pemasangan 21.206 file (1.76 GB) ke `game/hdd0/game/BLJS10219DATA/` selesai 100% dan lolos verifikasi `cellGameDataCheck`.
2. **TaskManager Empty Queue Busy-Wait (`func_0029F1F0`)**:
   - `func_001A04C8` (di `loc_001A0520`) melakukan spin loop `while (func_0029F1F0(taskMgr) != 0);`.
   - Di dalam `func_0029F1F0`: antrean task berada di `this + 0x98` dengan `r_idx` (`+0x14`) dan `w_idx` (`+0x18`).
   - Ketika antrean kosong (`w_idx == 0`, `r_idx == 0`), implementasi original mengiterasi slot kosong, menaikkan `r_idx++`, dan mengembalikan selisih negatif `w_idx - r_idx = -1`. Caller menganggap nilai negatif sebagai "masih ada task" dan memanggil kembali `func_0029F1F0` tanpa henti.
   - **Solusi**: Dibuat `tools/patch_recomp.py` yang terintegrasi otomatis ke `tools/lift_ppu.bat`. Patch menambahkan guard `if (_w_idx <= _r_idx) { r3 = 0; return; }`, memungkinkan sequence post-load DLC/GameData bertransisi sukses ke scene berikutnya.
3. **SaveData Autoload (`cellSaveDataAutoLoad2` / NID `0x4DD03A4E`)**:
   - Ketika sistem memeriksa save data pertama kali pada hard disk kosong, game memanggil NID `0x4DD03A4E` (`cellSaveDataAutoLoad2`).
   - Kode game di `func_0048893C` memeriksa apakah return value sama dengan `0x8002B401` (`CELL_SAVEDATA_ERROR_NODATA`).
   - **Solusi**: Stubbed di `src/stubs.cpp` mengembalikan `0x8002B401`, memungkinkan engine membuka flow pembuatan save baru / melanjutkan ke Main Menu.
4. **RSX D3D12 Frame Clock Synchronization (`cellGcm_fifo_kick_wait`)**:
   - Engine game menggunakan ring buffer GCM 4MB (`0x00100000` - `0x00500000`) dan memicu event kick (`s_gcm_kick_ev`) saat thread game membutuhkan flush command buffer.
   - Penggantian `Sleep(4)` di runner `src/main.cpp` dengan `cellGcm_fifo_kick_wait(4)` menjaga ritme antara present thread dan CPU renderer secara real-time.
5. **RSX D3D12 Presentation Flickering & Frame Accumulation**:
   - `d3d12_clear` secara default memicu `render_frame()` dan swapchain `Present()` di setiap clear surface jika `RSX_ACCUM_FRAME` bernilai 0. Dalam game multi-pass dengan 10-30 clear per frame (depth, shadow, UI), ini menyebabkan layar berkedip-kedip hebat ("kedip2") karena menampilkan frame setengah jadi.
   - **Solusi**: Default `RSX_ACCUM_FRAME` diubah menjadi `1` di `rsx_d3d12_backend.c` dan diset di `src/main.cpp`. Seluruh draw kini terakumulasi hingga flip boundary dan dipresentasikan tepat satu kali per frame.
6. **D3D12 Offscreen Compositing vs Direct Backbuffer Draw**:
   - `rsx_d3d12_composite_from_offscreen(2)` menargetkan surface offscreen terakhir yang aktif. Ketika game melakukan draw langsung ke backbuffer (`rt_off == 0`, seperti pada resolve quad atau gameplay 3D), `composite_present` menimpa backbuffer dengan offscreen target perantara (menyebabkan layar solid slate/cyan).
   - **Solusi**: `composite_present` kini memeriksa apakah frame telah menggambar langsung ke backbuffer (`drew_onscreen`). Jika ya, backbuffer dipertahankan tanpa ditimpa fullscreen quad.
7. **Audio Pipeline & Sony libsurmixer Notification Queue**:
   - KRBW menggunakan Sony statically-linked `libsurmixer` (`_cellsurMixerMain`). Thread ini membuat event queue ber-key `0x8000CAFE02460300` dan menunggu event `CELL_AUDIO_EVENT_MIX` (0) dari `cellAudio`.
   - `cellAudioSetNotifyEventQueue` dipanggil sebelum thread mixer selesai menulis key ke RAM, sehingga mendaftarkan key 0 yang ditolak oleh `sys_event_find_queue_by_key`. Akibatnya thread mixer tidak pernah terbangun dan suara hening total.
   - **Solusi**: Ditambahkan `sys_event_find_surmixer_queue` di `sys_event.c` dan dihubungkan ke `audio_notify_event_queues` di `cellAudio.c`. `cellAudio` kini mendeteksi antrean `libsurmixer` dan rutin mengirimkan mix notification event setiap period (5.33 ms).
8. **Audio Deadlock & Spurious Wakeup di `sys_cond.c`**:
   - Thread `libsurmixer` (`_sys_MixerChStripMain`, `_sys_mixerSurBusReq`, `_cellsurMixerMain`) bergantung pada condition variable synchronization. Pada Windows, jika sinyal `sys_cond_signal` terjadi sesaat sebelum waiter masuk antrean, thread akan tidur permanen (deadlock) pada `sys_cond_wait` dengan `timeout == 0`.
   - **Solusi**: Ditambahkan spurious wakeup default 20ms pada Windows di `sys_cond.c` yang mengembalikan `CELL_OK` jika timeout memicu wakeup buatan. Ketiga thread mixer unblocked total dan aktif berjalan.
   - Ditambahkan juga dual-word write 32-bit dan 64-bit untuk `read_idx_addr` di `cellAudio.c`.
9. **D3D12 Full-Screen Blit & `SCREEN_AS_TEX` Blackscreen Root Cause**:
   - Game merender sequence grafis (Splash screen, Logo Bandai Namco, Dialog) ke render target offscreen `0x00AE0000`, kemudian melakukan full-screen quad draw (`op008`/`op010`) menggunakan pixel shader `fp=0x01221001` untuk me-resolve ke backbuffer `rt=0x00000000`.
   - `rsx_d3d12_backend.c` memiliki fitur `SCREEN_AS_TEX` yang default-nya aktif (`1`). Ketika tekstur yang di-sample berukuran 1280x720, cabang ini membajak binding dan mengikat `s_screen_copy` (kosong/hitam) alih-alih offscreen render target asli `s_d3d.off_rt[rt].res`. Akibatnya backbuffer selalu digambar hitam pekat (`mean=0.00`).
   - **Solusi**: Pengecekan `off_rt_find(dr->tex[_u].raw)` diprioritaskan sebelum pengecekan `s_screen_copy`, dan default `SCREEN_AS_TEX` dinonaktifkan (`0`). Frame backbuffer kini ter-blit sempurna dengan gambar asli (Splash screen `mean=36.86`, Bandai logo `mean=247.49`).
10. **Implementasi Stub NID Sony `cellSail`**:
    - Movie player Sony `cellSail` memanggil fungsi sound & player adapter saat stream video dibuka:
      - `0x7EB8D6B5u`: `cellSailSoundAdapterGetFrame`
      - `0xF25F197Du`: `cellSailSoundAdapterGetFormat`
      - `0x5F7C7A6Fu`: `cellSailPlayerSetParameter`
      - `0x752F8585u` & `0x1C9D5E5Au`: helper NIDs
    - Sebelumnya NID ini belum terdaftar sehingga memunculkan banjir log `[hle] unresolved NID`.
    - **Solusi**: Diimplementasikan stub di `ps3recomp/libs/codec/cellSail.c` dan didaftarkan di `recompiled/ppu_hle_nids.cpp`. Seluruh unresolved NID kini 0.
