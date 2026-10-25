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
- **Font Rendering**: Sony `cellFont` (18 imports) and `cellFontFT` (1 import).
- **Trophies & Network**: Sony `sceNpTrophy` (10 imports), `sceNp` (3 imports), `cellNetCtl` (1 import).
- **Custom BGM (Premium TV Sound Edition)**: `cellMusicUtility` (6 imports) & `cellSearchUtility` (8 imports).
