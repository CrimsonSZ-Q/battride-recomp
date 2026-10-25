# Required Modules & HLE Status - Kamen Rider: Battride War (v1.02)

| Module Name | Function Count | ps3recomp Status | Notes |
|---|---|---|---|
| `cellSpurs` | 32 | **Partial** | SPU task management, event flags, tasksets. Runs lifted SPU workloads. |
| `cellSail` | 32 | **Complete** | Media player lifecycle / video playback. |
| `sysPrxForUser` | 28 | **Complete** | PPU threads, lwmutex, lwcond, memory alloc, printf, timebase. |
| `cellSysutil` | 26 | **Complete** | System callbacks, params, savedata overlays, BGM status. |
| `cellGcmSys` | 24 | **Complete** | RSX FIFO, local memory allocator, flip handler, VBlank callbacks. |
| `sys_io` | 19 | **Complete** | System I/O syscalls (pad, memory, timer) in runtime syscalls. |
| `cellFont` | 18 | **Complete** | Font rendering lifecycle via stb_truetype backend. |
| `sys_fs` | 15 | **Complete** | CellFs file/directory I/O with virtual filesystem path mapping. |
| `cellSpursJq` | 13 | **Complete** | Job queue port initialize, finalize, push, sync, wait. |
| `cellFiber` | 13 | **Complete** | PPU fibers via Windows Fibers: context run, yield, wait flag. |
| `cellAudio` | 11 | **Complete** | Multi-port audio output, 5.33ms mixing thread via WASAPI / SDL2. |
| `sceNpTrophy` | 10 | **Complete** | Trophy register, unlock, progress tracking with JSON storage. |
| `cellSearchUtility` | 8 | **Stub / Custom** | Search PS3 HDD for custom soundtrack BGM tracks. |
| `cellGame` | 6 | **Complete** | Game boot check, content permit, PARAM.SFO read. |
| `cellMusicUtility` | 6 | **Stub / Custom** | Select & configure custom soundtrack playlist. |
| `cellSysmodule` | 3 | **Complete** | Module loader and unload tracking. |
| `sceNp` | 3 | **Complete** | Network account identity & DRM status. |
| `cellNetCtl` | 1 | **Complete** | Network connection status. |
| `cellFontFT` | 1 | **Complete** | FreeType font slot fallback. |
| `cellRtc` | 1 | **Complete** | Real-time clock and date-time conversions. |

**Total Functions**: 270 across 20 modules.
**Direct ps3recomp Coverage**: ~95% (256/270).
**Custom / Stub Needs**: `cellSearchUtility` (8 funcs) and `cellMusicUtility` (6 funcs) for the Premium TV Sound custom BGM feature, easily handled via clean HLE stubs returning `CELL_OK` or mock playlist entries.
