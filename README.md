# Kamen Rider: Battride War — PC Native Recompilation (`battride-recomp`)

An experimental native Windows PC port of **Kamen Rider: Battride War - Premium TV Sound Edition** (PS3, Japan, **`BLJS10219`**, Patch **`v1.02`**), built via static recompilation with **[ps3recomp](https://github.com/sp00nznet/ps3recomp)**, **Direct3D 12**, and **Vulkan 1.0**.

> **Legal Notice:** This repository contains **source code only**. No copyrighted game assets, encrypted/decrypted binaries (`EBOOT.BIN` / `.ELF`), PS3 firmware (`dev_flash`), or Sony decryption keys are included or distributed. You must supply your own legally obtained copy of `BLJS10219` and Update `v1.02`.

---

## Features

- **Dual Graphics Backends (Direct3D 12 & Vulkan 1.0)**
  - Batched, double-buffered **Direct3D 12** (default) and native **Vulkan 1.0** (HLSL → SPIR-V via `dxcompiler.dll`, no Vulkan SDK installation required).
  - Persistent **GPU Vertex Buffer Cache** + hardware index buffers + RSX split-batch merging.
  - RSX Vertex Texture (`TXL`) bone-palette skinning, dynamic fragment shader constant buffers (`b1`) for crisp 3D rendered cutscenes, and on-disk shader caching (`krbw_shader_cache.bin` / `krbw_vk_shader_cache.bin`).
  - **Post-Processing & Visual Enhancements (Direct3D 12):**
    - **Internal Resolution Scale** (`1x` 720p, `1.5x` 1080p, `2x` 1440p, `3x` 4K).
    - **AMD FSR 1.0** (`EASU` directional upscaling + `RCAS` contrast-adaptive sharpening with adjustable **FSR Sharpness** `0%–100%`).
    - **FXAA 3.11 Quality** anti-aliasing (live toggle).
    - **Anisotropic Filtering** up to **`16x`** (supported on both Direct3D 12 and Vulkan).
    - **Built-in GPU Optical-Flow Frame Generation 2×** (works on RTX 30-series and all D3D12 GPUs, live toggle).
    - **Graphics Device Selector** to choose a preferred GPU adapter (ideal for dual-GPU laptops).
- **Minimalist Translucent `F1` Settings Overlay**
  - Borderless *Battride War*-themed translucent overlay accessible anytime with **`F1`**.
  - **Display:** Windowed / Borderless Fullscreen, Window Size (`720p`–`1440p`), VSync, FPS Limit (`60 / 30 / Uncapped`), FPS Title Bar, Internal Resolution Scale (`1x`–`3x`), Anisotropic Filtering (`Auto`–`16x`), Anti-Aliasing (`FXAA 3.11`), AMD FSR 1.0 + Sharpness (`0%`–`100%`), GPU Frame Generation (`2x`), Shader Cache, Graphics Device Selector, and Renderer API (`Direct3D 12` / `Vulkan`).
  - **Controller:** Input Mode (`Auto`, `XInput`, `DualShock 4 / DualSense HID`, `Keyboard Only`), live active device indicator, and **24 customizable keyboard keybinds** persisted in `krbw_settings.ini`.
  - **Game:** One-click **Restart Game**, **Exit Game**, **Clear Shader Cache**, and live shader/pipeline status.
- **Native Audio & Video**
  - WASAPI audio output (`cellAudio`) and native PAMF movie/audio playback (`cellSail`, requires `ffmpeg` in `PATH`).
- **Simple 2-EXE Setup (`krbw_setup.exe` + `krbw.exe`)**
  - Built-in GUI installer with native **ISO 9660 / Joliet** and **PS3 Retail PKG (AES-128-CTR)** extraction—no external extractor tools required.

---

## Quick Start (Pre-built Release)

1. Download the latest `Windows-BattrideRecomp-*.zip` from the **[Releases](https://github.com/CrimsonSZ-Q/battride-recomp/releases)** page and extract it to a folder (e.g., `C:\Games\BattrideWar`).
2. Run **`krbw_setup.exe`**:
   - **Game Disc:** Select your decrypted PS3 Game **ISO** (`BLJS10219`) or extracted `PS3_GAME` folder.
   - **Update v1.02:** Select your **`BLJS10219` v1.02 `.pkg`** update file.
   - **Decrypted ELF:** Select your decrypted **`EBOOT_102.ELF`** (v1.02, decrypted via RPCS3 *Utilities → Decrypt PS3 Binaries*).
   - **PS3 `dev_flash` *(Optional)*:** Select your PS3 `dev_flash` folder for PS3 system fonts.
   - Click **Install**.
3. Run **`krbw.exe`** (or click **Launch Game**) to play!

---

## Shortcuts

| Shortcut | Action |
| :--- | :--- |
| **`F1`** | Open / Close Settings Overlay |
| **`Alt + Enter`** | Toggle Borderless Fullscreen |

---

## Building from Source (Windows x64)

### Prerequisites
- **Visual Studio 2022 Build Tools** (C++ desktop workload / `vcvars64.bat`)
- **LLVM / `clang-cl`**, **CMake 3.20+**, and **Ninja**
- **Python 3.10+** (for PPU/SPU lifting scripts)
- *(For Vulkan SPIR-V support)* Official Microsoft [DirectXShaderCompiler](https://github.com/microsoft/DirectXShaderCompiler/releases) `dxcompiler.dll` & `dxil.dll` placed in `third_party/dxc/bin/x64/` (the Windows SDK inbox `dxcompiler.dll` does not include SPIR-V codegen).
- Your own decrypted `elf/EBOOT_102.ELF` (`BLJS10219` v1.02) and game disc/update files under `game/disc/` and `game/hdd0/`.

### Steps
```bat
:: 1. Lift PPU/SPU code from elf/EBOOT_102.ELF into recompiled/ and spu/
tools\lift_ppu.bat

:: 2. Configure and build build\krbw.exe + build\krbw_setup.exe
tools\build_win.bat all

:: 3. (Optional) Package a distributable Release ZIP in release\
tools\package_release.bat v0.2.0
```

See [docs/BUILDING.md](docs/BUILDING.md) and [docs/STATUS.md](docs/STATUS.md) for additional technical notes.

---

## Project Status

- **Experimental / Active Development**
- Intro movies, Title Screen, menus, save data, 3D rendered cutscenes, and Stage 1 gameplay are playable on both Direct3D 12 and Vulkan 1.0.
- Game text and voices remain in Japanese (original `BLJS10219` release).

---

## Credits & Acknowledgments

- **[ps3recomp](https://github.com/sp00nznet/ps3recomp)** — PS3 static recompilation framework and HLE runtime.
- **[DirectXShaderCompiler (DXC)](https://github.com/microsoft/DirectXShaderCompiler)** — HLSL to SPIR-V compiler for the native Vulkan 1.0 backend.
