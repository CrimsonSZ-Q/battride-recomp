/*
 * Kamen Rider: Battride War (BLJS10219) - Game Specific Hooks & Stubs
 * PC Native Static Recompilation
 */

#include <stdio.h>
#include <stdint.h>

extern "C" {
void ps3_hle_register(unsigned int nid, const char* name, void* handler);
void ps3_hle_register_ctx(unsigned int nid, const char* name, void (*handler)(struct ppu_context*));
void ps3_savedata_list_auto_save(struct ppu_context* ctx);
void krbw_spu_register_all(void);
int32_t cellGamePatchCheck(void* size, void* reserved);
extern uint64_t (*g_ps3_guest_caller)(uint32_t opd,
    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
    uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7);
}

static uint32_t g_search_cb_opd   = 0;
static uint64_t g_search_userdata = 0;

static uint64_t stub_cellSearchInitialize(uint64_t mode, uint64_t container, uint64_t func_opd, uint64_t userdata,
                                          uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)mode; (void)container; (void)a4; (void)a5; (void)a6; (void)a7;
    g_search_cb_opd   = (uint32_t)func_opd;
    g_search_userdata = userdata;
    fprintf(stderr, "[cellSearch] Initialize(cb=0x%08X userdata=0x%08X) -> firing INITIALIZE_RESULT\n",
            g_search_cb_opd, (uint32_t)userdata);
    if (g_search_cb_opd && g_ps3_guest_caller) {
        /* CELL_SEARCH_EVENT_INITIALIZE_RESULT = 1, result = CELL_OK (0) */
        g_ps3_guest_caller(g_search_cb_opd, 1, 0, 0, g_search_userdata, 0, 0, 0, 0);
    }
    return 0;
}

static uint64_t stub_cellSearchFinalize(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                        uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    if (g_search_cb_opd && g_ps3_guest_caller) {
        /* CELL_SEARCH_EVENT_FINALIZE_RESULT = 2, result = CELL_OK (0) */
        g_ps3_guest_caller(g_search_cb_opd, 2, 0, 0, g_search_userdata, 0, 0, 0, 0);
    }
    g_search_cb_opd = 0;
    return 0;
}

static uint64_t stub_cellMusicInitialize2(uint64_t mode, uint64_t container, uint64_t func_opd, uint64_t userdata,
                                          uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)mode; (void)container; (void)a4; (void)a5; (void)a6; (void)a7;
    fprintf(stderr, "[cellMusic] Initialize2(cb=0x%08X userdata=0x%08X) -> firing INITIALIZE_RESULT\n",
            (uint32_t)func_opd, (uint32_t)userdata);
    if (func_opd && g_ps3_guest_caller) {
        /* CELL_MUSIC2_EVENT_INITIALIZE_RESULT = 0, param = NULL */
        g_ps3_guest_caller((uint32_t)func_opd, 0, 0, userdata, 0, 0, 0, 0, 0);
    }
    return 0;
}

static uint64_t stub_cellSaveData_nodata(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                         uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    // Return CELL_SAVEDATA_ERROR_NODATA (0x8002B401)
    return (uint64_t)(int64_t)(int32_t)0x8002B401;
}

static uint64_t stub_cellMusic_ok(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                  uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    static int n = 0;
    if (n++ < 20) fprintf(stderr, "[stub] cellMusic*(a0=0x%llX a1=0x%llX a2=0x%llX a3=0x%llX)\n",
                          (unsigned long long)a0, (unsigned long long)a1,
                          (unsigned long long)a2, (unsigned long long)a3);
    return 0;
}

static uint64_t stub_cellSearch_ok(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                   uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    static int n = 0;
    if (n++ < 20) fprintf(stderr, "[stub] cellSearch*(a0=0x%llX a1=0x%llX a2=0x%llX a3=0x%llX)\n",
                          (unsigned long long)a0, (unsigned long long)a1,
                          (unsigned long long)a2, (unsigned long long)a3);
    return 0;
}

static uint64_t stub_cellSail_ok(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                 uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    return 0;
}

static uint64_t stub_cellKbRead(uint64_t port, uint64_t data_ptr, uint64_t a2, uint64_t a3,
                                uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    // CELL_KB_ERROR_NO_DEVICE = 0x80121007
    return (uint64_t)(int64_t)(int32_t)0x80121007;
}

static uint64_t stub_cellFontInit_ok(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    // Return CELL_OK (0)
    return 0;
}

static uint64_t stub_spu_printf_ok(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                   uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    // Return CELL_OK (0)
    return 0;
}

extern "C" void ps3_load_prx_modules(void)
{
    // Register SPU workloads
    krbw_spu_register_all();

    // Minor stubs
    ps3_hle_register(0xFF0A21B7u, "cellKbRead", (void*)stub_cellKbRead);
    ps3_hle_register(0x7A0A83C4u, "cellFontInitLibraryFreeTypeWithRevision", (void*)stub_cellFontInit_ok);
    ps3_hle_register(0x45FE2FCEu, "_sys_spu_printf_initialize", (void*)stub_spu_printf_ok);
    ps3_hle_register(0xE7FA820Bu, "cellSysutil_E7FA820B", (void*)stub_cellSail_ok);
    ps3_hle_register(0x18B4629Du, "cellSailPlayerFinalize", (void*)stub_cellSail_ok);
    ps3_hle_register(0xD1462438u, "cellSailSoundAdapterFinalize", (void*)stub_cellSail_ok);
    ps3_hle_register(0xCE4374F6u, "cellGamePatchCheck", (void*)cellGamePatchCheck);

    // cellSaveDataListAutoSave (NID 0x4DD03A4E)
    ps3_hle_register_ctx(0x4DD03A4Eu, "cellSaveDataListAutoSave", ps3_savedata_list_auto_save);

    // Custom BGM stubs (cellMusicUtility)
    ps3_hle_register(0xBE50B11Eu, "cellMusicInitialize2", (void*)stub_cellMusicInitialize2);
    ps3_hle_register(0x7BE4DC31u, "cellMusicFinalize2", (void*)stub_cellMusic_ok);
    ps3_hle_register(0x648B7611u, "cellMusicGetPlaybackStatus2", (void*)stub_cellMusic_ok);
    ps3_hle_register(0x98947A6Eu, "cellMusicSetPlaybackCommand2", (void*)stub_cellMusic_ok);
    ps3_hle_register(0x2BDC5D6Bu, "cellMusicSetSelectionContext2", (void*)stub_cellMusic_ok);
    ps3_hle_register(0x4014C246u, "cellMusicSetVolume2", (void*)stub_cellMusic_ok);

    // Custom BGM Search stubs (cellSearchUtility)
    ps3_hle_register(0xC81CCF8Au, "cellSearchInitialize", (void*)stub_cellSearchInitialize);
    ps3_hle_register(0xBFAB7616u, "cellSearchFinalize", (void*)stub_cellSearchFinalize);
    ps3_hle_register(0x0A4C8295u, "cellSearchStartListSearch", (void*)stub_cellSearch_ok);
    ps3_hle_register(0x774033D6u, "cellSearchEnd", (void*)stub_cellSearch_ok);
    ps3_hle_register(0x3B210319u, "cellSearchGetContentInfoByOffset", (void*)stub_cellSearch_ok);
    ps3_hle_register(0x64FB0B76u, "cellSearchUtility_64FB0B76", (void*)stub_cellSearch_ok);
    ps3_hle_register(0x9663A44Bu, "cellSearchUtility_9663A44B", (void*)stub_cellSearch_ok);
    ps3_hle_register(0xED20E079u, "cellSearchUtility_ED20E079", (void*)stub_cellSearch_ok);

    printf("[stubs] Registered custom stubs for cellMusicUtility & cellSearchUtility\n");
}
