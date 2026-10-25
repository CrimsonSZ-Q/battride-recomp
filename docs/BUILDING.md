# Building Instructions - Kamen Rider: Battride War PC Port

## Prasyarat
- Windows 10/11 64-bit
- Visual Studio 2022 (MSVC v14.3+) atau Build Tools dengan Windows SDK
- LLVM / clang-cl
- CMake 3.20+
- Ninja
- Python 3.10+ dengan virtual environment (`.venv`)

## Alur Build
1. **Setup Environment**:
   ```cmd
   call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
   .venv\Scripts\activate
   ```
2. **PPU Loader & Lift**:
   *(Detail perintah akan difinalisasi pada Fase 2 & 3)*
3. **SPU Lift**:
   *(Detail perintah akan difinalisasi pada Fase 4)*
4. **Compile & Link**:
   ```cmd
   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl
   cmake --build build
   ```
