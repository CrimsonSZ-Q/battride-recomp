/*
 * krbw_settings_ui.c - Minimalist Translucent F1 Settings Overlay
 *
 * Layout based on user sketch:
 *   - Top-left bold "SETTINGS" title
 *   - Top horizontal angled parallelogram tab bar: Display / Controller / Game
 *   - Full-width minimalist option rows with subtle horizontal dividers
 *   - Bottom-left "Kamen Rider: Battride War | Active: ..." status bar
 *   - Kamen Rider: Battride War palette (Midnight Navy, Crimson, Rider Cyan, Gold)
 *   - Translucent borderless overlay (WS_EX_LAYERED)
 */
#ifdef _WIN32

#include "krbw_settings_ui.h"
#include "krbw_mods.h"
#include "cellPad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------------
 * Battride War Color Palette (COLORREF = 0x00BBGGRR)
 * -------------------------------------------------------------------------*/
#define COL_BG          RGB(10, 15, 24)     /* Deep midnight navy */
#define COL_BORDER      RGB(36, 54, 82)     /* Metallic steel border */
#define COL_DIVIDER     RGB(32, 49, 74)     /* Subtle row/section hairline */
#define COL_CRIMSON     RGB(224, 34, 52)    /* Battride War Crimson Red */
#define COL_CRIMSON_DK  RGB(120, 20, 34)    /* Deep crimson tint */
#define COL_CYAN        RGB(54, 198, 255)   /* Rider Energy Cyan */
#define COL_GOLD        RGB(242, 184, 75)   /* Metallic Gold ("next start" / notice) */
#define COL_GREEN       RGB(76, 224, 179)   /* Soft Emerald-Cyan ("now") */
#define COL_ACTION      RGB(255, 102, 114)  /* Soft Coral-Crimson ("action") */
#define COL_SEL_BG      RGB(24, 44, 72)     /* Selected row fill */
#define COL_HOV_BG      RGB(17, 31, 50)     /* Hovered row / tab fill */
#define COL_TAB_BG      RGB(16, 25, 40)     /* Inactive angled tab fill */
#define COL_TEXT_PRI    RGB(242, 246, 252)  /* Crisp off-white */
#define COL_TEXT_SEC    RGB(156, 174, 200)  /* Cool silver-slate */
#define COL_TEXT_MUTED  RGB(106, 126, 154)  /* Subtle footer/hints */

#define UI_W            900
#define UI_H            520
#define UI_ALPHA        226  /* ~89% opacity translucent overlay */

/* Top angled tab bar geometry (matches sketch) */
#define TAB_COUNT       4
#define TAB_Y           22
#define TAB_H           38
#define TAB_START_X     252
#define TAB_W           148
#define TAB_SLANT       20   /* diagonal '/' slant in pixels */

/* Main list geometry (full-width under SETTINGS, no left sidebar) */
#define LIST_X          40
#define LIST_W          (UI_W - LIST_X * 2)
#define LIST_Y          94
#define ROW_H           38
#define VISIBLE_ROWS    8

#define DESC_Y          422
#define FOOTER_Y        476
#define IDT_UI_POLL     2101

static const char* s_tab_names[TAB_COUNT] = {
    "Display",
    "Controller",
    "Mods",
    "Game"
};

static const char* s_res_labels[4] = {
    "1280 x 720",
    "1600 x 900",
    "1920 x 1080",
    "2560 x 1440"
};

static const char* s_fps_labels[3] = {
    "60 FPS",
    "30 FPS",
    "Uncapped"
};

static const char* s_renderer_labels[2] = {
    "Direct3D 12",
    "Vulkan"
};

static const char* s_res_scale_labels[4] = {
    "1x (720p Native)",
    "1.5x (1080p)",
    "2x (1440p)",
    "3x (2160p 4K)"
};

static const char* s_aniso_labels[5] = {
    "Auto (Off)",
    "2x",
    "4x",
    "8x",
    "16x"
};

static const char* s_fxaa_labels[2] = {
    "Off",
    "FXAA 3.11"
};

static const char* s_fsr_labels[2] = {
    "Off",
    "AMD FSR 1.0 (EASU + RCAS)"
};

static const char* s_fg_labels[2] = {
    "Off",
    "On (2x GPU Optical Flow)"
};

static const char* s_ctrl_labels[4] = {
    "Auto (XInput + DS4 + KB)",
    "XInput (Xbox)",
    "DualShock 4 / DualSense",
    "Keyboard Only"
};

typedef struct {
    HWND             hwnd;
    HWND             parent;
    KrbwSettingsHost host;
    int              tab;           /* 0=Display, 1=Controller, 2=Game */
    int              sel;
    int              scroll;
    int              hover_tab;
    int              hover_row;
    int              rebind_idx;
    unsigned char    prev_down[256];
    int              restart_dirty;
    char             toast[128];
    ULONGLONG        toast_until;
    HFONT            f_title;
    HFONT            f_tab;
    HFONT            f_item;
    HFONT            f_bold;
    HFONT            f_small;
} KrbwUiState;

static KrbwUiState s_ui;

/* ---------------------------------------------------------------------------
 * Helpers
 * -------------------------------------------------------------------------*/
static int ui_row_count(int tab)
{
    if (tab == 0) return 15;
    if (tab == 1) return 3 + cellPad_get_bind_count();
    if (tab == 2) return 3 + krbw_mods_count();
    return 5;
}

static void ui_ensure_visible(void)
{
    int n = ui_row_count(s_ui.tab);
    if (s_ui.sel < 0) s_ui.sel = 0;
    if (s_ui.sel >= n) s_ui.sel = n - 1;
    if (s_ui.sel < s_ui.scroll) s_ui.scroll = s_ui.sel;
    if (s_ui.sel >= s_ui.scroll + VISIBLE_ROWS) s_ui.scroll = s_ui.sel - VISIBLE_ROWS + 1;
    int max_scroll = n - VISIBLE_ROWS;
    if (max_scroll < 0) max_scroll = 0;
    if (s_ui.scroll > max_scroll) s_ui.scroll = max_scroll;
    if (s_ui.scroll < 0) s_ui.scroll = 0;
}

static void ui_set_toast(const char* msg)
{
    snprintf(s_ui.toast, sizeof(s_ui.toast), "%s", msg ? msg : "");
    s_ui.toast_until = GetTickCount64() + 2600;
}

static void ui_restart_game(void)
{
    if (s_ui.host.on_save) s_ui.host.on_save();

    char exe_path[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, exe_path, MAX_PATH);
    char cwd[MAX_PATH] = {0};
    GetCurrentDirectoryA(MAX_PATH, cwd);

    char cmd[MAX_PATH + 8];
    snprintf(cmd, sizeof(cmd), "\"%s\"", exe_path);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);

    if (CreateProcessA(exe_path, cmd, NULL, NULL, FALSE, 0, NULL, cwd, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        ExitProcess(0);
    } else {
        ui_set_toast("Failed to restart krbw.exe -- please relaunch manually.");
    }
}

/* ---------------------------------------------------------------------------
 * Row content
 * -------------------------------------------------------------------------*/
static void ui_get_row(int tab, int row,
                       char* label, size_t lsz,
                       char* val,   size_t vsz,
                       const char** tag, COLORREF* tag_col,
                       int* is_cyclable,
                       char* desc,  size_t dsz)
{
    label[0] = val[0] = desc[0] = '\0';
    *tag = "";
    *tag_col = COL_TEXT_MUTED;
    *is_cyclable = 0;

    if (tab == 0) {
        switch (row) {
        case 0:
            snprintf(label, lsz, "Window Mode");
            snprintf(val, vsz, "%s", (s_ui.host.p_fullscreen && *s_ui.host.p_fullscreen) ? "Borderless" : "Windowed");
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Switch between standard windowed mode and borderless fullscreen (Alt+Enter).");
            break;
        case 1: {
            int r = (s_ui.host.p_res_idx && *s_ui.host.p_res_idx >= 0 && *s_ui.host.p_res_idx < 4) ? *s_ui.host.p_res_idx : 0;
            snprintf(label, lsz, "Window Size");
            snprintf(val, vsz, "%s", s_res_labels[r]);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Windowed resolution preset. Ignored while Borderless Fullscreen is active.");
            break;
        }
        case 2:
            snprintf(label, lsz, "VSync");
            snprintf(val, vsz, "%s", (s_ui.host.p_vsync && *s_ui.host.p_vsync) ? "On" : "Off");
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Synchronize frame presentation with your monitor refresh rate to prevent tearing.");
            break;
        case 3: {
            int f = (s_ui.host.p_fps_idx && *s_ui.host.p_fps_idx >= 0 && *s_ui.host.p_fps_idx < 3) ? *s_ui.host.p_fps_idx : 0;
            snprintf(label, lsz, "FPS Limit");
            snprintf(val, vsz, "%s", s_fps_labels[f]);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Frame pacing target. 60 FPS is recommended for smooth Kamen Rider: Battride War timing.");
            break;
        }
        case 4:
            snprintf(label, lsz, "Show FPS in Title Bar");
            snprintf(val, vsz, "%s", (s_ui.host.p_show_fps && *s_ui.host.p_show_fps) ? "On" : "Off");
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Display live FPS and draw call counter in the game window title bar.");
            break;
        case 5: {
            int sc = (s_ui.host.p_res_scale && *s_ui.host.p_res_scale >= 0 && *s_ui.host.p_res_scale < 4) ? *s_ui.host.p_res_scale : 0;
            snprintf(label, lsz, "Internal Resolution Scale");
            snprintf(val, vsz, "%s", s_res_scale_labels[sc]);
            *tag = "next start"; *tag_col = COL_GOLD; *is_cyclable = 1;
            snprintf(desc, dsz, "Scale internal 3D render targets & depth buffer (1080p/1440p/4K). Restart via Game > Restart Game.");
            break;
        }
        case 6: {
            int af = (s_ui.host.p_aniso_level && *s_ui.host.p_aniso_level >= 0 && *s_ui.host.p_aniso_level < 5) ? *s_ui.host.p_aniso_level : 0;
            snprintf(label, lsz, "Anisotropic Filtering");
            snprintf(val, vsz, "%s", s_aniso_labels[af]);
            *tag = "next start"; *tag_col = COL_GOLD; *is_cyclable = 1;
            snprintf(desc, dsz, "Sharpen textures viewed at oblique angles (floors, roads, terrain) up to 16x. Restart to apply.");
            break;
        }
        case 7: {
            int aa = (s_ui.host.p_fxaa_mode && *s_ui.host.p_fxaa_mode) ? 1 : 0;
            snprintf(label, lsz, "Anti-Aliasing");
            snprintf(val, vsz, "%s", s_fxaa_labels[aa]);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Fast Approximate Anti-Aliasing (FXAA 3.11) to smooth jagged edges on 3D characters and stages.");
            break;
        }
        case 8: {
            int fm = (s_ui.host.p_fsr_mode && *s_ui.host.p_fsr_mode) ? 1 : 0;
            snprintf(label, lsz, "AMD FSR 1.0 Upscaling");
            snprintf(val, vsz, "%s", s_fsr_labels[fm]);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Edge-Adaptive Spatial Upsampling (EASU) + Contrast-Adaptive Sharpening (RCAS). Works on all GPUs.");
            break;
        }
        case 9: {
            int sh = (s_ui.host.p_fsr_sharpness && *s_ui.host.p_fsr_sharpness >= 0 && *s_ui.host.p_fsr_sharpness <= 10) ? *s_ui.host.p_fsr_sharpness : 8;
            snprintf(label, lsz, "FSR Sharpness");
            snprintf(val, vsz, "%d%%", sh * 10);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Adjust AMD FSR 1.0 RCAS sharpening intensity (0%% = soft, 80%% = default, 100%% = maximum crispness).");
            break;
        }
        case 10: {
            int fg = (s_ui.host.p_frame_gen && *s_ui.host.p_frame_gen) ? 1 : 0;
            snprintf(label, lsz, "GPU Frame Generation");
            snprintf(val, vsz, "%s", s_fg_labels[fg]);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Built-in 2x GPU optical-flow frame interpolation (works on RTX 3060 Ti & all DX12 GPUs). Doubles smoothness.");
            break;
        }
        case 11: {
            int shw = (s_ui.host.p_shadows && *s_ui.host.p_shadows) ? 1 : 0;
            snprintf(label, lsz, "Shadows");
            snprintf(val, vsz, "%s", shw ? "On" : "Off (FPS Boost)");
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Render real-time character & enemy cast shadows. Turn Off for a major FPS boost in crowded battles.");
            break;
        }
        case 12:
            snprintf(label, lsz, "Shader Cache");
            snprintf(val, vsz, "%s", (s_ui.host.p_shader_cache && *s_ui.host.p_shader_cache) ? "On" : "Off");
            *tag = "next start"; *tag_col = COL_GOLD; *is_cyclable = 1;
            snprintf(desc, dsz, "Pre-compile cached shaders at startup to eliminate gameplay stutter.");
            break;
        case 13: {
            int cnt = (s_ui.host.gpu_count > 0 && s_ui.host.gpu_names) ? s_ui.host.gpu_count : 1;
            int gi = (s_ui.host.p_gpu_idx && *s_ui.host.p_gpu_idx >= 0 && *s_ui.host.p_gpu_idx < cnt) ? *s_ui.host.p_gpu_idx : 0;
            const char* gname = (s_ui.host.gpu_names && s_ui.host.gpu_names[gi]) ? s_ui.host.gpu_names[gi] : "Auto (High Performance)";
            snprintf(label, lsz, "Graphics Device");
            snprintf(val, vsz, "%s", gname);
            *tag = "next start"; *tag_col = COL_GOLD; *is_cyclable = (cnt > 1);
            snprintf(desc, dsz, "Select preferred GPU adapter (useful on dual-GPU laptops). Apply via Game > Restart Game.");
            break;
        }
        case 14: {
            int api = (s_ui.host.p_renderer && *s_ui.host.p_renderer) ? 1 : 0;
            snprintf(label, lsz, "Renderer API");
            snprintf(val, vsz, "%s", s_renderer_labels[api]);
            *tag = "next start"; *tag_col = COL_GOLD; *is_cyclable = 1;
            snprintf(desc, dsz, "Graphics backend: Direct3D 12 or native Vulkan 1.0. Apply via Game > Restart Game.");
            break;
        }
        }
    } else if (tab == 1) {
        if (row == 0) {
            int m = cellPad_get_controller_mode();
            if (m < 0 || m > 3) m = 0;
            snprintf(label, lsz, "Input Mode");
            snprintf(val, vsz, "%s", s_ctrl_labels[m]);
            *tag = "now"; *tag_col = COL_GREEN; *is_cyclable = 1;
            snprintf(desc, dsz, "Select controller backend: Auto-detect, XInput (Xbox), DualShock 4/DualSense HID, or Keyboard.");
        } else if (row == 1) {
            snprintf(label, lsz, "Active Device");
            snprintf(val, vsz, "%s", cellPad_get_active_device_name());
            *tag = "live"; *tag_col = COL_CYAN;
            snprintf(desc, dsz, "Currently active gamepad or keyboard device mapped to PS3 DualShock 3.");
        } else if (row == 2) {
            snprintf(label, lsz, "Reset Keyboard Binds");
            snprintf(val, vsz, "Reset Defaults");
            *tag = "action"; *tag_col = COL_ACTION;
            snprintf(desc, dsz, "Restore all 24 keyboard keybinds to default Kamen Rider: Battride War mappings.");
        } else {
            int bi = row - 3;
            snprintf(label, lsz, "%s", cellPad_get_bind_label(bi));
            if (s_ui.rebind_idx == bi) {
                snprintf(val, vsz, "[ Press any key... ]");
                *tag = "Esc / Del"; *tag_col = COL_GOLD;
                snprintf(desc, dsz, "Press the new key for [%s]. Press Esc to cancel, or Delete to unbind.", cellPad_get_bind_label(bi));
            } else {
                snprintf(val, vsz, "%s", cellPad_get_bind_key_name(bi));
                *tag = "rebind"; *tag_col = COL_TEXT_SEC;
                snprintf(desc, dsz, "Press Enter or click to rebind [%s]. Scroll with Arrow keys or Mouse Wheel.", cellPad_get_bind_label(bi));
            }
        }
    } else if (tab == 2) {
        if (row == 0) {
            snprintf(label, lsz, "Install Mod (.pkg / .zip)");
            snprintf(val, vsz, "Browse & Install");
            *tag = "action"; *tag_col = COL_ACTION;
            snprintf(desc, dsz, "Select a PS3 .pkg (Retail or Debug) or .zip mod archive to install non-destructively into mods/.");
        } else if (row == 1) {
            snprintf(label, lsz, "Open Mods Folder");
            snprintf(val, vsz, "mods\\");
            *tag = "action"; *tag_col = COL_CYAN;
            snprintf(desc, dsz, "Open the mods folder in Windows Explorer to inspect or drop unpacked mod folders.");
        } else if (row == 2) {
            snprintf(label, lsz, "Refresh Mod List");
            snprintf(val, vsz, "%d installed (%d active)", krbw_mods_count(), krbw_mods_enabled_count());
            *tag = "action"; *tag_col = COL_GREEN;
            snprintf(desc, dsz, "Rescan mods/ for newly added or removed mod folders.");
        } else {
            KrbwModInfo mi;
            if (krbw_mods_get(row - 3, &mi)) {
                snprintf(label, lsz, "%s", mi.name);
                snprintf(val, vsz, "%s  [%s, %d files]",
                         mi.enabled ? "ON" : "OFF", mi.source, mi.file_count);
                *tag = mi.enabled ? "enabled" : "disabled";
                *tag_col = mi.enabled ? COL_GREEN : COL_TEXT_MUTED;
                snprintf(desc, dsz, "Click or press Enter/Left/Right to toggle ON/OFF. Press Delete or Right-Click to uninstall. Restart Game to apply.");
            }
        }
    } else if (tab == 3) {
        switch (row) {
        case 0:
            snprintf(label, lsz, "Restart Game");
            snprintf(val, vsz, "Restart Now");
            *tag = "action"; *tag_col = COL_ACTION;
            snprintf(desc, dsz, "Save all settings and immediately relaunch krbw.exe without closing manually.");
            break;
        case 1:
            snprintf(label, lsz, "Exit Game");
            snprintf(val, vsz, "Quit to Desktop");
            *tag = "action"; *tag_col = COL_ACTION;
            snprintf(desc, dsz, "Save all settings and cleanly exit Kamen Rider: Battride War.");
            break;
        case 2:
            snprintf(label, lsz, "Clear Shader Cache");
            snprintf(val, vsz, "Delete Cache Files");
            *tag = "action"; *tag_col = COL_ACTION;
            snprintf(desc, dsz, "Delete D3D12 and Vulkan shader cache files so shaders recompile fresh next launch.");
            break;
        case 3:
            snprintf(label, lsz, "Runtime Status");
            if (s_ui.host.on_get_status) s_ui.host.on_get_status(val, vsz);
            else snprintf(val, vsz, "%s", s_ui.host.active_renderer ? "Vulkan 1.0" : "Direct3D 12");
            *tag = "info"; *tag_col = COL_CYAN;
            snprintf(desc, dsz, "Current active graphics backend and loaded shader pipeline count.");
            break;
        case 4:
            snprintf(label, lsz, "Close Settings");
            snprintf(val, vsz, "Return to Game");
            *tag = "F1 / Esc"; *tag_col = COL_GREEN;
            snprintf(desc, dsz, "Close this overlay and return to Kamen Rider: Battride War.");
            break;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Option modification / activation
 * -------------------------------------------------------------------------*/
static void ui_change_row(int delta, int activate)
{
    int tab = s_ui.tab, row = s_ui.sel;
    if (tab == 0) {
        switch (row) {
        case 0:
            if (s_ui.host.p_fullscreen) {
                *s_ui.host.p_fullscreen = !(*s_ui.host.p_fullscreen);
                if (s_ui.host.on_save) s_ui.host.on_save();
                if (s_ui.host.on_apply_window_mode) s_ui.host.on_apply_window_mode();
            }
            break;
        case 1:
            if (s_ui.host.p_res_idx) {
                *s_ui.host.p_res_idx = (*s_ui.host.p_res_idx + (delta ? delta : 1) + 4) % 4;
                if (s_ui.host.on_save) s_ui.host.on_save();
                if (s_ui.host.on_apply_window_mode) s_ui.host.on_apply_window_mode();
            }
            break;
        case 2:
            if (s_ui.host.p_vsync) {
                *s_ui.host.p_vsync = !(*s_ui.host.p_vsync);
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 3:
            if (s_ui.host.p_fps_idx) {
                *s_ui.host.p_fps_idx = (*s_ui.host.p_fps_idx + (delta ? delta : 1) + 3) % 3;
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 4:
            if (s_ui.host.p_show_fps) {
                *s_ui.host.p_show_fps = !(*s_ui.host.p_show_fps);
                if (s_ui.host.on_save) s_ui.host.on_save();
                if (s_ui.host.on_apply_window_mode) s_ui.host.on_apply_window_mode();
            }
            break;
        case 5:
            if (s_ui.host.p_res_scale) {
                *s_ui.host.p_res_scale = (*s_ui.host.p_res_scale + (delta ? delta : 1) + 4) % 4;
                s_ui.restart_dirty = 1;
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 6:
            if (s_ui.host.p_aniso_level) {
                *s_ui.host.p_aniso_level = (*s_ui.host.p_aniso_level + (delta ? delta : 1) + 5) % 5;
                s_ui.restart_dirty = 1;
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 7:
            if (s_ui.host.p_fxaa_mode) {
                *s_ui.host.p_fxaa_mode = !(*s_ui.host.p_fxaa_mode);
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 8:
            if (s_ui.host.p_fsr_mode) {
                *s_ui.host.p_fsr_mode = !(*s_ui.host.p_fsr_mode);
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 9:
            if (s_ui.host.p_fsr_sharpness) {
                *s_ui.host.p_fsr_sharpness = (*s_ui.host.p_fsr_sharpness + (delta ? delta : 1) + 11) % 11;
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 10:
            if (s_ui.host.p_frame_gen) {
                *s_ui.host.p_frame_gen = !(*s_ui.host.p_frame_gen);
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 11:
            if (s_ui.host.p_shadows) {
                *s_ui.host.p_shadows = !(*s_ui.host.p_shadows);
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 12:
            if (s_ui.host.p_shader_cache) {
                *s_ui.host.p_shader_cache = !(*s_ui.host.p_shader_cache);
                s_ui.restart_dirty = 1;
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 13:
            if (s_ui.host.p_gpu_idx && s_ui.host.gpu_count > 1) {
                *s_ui.host.p_gpu_idx = (*s_ui.host.p_gpu_idx + (delta ? delta : 1) + s_ui.host.gpu_count) % s_ui.host.gpu_count;
                s_ui.restart_dirty = 1;
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        case 14:
            if (s_ui.host.p_renderer) {
                *s_ui.host.p_renderer = !(*s_ui.host.p_renderer);
                s_ui.restart_dirty = (*s_ui.host.p_renderer != s_ui.host.active_renderer);
                if (s_ui.host.on_save) s_ui.host.on_save();
            }
            break;
        }
    } else if (tab == 1) {
        if (row == 0) {
            cellPad_set_controller_mode((cellPad_get_controller_mode() + (delta ? delta : 1) + 4) % 4);
            if (s_ui.host.on_save) s_ui.host.on_save();
        } else if (row == 2 && activate) {
            cellPad_reset_default_binds();
            if (s_ui.host.on_save) s_ui.host.on_save();
            ui_set_toast("Keyboard binds reset to defaults.");
        } else if (row >= 3 && activate) {
            s_ui.rebind_idx = row - 3;
            for (int vk = 0; vk < 256; vk++)
                s_ui.prev_down[vk] = (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
        }
    } else if (tab == 2) {
        if (row == 0 && activate) {
            char msg[256] = {0};
            /* Temporarily clear topmost so Windows Open File dialog sits cleanly in front */
            if (s_ui.hwnd) SetWindowPos(s_ui.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            int r = krbw_mods_browse_and_install(s_ui.hwnd, msg, sizeof(msg));
            if (s_ui.hwnd) {
                SetWindowPos(s_ui.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                SetForegroundWindow(s_ui.hwnd);
                SetFocus(s_ui.hwnd);
            }
            if (r > 0) {
                s_ui.restart_dirty = 1;
                ui_set_toast(msg);
                ui_ensure_visible();
            } else if (r < 0) {
                ui_set_toast(msg[0] ? msg : "Mod installation failed.");
            }
        } else if (row == 1 && activate) {
            krbw_mods_open_folder();
            ui_set_toast("Opened mods/ folder in Explorer.");
        } else if (row == 2 && activate) {
            krbw_mods_refresh();
            ui_ensure_visible();
            ui_set_toast("Mod list refreshed.");
        } else if (row >= 3) {
            int st = krbw_mods_toggle(row - 3);
            if (st >= 0) {
                s_ui.restart_dirty = 1;
                ui_set_toast(st ? "Mod enabled (Restart Game to apply)." : "Mod disabled (Restart Game to apply).");
            }
        }
    } else if (tab == 3 && activate) {
        if (row == 0) {
            ui_restart_game();
        } else if (row == 1) {
            if (s_ui.host.on_save) s_ui.host.on_save();
            ExitProcess(0);
        } else if (row == 2) {
            if (s_ui.host.on_clear_cache) s_ui.host.on_clear_cache();
            DeleteFileA("krbw_shader_cache.bin");
            DeleteFileA("krbw_vk_shader_cache.bin");
            ui_set_toast("Shader cache cleared (D3D12 & Vulkan).");
        } else if (row == 4) {
            krbw_settings_ui_close();
            return;
        }
    }
    if (s_ui.hwnd) InvalidateRect(s_ui.hwnd, NULL, FALSE);
}

/* ---------------------------------------------------------------------------
 * Custom GDI Drawing Helpers
 * -------------------------------------------------------------------------*/
static void ui_fill_rect(HDC dc, int x, int y, int w, int h, COLORREF col)
{
    RECT r = { x, y, x + w, y + h };
    HBRUSH br = CreateSolidBrush(col);
    FillRect(dc, &r, br);
    DeleteObject(br);
}

static void ui_draw_line(HDC dc, int x0, int y0, int x1, int y1, COLORREF col, int width)
{
    HPEN pen = CreatePen(PS_SOLID, width, col);
    HPEN old = (HPEN)SelectObject(dc, pen);
    MoveToEx(dc, x0, y0, NULL);
    LineTo(dc, x1, y1);
    SelectObject(dc, old);
    DeleteObject(pen);
}

static void ui_fill_poly(HDC dc, const POINT* pts, int count, COLORREF fill_col)
{
    HBRUSH br = CreateSolidBrush(fill_col);
    HPEN pen = CreatePen(PS_NULL, 0, 0);
    HBRUSH old_br = (HBRUSH)SelectObject(dc, br);
    HPEN old_pen = (HPEN)SelectObject(dc, pen);
    Polygon(dc, pts, count);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);
}

/* Compute angled parallelogram polygon for tab i (matches sketch's '/' slanted tabs) */
static void ui_tab_poly(int i, POINT pts[4])
{
    int x0 = TAB_START_X + i * TAB_W;
    int x1 = x0 + TAB_W;
    /* Left edge: tab 0 has a clean vertical left edge as drawn in sketch;
     * tabs 1..2 slant diagonally '/' matching the previous tab's right edge. */
    int tl_x = (i == 0) ? x0 : (x0 + TAB_SLANT);
    int bl_x = x0;
    int tr_x = x1 + TAB_SLANT;
    int br_x = x1;

    pts[0].x = tl_x; pts[0].y = TAB_Y;
    pts[1].x = tr_x; pts[1].y = TAB_Y;
    pts[2].x = br_x; pts[2].y = TAB_Y + TAB_H;
    pts[3].x = bl_x; pts[3].y = TAB_Y + TAB_H;
}

static void ui_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT cr;
    GetClientRect(hwnd, &cr);
    int w = cr.right - cr.left;
    int h = cr.bottom - cr.top;
    if (w <= 0 || h <= 0) { EndPaint(hwnd, &ps); return; }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HBITMAP old_bmp = (HBITMAP)SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);

    /* Deep midnight translucent backdrop + subtle steel frame */
    ui_fill_rect(mem, 0, 0, w, h, COL_BG);
    HBRUSH bdr = CreateSolidBrush(COL_BORDER);
    FrameRect(mem, &cr, bdr);
    DeleteObject(bdr);

    /* Thin Battride War top accent bar (Crimson -> Cyan) */
    ui_fill_rect(mem, 0, 0, (w * 65) / 100, 3, COL_CRIMSON);
    ui_fill_rect(mem, (w * 65) / 100, 0, w - (w * 65) / 100, 3, COL_CYAN);

    /* Top-left bold "SETTINGS" title (matches sketch) */
    SelectObject(mem, s_ui.f_title);
    SetTextColor(mem, COL_TEXT_PRI);
    RECT r_title = { LIST_X, 18, TAB_START_X - 16, 62 };
    DrawTextA(mem, "SETTINGS", -1, &r_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    /* Top horizontal angled tab bar: Display / Controller / Game */
    for (int i = 0; i < TAB_COUNT; i++) {
        POINT poly[4];
        ui_tab_poly(i, poly);
        int active = (i == s_ui.tab);
        int hover  = (i == s_ui.hover_tab);

        if (active) {
            ui_fill_poly(mem, poly, 4, COL_CRIMSON);
        } else if (hover) {
            ui_fill_poly(mem, poly, 4, COL_HOV_BG);
        } else {
            ui_fill_poly(mem, poly, 4, COL_TAB_BG);
        }

        /* Crisp slanted divider line between tabs (matching sketch's '/' slashes) */
        if (i == 0) {
            ui_draw_line(mem, poly[0].x, poly[0].y, poly[3].x, poly[3].y,
                         active ? COL_CRIMSON : COL_BORDER, 2);
        } else {
            ui_draw_line(mem, poly[0].x, poly[0].y, poly[3].x, poly[3].y,
                         COL_CYAN, 1);
        }

        /* Tab label centered inside parallelogram */
        SelectObject(mem, active ? s_ui.f_bold : s_ui.f_tab);
        SetTextColor(mem, active ? COL_TEXT_PRI : (hover ? COL_TEXT_PRI : COL_TEXT_SEC));
        RECT rt = {
            TAB_START_X + i * TAB_W + (i == 0 ? 4 : 14),
            TAB_Y,
            TAB_START_X + (i + 1) * TAB_W + 6,
            TAB_Y + TAB_H
        };
        DrawTextA(mem, s_tab_names[i], -1, &rt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    /* Sleek bottom baseline under the angled tab bar (matches sketch's underline) */
    ui_draw_line(mem, TAB_START_X, TAB_Y + TAB_H,
                 TAB_START_X + TAB_COUNT * TAB_W + TAB_SLANT, TAB_Y + TAB_H,
                 COL_CYAN, 2);

    /* Main full-width minimalist settings rows */
    int n = ui_row_count(s_ui.tab);
    /* Clamp sel & scroll to valid bounds without overriding mouse-wheel scroll */
    if (s_ui.sel < 0) s_ui.sel = 0;
    if (s_ui.sel >= n) s_ui.sel = n - 1;
    {
        int max_scroll = n - VISIBLE_ROWS;
        if (max_scroll < 0) max_scroll = 0;
        if (s_ui.scroll > max_scroll) s_ui.scroll = max_scroll;
        if (s_ui.scroll < 0) s_ui.scroll = 0;
    }
    char sel_desc[256] = {0};

    for (int vi = 0; vi < VISIBLE_ROWS; vi++) {
        int row = s_ui.scroll + vi;
        if (row >= n) break;
        int ry = LIST_Y + vi * ROW_H;
        int selected = (row == s_ui.sel);
        int hovered  = (row == s_ui.hover_row);

        char label[96], val[128], desc[256];
        const char* tag = "";
        COLORREF tag_col = COL_TEXT_MUTED;
        int cyclable = 0;
        ui_get_row(s_ui.tab, row, label, sizeof(label), val, sizeof(val),
                   &tag, &tag_col, &cyclable, desc, sizeof(desc));
        if (selected) snprintf(sel_desc, sizeof(sel_desc), "%s", desc);

        if (selected) {
            /* Angled right-edge highlight bar (Battride War style) */
            POINT hp[4] = {
                { LIST_X,              ry + 1 },
                { LIST_X + LIST_W,     ry + 1 },
                { LIST_X + LIST_W - 14, ry + ROW_H - 3 },
                { LIST_X,              ry + ROW_H - 3 }
            };
            ui_fill_poly(mem, hp, 4, COL_SEL_BG);
            ui_fill_rect(mem, LIST_X, ry + 1, 4, ROW_H - 4, COL_CRIMSON);
        } else if (hovered) {
            ui_fill_rect(mem, LIST_X, ry + 1, LIST_W - 14, ROW_H - 4, COL_HOV_BG);
        }

        /* Subtle horizontal divider under each row (matches sketch's clean lines) */
        ui_draw_line(mem, LIST_X, ry + ROW_H - 1, LIST_X + LIST_W - 14, ry + ROW_H - 1, COL_DIVIDER, 1);

        /* Label (left) */
        SelectObject(mem, selected ? s_ui.f_bold : s_ui.f_item);
        SetTextColor(mem, selected ? COL_TEXT_PRI : RGB(214, 224, 238));
        RECT rl = { LIST_X + 18, ry, LIST_X + 345, ry + ROW_H - 2 };
        DrawTextA(mem, label, -1, &rl, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        /* Value (middle-right) */
        char vfmt[160];
        if (selected && cyclable) snprintf(vfmt, sizeof(vfmt), "<  %s  >", val);
        else snprintf(vfmt, sizeof(vfmt), "%s", val);
        SelectObject(mem, selected ? s_ui.f_bold : s_ui.f_item);
        SetTextColor(mem, (selected && cyclable) ? COL_CYAN : COL_TEXT_PRI);
        RECT rv = { LIST_X + 360, ry, LIST_X + LIST_W - 125, ry + ROW_H - 2 };
        DrawTextA(mem, vfmt, -1, &rv, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        /* Status Tag (far right) */
        if (tag && *tag) {
            SelectObject(mem, s_ui.f_small);
            SetTextColor(mem, tag_col);
            RECT rg = { LIST_X + LIST_W - 120, ry, LIST_X + LIST_W - 22, ry + ROW_H - 2 };
            DrawTextA(mem, tag, -1, &rg, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    /* Vertical scrollbar for scrollable lists (Display, Controller, Mods) */
    if (n > VISIBLE_ROWS) {
        int tx = LIST_X + LIST_W + 8;
        int ty = LIST_Y;
        int th = VISIBLE_ROWS * ROW_H - 2;
        ui_fill_rect(mem, tx, ty, 5, th, COL_DIVIDER);
        int sh = (th * VISIBLE_ROWS) / n;
        if (sh < 28) sh = 28;
        int sy = ty + ((th - sh) * s_ui.scroll) / (n - VISIBLE_ROWS);
        ui_fill_rect(mem, tx, sy, 5, sh, COL_CYAN);
    }

    /* Description / Toast / Restart Notice strip */
    int show_restart_hint = s_ui.restart_dirty ||
        (s_ui.host.p_renderer && *s_ui.host.p_renderer != s_ui.host.active_renderer);

    SelectObject(mem, s_ui.f_small);
    if (s_ui.toast[0] && GetTickCount64() < s_ui.toast_until) {
        SetTextColor(mem, COL_CYAN);
        RECT rt = { LIST_X, DESC_Y, w - LIST_X, DESC_Y + 34 };
        DrawTextA(mem, s_ui.toast, -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else if (show_restart_hint) {
        SetTextColor(mem, COL_GOLD);
        RECT rt = { LIST_X, DESC_Y, w - LIST_X, DESC_Y + 34 };
        DrawTextA(mem, "Restart required to apply changes: open Game > Restart Game.",
                  -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        SetTextColor(mem, COL_TEXT_SEC);
        RECT rd = { LIST_X, DESC_Y, w - LIST_X, DESC_Y + 40 };
        DrawTextA(mem, sel_desc, -1, &rd, DT_LEFT | DT_WORDBREAK);
    }

    /* Bottom status bar (matches sketch: bottom-left "Kamen Rider: Battride War | Active ...") */
    ui_draw_line(mem, LIST_X, FOOTER_Y - 8, w - LIST_X, FOOTER_Y - 8, COL_DIVIDER, 1);

    SelectObject(mem, s_ui.f_small);
    SetTextColor(mem, COL_TEXT_SEC);
    char foot_l[128];
    snprintf(foot_l, sizeof(foot_l), "Kamen Rider: Battride War  |  Active %s",
             s_ui.host.active_renderer ? "Vulkan 1.0" : "Direct3D 12");
    RECT rfl = { LIST_X, FOOTER_Y, LIST_X + 410, h - 12 };
    DrawTextA(mem, foot_l, -1, &rfl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SetTextColor(mem, COL_TEXT_MUTED);
    RECT rfr = { LIST_X + 415, FOOTER_Y, w - LIST_X, h - 12 };
    DrawTextA(mem, "Up/Down: Select   Left/Right: Change   Tab: Page   F1/Esc: Close",
              -1, &rfr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

/* ---------------------------------------------------------------------------
 * Hit-testing (angled top tabs + main rows)
 * -------------------------------------------------------------------------*/
static int ui_hit_tab(int mx, int my)
{
    if (my < TAB_Y || my > TAB_Y + TAB_H) return -1;
    /* Account for diagonal slant at vertical position my */
    int slant_off = ((TAB_Y + TAB_H - my) * TAB_SLANT) / TAB_H;
    int adj_x = mx - slant_off;
    if (adj_x < TAB_START_X) {
        /* Tab 0's left edge is vertical, so allow hits inside its left triangle */
        if (mx >= TAB_START_X && adj_x < TAB_START_X + TAB_W) return 0;
        return -1;
    }
    int idx = (adj_x - TAB_START_X) / TAB_W;
    if (idx >= 0 && idx < TAB_COUNT) return idx;
    return -1;
}

static int ui_hit_row(int mx, int my)
{
    if (mx < LIST_X || mx > LIST_X + LIST_W) return -1;
    if (my < LIST_Y || my >= LIST_Y + VISIBLE_ROWS * ROW_H) return -1;
    int vi = (my - LIST_Y) / ROW_H;
    int row = s_ui.scroll + vi;
    if (row >= 0 && row < ui_row_count(s_ui.tab)) return row;
    return -1;
}

static void ui_delete_selected_mod(int row)
{
    if (s_ui.tab != 2 || row < 3) return;
    KrbwModInfo mi;
    if (!krbw_mods_get(row - 3, &mi)) return;
    char prompt[256];
    snprintf(prompt, sizeof(prompt),
             "Uninstall mod \"%s\"?\n\nThis will delete mods\\%s from disk.",
             mi.name, mi.folder);
    if (s_ui.hwnd) SetWindowPos(s_ui.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    int ans = MessageBoxA(s_ui.hwnd, prompt, "Uninstall Mod", MB_YESNO | MB_ICONWARNING);
    if (s_ui.hwnd) {
        SetWindowPos(s_ui.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(s_ui.hwnd);
        SetFocus(s_ui.hwnd);
    }
    if (ans == IDYES) {
        if (krbw_mods_delete(row - 3)) {
            s_ui.restart_dirty = 1;
            ui_ensure_visible();
            ui_set_toast("Mod uninstalled (Restart Game to apply).");
            if (s_ui.hwnd) InvalidateRect(s_ui.hwnd, NULL, FALSE);
        }
    }
}

void krbw_settings_ui_mouse_wheel(int delta)
{
    if (!s_ui.hwnd || !IsWindow(s_ui.hwnd)) return;
    int n = ui_row_count(s_ui.tab);
    if (n <= VISIBLE_ROWS) return;
    int steps = -(delta / WHEEL_DELTA);
    if (steps == 0) steps = (delta > 0) ? -1 : 1;
    s_ui.scroll += steps;
    int max_s = n - VISIBLE_ROWS;
    if (s_ui.scroll < 0) s_ui.scroll = 0;
    if (s_ui.scroll > max_s) s_ui.scroll = max_s;
    /* Keep hover highlight aligned with cursor position after scrolling */
    POINT pt;
    if (GetCursorPos(&pt) && ScreenToClient(s_ui.hwnd, &pt)) {
        s_ui.hover_row = ui_hit_row(pt.x, pt.y);
    }
    InvalidateRect(s_ui.hwnd, NULL, FALSE);
}

/* ---------------------------------------------------------------------------
 * Window Procedure
 * -------------------------------------------------------------------------*/
static LRESULT CALLBACK krbw_ui_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ui_paint(hwnd);
        return 0;
    case WM_MOUSEMOVE: {
        int mx = (int)(short)LOWORD(lp), my = (int)(short)HIWORD(lp);
        int ht = ui_hit_tab(mx, my);
        int hr = ui_hit_row(mx, my);
        if (ht != s_ui.hover_tab || hr != s_ui.hover_row) {
            s_ui.hover_tab = ht;
            s_ui.hover_row = hr;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        if (s_ui.rebind_idx >= 0) return 0;
        int mx = (int)(short)LOWORD(lp), my = (int)(short)HIWORD(lp);
        int ht = ui_hit_tab(mx, my);
        if (ht >= 0) {
            s_ui.tab = ht; s_ui.sel = 0; s_ui.scroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        int hr = ui_hit_row(mx, my);
        if (hr >= 0) {
            s_ui.sel = hr;
            int delta = (mx >= LIST_X + 350 && mx < LIST_X + 430) ? -1 : 1;
            ui_change_row(delta, 1);
            return 0;
        }
        return 0;
    }
    case WM_RBUTTONDOWN: {
        SetFocus(hwnd);
        if (s_ui.rebind_idx >= 0) return 0;
        int mx = (int)(short)LOWORD(lp), my = (int)(short)HIWORD(lp);
        int hr = ui_hit_row(mx, my);
        if (s_ui.tab == 2 && hr >= 3) {
            s_ui.sel = hr;
            ui_delete_selected_mod(hr);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        krbw_settings_ui_mouse_wheel(GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    }
    case WM_KEYDOWN: {
        if (s_ui.rebind_idx >= 0) return 0;
        int n = ui_row_count(s_ui.tab);
        if (wp == VK_F1 || wp == VK_ESCAPE) {
            krbw_settings_ui_close();
            return 0;
        }
        if (wp == VK_UP) {
            s_ui.sel = (s_ui.sel - 1 + n) % n;
            ui_ensure_visible();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wp == VK_DOWN) {
            s_ui.sel = (s_ui.sel + 1) % n;
            ui_ensure_visible();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wp == VK_LEFT)  { ui_change_row(-1, 0); return 0; }
        if (wp == VK_RIGHT) { ui_change_row( 1, 0); return 0; }
        if (wp == VK_RETURN || wp == VK_SPACE) { ui_change_row(1, 1); return 0; }
        if (wp == VK_DELETE && s_ui.tab == 2 && s_ui.sel >= 3) {
            ui_delete_selected_mod(s_ui.sel);
            return 0;
        }
        if (wp == VK_TAB) {
            s_ui.tab = (s_ui.tab + 1) % TAB_COUNT;
            s_ui.sel = 0; s_ui.scroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (wp >= '1' && wp <= '4') {
            s_ui.tab = (int)(wp - '1');
            s_ui.sel = 0; s_ui.scroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == IDT_UI_POLL) {
            static int s_tick = 0;
            if ((++s_tick % 16) == 0 && (s_ui.tab == 1 || s_ui.tab == 3))
                InvalidateRect(hwnd, NULL, FALSE);
            if (s_ui.rebind_idx >= 0) {
                for (int vk = 8; vk <= 254; vk++) {
                    if (vk == VK_F1 || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU)
                        continue;
                    unsigned char down = (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
                    if (down && !s_ui.prev_down[vk]) {
                        int idx = s_ui.rebind_idx;
                        s_ui.rebind_idx = -1;
                        if (vk == VK_DELETE) {
                            cellPad_set_bind_vk(idx, 0);
                            if (s_ui.host.on_save) s_ui.host.on_save();
                        } else if (vk != VK_ESCAPE) {
                            cellPad_set_bind_vk(idx, vk);
                            if (s_ui.host.on_save) s_ui.host.on_save();
                        }
                        InvalidateRect(hwnd, NULL, FALSE);
                        break;
                    }
                    s_ui.prev_down[vk] = down;
                }
            }
            return 0;
        }
        break;
    case WM_CLOSE:
        krbw_settings_ui_close();
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, IDT_UI_POLL);
        s_ui.rebind_idx = -1;
        s_ui.hwnd = NULL;
        cellPad_set_ui_capture(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* ---------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------*/
void krbw_settings_ui_close(void)
{
    s_ui.rebind_idx = -1;
    cellPad_set_ui_capture(0);
    if (s_ui.hwnd && IsWindow(s_ui.hwnd)) {
        KillTimer(s_ui.hwnd, IDT_UI_POLL);
        DestroyWindow(s_ui.hwnd);
    }
    s_ui.hwnd = NULL;
    if (s_ui.parent && IsWindow(s_ui.parent)) {
        SetForegroundWindow(s_ui.parent);
        SetFocus(s_ui.parent);
    }
}

int krbw_settings_ui_is_open(void)
{
    return (s_ui.hwnd && IsWindow(s_ui.hwnd)) ? 1 : 0;
}

void krbw_settings_ui_toggle(HWND parent, const KrbwSettingsHost* host)
{
    if (krbw_settings_ui_is_open()) {
        krbw_settings_ui_close();
        return;
    }
    if (!host) return;

    static int s_cls = 0;
    HINSTANCE hInst = GetModuleHandle(NULL);
    if (!s_cls) {
        WNDCLASSEXA wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = krbw_ui_wndproc;
        wc.hInstance     = hInst;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = "krbw_minimal_settings_overlay";
        RegisterClassExA(&wc);
        s_cls = 1;
    }

    if (!s_ui.f_title) {
        s_ui.f_title = CreateFontA(-28, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        s_ui.f_tab = CreateFontA(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        s_ui.f_bold = CreateFontA(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        s_ui.f_item = CreateFontA(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        s_ui.f_small = CreateFontA(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    }

    s_ui.parent     = parent;
    s_ui.host       = *host;
    s_ui.hover_tab  = -1;
    s_ui.hover_row  = -1;
    s_ui.rebind_idx = -1;
    s_ui.toast[0]   = '\0';

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (parent && IsWindow(parent)) {
        RECT pr;
        if (GetWindowRect(parent, &pr)) {
            x = pr.left + ((pr.right - pr.left) - UI_W) / 2;
            y = pr.top  + ((pr.bottom - pr.top) - UI_H) / 2;
        }
    }

    s_ui.hwnd = CreateWindowExA(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        "krbw_minimal_settings_overlay",
        "SETTINGS",
        WS_POPUP | WS_VISIBLE,
        x, y, UI_W, UI_H,
        parent, NULL, hInst, NULL);
    if (!s_ui.hwnd) return;

    SetLayeredWindowAttributes(s_ui.hwnd, 0, UI_ALPHA, LWA_ALPHA);
    cellPad_set_ui_capture(1);
    SetTimer(s_ui.hwnd, IDT_UI_POLL, 30, NULL);
    SetForegroundWindow(s_ui.hwnd);
    SetFocus(s_ui.hwnd);
    InvalidateRect(s_ui.hwnd, NULL, FALSE);
}

#endif /* _WIN32 */
