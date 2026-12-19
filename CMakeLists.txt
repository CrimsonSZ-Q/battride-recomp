cmake_minimum_required(VERSION 3.20)
project(krbw
    VERSION 1.0.2
    LANGUAGES C CXX
    DESCRIPTION "Kamen Rider: Battride War (PS3) PC Native Recompilation"
)

# ---------------------------------------------------------------------------
# Standards
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------------------
# Directories
# ---------------------------------------------------------------------------
set(PS3RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ps3recomp" CACHE PATH "ps3recomp SDK directory")
set(RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/recompiled" CACHE PATH "Lifted PPU code directory")
set(SPU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/spu" CACHE PATH "Lifted SPU code directory")

get_filename_component(PS3RECOMP_DIR "${PS3RECOMP_DIR}" ABSOLUTE)
get_filename_component(RECOMP_DIR "${RECOMP_DIR}" ABSOLUTE)
get_filename_component(SPU_DIR "${SPU_DIR}" ABSOLUTE)

message(STATUS "ps3recomp SDK:   ${PS3RECOMP_DIR}")
message(STATUS "Lifted PPU:      ${RECOMP_DIR}")
message(STATUS "Lifted SPU:      ${SPU_DIR}")

if(NOT EXISTS "${RECOMP_DIR}/ppu_recomp.h")
    message(FATAL_ERROR "No ppu_recomp.h in ${RECOMP_DIR}. Run tools/lift_ppu.bat first.")
endif()

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS
    "${RECOMP_DIR}/ppu_recomp_*.cpp"
)
if(NOT RECOMP_SOURCES)
    message(FATAL_ERROR "No ppu_recomp_*.cpp files found in ${RECOMP_DIR}!")
endif()
list(LENGTH RECOMP_SOURCES RECOMP_COUNT)
message(STATUS "Lifted PPU TUs:  ${RECOMP_COUNT} file(s)")

# HLE NID table
set(HLE_NID_TABLE "${RECOMP_DIR}/ppu_hle_nids.cpp")
if(NOT EXISTS "${HLE_NID_TABLE}")
    message(FATAL_ERROR "No ppu_hle_nids.cpp in ${RECOMP_DIR}. Run gen_hle_nids.py first.")
endif()

# SPU sources
file(GLOB SPU_LIFTED CONFIGURE_DEPENDS "${SPU_DIR}/*/spu_recomp.c")
set(SPU_SOURCES ${SPU_LIFTED})
if(EXISTS "${SPU_DIR}/spu_workloads.c")
    list(APPEND SPU_SOURCES "${SPU_DIR}/spu_workloads.c")
endif()
if(EXISTS "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
    list(APPEND SPU_SOURCES "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
endif()
list(LENGTH SPU_SOURCES SPU_COUNT)
message(STATUS "Lifted SPU TUs:  ${SPU_COUNT} file(s)")

# ---------------------------------------------------------------------------
# ps3recomp runtime library
# ---------------------------------------------------------------------------
add_subdirectory("${PS3RECOMP_DIR}" "${CMAKE_BINARY_DIR}/ps3recomp_sdk" EXCLUDE_FROM_ALL)

# PPU boot scaffold (compiled per-game against ppu_recomp.h)
set(PS3RECOMP_SCAFFOLD
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
)

# ---------------------------------------------------------------------------
# Executable target
# ---------------------------------------------------------------------------
add_executable(${PROJECT_NAME}
    src/main.cpp
    src/stubs.cpp
    src/sail_video.cpp
    src/dxc_spirv.cpp
    src/rsx_vulkan_win32.c
    src/krbw_mods.cpp
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
    ${RECOMP_SOURCES}
    ${SPU_SOURCES}
)

set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

target_include_directories(${PROJECT_NAME} PRIVATE
    "${RECOMP_DIR}"
    "${PS3RECOMP_DIR}/include"
    "${PS3RECOMP_DIR}/runtime/ppu"
    "${PS3RECOMP_DIR}/runtime/spu"
    "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls"
    "${PS3RECOMP_DIR}/runtime/platform"
    "${PS3RECOMP_DIR}/libs/video"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

# SPU-specific compilation settings
if(SPU_SOURCES)
    set_source_files_properties(${SPU_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT
    )
    if(NOT MSVC OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2;-mavx2;-mfma")
    endif()
endif()

# Recompiled PPU chunk flags (/bigobj, -w, AVX2+FMA for hardware fmaf/fma/round)
if(MSVC)
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "/w;/bigobj;/arch:AVX2"
    )
else()
    set_source_files_properties(${RECOMP_SOURCES} PROPERTIES
        COMPILE_OPTIONS "-w;-ffp-contract=off;-mavx2;-mfma"
    )
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-strict-aliasing
        -fwrapv
    )
    if(MSVC)
        target_compile_definitions(${PROJECT_NAME} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
elseif(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W3 /wd4100 /wd4244 /wd4267
        /Zc:__cplusplus
        /experimental:c11atomics
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE
    ps3recomp_runtime
)

if(WIN32)
    target_include_directories(ps3recomp_runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(${PROJECT_NAME} PRIVATE
        dbghelp
        user32
        gdi32
        winmm
        d3d12
        dxgi
        d3dcompiler
        comdlg32
        shell32
        bcrypt
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dxc/bin/x64/dxcompiler.dll")
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dxc/bin/x64/dxcompiler.dll"
                "$<TARGET_FILE_DIR:${PROJECT_NAME}>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dxc/bin/x64/dxil.dll"
                "$<TARGET_FILE_DIR:${PROJECT_NAME}>/dxil.dll"
        )
    endif()

    # Standalone GUI setup installer (ISO + PKG Update v1.02 + ELF + dev_flash)
    add_executable(krbw_setup WIN32
        src/krbw_setup.cpp
    )
    target_link_libraries(krbw_setup PRIVATE
        user32 gdi32 comctl32 comdlg32 shell32 ole32 bcrypt
    )
endif()
