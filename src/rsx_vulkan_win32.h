/*
 * Native Windows Batched Vulkan 1.0 RSX Backend for Kamen Rider: Battride War
 */
#ifndef KRBW_RSX_VULKAN_WIN32_H
#define KRBW_RSX_VULKAN_WIN32_H

#include "ps3emu/ps3types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize Vulkan 1.0 device, Win32 surface, swapchain, and register as RSX backend.
 * Returns 0 on success, -1 on failure (caller can fall back to D3D12). */
int  rsx_vulkan_win32_init(u32 width, u32 height, const char* title);

/* Shutdown Vulkan resources and destroy window. */
void rsx_vulkan_win32_shutdown(void);

/* Pump Win32 messages (including F1 settings menu). Returns -1 if window closed. */
int  rsx_vulkan_win32_pump_messages(void);

/* Present accumulated RSX draws in one batched Vulkan command buffer submission. */
void rsx_vulkan_win32_present(void);

/* Return configured FPS limit (60, 30, or 0 for uncapped). */
int  rsx_vulkan_win32_get_fps_limit(void);

/* Return 1 if krbw_settings.ini (or KRBW_RENDERER=vulkan) requests Vulkan. */
int  rsx_vulkan_win32_is_selected_in_config(void);

#ifdef __cplusplus
}
#endif
#endif /* KRBW_RSX_VULKAN_WIN32_H */
