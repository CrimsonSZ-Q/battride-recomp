/*
 * krbw_mods.h - Non-Destructive Mod Manager for Kamen Rider: Battride War PC Port
 *
 * Supports installing PS3 .pkg (both Retail AES-128-CTR and Debug SHA-1 CTR)
 * and .zip mod archives into mods/<name>/, with per-mod enable/disable toggles
 * and transparent VFS USRDIR override resolution.
 */
#ifndef KRBW_MODS_H
#define KRBW_MODS_H

#include <stddef.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KrbwModInfo {
    char name[128];
    char folder[128];
    char source[16];  /* "pkg", "zip", or "folder" */
    int  enabled;
    int  file_count;
} KrbwModInfo;

/* Initialize mod manager and load mods/mods.ini (+ discover loose folders in mods/). */
void krbw_mods_init(void);

/* Reload mod list from disk. */
void krbw_mods_refresh(void);

/* Query installed mods. */
int  krbw_mods_count(void);
int  krbw_mods_enabled_count(void);
int  krbw_mods_get(int idx, KrbwModInfo* out);

/* Toggle enabled state of mod at `idx`; returns new enabled state (0/1) or -1. */
int  krbw_mods_toggle(int idx);

/* Uninstall (delete folder + remove entry) mod at `idx`; returns 1 on success. */
int  krbw_mods_delete(int idx);

/* Install a .pkg or .zip mod archive; returns 1 on success, 0 on failure. */
int  krbw_mods_install_file(const char* filepath, char* msg, size_t msg_sz);

#ifdef _WIN32
/* Open Windows file picker for .pkg/.zip and install the selected mod.
 * Returns 1 on installed, 0 on cancelled, -1 on error. */
int  krbw_mods_browse_and_install(HWND owner, char* msg, size_t msg_sz);

/* Open the mods/ directory in Windows Explorer. */
void krbw_mods_open_folder(void);
#endif

/* Non-destructive VFS override hook called by cellFs / sys_fs.
 * If `host_path` references a file inside USRDIR/ and an enabled mod provides
 * a replacement file, writes the mod file path to `out_path` and returns 1.
 * Otherwise returns 0. */
int  krbw_mod_resolve_override(const char* host_path, char* out_path, size_t out_cap);

/* Overlay PT_LOAD data/rodata segments from enabled mod EBOOT.BIN (unencrypted
 * FSELF or plain ELF) onto guest vm_base after ppu_load_elf(). Enables modded
 * hardcoded strings/tables inside EBOOT.BIN without modifying elf/EBOOT_102.ELF. */
void krbw_mods_apply_eboot_overlay(void* vm_base_ptr);

#ifdef __cplusplus
}
#endif

#endif /* KRBW_MODS_H */
