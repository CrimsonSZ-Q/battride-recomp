/*
 * Kamen Rider: Battride War - Premium TV Sound Edition (BLJS10219)
 * PC Native Static Recompilation Runner
 * Architecture based on ps3recomp framework and dod3-recomp.
 */

#include "ppu_recomp.h"
#include "win32_compat.h"
#include "rsx_vulkan_win32.h"
#include "krbw_mods.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#endif

extern "C" {
uint32_t ppu_load_elf(const char* path);
void     ppu_recomp_register(void);
void     ppu_hle_init(void);
void     ppu_sysprx_register(void);
void     ppu_fs_register(void);
void     lv2_init_syscalls(void);
int      ppu_run(uint32_t entry_opd, uint32_t stack_top);

void     ps3_load_prx_modules(void);
void     cellGame_init_from_paramsfo(const char* sfo_path);

extern const char* ppu_vfs_root;

extern int     g_sys_process_exit_called;
extern int32_t g_sys_process_exit_code;

uint8_t* vm_base = nullptr;
extern uint32_t ppu_vm_size;

typedef void (*ps3_guest_caller_fn)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern ps3_guest_caller_fn g_ps3_guest_caller;
uint64_t ppu_guest_call(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t);

/* RSX & GCM Entry Points */
void     cellGcmTickVBlank(void);
void     cellGcmTickFlip(void);
int      cellGcm_take_flip_pending(void);
void     cellGcm_rsx_process_fifo(void);
void     cellGcm_fifo_kick_wait(unsigned ms);
unsigned cellGcm_flip_request_count(void);

int      rsx_d3d12_backend_init(uint32_t w, uint32_t h, const char* title);
void     rsx_d3d12_backend_present(void);
void     rsx_d3d12_composite_from_offscreen(uint32_t raw_off);
int      rsx_d3d12_backend_pump_messages(void);
int      rsx_d3d12_get_fps_limit(void);
}

#define VM_SIZE       0x100010000ull   /* Full 4GB 32-bit guest space + 64KB guard */
#define STACK_TOP     0x0FF00000u      /* Canonical PS3 main-thread stack top */
#define WINDOW_WIDTH  1280
#define WINDOW_HEIGHT 720

extern "C" void sys_ppu_thread_dump_active(void);
extern "C" ppu_context* volatile g_ppu_main_ctx;

static volatile LONG g_frames_presented = 0;
static volatile LONG g_frame_clock_stop = 0;
static int           g_use_vulkan       = 0;

static void present_guest_frame(void)
{
    if (g_use_vulkan) {
        rsx_vulkan_win32_present();
    } else {
        rsx_d3d12_backend_present();
    }
    InterlockedIncrement(&g_frames_presented);
}

static DWORD WINAPI frame_clock(LPVOID)
{
    const char* title = "Kamen Rider: Battride War (PC Native Recomp)";
    int rsx_ok = 0;
    if (rsx_vulkan_win32_is_selected_in_config()) {
        if (rsx_vulkan_win32_init(WINDOW_WIDTH, WINDOW_HEIGHT, title) == 0) {
            g_use_vulkan = 1;
            rsx_ok = 1;
            fprintf(stderr, "[rsx] Vulkan 1.0 backend init SUCCESS -- Window Active (1280x720)\n");
        } else {
            fprintf(stderr, "[rsx] Vulkan init failed, falling back to D3D12\n");
            g_use_vulkan = 0;
        }
    }
    if (!rsx_ok) {
        rsx_ok = (rsx_d3d12_backend_init(WINDOW_WIDTH, WINDOW_HEIGHT, title) == 0);
        fprintf(stderr, "[rsx] D3D12 backend init %s (1280x720)\n",
                rsx_ok ? "SUCCESS -- Window Active" : "FAILED");
    }

    unsigned  last_flip = 0;
    LARGE_INTEGER qpc_freq = {0}, qpc_now = {0};
    QueryPerformanceFrequency(&qpc_freq);
    QueryPerformanceCounter(&qpc_now);
    double ticks_per_frame = (double)qpc_freq.QuadPart / 60.0;
    double next_tick_qpc   = (double)qpc_now.QuadPart;
    static ULONGLONG s_last_dump = 0;
    const int scene_dbg = (getenv("KRBW_SCENE_DBG") != NULL);

    while (!InterlockedCompareExchange(&g_frame_clock_stop, 0, 0)) {
        cellGcm_fifo_kick_wait(2);
        QueryPerformanceCounter(&qpc_now);
        double now_qpc = (double)qpc_now.QuadPart;

        if (scene_dbg) {
            ULONGLONG now = GetTickCount64();
            if (now - s_last_dump >= 3000) {
                s_last_dump = now;
                auto read32 = [](uint32_t ea) -> uint32_t {
                    if (!vm_base) return 0;
                    uint8_t* p = vm_base + ea;
                    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
                };
                if (g_ppu_main_ctx) {
                    printf("[MAIN_THREAD] cia=0x%08X lr=0x%08X sp=0x%08X r3=0x%llX r4=0x%llX\n",
                           (uint32_t)g_ppu_main_ctx->cia,
                           (uint32_t)g_ppu_main_ctx->lr,
                           (uint32_t)g_ppu_main_ctx->gpr[1],
                           (unsigned long long)g_ppu_main_ctx->gpr[3],
                           (unsigned long long)g_ppu_main_ctx->gpr[4]);
                    uint32_t cur_sp = (uint32_t)g_ppu_main_ctx->gpr[1];
                    for (int depth = 0; depth < 8 && cur_sp > 0x10000 && cur_sp < 0x10000000; depth++) {
                        uint32_t next_sp = read32(cur_sp);
                        uint32_t ret_addr = next_sp ? read32(next_sp + 0x14) : 0;
                        if (!ret_addr) ret_addr = next_sp ? read32(next_sp + 0x10) : 0;
                        printf("    #%d sp=0x%08X ret=0x%08X\n", depth, cur_sp, ret_addr);
                        if (!next_sp || next_sp <= cur_sp || next_sp >= 0x10000000) break;
                        cur_sp = next_sp;
                    }
                }
                sys_ppu_thread_dump_active();
                if (vm_base) {
                    uint32_t sm = read32(0x735220);
                    printf("[SCENE_DBG] g_scene_manager (0x735220) = 0x%08X\n", sm);
                    if (sm && sm < 0xE0000000) {
                        for (int w = 0; w < 16; w++) {
                            printf("  sm+0x%02X: 0x%08X\n", w * 4, read32(sm + w * 4));
                        }
                        printf("  --- scene table at sm+0x400 ---\n");
                        for (int s = 0; s < 30; s++) {
                            uint32_t token = read32(sm + 0x400 + s * 4);
                            if (token) {
                                printf("  Scene %2d: token=0x%04X (%d)\n", s, token, token);
                            }
                        }
                        printf("  --- active scene instances ---\n");
                        for (int w = 1; w < 16; w++) {
                            uint32_t obj = read32(sm + w * 4);
                            if (obj && obj < 0xE0000000) {
                                uint32_t vt = read32(obj);
                                uint32_t opd0 = (vt && vt < 0xE0000000) ? read32(vt) : 0;
                                uint32_t fn0 = (opd0 && opd0 < 0xE0000000) ? read32(opd0) : 0;
                                printf("  slot %2d: obj=0x%08X vt=0x%08X opd0=0x%08X fn0=0x%08X\n", w, obj, vt, opd0, fn0);
                            }
                        }
                    }
                }
            }
        }

        if (rsx_ok) {
            static const int perf_main = (getenv("PERF") != NULL);
            static double acc_fifo = 0.0, acc_pres = 0.0, acc_wait = 0.0;
            static int acc_frames = 0;
            static LARGE_INTEGER t_prev = {0};
            LARGE_INTEGER t0, t1, t2;
            if (perf_main) {
                QueryPerformanceCounter(&t0);
                if (t_prev.QuadPart) acc_wait += (double)(t0.QuadPart - t_prev.QuadPart) * 1000.0 / (double)qpc_freq.QuadPart;
            }
            /* 1. Drain RSX commands up to the next FIFO flip marker FIRST,
             *    before ticking VBlank/Flip, so the guest cannot race ahead
             *    into Frame N+1 while Frame N is still being drained (fixes
             *    split-frame object flickering). */
            cellGcm_rsx_process_fifo();
            if (perf_main) {
                QueryPerformanceCounter(&t1);
                acc_fifo += (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)qpc_freq.QuadPart;
            }

            int pump_rc = g_use_vulkan ? rsx_vulkan_win32_pump_messages()
                                       : rsx_d3d12_backend_pump_messages();
            if (pump_rc != 0) {
                rsx_ok = 0; /* Window closed by user */
                break;
            }

            unsigned fc = cellGcm_flip_request_count();
            bool did_present = false;
            if (cellGcm_take_flip_pending()) {
                /* Release guest into Frame N+1 NOW so PPU/SPU runs in parallel
                 * while D3D12 executes present_guest_frame() for Frame N! */
                cellGcmTickVBlank();
                cellGcmTickFlip();
                present_guest_frame();
                last_flip = fc;
                did_present = true;
            } else if (last_flip == 0 && fc == 0) {
                present_guest_frame();
                did_present = true;
            }
            if (perf_main) {
                QueryPerformanceCounter(&t2);
                t_prev = t2;
                if (did_present) {
                    acc_pres += (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)qpc_freq.QuadPart;
                    if (++acc_frames >= 20) {
                        fprintf(stderr, "[PERF-MAIN] per-frame avg: fifo=%.1fms present=%.1fms guest_wait=%.1fms\n",
                                acc_fifo / acc_frames, acc_pres / acc_frames, acc_wait / acc_frames);
                        acc_fifo = acc_pres = acc_wait = 0.0;
                        acc_frames = 0;
                    }
                }
            }
        }

        /* 2. Tick vblank / flip timers AFTER presenting Frame N (honours FPS Limit) */
        int fps_cap = g_use_vulkan ? rsx_vulkan_win32_get_fps_limit() : rsx_d3d12_get_fps_limit();
        ticks_per_frame = (double)qpc_freq.QuadPart / (fps_cap > 0 ? (double)fps_cap : 60.0);
        int fired = 0;
        while (now_qpc >= next_tick_qpc && fired < 4) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            next_tick_qpc += ticks_per_frame;
            fired++;
        }
        if (fired >= 4 || (now_qpc - next_tick_qpc) > ticks_per_frame * 4.0) {
            next_tick_qpc = now_qpc;
        }
    }
    return 0;
}

#ifdef _WIN32
/* Demand-paging VEH: reserve 4GB, commit 64KB on demand for faulting addresses */
static LONG WINAPI vm_commit_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base  = (uintptr_t)vm_base;
        if (vm_base && fault >= base && fault < base + VM_SIZE) {
            void* page = (void*)(fault & ~(uintptr_t)0xFFFF);
            if (VirtualAlloc(page, 0x10000, MEM_COMMIT, PAGE_READWRITE))
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static bool alloc_guest_vm(void)
{
#ifdef _WIN32
    AddVectoredExceptionHandler(1, vm_commit_veh);
    vm_base = (uint8_t*)VirtualAlloc(NULL, VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
    ppu_vm_size = 0; /* Whole 4GB space is demand-backed */
#else
    void* p = mmap(NULL, 0xE0000000u, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    vm_base = (p == MAP_FAILED) ? nullptr : (uint8_t*)p;
    ppu_vm_size = 0xE0000000u;
#endif
    return vm_base != nullptr;
}

static void harness_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1,
                                 uint64_t a2, uint64_t a3, uint64_t a4,
                                 uint64_t a5, uint64_t a6, uint64_t a7)
{
    ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

int main(int argc, char** argv)
{
    printf("=================================================================\n");
    printf("  Kamen Rider: Battride War - Premium TV Sound Edition (PC Port)\n");
    printf("  Static Recompilation based on ps3recomp\n");
    printf("=================================================================\n\n");

    const char* elf_file = "elf/EBOOT_102.ELF";
    if (argc >= 2) {
        elf_file = argv[1];
    }

#ifdef _WIN32
    /* If launched from inside build/ (or double-clicked), step up to project root */
    if (GetFileAttributesA(elf_file) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesA("../elf/EBOOT_102.ELF") != INVALID_FILE_ATTRIBUTES) {
        SetCurrentDirectoryA("..");
    }
    timeBeginPeriod(1);
    if (!getenv("RSX_ACCUM_FRAME")) {
        _putenv("RSX_ACCUM_FRAME=1");
    }
    if (!getenv("SPU_INTERP_UNLIFTED")) {
        _putenv("SPU_INTERP_UNLIFTED=1");
    }
    if (!getenv("PS3_VERBOSE")) {
        _putenv("PS3_VERBOSE=0");
    }
#endif

    /* Setup default paths if not already provided via environment */
    if (!getenv("PS3_VFS_ROOT")) {
        _putenv("PS3_VFS_ROOT=game/disc");
    }
    if (!getenv("PS3_HDD0_ROOT")) {
        _putenv("PS3_HDD0_ROOT=game/hdd0");
    }
    if (!getenv("PS3_DEV_FLASH")) {
        if (GetFileAttributesA("dev_flash") != INVALID_FILE_ATTRIBUTES) {
            _putenv("PS3_DEV_FLASH=dev_flash");
        } else {
            _putenv("PS3_DEV_FLASH=D:/Game/Emulator/RPCS3/dev_flash");
        }
    }

    if (GetFileAttributesA(elf_file) == INVALID_FILE_ATTRIBUTES) {
        if (GetFileAttributesA("krbw_setup.exe") != INVALID_FILE_ATTRIBUTES) {
            int r = MessageBoxA(NULL,
                "Game files are not installed yet (missing elf/EBOOT_102.ELF).\n\n"
                "Would you like to launch krbw_setup.exe to install your PS3 ISO & Update v1.02 now?",
                "Kamen Rider: Battride War - First-Time Setup",
                MB_YESNO | MB_ICONQUESTION);
            if (r == IDYES) {
                STARTUPINFOA si; PROCESS_INFORMATION pi;
                memset(&si, 0, sizeof(si)); memset(&pi, 0, sizeof(pi)); si.cb = sizeof(si);
                if (CreateProcessA("krbw_setup.exe", (LPSTR)"\"krbw_setup.exe\"", NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
                    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
                }
            }
            return 0;
        }
    }

    const char* vfs_root = getenv("PS3_VFS_ROOT");
    ppu_vfs_root = vfs_root ? vfs_root : "game/disc";

    printf("[vfs] Disc Root (/dev_bdvd): %s\n", ppu_vfs_root);
    printf("[vfs] HDD0 Root (/dev_hdd0): %s\n", getenv("PS3_HDD0_ROOT"));
    printf("[vfs] Flash Root (/dev_flash): %s\n", getenv("PS3_DEV_FLASH"));

    /* Initialize PARAM.SFO info */
    const char* sfo_path = "game/disc/PS3_GAME/PARAM.SFO";
    cellGame_init_from_paramsfo(sfo_path);

#ifdef _WIN32
    /* Initialize non-destructive Mod Manager (mods/mods.ini) */
    krbw_mods_init();
#endif

    if (!alloc_guest_vm()) {
        fprintf(stderr, "ERROR: Could not reserve guest address space!\n");
        return 1;
    }
    printf("[vm] Allocated 4.0GB demand-paged guest virtual memory at %p\n", vm_base);

    uint32_t entry = ppu_load_elf(elf_file);
    if (!entry) {
        fprintf(stderr, "ERROR: Could not load ELF binary '%s'!\n", elf_file);
        return 1;
    }
    printf("[elf] Loaded binary: %s (Entry OPD: 0x%08X)\n", elf_file, entry);
#ifdef _WIN32
    krbw_mods_apply_eboot_overlay(vm_base);
#endif

    printf("[init] Registering recompiled PPU functions...\n");
    ppu_recomp_register();

    printf("[init] Loading PRX / HLE modules...\n");
    ps3_load_prx_modules();
    ppu_hle_init();
    ppu_sysprx_register();
    ppu_fs_register();
    lv2_init_syscalls();

    extern void ps3_sampler_start(void);
    ps3_sampler_start();

    g_ps3_guest_caller = harness_guest_caller;

    printf("[init] Starting RSX D3D12 frame clock thread...\n");
    CreateThread(NULL, 4u * 1024 * 1024, frame_clock, NULL, 0, NULL);

    printf("\n[boot] Dispatching entry OPD 0x%08X (stack top 0x%08X)...\n\n",
           entry, STACK_TOP);

    int rc = ppu_run(entry, STACK_TOP);
    printf("\n[exit] ppu_run returned %d\n", rc);

    InterlockedExchange(&g_frame_clock_stop, 1);
    return g_sys_process_exit_called ? (int)g_sys_process_exit_code : rc;
}
