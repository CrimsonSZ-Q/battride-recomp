/*
 * krbw_settings_ui.h - Minimalist Translucent F1 Settings Overlay
 * Styled with Kamen Rider: Battride War accents (Midnight Navy, Crimson, Rider Cyan, Gold).
 * Shared by both Direct3D 12 and Vulkan backends.
 */
#ifndef KRBW_SETTINGS_UI_H
#define KRBW_SETTINGS_UI_H

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KrbwSettingsHost {
    int*  p_renderer;      /* 0=Direct3D 12, 1=Vulkan */
    int*  p_shader_cache;  /* 0/1 */
    int*  p_vsync;         /* 0/1 */
    int*  p_fullscreen;    /* 0=windowed, 1=borderless */
    int*  p_show_fps;      /* 0/1 */
    int*  p_res_idx;       /* 0..3 (720p/900p/1080p/1440p) */
    int*  p_fps_idx;       /* 0=60, 1=30, 2=Uncapped */
    int*  p_res_scale;     /* 0=1x(720p), 1=1.5x(1080p), 2=2x(1440p), 3=3x(4K) */
    int*  p_aniso_level;   /* 0=Auto(Off), 1=2x, 2=4x, 3=8x, 4=16x */
    int*  p_fxaa_mode;     /* 0=Off, 1=FXAA 3.11 */
    int*  p_fsr_mode;      /* 0=Off, 1=AMD FSR 1.0 (EASU + RCAS) */
    int*  p_fsr_sharpness; /* 0..10 (0%..100%, default 8=80%) */
    int*  p_frame_gen;     /* 0=Off, 1=GPU Frame Gen 2x */
    int*  p_shadows;       /* 0=Off (FPS boost), 1=On (Cast Shadows) */
    int*  p_gpu_idx;       /* 0=Auto (High Performance), 1..gpu_count-1 */
    const char* const* gpu_names; /* index 0 = "Auto (High Performance)", 1.. = GPUs */
    int   gpu_count;
    int   active_renderer; /* 0=D3D12 currently running, 1=Vulkan currently running */

    void (*on_save)(void);
    void (*on_apply_window_mode)(void);
    void (*on_clear_cache)(void);
    void (*on_get_status)(char* buf, size_t buf_sz);
} KrbwSettingsHost;

/* Toggle the translucent minimalist F1 Settings overlay centered over `parent`. */
void krbw_settings_ui_toggle(HWND parent, const KrbwSettingsHost* host);

/* Close the overlay if currently open. */
void krbw_settings_ui_close(void);

/* Returns 1 if the overlay window is currently open. */
int  krbw_settings_ui_is_open(void);

/* Scroll the currently open settings tab via mouse wheel delta (e.g. +/-120). */
void krbw_settings_ui_mouse_wheel(int delta);

#ifdef __cplusplus
}
#endif
#endif /* _WIN32 */
#endif /* KRBW_SETTINGS_UI_H */
