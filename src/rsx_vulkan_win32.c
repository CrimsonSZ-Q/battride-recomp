/*
 * Native Windows Batched Vulkan 1.0 RSX Backend for Kamen Rider: Battride War
 *
 * Cleanroom implementation:
 *  - Dynamically loads vulkan-1.dll (no Vulkan SDK required)
 *  - Compiles decompiled RSX VP/FP HLSL -> Vulkan 1.0 SPIR-V via dxcompiler.dll
 *  - Batches all draws per frame into ONE VkCommandBuffer + ONE vkQueueSubmit
 *  - Supports MRT offscreen render targets, hardware index buffers + batch
 *    merging, vertex textures (TXL bone skinning), dynamic FP constants (b1),
 *    on-disk SPIR-V shader cache, and the F1 Settings/Controls menu.
 */
#ifdef _WIN32

#include "rsx_vulkan_win32.h"
#include "vk_win32_min.h"
#include "dxc_spirv.h"

#include "rsx_commands.h"
#include "rsx_primitives.h"
#include "rsx_vertex_fetch.h"
#include "rsx_texture_layout.h"
#include "rsx_vp_decompiler.h"
#include "rsx_fp_decompiler.h"
#include "krbw_settings_ui.h"
#include "../ps3recomp/libs/input/cellPad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---------------------------------------------------------------------------
 * Constants & Limits (matching D3D12 backend)
 * -------------------------------------------------------------------------*/
#define VK_MAX_FRAMES      2
#define VK_MAX_SWAP_IMGS   4
#define VK_MAX_VERTICES    524288u
#define VK_MAX_INDICES     (VK_MAX_VERTICES * 3u)
#define VK_MAX_DRAWS       3072u
#define VK_VERT_STRIDE     256u
#define VK_CB_STRIDE       8448u
#define VK_FPCB_MAX_CONSTS 128
#define VK_FPCB_STRIDE     2048u
#define VK_MAX_TEX_UNITS   16
#define VK_MAX_VTEX_UNITS  4
#define VK_TEX_SLOTS       512
#define VK_MAX_OFF_RTS     32
#define VK_VS_CACHE        256
#define VK_PS_CACHE        1024
#define VK_PSO_CACHE       1024
#define VK_RP_CACHE        32
#define VK_STAGING_SIZE    (32u * 1024u * 1024u)

#define KRBW_SETTINGS_FILE     "krbw_settings.ini"
#define KRBW_VK_SC_FILE        "krbw_vk_shader_cache.bin"
#define KRBW_VK_SC_MAGIC       0x4B565343u /* 'KVSC' */
#define KRBW_VK_SC_VERSION     1u

/* ---------------------------------------------------------------------------
 * Dynamic Vulkan Function Pointers
 * -------------------------------------------------------------------------*/
#define VK_GLOBAL_FNS(X) X(vkCreateInstance)
#define VK_INSTANCE_FNS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceFeatures) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkCreateWin32SurfaceKHR) X(vkDestroySurfaceKHR) \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define VK_DEVICE_FNS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkQueueSubmit) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) \
    X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) \
    X(vkCmdBindDescriptorSets) X(vkCmdSetViewport) X(vkCmdSetScissor) \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdClearAttachments) \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage)

#define VK_DECL(fn) static PFN_##fn p##fn;
static HMODULE s_vk_dll = NULL;
static PFN_vkGetInstanceProcAddr pvkGetInstanceProcAddr = NULL;
VK_GLOBAL_FNS(VK_DECL)
VK_INSTANCE_FNS(VK_DECL)
VK_DEVICE_FNS(VK_DECL)

/* ---------------------------------------------------------------------------
 * Internal Data Structures
 * -------------------------------------------------------------------------*/
typedef struct { float v[4]; } VkVPSlot;

typedef struct {
    u32 off, raw, w, h, fmt, pitch, ctrl1, mips;
    int cube, set;
} VkTexBinding;

typedef struct {
    u32 off, raw, w, h, fmt, pitch;
    int set;
} VkVTexBinding;

typedef struct {
    u32 vb_byte_offset;
    u32 vertex_count;
    int indexed;
    u32 ib_first;
    u32 index_count;
    u32 fp_addr;
    int fp_exp32;
    u32 begin_epoch;
    u32 cull;
    u32 cmask;
    int blend;
    u32 blend_key;
    int vs_idx;
    u32 cb_slot;
    u32 rt_off;
    u32 rt_mrt[3];
    u32 rt_w, rt_h, rt_fmt;
    u32 vp_x, vp_y, vp_w, vp_h;
    int is_clear;
    float cc[4];
    u32 clear_mask;
    float clear_z;
    u8 clear_s;
    u8 use_vbc;
    VkTexBinding  tex[VK_MAX_TEX_UNITS];
    VkVTexBinding vtex[VK_MAX_VTEX_UNITS];
    int tex_rt[VK_MAX_TEX_UNITS];
    int tex_slot[VK_MAX_TEX_UNITS];
    int vtex_slot[VK_MAX_VTEX_UNITS];
} VkDrawRecord;

typedef struct {
    VkImage        img;
    VkDeviceMemory mem;
    VkImageView    view;
    VkFormat       fmt;
    u32            off, w, h;
    int            used;
} VkOffRT;

typedef struct {
    VkImage        img;
    VkDeviceMemory mem;
    VkImageView    view;
    VkFormat       vkfmt;
    u32            key, off, w, h, fmt, pitch, ctrl1, csum;
    int            cube, used;
} VkTexSlot;

typedef struct {
    u32            hash;
    VkShaderModule mod;
    int            uses_c03;
} VkVSEntry;

typedef struct {
    u32            uhash;
    int            exp32;
    u32            cube_mask;
    VkShaderModule mod;
} VkPSEntry;

typedef struct {
    u32            vs_hash;
    u32            ps_hash;
    int            exp32;
    u32            cube_mask;
    u32            blend;
    int            nrt;
    VkFormat       rtfmt;
    u32            cmask;
    u32            cull;
    int            is_swap;
    VkPipeline     pipe;
} VkPSOEntry;

typedef struct {
    int          nrt;
    VkFormat     fmt;
    int          is_swap;
    VkRenderPass rp;
} VkRPEntry;

typedef struct {
    VkRenderPass  rp;
    VkImageView   views[5];
    u32           nviews;
    u32           w, h;
    VkFramebuffer fb;
} VkFBEntry;
#define VK_FB_CACHE 64

#define VK_VBC_MAX_VERTS   524288u
#define VK_VBC_MAX_INDICES 4194304u
#define VK_VBC_HASH_SIZE   4096u

typedef struct {
    u64 key_hash, vb_csum, ib_csum;
    u32 ib_ea, first, count, prim, min_i, span;
    u32 vb_base_vert, ib_first, idx_count;
    u8  valid;
} VkVBCEntry;

typedef struct {
    HWND hwnd;
    u32  width, height;
    int  window_closed;
    int  initialized;
    char title_base[128];

    VkInstance       instance;
    VkPhysicalDevice phys;
    VkDevice         device;
    VkQueue          queue;
    uint32_t         qfam;
    VkPhysicalDeviceMemoryProperties mem_props;
    char             gpu_name[256];

    VkSurfaceKHR     surface;
    VkSwapchainKHR   swapchain;
    VkFormat         swap_fmt;
    VkExtent2D       swap_ext;
    u32              swap_img_count;
    VkImage          swap_imgs[VK_MAX_SWAP_IMGS];
    VkImageView      swap_views[VK_MAX_SWAP_IMGS];
    int              swap_inited[VK_MAX_SWAP_IMGS];

    VkImage          depth_img;
    VkDeviceMemory   depth_mem;
    VkImageView      depth_view;
    VkFormat         depth_fmt;

    VkSampler        samp_linear;
    VkSampler        samp_point;
    VkImage          dummy_img;
    VkDeviceMemory   dummy_mem;
    VkImageView      dummy_view;
    VkImage          dummy_cube_img;
    VkDeviceMemory   dummy_cube_mem;
    VkImageView      dummy_cube_view;

    VkDescriptorSetLayout dsl_arr;
    VkDescriptorSetLayout dsl_sep;
    VkPipelineLayout      pl_arr;
    VkPipelineLayout      pl_sep;
    VkDescriptorPool      dpool[VK_MAX_FRAMES];

    VkCommandPool    cmd_pool[VK_MAX_FRAMES];
    VkCommandBuffer  cmd_buf[VK_MAX_FRAMES];
    VkFence          fence[VK_MAX_FRAMES];
    VkSemaphore      sem_acq[VK_MAX_FRAMES];
    VkSemaphore      sem_ren[VK_MAX_FRAMES];
    int              parity;

    /* Double-buffered host-visible streams */
    VkBuffer         vp_vb;   VkDeviceMemory vp_vb_mem;   void* vp_vb_mapped;   u32 vp_vb_offset;
    VkBuffer         vp_ib;   VkDeviceMemory vp_ib_mem;   void* vp_ib_mapped;   u32 vp_ib_offset;
    VkBuffer         vbc_vb;  VkDeviceMemory vbc_vb_mem;  void* vbc_vb_mapped;  u32 vbc_vb_cursor;
    VkBuffer         vbc_ib;  VkDeviceMemory vbc_ib_mem;  void* vbc_ib_mapped;  u32 vbc_ib_cursor;
    u32              vbc_used_slots;
    int              vbc_need_reset;
    VkVBCEntry*      vbc_table;
    u64              vbc_hits, vbc_misses;
    VkBuffer         vp_cb;   VkDeviceMemory vp_cb_mem;   void* vp_cb_mapped;
    VkBuffer         vp_fpcb; VkDeviceMemory vp_fpcb_mem; void* vp_fpcb_mapped;
    VkBuffer         staging; VkDeviceMemory staging_mem; void* staging_mapped; u32 staging_off;

    /* Caches */
    VkOffRT          off_rt[VK_MAX_OFF_RTS];
    VkTexSlot        tex[VK_TEX_SLOTS];
    VkVSEntry        vs[VK_VS_CACHE];   int vs_n;
    VkPSEntry        ps[VK_PS_CACHE];   int ps_n;
    VkPSOEntry       pso[VK_PSO_CACHE]; int pso_n;
    VkRPEntry        rp[VK_RP_CACHE];   int rp_n;
    VkFBEntry        fb[VK_FB_CACHE];   int fb_n;

    /* Per-frame draw recording */
    const rsx_state* current_rsx_state;
    VkTexBinding     cur_texs[VK_MAX_TEX_UNITS];
    VkDrawRecord     draws[VK_MAX_DRAWS];
    u32              draw_count;
    u32              merge_first_end;
    int              merge_prev_draw;
    float            clear_color[4];

    u64              frame_count;
    u64              last_fps_time;
    u32              fps;
    int              need_swapchain_recreate;
} VkState;

static VkState s_vk;

/* ---------------------------------------------------------------------------
 * Settings & F1 Menu (shared krbw_settings.ini format with D3D12 backend)
 * -------------------------------------------------------------------------*/
#define IDC_VK_RENDERER     1020
#define IDC_VK_SHADER_CACHE 1001
#define IDC_VK_CLEAR_CACHE  1002
#define IDC_VK_CLOSE        1003
#define IDC_VK_VSYNC        1004
#define IDC_VK_FULLSCREEN   1005
#define IDC_VK_SHOW_FPS     1006
#define IDC_VK_RESOLUTION   1007
#define IDC_VK_FPS_LIMIT    1008
#define IDC_VK_CTRL_MODE    1009
#define IDC_VK_KEYBINDS     1010
#define IDC_VK_REBIND       1011
#define IDC_VK_RESET_KEYS   1012
#define IDT_VK_POLL         2001

typedef struct { u32 w, h; const char* label; } VkResPreset;
static const VkResPreset s_vk_res_presets[] = {
    { 1280,  720, "1280 x 720 (720p)"   },
    { 1600,  900, "1600 x 900 (900p)"   },
    { 1920, 1080, "1920 x 1080 (1080p)" },
    { 2560, 1440, "2560 x 1440 (1440p)" },
};
static const int s_vk_fps_presets[] = { 60, 30, 0 };
static const char* s_vk_fps_labels[] = { "60 FPS (Default)", "30 FPS", "Uncapped" };
static const char* s_vk_renderer_labels[] = { "Direct3D 12", "Vulkan (Restart to Apply)" };
static const char* s_vk_ctrl_labels[] = {
    "Auto (XInput + DS4/HID + KB)",
    "XInput (Xbox Controller)",
    "DualShock 4 / DualSense (HID)",
    "Keyboard Only"
};

static int   s_vk_cfg_renderer     = 1; /* 0=d3d12, 1=vulkan */
static int   s_vk_cfg_shader_cache = 1;
static int   s_vk_cfg_vsync        = 1;
static int   s_vk_cfg_fullscreen   = 0;
static int   s_vk_cfg_show_fps     = 1;
static int   s_vk_cfg_res_idx      = 0;
static int   s_vk_cfg_fps_idx      = 0;
static int   s_vk_cfg_res_scale    = 0;
static int   s_vk_cfg_aniso_level  = 0;
static int   s_vk_cfg_fxaa_mode    = 0;
static int   s_vk_cfg_fsr_mode     = 0;
static int   s_vk_cfg_fsr_sharpness= 8;
static int   s_vk_cfg_frame_gen    = 0;
static int   s_vk_cfg_shadows      = 1;
static int   s_vk_cfg_gpu_idx      = 0;
#define KRBW_VK_MAX_GPUS 8
static char        s_vk_gpu_buf[KRBW_VK_MAX_GPUS][128];
static const char* s_vk_gpu_ptrs[KRBW_VK_MAX_GPUS] = { "Auto (High Performance)" };
static int         s_vk_gpu_count = 1;
static HWND  s_vk_set_hwnd         = NULL;
static HWND  s_vk_cmb_ren          = NULL;
static HWND  s_vk_chk_sc           = NULL;
static HWND  s_vk_chk_vsync        = NULL;
static HWND  s_vk_chk_fs           = NULL;
static HWND  s_vk_chk_fps          = NULL;
static HWND  s_vk_cmb_res          = NULL;
static HWND  s_vk_cmb_fps          = NULL;
static HWND  s_vk_lbl_info         = NULL;
static HWND  s_vk_cmb_ctrl         = NULL;
static HWND  s_vk_lbl_dev          = NULL;
static HWND  s_vk_lst_binds        = NULL;
static HWND  s_vk_lbl_rebind       = NULL;
static int   s_vk_rebind_idx       = -1;
static u8    s_vk_rebind_prev[256];
static HFONT s_vk_set_font         = NULL;

int rsx_vulkan_win32_is_selected_in_config(void)
{
    const char* env = getenv("KRBW_RENDERER");
    if (env && *env) {
        if (_stricmp(env, "vulkan") == 0 || _stricmp(env, "vk") == 0) return 1;
        if (_stricmp(env, "d3d12") == 0 || _stricmp(env, "dx12") == 0) return 0;
    }
    FILE* f = fopen(KRBW_SETTINGS_FILE, "r");
    if (!f) return 0;
    char line[256];
    int use_vk = 0;
    while (fgets(line, sizeof(line), f)) {
        char val[64] = {0};
        if (sscanf(line, "renderer = %63s", val) == 1 ||
            sscanf(line, "renderer=%63s", val) == 1) {
            if (_stricmp(val, "vulkan") == 0 || _stricmp(val, "vk") == 0) use_vk = 1;
            else use_vk = 0;
        }
    }
    fclose(f);
    return use_vk;
}

int rsx_vulkan_win32_get_fps_limit(void)
{
    if (s_vk_cfg_fps_idx >= 0 && s_vk_cfg_fps_idx < 3)
        return s_vk_fps_presets[s_vk_cfg_fps_idx];
    return 60;
}

static void vk_settings_load(void)
{
    FILE* f = fopen(KRBW_SETTINGS_FILE, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        int val = 0;
        char sval[64] = {0};
        if (sscanf(line, "renderer = %63s", sval) == 1 ||
            sscanf(line, "renderer=%63s", sval) == 1) {
            s_vk_cfg_renderer = (_stricmp(sval, "vulkan") == 0) ? 1 : 0;
        } else if (sscanf(line, "shader_cache = %d", &val) == 1 || sscanf(line, "shader_cache=%d", &val) == 1) {
            s_vk_cfg_shader_cache = val ? 1 : 0;
        } else if (sscanf(line, "vsync = %d", &val) == 1 || sscanf(line, "vsync=%d", &val) == 1) {
            s_vk_cfg_vsync = val ? 1 : 0;
        } else if (sscanf(line, "fullscreen = %d", &val) == 1 || sscanf(line, "fullscreen=%d", &val) == 1) {
            s_vk_cfg_fullscreen = val ? 1 : 0;
        } else if (sscanf(line, "show_fps = %d", &val) == 1 || sscanf(line, "show_fps=%d", &val) == 1) {
            s_vk_cfg_show_fps = val ? 1 : 0;
        } else if (sscanf(line, "resolution = %d", &val) == 1 || sscanf(line, "resolution=%d", &val) == 1) {
            if (val >= 0 && val < 4) s_vk_cfg_res_idx = val;
        } else if (sscanf(line, "fps_limit = %d", &val) == 1 || sscanf(line, "fps_limit=%d", &val) == 1) {
            for (int i = 0; i < 3; i++) if (s_vk_fps_presets[i] == val) { s_vk_cfg_fps_idx = i; break; }
        } else if (sscanf(line, "res_scale = %d", &val) == 1 || sscanf(line, "res_scale=%d", &val) == 1) {
            if (val >= 0 && val < 4) s_vk_cfg_res_scale = val;
        } else if (sscanf(line, "aniso_level = %d", &val) == 1 || sscanf(line, "aniso_level=%d", &val) == 1) {
            if (val >= 0 && val < 5) s_vk_cfg_aniso_level = val;
        } else if (sscanf(line, "fxaa_mode = %d", &val) == 1 || sscanf(line, "fxaa_mode=%d", &val) == 1) {
            s_vk_cfg_fxaa_mode = val ? 1 : 0;
        } else if (sscanf(line, "fsr_mode = %d", &val) == 1 || sscanf(line, "fsr_mode=%d", &val) == 1) {
            s_vk_cfg_fsr_mode = val ? 1 : 0;
        } else if (sscanf(line, "fsr_sharpness = %d", &val) == 1 || sscanf(line, "fsr_sharpness=%d", &val) == 1) {
            if (val >= 0 && val <= 10) s_vk_cfg_fsr_sharpness = val;
        } else if (sscanf(line, "frame_gen = %d", &val) == 1 || sscanf(line, "frame_gen=%d", &val) == 1) {
            s_vk_cfg_frame_gen = val ? 1 : 0;
        } else if (sscanf(line, "shadows = %d", &val) == 1 || sscanf(line, "shadows=%d", &val) == 1) {
            s_vk_cfg_shadows = val ? 1 : 0;
        } else if (sscanf(line, "gpu_idx = %d", &val) == 1 || sscanf(line, "gpu_idx=%d", &val) == 1) {
            if (val >= 0 && val < KRBW_VK_MAX_GPUS) s_vk_cfg_gpu_idx = val;
        }
    }
    fclose(f);
    cellPad_load_config_file(KRBW_SETTINGS_FILE);
}

static void vk_settings_save(void)
{
    FILE* f = fopen(KRBW_SETTINGS_FILE, "w");
    if (!f) return;
    fprintf(f, "[graphics]\n");
    fprintf(f, "renderer=%s\n",       s_vk_cfg_renderer ? "vulkan" : "d3d12");
    fprintf(f, "shader_cache=%d\n",   s_vk_cfg_shader_cache ? 1 : 0);
    fprintf(f, "vsync=%d\n",          s_vk_cfg_vsync        ? 1 : 0);
    fprintf(f, "fullscreen=%d\n",     s_vk_cfg_fullscreen   ? 1 : 0);
    fprintf(f, "resolution=%d\n",     s_vk_cfg_res_idx);
    fprintf(f, "fps_limit=%d\n",      rsx_vulkan_win32_get_fps_limit());
    fprintf(f, "show_fps=%d\n",       s_vk_cfg_show_fps     ? 1 : 0);
    fprintf(f, "res_scale=%d\n",      s_vk_cfg_res_scale);
    fprintf(f, "aniso_level=%d\n",    s_vk_cfg_aniso_level);
    fprintf(f, "fxaa_mode=%d\n",      s_vk_cfg_fxaa_mode    ? 1 : 0);
    fprintf(f, "fsr_mode=%d\n",       s_vk_cfg_fsr_mode     ? 1 : 0);
    fprintf(f, "fsr_sharpness=%d\n",  s_vk_cfg_fsr_sharpness);
    fprintf(f, "frame_gen=%d\n",      s_vk_cfg_frame_gen    ? 1 : 0);
    fprintf(f, "shadows=%d\n",        s_vk_cfg_shadows      ? 1 : 0);
    fprintf(f, "gpu_idx=%d\n",        s_vk_cfg_gpu_idx);
    cellPad_save_config_section(f);
    fclose(f);
}

static void vk_apply_window_mode(void)
{
    if (!s_vk.hwnd || !IsWindow(s_vk.hwnd)) return;
    HMONITOR mon = MonitorFromWindow(s_vk.hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoA(mon, &mi);
    if (s_vk_cfg_fullscreen) {
        SetWindowLongA(s_vk.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(s_vk.hwnd, HWND_TOP,
                     mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        int idx = (s_vk_cfg_res_idx >= 0 && s_vk_cfg_res_idx < 4) ? s_vk_cfg_res_idx : 0;
        RECT wr = { 0, 0, (LONG)s_vk_res_presets[idx].w, (LONG)s_vk_res_presets[idx].h };
        AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
        int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
        int wx = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - ww) / 2;
        int wy = mi.rcWork.top  + ((mi.rcWork.bottom - mi.rcWork.top) - wh) / 2;
        SetWindowLongA(s_vk.hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(s_vk.hwnd, HWND_NOTOPMOST, wx, wy, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    s_vk.need_swapchain_recreate = 1;
}

static void vk_refresh_binds_list(int keep_sel)
{
    if (!s_vk_lst_binds || !IsWindow(s_vk_lst_binds)) return;
    int top = (int)SendMessageA(s_vk_lst_binds, LB_GETTOPINDEX, 0, 0);
    SendMessageA(s_vk_lst_binds, LB_RESETCONTENT, 0, 0);
    int n = cellPad_get_bind_count();
    for (int i = 0; i < n; i++) {
        char row[128];
        if (i == s_vk_rebind_idx)
            snprintf(row, sizeof(row), "%s\t[ Press any key... ]", cellPad_get_bind_label(i));
        else
            snprintf(row, sizeof(row), "%s\t%s", cellPad_get_bind_label(i), cellPad_get_bind_key_name(i));
        SendMessageA(s_vk_lst_binds, LB_ADDSTRING, 0, (LPARAM)row);
    }
    if (keep_sel >= 0 && keep_sel < n) SendMessageA(s_vk_lst_binds, LB_SETCURSEL, (WPARAM)keep_sel, 0);
    if (top >= 0) SendMessageA(s_vk_lst_binds, LB_SETTOPINDEX, (WPARAM)top, 0);
}

static void vk_update_status_text(void)
{
    if (s_vk_lbl_info && IsWindow(s_vk_lbl_info)) {
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "Active: Vulkan 1.0 (%s)\n"
                 "Shaders: %d VS, %d PS, %d PSO%s",
                 s_vk.gpu_name[0] ? s_vk.gpu_name : "GPU",
                 s_vk.vs_n, s_vk.ps_n, s_vk.pso_n,
                 (s_vk_cfg_renderer == 0) ? "  [Restart -> D3D12]" : "");
        SetWindowTextA(s_vk_lbl_info, buf);
    }
    if (s_vk_cmb_res && IsWindow(s_vk_cmb_res))
        EnableWindow(s_vk_cmb_res, s_vk_cfg_fullscreen ? FALSE : TRUE);
    if (s_vk_lbl_dev && IsWindow(s_vk_lbl_dev)) {
        char dbuf[128];
        snprintf(dbuf, sizeof(dbuf), "Active Input: %s", cellPad_get_active_device_name());
        SetWindowTextA(s_vk_lbl_dev, dbuf);
    }
}

static void vk_start_rebind(int idx)
{
    if (idx < 0 || idx >= cellPad_get_bind_count()) return;
    s_vk_rebind_idx = idx;
    for (int vk = 0; vk < 256; vk++)
        s_vk_rebind_prev[vk] = (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
    if (s_vk_lbl_rebind && IsWindow(s_vk_lbl_rebind)) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Press key for [%s]  (Esc=Cancel, Del=Unbind)", cellPad_get_bind_label(idx));
        SetWindowTextA(s_vk_lbl_rebind, msg);
    }
    vk_refresh_binds_list(idx);
}

static void vk_cancel_rebind(void)
{
    int prev = s_vk_rebind_idx;
    s_vk_rebind_idx = -1;
    if (s_vk_lbl_rebind && IsWindow(s_vk_lbl_rebind))
        SetWindowTextA(s_vk_lbl_rebind, "Double-click an action or click Rebind Key");
    vk_refresh_binds_list(prev);
}

static void vk_settings_close(void)
{
    s_vk_rebind_idx = -1;
    cellPad_set_ui_capture(0);
    if (s_vk_set_hwnd && IsWindow(s_vk_set_hwnd)) {
        KillTimer(s_vk_set_hwnd, IDT_VK_POLL);
        DestroyWindow(s_vk_set_hwnd);
    }
    s_vk_set_hwnd = s_vk_cmb_ren = s_vk_chk_sc = s_vk_chk_vsync = s_vk_chk_fs = NULL;
    s_vk_chk_fps = s_vk_cmb_res = s_vk_cmb_fps = s_vk_lbl_info = NULL;
    s_vk_cmb_ctrl = s_vk_lbl_dev = s_vk_lst_binds = s_vk_lbl_rebind = NULL;
    if (s_vk.hwnd && IsWindow(s_vk.hwnd)) { SetForegroundWindow(s_vk.hwnd); SetFocus(s_vk.hwnd); }
}

static LRESULT CALLBACK vk_settings_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND: {
        WORD id = LOWORD(wp), code = HIWORD(wp);
        if (id == IDC_VK_RENDERER && code == CBN_SELCHANGE) {
            int sel = (int)SendMessageA(s_vk_cmb_ren, CB_GETCURSEL, 0, 0);
            if (sel == 0 || sel == 1) { s_vk_cfg_renderer = sel; vk_settings_save(); vk_update_status_text(); }
            return 0;
        }
        if (id == IDC_VK_SHADER_CACHE) {
            s_vk_cfg_shader_cache = (SendMessageA(s_vk_chk_sc, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            vk_settings_save(); vk_update_status_text(); return 0;
        }
        if (id == IDC_VK_VSYNC) {
            s_vk_cfg_vsync = (SendMessageA(s_vk_chk_vsync, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            vk_settings_save(); s_vk.need_swapchain_recreate = 1; return 0;
        }
        if (id == IDC_VK_FULLSCREEN) {
            s_vk_cfg_fullscreen = (SendMessageA(s_vk_chk_fs, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            vk_settings_save(); vk_apply_window_mode(); vk_update_status_text(); return 0;
        }
        if (id == IDC_VK_SHOW_FPS) {
            s_vk_cfg_show_fps = (SendMessageA(s_vk_chk_fps, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            vk_settings_save(); return 0;
        }
        if (id == IDC_VK_RESOLUTION && code == CBN_SELCHANGE) {
            int sel = (int)SendMessageA(s_vk_cmb_res, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < 4) { s_vk_cfg_res_idx = sel; vk_settings_save(); vk_apply_window_mode(); }
            return 0;
        }
        if (id == IDC_VK_FPS_LIMIT && code == CBN_SELCHANGE) {
            int sel = (int)SendMessageA(s_vk_cmb_fps, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < 3) { s_vk_cfg_fps_idx = sel; vk_settings_save(); }
            return 0;
        }
        if (id == IDC_VK_CTRL_MODE && code == CBN_SELCHANGE) {
            int sel = (int)SendMessageA(s_vk_cmb_ctrl, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < 4) { cellPad_set_controller_mode(sel); vk_settings_save(); vk_update_status_text(); }
            return 0;
        }
        if (id == IDC_VK_KEYBINDS && code == LBN_DBLCLK) {
            int sel = (int)SendMessageA(s_vk_lst_binds, LB_GETCURSEL, 0, 0);
            if (sel >= 0) vk_start_rebind(sel);
            return 0;
        }
        if (id == IDC_VK_REBIND) {
            int sel = (int)SendMessageA(s_vk_lst_binds, LB_GETCURSEL, 0, 0);
            if (sel >= 0) vk_start_rebind(sel);
            return 0;
        }
        if (id == IDC_VK_RESET_KEYS) {
            cellPad_reset_default_binds(); vk_settings_save(); vk_cancel_rebind(); return 0;
        }
        if (id == IDC_VK_CLEAR_CACHE) {
            DeleteFileA(KRBW_VK_SC_FILE); vk_update_status_text(); return 0;
        }
        if (id == IDC_VK_CLOSE) { vk_settings_close(); return 0; }
        break;
    }
    case WM_TIMER:
        if (wp == IDT_VK_POLL) {
            static int s_t = 0;
            if ((++s_t % 12) == 0) vk_update_status_text();
            if (s_vk_rebind_idx >= 0) {
                for (int vk = 8; vk <= 254; vk++) {
                    if (vk == VK_F1 || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) continue;
                    u8 down = (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
                    if (down && !s_vk_rebind_prev[vk]) {
                        int idx = s_vk_rebind_idx;
                        if (vk == VK_ESCAPE) vk_cancel_rebind();
                        else if (vk == VK_DELETE) { cellPad_set_bind_vk(idx, 0); vk_settings_save(); vk_cancel_rebind(); }
                        else { cellPad_set_bind_vk(idx, vk); vk_settings_save(); vk_cancel_rebind(); }
                        break;
                    }
                    s_vk_rebind_prev[vk] = down;
                }
            }
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (s_vk_rebind_idx >= 0) return 0;
        if (wp == VK_F1 || wp == VK_ESCAPE) { vk_settings_close(); return 0; }
        break;
    case WM_CLOSE: vk_settings_close(); return 0;
    case WM_DESTROY:
        KillTimer(hwnd, IDT_VK_POLL);
        s_vk_rebind_idx = -1;
        cellPad_set_ui_capture(0);
        s_vk_set_hwnd = NULL;
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void vk_ui_clear_cache(void)
{
    DeleteFileA(KRBW_VK_SC_FILE);
}

static void vk_ui_get_status(char* buf, size_t sz)
{
    snprintf(buf, sz, "Vulkan (%d VS, %d PS, %d PSO)", s_vk.vs_n, s_vk.ps_n, s_vk.pso_n);
}

static void vk_settings_toggle(HWND parent)
{
    KrbwSettingsHost host;
    memset(&host, 0, sizeof(host));
    host.p_renderer           = &s_vk_cfg_renderer;
    host.p_shader_cache       = &s_vk_cfg_shader_cache;
    host.p_vsync              = &s_vk_cfg_vsync;
    host.p_fullscreen         = &s_vk_cfg_fullscreen;
    host.p_show_fps           = &s_vk_cfg_show_fps;
    host.p_res_idx            = &s_vk_cfg_res_idx;
    host.p_fps_idx            = &s_vk_cfg_fps_idx;
    host.p_res_scale          = &s_vk_cfg_res_scale;
    host.p_aniso_level        = &s_vk_cfg_aniso_level;
    host.p_fxaa_mode          = &s_vk_cfg_fxaa_mode;
    host.p_fsr_mode           = &s_vk_cfg_fsr_mode;
    host.p_fsr_sharpness      = &s_vk_cfg_fsr_sharpness;
    host.p_frame_gen          = &s_vk_cfg_frame_gen;
    host.p_shadows            = &s_vk_cfg_shadows;
    host.p_gpu_idx            = &s_vk_cfg_gpu_idx;
    host.gpu_names            = s_vk_gpu_ptrs;
    host.gpu_count            = s_vk_gpu_count;
    host.active_renderer      = 1;
    host.on_save              = vk_settings_save;
    host.on_apply_window_mode = vk_apply_window_mode;
    host.on_clear_cache       = vk_ui_clear_cache;
    host.on_get_status        = vk_ui_get_status;
    krbw_settings_ui_toggle(parent, &host);
    return;
#if 0
    if (s_vk_set_hwnd && IsWindow(s_vk_set_hwnd)) { vk_settings_close(); return; }
    static int s_reg = 0;
    HINSTANCE hInst = GetModuleHandle(NULL);
    if (!s_reg) {
        WNDCLASSEXA wc = {0};
        wc.cbSize = sizeof(wc); wc.lpfnWndProc = vk_settings_wndproc;
        wc.hInstance = hInst; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "krbw_vk_settings_wnd";
        RegisterClassExA(&wc); s_reg = 1;
    }
    if (!s_vk_set_font) {
        s_vk_set_font = CreateFontA(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    }
    const int w = 780, h = 420;
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    RECT pr;
    if (parent && GetWindowRect(parent, &pr)) {
        x = pr.left + ((pr.right - pr.left) - w) / 2;
        y = pr.top  + ((pr.bottom - pr.top) - h) / 2;
    }
    s_vk_set_hwnd = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "krbw_vk_settings_wnd",
        "Kamen Rider: Battride War Settings [Vulkan] (F1 to Close)",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, w, h, parent, NULL, hInst, NULL);
    if (!s_vk_set_hwnd) return;
    cellPad_set_ui_capture(1);

    HWND grp_g = CreateWindowExA(0, "BUTTON", "Graphics (Vulkan)", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 12, 10, 382, 360, s_vk_set_hwnd, NULL, hInst, NULL);
    HWND lbl_ren = CreateWindowExA(0, "STATIC", "Renderer API:", WS_CHILD | WS_VISIBLE, 26, 36, 110, 22, s_vk_set_hwnd, NULL, hInst, NULL);
    s_vk_cmb_ren = CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 140, 32, 240, 100, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_RENDERER, hInst, NULL);
    for (int i = 0; i < 2; i++) SendMessageA(s_vk_cmb_ren, CB_ADDSTRING, 0, (LPARAM)s_vk_renderer_labels[i]);
    SendMessageA(s_vk_cmb_ren, CB_SETCURSEL, (WPARAM)s_vk_cfg_renderer, 0);

    s_vk_chk_sc = CreateWindowExA(0, "BUTTON", "Shader Cache (SPIR-V disk cache)", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 26, 66, 355, 24, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_SHADER_CACHE, hInst, NULL);
    SendMessageA(s_vk_chk_sc, BM_SETCHECK, s_vk_cfg_shader_cache ? BST_CHECKED : BST_UNCHECKED, 0);
    s_vk_chk_vsync = CreateWindowExA(0, "BUTTON", "VSync (FIFO / Immediate)", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 26, 94, 355, 24, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_VSYNC, hInst, NULL);
    SendMessageA(s_vk_chk_vsync, BM_SETCHECK, s_vk_cfg_vsync ? BST_CHECKED : BST_UNCHECKED, 0);
    s_vk_chk_fs = CreateWindowExA(0, "BUTTON", "Borderless Fullscreen (Alt+Enter)", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 26, 122, 355, 24, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_FULLSCREEN, hInst, NULL);
    SendMessageA(s_vk_chk_fs, BM_SETCHECK, s_vk_cfg_fullscreen ? BST_CHECKED : BST_UNCHECKED, 0);
    s_vk_chk_fps = CreateWindowExA(0, "BUTTON", "Show FPS in Window Title Bar", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 26, 150, 355, 24, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_SHOW_FPS, hInst, NULL);
    SendMessageA(s_vk_chk_fps, BM_SETCHECK, s_vk_cfg_show_fps ? BST_CHECKED : BST_UNCHECKED, 0);

    HWND lbl_res = CreateWindowExA(0, "STATIC", "Window Resolution:", WS_CHILD | WS_VISIBLE, 26, 186, 138, 22, s_vk_set_hwnd, NULL, hInst, NULL);
    s_vk_cmb_res = CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 168, 182, 212, 140, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_RESOLUTION, hInst, NULL);
    for (int i = 0; i < 4; i++) SendMessageA(s_vk_cmb_res, CB_ADDSTRING, 0, (LPARAM)s_vk_res_presets[i].label);
    SendMessageA(s_vk_cmb_res, CB_SETCURSEL, (WPARAM)s_vk_cfg_res_idx, 0);

    HWND lbl_fps = CreateWindowExA(0, "STATIC", "FPS Limit:", WS_CHILD | WS_VISIBLE, 26, 220, 138, 22, s_vk_set_hwnd, NULL, hInst, NULL);
    s_vk_cmb_fps = CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 168, 216, 212, 120, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_FPS_LIMIT, hInst, NULL);
    for (int i = 0; i < 3; i++) SendMessageA(s_vk_cmb_fps, CB_ADDSTRING, 0, (LPARAM)s_vk_fps_labels[i]);
    SendMessageA(s_vk_cmb_fps, CB_SETCURSEL, (WPARAM)s_vk_cfg_fps_idx, 0);

    s_vk_lbl_info = CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE, 26, 254, 355, 44, s_vk_set_hwnd, NULL, hInst, NULL);
    HWND btn_clr = CreateWindowExA(0, "BUTTON", "Clear Shader Cache", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 26, 326, 150, 28, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_CLEAR_CACHE, hInst, NULL);
    HWND btn_cls = CreateWindowExA(0, "BUTTON", "Close (F1)", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 270, 326, 110, 28, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_CLOSE, hInst, NULL);

    HWND grp_c = CreateWindowExA(0, "BUTTON", "Controls (XInput / DualShock 4 / Keyboard)", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 406, 10, 352, 360, s_vk_set_hwnd, NULL, hInst, NULL);
    HWND lbl_cm = CreateWindowExA(0, "STATIC", "Input Mode:", WS_CHILD | WS_VISIBLE, 420, 36, 82, 22, s_vk_set_hwnd, NULL, hInst, NULL);
    s_vk_cmb_ctrl = CreateWindowExA(0, "COMBOBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 506, 32, 238, 140, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_CTRL_MODE, hInst, NULL);
    for (int i = 0; i < 4; i++) SendMessageA(s_vk_cmb_ctrl, CB_ADDSTRING, 0, (LPARAM)s_vk_ctrl_labels[i]);
    SendMessageA(s_vk_cmb_ctrl, CB_SETCURSEL, (WPARAM)cellPad_get_controller_mode(), 0);
    s_vk_lbl_dev = CreateWindowExA(0, "STATIC", "Active Input: Keyboard", WS_CHILD | WS_VISIBLE, 420, 62, 324, 20, s_vk_set_hwnd, NULL, hInst, NULL);
    s_vk_lst_binds = CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_USETABSTOPS, 420, 86, 324, 206, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_KEYBINDS, hInst, NULL);
    { INT tabs[1] = { 96 }; SendMessageA(s_vk_lst_binds, LB_SETTABSTOPS, 1, (LPARAM)tabs); }
    s_vk_lbl_rebind = CreateWindowExA(0, "STATIC", "Double-click an action or click Rebind Key", WS_CHILD | WS_VISIBLE, 420, 298, 324, 20, s_vk_set_hwnd, NULL, hInst, NULL);
    HWND btn_rb = CreateWindowExA(0, "BUTTON", "Rebind Key", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 420, 326, 150, 28, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_REBIND, hInst, NULL);
    HWND btn_rs = CreateWindowExA(0, "BUTTON", "Reset Defaults", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 594, 326, 150, 28, s_vk_set_hwnd, (HMENU)(INT_PTR)IDC_VK_RESET_KEYS, hInst, NULL);

    if (s_vk_set_font) {
        HWND all[] = { grp_g, lbl_ren, s_vk_cmb_ren, s_vk_chk_sc, s_vk_chk_vsync, s_vk_chk_fs, s_vk_chk_fps,
                       lbl_res, s_vk_cmb_res, lbl_fps, s_vk_cmb_fps, s_vk_lbl_info, btn_clr, btn_cls,
                       grp_c, lbl_cm, s_vk_cmb_ctrl, s_vk_lbl_dev, s_vk_lst_binds, s_vk_lbl_rebind, btn_rb, btn_rs };
        for (size_t i = 0; i < sizeof(all)/sizeof(all[0]); i++)
            SendMessageA(all[i], WM_SETFONT, (WPARAM)s_vk_set_font, TRUE);
    }
    vk_refresh_binds_list(0);
    vk_update_status_text();
    SetTimer(s_vk_set_hwnd, IDT_VK_POLL, 30, NULL);
    SetForegroundWindow(s_vk_set_hwnd);
#endif
}

/* ---------------------------------------------------------------------------
 * Vulkan Memory, Buffer, Image & Barrier Helpers
 * -------------------------------------------------------------------------*/
static uint32_t vk_find_mem(uint32_t bits, VkFlags req)
{
    for (uint32_t i = 0; i < s_vk.mem_props.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (s_vk.mem_props.memoryTypes[i].propertyFlags & req) == req)
            return i;
    }
    return ~0u;
}

static int vk_create_buffer(VkDeviceSize sz, VkFlags usage, VkFlags mem_flags,
                            VkBuffer* out_buf, VkDeviceMemory* out_mem, void** out_map)
{
    VkBufferCreateInfo bi = {0};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size  = sz; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (pvkCreateBuffer(s_vk.device, &bi, NULL, out_buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr;
    pvkGetBufferMemoryRequirements(s_vk.device, *out_buf, &mr);
    uint32_t mt = vk_find_mem(mr.memoryTypeBits, mem_flags);
    if (mt == ~0u) return -1;
    VkMemoryAllocateInfo ai = {0};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size; ai.memoryTypeIndex = mt;
    if (pvkAllocateMemory(s_vk.device, &ai, NULL, out_mem) != VK_SUCCESS) return -1;
    if (pvkBindBufferMemory(s_vk.device, *out_buf, *out_mem, 0) != VK_SUCCESS) return -1;
    if (out_map) {
        if (pvkMapMemory(s_vk.device, *out_mem, 0, sz, 0, out_map) != VK_SUCCESS) return -1;
    }
    return 0;
}

static int vk_create_image_2d(u32 w, u32 h, VkFormat fmt, VkFlags usage, int cube,
                              VkImage* out_img, VkDeviceMemory* out_mem, VkImageView* out_view,
                              VkFlags aspect, VkComponentMapping* swizzle)
{
    VkImageCreateInfo ii = {0};
    ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.flags         = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0u;
    ii.imageType     = VK_IMAGE_TYPE_2D;
    ii.format        = fmt;
    ii.extent.width  = w; ii.extent.height = h; ii.extent.depth = 1;
    ii.mipLevels     = 1;
    ii.arrayLayers   = cube ? 6u : 1u;
    ii.samples       = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = usage;
    ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (pvkCreateImage(s_vk.device, &ii, NULL, out_img) != VK_SUCCESS) return -1;

    VkMemoryRequirements mr;
    pvkGetImageMemoryRequirements(s_vk.device, *out_img, &mr);
    uint32_t mt = vk_find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == ~0u) mt = vk_find_mem(mr.memoryTypeBits, 0);
    if (mt == ~0u) return -1;
    VkMemoryAllocateInfo ai = {0};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size; ai.memoryTypeIndex = mt;
    if (pvkAllocateMemory(s_vk.device, &ai, NULL, out_mem) != VK_SUCCESS) return -1;
    if (pvkBindImageMemory(s_vk.device, *out_img, *out_mem, 0) != VK_SUCCESS) return -1;

    if (out_view) {
        VkImageViewCreateInfo vi = {0};
        vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image    = *out_img;
        vi.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        vi.format   = fmt;
        if (swizzle) vi.components = *swizzle;
        vi.subresourceRange.aspectMask     = aspect;
        vi.subresourceRange.baseMipLevel   = 0;
        vi.subresourceRange.levelCount     = 1;
        vi.subresourceRange.baseArrayLayer = 0;
        vi.subresourceRange.layerCount     = cube ? 6u : 1u;
        if (pvkCreateImageView(s_vk.device, &vi, NULL, out_view) != VK_SUCCESS) return -1;
    }
    return 0;
}

static void vk_img_barrier(VkCommandBuffer cb, VkImage img, VkFlags aspect, u32 layers,
                           VkImageLayout old_l, VkImageLayout new_l,
                           VkFlags src_acc, VkFlags dst_acc,
                           VkFlags src_stg, VkFlags dst_stg)
{
    VkImageMemoryBarrier b = {0};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_acc; b.dstAccessMask = dst_acc;
    b.oldLayout = old_l; b.newLayout = new_l;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = layers;
    pvkCmdPipelineBarrier(cb, src_stg, dst_stg, 0, 0, NULL, 0, NULL, 1, &b);
}

/* ---------------------------------------------------------------------------
 * RSX State Helpers (Blend, Cull, RT Format, Checksum, FastVtxPlan)
 * -------------------------------------------------------------------------*/
static VkFormat vk_rt_format(u32 rsx_sfmt)
{
    u32 cf = rsx_sfmt & 0x1Fu;
    if (cf == 0x0Bu) return VK_FORMAT_R16G16B16A16_SFLOAT;
    if (cf == 0x0Cu) return VK_FORMAT_R32G32B32A32_SFLOAT;
    if (cf == 0x0Du) return VK_FORMAT_R32_SFLOAT;
    return VK_FORMAT_R8G8B8A8_UNORM;
}

static u32 vk_cull_key(const rsx_state* st)
{
    if (!st || !st->cull_face_enable) return 0;
    u32 k = 1u;
    if (st->cull_face == 0x0404u) k |= 2u; /* FRONT */
    if (st->front_face == 0x0901u) k |= 4u;     /* CW -> CCW in Vulkan */
    return k;
}

static u32 vk_blend_key(const rsx_state* st, int enable)
{
    if (!enable || !st) return 0;
    u32 srgb = st->blend_sfactor & 0xFFFFu;
    u32 sa   = (st->blend_sfactor >> 16) & 0xFFFFu;
    u32 drgb = st->blend_dfactor & 0xFFFFu;
    u32 da   = (st->blend_dfactor >> 16) & 0xFFFFu;
    u32 eq   = st->blend_equation & 0xFFFFu;
    return ((srgb & 0xFFu)) | ((drgb & 0xFFu) << 8) | ((sa & 0xFFu) << 16) | ((da & 0xFFu) << 24) | ((eq == 0x800Au ? 1u : eq == 0x800Bu ? 2u : 0u) << 28);
}

static VkBlendFactor rsx_bf_to_vk(u32 f)
{
    switch (f) {
    case 0x0000: return VK_BLEND_FACTOR_ZERO;
    case 0x0001: return VK_BLEND_FACTOR_ONE;
    case 0x0300: return VK_BLEND_FACTOR_SRC_COLOR;
    case 0x0301: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x0302: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 0x0303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x0304: return VK_BLEND_FACTOR_DST_ALPHA;
    case 0x0305: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 0x0306: return VK_BLEND_FACTOR_DST_COLOR;
    case 0x0307: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x0308: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default:     return VK_BLEND_FACTOR_ONE;
    }
}

static u32 vk_fnv1a(const u8* p, u32 n)
{
    u32 h = 2166136261u;
    for (u32 i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static u32 vk_tex_csum(const u8* base, u32 nbytes)
{
    u32 h = 2166136261u;
    u32 step = nbytes / 128u;
    if (step < 1u) step = 1u;
    for (u32 i = 0; i < nbytes; i += step) { h ^= base[i]; h *= 16777619u; }
    return h;
}

static u32 vk_current_rt_off(u32* out_w, u32* out_h, u32 mrt[3])
{
    extern int cellGcmOffsetIsDisplay(u32 offset);
    const rsx_state* st = s_vk.current_rsx_state;
    if (mrt) mrt[0] = mrt[1] = mrt[2] = 0;
    if (!st) { if (out_w) *out_w = s_vk.width; if (out_h) *out_h = s_vk.height; return 0; }
    if (out_w) *out_w = st->surface_clip_w ? st->surface_clip_w : s_vk.width;
    if (out_h) *out_h = st->surface_clip_h ? st->surface_clip_h : s_vk.height;
    if (st->color_target == 0) return st->surface_zeta_offset ? st->surface_zeta_offset : 0xDEAD0000u;
    u32 o0 = (st->color_target == 2) ? st->surface_color_offset[1] : st->surface_color_offset[0];
    if (st->color_target == 0x13u || st->color_target == 0x17u || st->color_target == 0x1Fu) {
        if (mrt) {
            mrt[0] = st->surface_color_offset[1];
            if (st->color_target >= 0x17u) mrt[1] = st->surface_color_offset[2];
            if (st->color_target >= 0x1Fu) mrt[2] = st->surface_color_offset[3];
        }
    }
    if (!o0 || cellGcmOffsetIsDisplay(o0)) return 0;
    return o0;
}

/* ---------------------------------------------------------------------------
 * Fast Pre-Resolved Vertex Fetcher (same as optimized D3D12 path)
 * -------------------------------------------------------------------------*/
typedef struct {
    float tmpl[64];
    int   n_active;
    int   idx[16];
    u32   stride[16], type[16], size[16], freq[16];
    int   freq_mod[16], is_local[16];
    u32   raw_off[16];
    const u8* direct[16];
    u32   direct_base_vi[16];
} VkFastVtxPlan;

static void vk_fast_vtx_init(VkFastVtxPlan* p, const rsx_state* st, u32 min_vi, u32 max_vi)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    memcpy(p->tmpl, st->vertex_data4f, 64 * sizeof(float));
    p->n_active = 0;
    if (!vm_base) return;
    for (int i = 0; i < 16; i++) {
        const rsx_vertex_attrib* a = &st->vertex_attribs[i];
        if (!a->enabled || a->stride == 0) continue;
        int k = p->n_active++;
        p->idx[k]      = i;
        p->stride[k]   = a->stride;
        p->type[k]     = a->type;
        p->size[k]     = (a->size && a->size <= 4) ? a->size : 4u;
        p->freq[k]     = a->frequency;
        p->freq_mod[k] = (st->frequency_divider_op & (1u << i)) ? 1 : 0;
        p->is_local[k] = ((a->offset & 0x80000000u) == 0);
        p->raw_off[k]  = a->offset & 0x7FFFFFFFu;
        p->direct[k]   = NULL;
        p->direct_base_vi[k] = 0;

        u32 emin = min_vi, emax = max_vi;
        if (a->frequency > 1) {
            if (p->freq_mod[k]) { emin = 0; emax = a->frequency - 1; }
            else { emin = min_vi / a->frequency; emax = max_vi / a->frequency; }
        }
        u32 off0 = p->raw_off[k] + emin * a->stride;
        u32 span = (emax >= emin) ? (emax - emin) * a->stride : 0;
        if (p->is_local[k]) {
            p->direct[k] = vm_base + cellGcmResolveLocated(1, off0);
            p->direct_base_vi[k] = emin;
        } else if (span < 0x100000u) {
            u32 ea0 = cellGcmResolveLocated(0, off0);
            u32 ea1 = cellGcmResolveLocated(0, off0 + span + a->stride);
            if (ea1 == ea0 + span + a->stride) {
                p->direct[k] = vm_base + ea0;
                p->direct_base_vi[k] = emin;
            }
        }
    }
}

static inline void vk_fast_vtx_fetch(const VkFastVtxPlan* plan, u32 vi, VkVPSlot* dst16)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    float vbuf[64];
    memcpy(vbuf, plan->tmpl, sizeof(vbuf));
    for (int k = 0; k < plan->n_active; k++) {
        u32 ei = vi;
        if (plan->freq[k] > 1)
            ei = plan->freq_mod[k] ? (vi % plan->freq[k]) : (vi / plan->freq[k]);
        const u8* p = plan->direct[k]
            ? (plan->direct[k] + (u64)(ei - plan->direct_base_vi[k]) * plan->stride[k])
            : (vm_base + cellGcmResolveLocated(plan->is_local[k], plan->raw_off[k] + ei * plan->stride[k]));
        float* out = &vbuf[plan->idx[k] * 4];
        u32 n = plan->size[k];
        switch (plan->type[k]) {
        case 2:
            for (u32 c = 0; c < n; c++) { u32 w; memcpy(&w, p + c*4, 4); w = _byteswap_ulong(w); memcpy(&out[c], &w, 4); }
            break;
        case 3:
            for (u32 c = 0; c < n; c++) {
                u16 h = (u16)((p[c*2] << 8) | p[c*2 + 1]);
                u32 sgn = (h >> 15) & 1u, exp = (h >> 10) & 0x1Fu, man = h & 0x3FFu, f;
                if (exp == 0) f = sgn << 31;
                else if (exp == 31) f = (sgn << 31) | 0x7F800000u | (man << 13);
                else f = (sgn << 31) | ((exp - 15u + 127u) << 23) | (man << 13);
                memcpy(&out[c], &f, 4);
            }
            break;
        case 4:
            for (u32 c = 0; c < n; c++) out[c] = (float)p[c] * (1.0f / 255.0f);
            break;
        case 1:
            for (u32 c = 0; c < n; c++) out[c] = (float)(s16)((p[c*2] << 8) | p[c*2 + 1]) * (1.0f / 32767.0f);
            break;
        case 5:
            for (u32 c = 0; c < n; c++) out[c] = (float)(s16)((p[c*2] << 8) | p[c*2 + 1]);
            break;
        case 6: {
            u32 w; memcpy(&w, p, 4); w = _byteswap_ulong(w);
            s32 x = (s32)(w << 21) >> 21, y = (s32)(w << 10) >> 21, z = (s32)w >> 22;
            out[0] = (float)x * (1.0f / 1023.0f);
            out[1] = (float)y * (1.0f / 1023.0f);
            out[2] = (float)z * (1.0f / 511.0f);
            out[3] = 1.0f;
            break;
        }
        case 7:
            for (u32 c = 0; c < n; c++) out[c] = (float)p[c];
            break;
        default:
            for (u32 c = 0; c < n; c++) { u32 w; memcpy(&w, p + c*4, 4); w = _byteswap_ulong(w); memcpy(&out[c], &w, 4); }
            break;
        }
    }
    memcpy(dst16, vbuf, sizeof(vbuf));
}

/* ---------------------------------------------------------------------------
 * SPIR-V Disk Shader Cache & Shader / Pipeline Compilation
 * -------------------------------------------------------------------------*/
typedef struct { u32 type, k0, k1, k2, word_count; } VkSCRec;

static void vk_sc_save(u32 type, u32 k0, u32 k1, u32 k2, const u32* words, u32 wc)
{
    if (!s_vk_cfg_shader_cache || !words || !wc) return;
    FILE* f = fopen(KRBW_VK_SC_FILE, "ab");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    if (ftell(f) == 0) {
        u32 hdr[2] = { KRBW_VK_SC_MAGIC, KRBW_VK_SC_VERSION };
        fwrite(hdr, sizeof(u32), 2, f);
    }
    VkSCRec rec = { type, k0, k1, k2, wc };
    fwrite(&rec, sizeof(rec), 1, f);
    fwrite(words, sizeof(u32), wc, f);
    fclose(f);
}

static void vk_sc_preload(void)
{
    if (!s_vk_cfg_shader_cache) return;
    FILE* f = fopen(KRBW_VK_SC_FILE, "rb");
    if (!f) return;
    u32 hdr[2] = {0};
    if (fread(hdr, sizeof(u32), 2, f) != 2 || hdr[0] != KRBW_VK_SC_MAGIC || hdr[1] != KRBW_VK_SC_VERSION) {
        fclose(f); DeleteFileA(KRBW_VK_SC_FILE); return;
    }
    int nvs = 0, nps = 0;
    VkSCRec rec;
    while (fread(&rec, sizeof(rec), 1, f) == 1) {
        if (rec.word_count == 0 || rec.word_count > 1024 * 1024) break;
        u32* words = (u32*)malloc((size_t)rec.word_count * 4u);
        if (!words || fread(words, 4, rec.word_count, f) != rec.word_count) { free(words); break; }
        VkShaderModuleCreateInfo ci = {0};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = (size_t)rec.word_count * 4u;
        ci.pCode = words;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (pvkCreateShaderModule(s_vk.device, &ci, NULL, &mod) == VK_SUCCESS && mod) {
            if (rec.type == 1 && s_vk.vs_n < VK_VS_CACHE) {
                s_vk.vs[s_vk.vs_n].hash = rec.k0;
                s_vk.vs[s_vk.vs_n].uses_c03 = (int)rec.k1;
                s_vk.vs[s_vk.vs_n].mod = mod;
                s_vk.vs_n++; nvs++;
            } else if (rec.type == 2 && s_vk.ps_n < VK_PS_CACHE) {
                s_vk.ps[s_vk.ps_n].uhash = rec.k0;
                s_vk.ps[s_vk.ps_n].exp32 = (int)rec.k1;
                s_vk.ps[s_vk.ps_n].cube_mask = rec.k2;
                s_vk.ps[s_vk.ps_n].mod = mod;
                s_vk.ps_n++; nps++;
            } else {
                pvkDestroyShaderModule(s_vk.device, mod, NULL);
            }
        }
        free(words);
    }
    fclose(f);
    fprintf(stderr, "[vk-cache] Preloaded %d VS + %d PS SPIR-V modules\n", nvs, nps);
}

static int vk_get_vs(const rsx_state* st)
{
    if (!st || st->vp_ucode_bytes < 16) return -1;
    u32 vstart = st->transform_program_start * 16u;
    if (vstart >= st->vp_ucode_bytes) vstart = 0;
    const u8* vuc = st->vp_ucode + vstart;
    u32 vlen = st->vp_ucode_bytes - vstart;
    u32 instrs = rsx_vp_program_size_instrs(vuc, vlen);
    if (instrs) vlen = instrs * 16u;
    u32 hash = vk_fnv1a(vuc, vlen);

    for (int i = 0; i < s_vk.vs_n; i++)
        if (s_vk.vs[i].hash == hash) return i;
    if (s_vk.vs_n >= VK_VS_CACHE) return 0;

    u32 vtex_mask = 0;
    for (u32 o = 0; o + 16 <= vlen; o += 16) {
        u32 d1 = (u32)vuc[o+4] | ((u32)vuc[o+5]<<8) | ((u32)vuc[o+6]<<16) | ((u32)vuc[o+7]<<24);
        u32 d2 = (u32)vuc[o+8] | ((u32)vuc[o+9]<<8) | ((u32)vuc[o+10]<<16) | ((u32)vuc[o+11]<<24);
        u32 d3 = (u32)vuc[o+12]| ((u32)vuc[o+13]<<8)| ((u32)vuc[o+14]<<16)| ((u32)vuc[o+15]<<24);
        if (((d1 >> 22) & 0x1Fu) == 0x19u) vtex_mask |= 1u << ((d2 >> 8) & 3u);
        if (d3 & 1u) break;
    }

    static char hlsl[262144];
    int ni = rsx_vp_decompile_ex(vuc, vlen, vtex_mask, hlsl, sizeof(hlsl));
    if (ni <= 0) return -1;

    uint32_t* words = NULL; uint32_t wc = 0; char err[512] = {0};
    if (dxc_hlsl_to_spirv(hlsl, 1, &words, &wc, err, sizeof(err)) != 0) {
        static int _e = 0;
        if (_e < 8) { _e++; fprintf(stderr, "[vk] VS SPIR-V fail (hash=0x%08X): %s\n", hash, err); }
        return -1;
    }
    VkShaderModuleCreateInfo ci = {0};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = (size_t)wc * 4u; ci.pCode = words;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (pvkCreateShaderModule(s_vk.device, &ci, NULL, &mod) != VK_SUCCESS) { free(words); return -1; }
    int uses_c03 = (strstr(hlsl, "vp_c[0]") != NULL) ? 1 : 0;
    vk_sc_save(1, hash, (u32)uses_c03, 0, words, wc);
    free(words);

    int idx = s_vk.vs_n++;
    s_vk.vs[idx].hash = hash; s_vk.vs[idx].mod = mod; s_vk.vs[idx].uses_c03 = uses_c03;
    return idx;
}

static VkShaderModule vk_get_ps(u32 fp_addr, int exp32, u32 cube_mask, u32* out_uhash)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    if (!fp_addr || !vm_base) return VK_NULL_HANDLE;
    u32 off = cellGcmResolveLocated((fp_addr & 0x3u) == 1, fp_addr & ~0x3u);
    if (off == 0xFFFFFFFFu) return VK_NULL_HANDLE;

    static struct { u32 off; u32 uhash; u64 frame; } s_fhc[128];
    u32 hslot = (off >> 4) & 127u;
    u32 uhash;
    if (s_fhc[hslot].frame == (s_vk.frame_count + 1ull) && s_fhc[hslot].off == off) {
        uhash = s_fhc[hslot].uhash;
    } else {
        uhash = rsx_fp_code_hash(vm_base + off, 4096);
        s_fhc[hslot].off = off; s_fhc[hslot].uhash = uhash; s_fhc[hslot].frame = s_vk.frame_count + 1ull;
    }
    if (out_uhash) *out_uhash = uhash;

    for (int i = 0; i < s_vk.ps_n; i++)
        if (s_vk.ps[i].uhash == uhash && s_vk.ps[i].exp32 == exp32 && s_vk.ps[i].cube_mask == cube_mask)
            return s_vk.ps[i].mod;
    if (s_vk.ps_n >= VK_PS_CACHE) return VK_NULL_HANDLE;

    static char hlsl[RSX_FP_HLSL_BUFFER_SIZE];
    u32 fp_ctrl = exp32 ? CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS : 0u;
    u32 fp_nc = 0;
    int ni = rsx_fp_decompile_buffered_ex(vm_base + off, 4096, fp_ctrl, cube_mask, hlsl, sizeof(hlsl), &fp_nc);
    if (ni <= 0) return VK_NULL_HANDLE;

    uint32_t* words = NULL; uint32_t wc = 0; char err[512] = {0};
    if (dxc_hlsl_to_spirv(hlsl, 0, &words, &wc, err, sizeof(err)) != 0) {
        static int _e = 0;
        if (_e < 8) { _e++; fprintf(stderr, "[vk] PS SPIR-V fail (fp=0x%08X): %s\n", fp_addr, err); }
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci = {0};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = (size_t)wc * 4u; ci.pCode = words;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (pvkCreateShaderModule(s_vk.device, &ci, NULL, &mod) != VK_SUCCESS) { free(words); return VK_NULL_HANDLE; }
    vk_sc_save(2, uhash, (u32)exp32, cube_mask, words, wc);
    free(words);

    int idx = s_vk.ps_n++;
    s_vk.ps[idx].uhash = uhash; s_vk.ps[idx].exp32 = exp32; s_vk.ps[idx].cube_mask = cube_mask; s_vk.ps[idx].mod = mod;
    return mod;
}

static VkRenderPass vk_get_render_pass(int nrt, VkFormat fmt, int is_swap)
{
    if (nrt < 1) nrt = 1; if (nrt > 4) nrt = 4;
    for (int i = 0; i < s_vk.rp_n; i++)
        if (s_vk.rp[i].nrt == nrt && s_vk.rp[i].fmt == fmt && s_vk.rp[i].is_swap == is_swap)
            return s_vk.rp[i].rp;
    if (s_vk.rp_n >= VK_RP_CACHE) return VK_NULL_HANDLE;

    VkAttachmentDescription att[5];
    VkAttachmentReference cref[4];
    memset(att, 0, sizeof(att));
    for (int i = 0; i < nrt; i++) {
        att[i].format        = fmt;
        att[i].samples       = VK_SAMPLE_COUNT_1_BIT;
        att[i].loadOp        = VK_ATTACHMENT_LOAD_OP_LOAD;
        att[i].storeOp       = VK_ATTACHMENT_STORE_OP_STORE;
        att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[i].stencilStoreOp= VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[i].initialLayout = is_swap ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        att[i].finalLayout   = is_swap ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        cref[i].attachment   = (uint32_t)i;
        cref[i].layout       = is_swap ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    }
    att[nrt].format         = s_vk.depth_fmt;
    att[nrt].samples        = VK_SAMPLE_COUNT_1_BIT;
    att[nrt].loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[nrt].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att[nrt].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[nrt].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[nrt].initialLayout  = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    att[nrt].finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference dref = { (uint32_t)nrt, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

    VkSubpassDescription sp = {0};
    sp.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount    = (uint32_t)nrt;
    sp.pColorAttachments       = cref;
    sp.pDepthStencilAttachment = &dref;

    VkRenderPassCreateInfo rpci = {0};
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = (uint32_t)(nrt + 1);
    rpci.pAttachments    = att;
    rpci.subpassCount    = 1;
    rpci.pSubpasses      = &sp;
    VkRenderPass rp = VK_NULL_HANDLE;
    if (pvkCreateRenderPass(s_vk.device, &rpci, NULL, &rp) != VK_SUCCESS) return VK_NULL_HANDLE;
    int idx = s_vk.rp_n++;
    s_vk.rp[idx].nrt = nrt; s_vk.rp[idx].fmt = fmt; s_vk.rp[idx].is_swap = is_swap; s_vk.rp[idx].rp = rp;
    return rp;
}

static VkFramebuffer vk_get_framebuffer(VkRenderPass rp, const VkImageView* views, u32 nviews, u32 w, u32 h)
{
    for (int i = 0; i < s_vk.fb_n; i++) {
        if (s_vk.fb[i].rp == rp && s_vk.fb[i].nviews == nviews && s_vk.fb[i].w == w && s_vk.fb[i].h == h &&
            memcmp(s_vk.fb[i].views, views, nviews * sizeof(VkImageView)) == 0)
            return s_vk.fb[i].fb;
    }
    if (s_vk.fb_n >= VK_FB_CACHE) {
        pvkDestroyFramebuffer(s_vk.device, s_vk.fb[0].fb, NULL);
        memmove(&s_vk.fb[0], &s_vk.fb[1], (VK_FB_CACHE - 1) * sizeof(VkFBEntry));
        s_vk.fb_n--;
    }
    VkFramebufferCreateInfo fci = {0};
    fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fci.renderPass = rp; fci.attachmentCount = nviews; fci.pAttachments = views;
    fci.width = w; fci.height = h; fci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (pvkCreateFramebuffer(s_vk.device, &fci, NULL, &fb) != VK_SUCCESS) return VK_NULL_HANDLE;
    int idx = s_vk.fb_n++;
    s_vk.fb[idx].rp = rp; s_vk.fb[idx].nviews = nviews; s_vk.fb[idx].w = w; s_vk.fb[idx].h = h;
    memcpy(s_vk.fb[idx].views, views, nviews * sizeof(VkImageView));
    s_vk.fb[idx].fb = fb;
    return fb;
}

static VkPipeline vk_get_pso(int vs_idx, u32 fp_addr, int exp32, u32 cube_mask,
                             u32 blend_key, int nrt, VkFormat rtfmt, u32 cmask,
                             u32 cull, int is_swap, VkRenderPass rp)
{
    if (vs_idx < 0 || vs_idx >= s_vk.vs_n) return VK_NULL_HANDLE;
    u32 ps_hash = 0;
    VkShaderModule ps_mod = vk_get_ps(fp_addr, exp32, cube_mask, &ps_hash);
    if (!ps_mod) return VK_NULL_HANDLE;
    u32 vs_hash = s_vk.vs[vs_idx].hash;

    static int s_pso_fast[512];
    u32 pkey = (ps_hash ^ (vs_hash * 2654435761u) ^ (blend_key * 40503u) ^
                ((u32)rtfmt << 16) ^ (cmask << 8) ^ (cull << 4) ^ (cube_mask << 12) ^ ((u32)is_swap << 20)) & 511u;
    int fi = s_pso_fast[pkey];
    if (fi >= 0 && fi < s_vk.pso_n) {
        const VkPSOEntry* e = &s_vk.pso[fi];
        if (e->vs_hash == vs_hash && e->ps_hash == ps_hash && e->exp32 == exp32 &&
            e->cube_mask == cube_mask && e->blend == blend_key && e->nrt == nrt &&
            e->rtfmt == rtfmt && e->cmask == cmask && e->cull == cull && e->is_swap == is_swap)
            return e->pipe;
    }
    for (int i = 0; i < s_vk.pso_n; i++) {
        const VkPSOEntry* e = &s_vk.pso[i];
        if (e->ps_hash == ps_hash && e->vs_hash == vs_hash && e->exp32 == exp32 &&
            e->cube_mask == cube_mask && e->blend == blend_key && e->nrt == nrt &&
            e->rtfmt == rtfmt && e->cmask == cmask && e->cull == cull && e->is_swap == is_swap) {
            s_pso_fast[pkey] = i;
            return e->pipe;
        }
    }
    if (s_vk.pso_n >= VK_PSO_CACHE) return VK_NULL_HANDLE;

    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = s_vk.vs[vs_idx].mod; stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = ps_mod; stages[1].pName = "main";

    VkVertexInputBindingDescription vbd = { 0, VK_VERT_STRIDE, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription vad[16];
    for (u32 i = 0; i < 16; i++) {
        vad[i].location = i; vad[i].binding = 0;
        vad[i].format = VK_FORMAT_R32G32B32A32_SFLOAT; vad[i].offset = i * 16u;
    }
    VkPipelineVertexInputStateCreateInfo vi = {0};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vbd;
    vi.vertexAttributeDescriptionCount = 16; vi.pVertexAttributeDescriptions = vad;

    VkPipelineInputAssemblyStateCreateInfo ia = {0};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vps = {0};
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1; vps.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs = {0};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = (cull & 1u) ? ((cull & 2u) ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT) : VK_CULL_MODE_NONE;
    /* DXC -fvk-invert-y flips triangle winding in clip space, so invert FrontFace */
    rs.frontFace = (cull & 4u) ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds = {0};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = VK_TRUE;
    ds.depthWriteEnable = (blend_key == 0) ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState cba[4];
    memset(cba, 0, sizeof(cba));
    for (int i = 0; i < nrt; i++) {
        cba[i].colorWriteMask = cmask & 0xFu;
        if (blend_key != 0) {
            cba[i].blendEnable = VK_TRUE;
            cba[i].srcColorBlendFactor = rsx_bf_to_vk(blend_key & 0xFFu);
            cba[i].dstColorBlendFactor = rsx_bf_to_vk((blend_key >> 8) & 0xFFu);
            cba[i].srcAlphaBlendFactor = rsx_bf_to_vk((blend_key >> 16) & 0xFFu);
            cba[i].dstAlphaBlendFactor = rsx_bf_to_vk((blend_key >> 24) & 0xFFu);
            u32 eq = (blend_key >> 28) & 3u;
            cba[i].colorBlendOp = (eq == 1) ? VK_BLEND_OP_SUBTRACT : (eq == 2) ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
            cba[i].alphaBlendOp = cba[i].colorBlendOp;
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = {0};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = (uint32_t)nrt; cb.pAttachments = cba;

    VkDynamicState dyns[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = {0};
    dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyns;

    VkGraphicsPipelineCreateInfo pci = {0};
    pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount = 2; pci.pStages = stages;
    pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vps; pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms; pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb; pci.pDynamicState = &dy;
    pci.layout = cube_mask ? s_vk.pl_sep : s_vk.pl_arr;
    pci.renderPass = rp;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (pvkCreateGraphicsPipelines(s_vk.device, VK_NULL_HANDLE, 1, &pci, NULL, &pipe) != VK_SUCCESS)
        return VK_NULL_HANDLE;

    int idx = s_vk.pso_n++;
    VkPSOEntry* e = &s_vk.pso[idx];
    e->vs_hash = vs_hash; e->ps_hash = ps_hash; e->exp32 = exp32; e->cube_mask = cube_mask;
    e->blend = blend_key; e->nrt = nrt; e->rtfmt = rtfmt; e->cmask = cmask; e->cull = cull;
    e->is_swap = is_swap; e->pipe = pipe;
    s_pso_fast[pkey] = idx;
    return pipe;
}

/* ---------------------------------------------------------------------------
 * Offscreen Render Targets & Textures
 * -------------------------------------------------------------------------*/
static int vk_off_rt_find(u32 off)
{
    for (int i = 0; i < VK_MAX_OFF_RTS; i++)
        if (s_vk.off_rt[i].img && s_vk.off_rt[i].off == off) return i;
    return -1;
}

static int vk_off_rt_get(VkCommandBuffer cb, u32 off, u32 w, u32 h, u32 rsx_sfmt)
{
    if (!off || !w || !h) return -1;
    VkFormat fmt = vk_rt_format(rsx_sfmt);
    int slot = -1, free_slot = -1;
    for (int i = 0; i < VK_MAX_OFF_RTS; i++) {
        if (s_vk.off_rt[i].img && s_vk.off_rt[i].off == off) { slot = i; break; }
        if (!s_vk.off_rt[i].img && free_slot < 0) free_slot = i;
    }
    if (slot < 0) slot = (free_slot >= 0) ? free_slot : (VK_MAX_OFF_RTS - 1);
    VkOffRT* rt = &s_vk.off_rt[slot];
    if (rt->img && rt->w == w && rt->h == h && rt->fmt == fmt) {
        rt->used = 1; return slot;
    }
    if (rt->img) {
        pvkDeviceWaitIdle(s_vk.device);
        pvkDestroyImageView(s_vk.device, rt->view, NULL);
        pvkDestroyImage(s_vk.device, rt->img, NULL);
        pvkFreeMemory(s_vk.device, rt->mem, NULL);
        memset(rt, 0, sizeof(*rt));
    }
    VkFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (vk_create_image_2d(w, h, fmt, usage, 0, &rt->img, &rt->mem, &rt->view, VK_IMAGE_ASPECT_COLOR_BIT, NULL) != 0)
        return -1;
    rt->off = off; rt->w = w; rt->h = h; rt->fmt = fmt; rt->used = 1;
    vk_img_barrier(cb, rt->img, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                   0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    return slot;
}

static VkFormat vk_tex_format(rsx_texfmt tf)
{
    switch (tf) {
    case RSX_TEXFMT_R8G8B8A8:      return VK_FORMAT_R8G8B8A8_UNORM;
    case RSX_TEXFMT_R8G8:          return VK_FORMAT_R8G8_UNORM;
    case RSX_TEXFMT_BC1:           return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case RSX_TEXFMT_BC2:           return VK_FORMAT_BC2_UNORM_BLOCK;
    case RSX_TEXFMT_BC3:           return VK_FORMAT_BC3_UNORM_BLOCK;
    case RSX_TEXFMT_R16:           return VK_FORMAT_R16_UNORM;
    case RSX_TEXFMT_R16G16:        return VK_FORMAT_R16G16_UNORM;
    case RSX_TEXFMT_R16G16F:       return VK_FORMAT_R16G16_SFLOAT;
    case RSX_TEXFMT_R16G16B16A16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case RSX_TEXFMT_R32F:          return VK_FORMAT_R32_SFLOAT;
    case RSX_TEXFMT_R32G32B32A32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    default:                       return VK_FORMAT_R8_UNORM;
    }
}

static int vk_upload_tex_slot(VkCommandBuffer cb, u32 off, u32 w, u32 h, u32 fmt,
                              u32 guest_pitch, u32 ctrl1, int cube, u32 mips)
{
    extern uint8_t* vm_base;
    if (!off || !w || !h || !vm_base) return -1;
    rsx_tex_layout tl;
    rsx_texture_layout_pitched(fmt, w, h, guest_pitch, &tl);
    VkFormat vkfmt = vk_tex_format(tl.fmt);

    int slot = -1, freeslot = -1;
    for (int i = 0; i < VK_TEX_SLOTS; i++) {
        VkTexSlot* c = &s_vk.tex[i];
        if (c->img && c->key == off && c->w == w && c->h == h && c->fmt == fmt &&
            c->pitch == guest_pitch && c->cube == cube) {
            if (c->used) return i;
            u32 cs = vk_tex_csum(vm_base + off, tl.face_bytes);
            if (cs == c->csum) { c->used = 1; return i; }
            slot = i; break;
        }
        if (!c->used && freeslot < 0) freeslot = i;
    }
    if (slot < 0) slot = freeslot;
    if (slot < 0) return -1;

    u32 face_dst = tl.dst_row_bytes * tl.rows;
    u32 total_dst = face_dst * (cube ? 6u : 1u);
    u32 aligned_off = (s_vk.staging_off + 15u) & ~15u;
    if (aligned_off + total_dst > VK_STAGING_SIZE) return -1;

    VkTexSlot* t = &s_vk.tex[slot];
    if (t->img && (t->w != w || t->h != h || t->vkfmt != vkfmt || t->cube != cube)) {
        pvkDestroyImageView(s_vk.device, t->view, NULL);
        pvkDestroyImage(s_vk.device, t->img, NULL);
        pvkFreeMemory(s_vk.device, t->mem, NULL);
        memset(t, 0, sizeof(*t));
    }
    if (!t->img) {
        VkComponentMapping swz = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                   VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
        if (tl.fmt == RSX_TEXFMT_R8) {
            swz.r = VK_COMPONENT_SWIZZLE_R; swz.g = VK_COMPONENT_SWIZZLE_R;
            swz.b = VK_COMPONENT_SWIZZLE_R; swz.a = VK_COMPONENT_SWIZZLE_R;
        }
        if (vk_create_image_2d(w, h, vkfmt, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                               cube, &t->img, &t->mem, &t->view, VK_IMAGE_ASPECT_COLOR_BIT, &swz) != 0)
            return -1;
    }

    u8* dst = (u8*)s_vk.staging_mapped + aligned_off;
    u32 face_stride = cube ? rsx_texture_cube_face_stride(fmt, w, h, mips, guest_pitch) : 0;
    int argb_rgba = rsx_texture_argb_is_rgba();
    for (int f = 0; f < (cube ? 6 : 1); f++) {
        rsx_texture_decode(dst + (u32)f * face_dst, tl.dst_row_bytes,
                           vm_base + off + (u32)f * face_stride, w, h, &tl, argb_rgba);
    }
    s_vk.staging_off = aligned_off + total_dst;

    vk_img_barrier(cb, t->img, VK_IMAGE_ASPECT_COLOR_BIT, cube ? 6u : 1u,
                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy bic = {0};
    bic.bufferOffset = aligned_off;
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = cube ? 6u : 1u;
    bic.imageExtent.width = w; bic.imageExtent.height = h; bic.imageExtent.depth = 1;
    pvkCmdCopyBufferToImage(cb, s_vk.staging, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    vk_img_barrier(cb, t->img, VK_IMAGE_ASPECT_COLOR_BIT, cube ? 6u : 1u,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    t->key = off; t->off = off; t->w = w; t->h = h; t->fmt = fmt; t->vkfmt = vkfmt;
    t->pitch = guest_pitch; t->ctrl1 = ctrl1; t->cube = cube;
    t->csum = vk_tex_csum(vm_base + off, tl.face_bytes);
    t->used = 1;
    return slot;
}

/* ---------------------------------------------------------------------------
 * Draw Recording (RSX Backend Callbacks)
 * -------------------------------------------------------------------------*/
static void vk_record_cb(u32 slot, const VkDrawRecord* dr)
{
    const rsx_state* st = s_vk.current_rsx_state;
    if (!st || slot >= VK_MAX_DRAWS) return;

    if (s_vk.vp_fpcb_mapped) {
        float* ts_wc = (float*)((u8*)s_vk.vp_fpcb_mapped + ((u64)s_vk.parity * VK_MAX_DRAWS + slot) * VK_FPCB_STRIDE);
        float ts[VK_FPCB_MAX_CONSTS * 4];
        int nc = 0;
        if (dr && dr->fp_addr) {
            extern uint8_t* vm_base;
            extern u32 cellGcmResolveLocated(int, u32);
            u32 foff = cellGcmResolveLocated((dr->fp_addr & 0x3u) == 1, dr->fp_addr & ~0x3u);
            if (vm_base && foff != 0xFFFFFFFFu)
                nc = rsx_fp_extract_consts(vm_base + foff, 4096, ts, VK_FPCB_MAX_CONSTS);
        }
        if (nc > 0) {
            if (nc > VK_FPCB_MAX_CONSTS) nc = VK_FPCB_MAX_CONSTS;
            memcpy(ts_wc, ts, (size_t)nc * 16u);
        }
    }

    u8* dst = (u8*)s_vk.vp_cb_mapped + ((u64)s_vk.parity * VK_MAX_DRAWS + slot) * VK_CB_STRIDE;
    memcpy(dst, st->vertex_constants, RSX_MAX_VERTEX_CONSTANTS * 16u);
    /* Viewport scale/offset mapped to D3D/Vulkan clip space (DXC -fvk-invert-y handles Y flip). */
    float vp_xform[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    float tw = (dr && dr->rt_w) ? (float)dr->rt_w : (float)s_vk.width;
    float th = (dr && dr->rt_h) ? (float)dr->rt_h : (float)s_vk.height;
    float vsx = st->viewport_scale[0], vsy = st->viewport_scale[1], vsz = st->viewport_scale[2];
    float vox = st->viewport_offset[0], voy = st->viewport_offset[1], voz = st->viewport_offset[2];
    if (fabsf(vsx) > 1e-3f && fabsf(vsy) > 1e-3f) {
        float vx = (dr && dr->vp_w) ? (float)dr->vp_x : 0.0f;
        float vy = (dr && dr->vp_h) ? (float)dr->vp_y : 0.0f;
        float vw = (dr && dr->vp_w) ? (float)dr->vp_w : tw;
        float vh = (dr && dr->vp_h) ? (float)dr->vp_h : th;
        vp_xform[0] = vsx / (vw * 0.5f);
        vp_xform[1] = -vsy / (vh * 0.5f);
        vp_xform[2] = vsz;
        vp_xform[4] = ((vox - vx) / (vw * 0.5f)) - 1.0f;
        vp_xform[5] = 1.0f - ((voy - vy) / (vh * 0.5f));
        vp_xform[6] = voz;
    }
    memcpy(dst + RSX_MAX_VERTEX_CONSTANTS * 16u, vp_xform, sizeof(vp_xform));
}

static void vk_capture_draw_state(VkDrawRecord* dr, u32 rec_vb, u32 emitted, int indexed, u32 ib_first, u32 idx_count)
{
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    const rsx_state* st = s_vk.current_rsx_state;
    dr->vb_byte_offset = rec_vb;
    dr->vertex_count   = emitted;
    dr->indexed        = indexed;
    dr->use_vbc        = 0;
    dr->ib_first       = ib_first;
    dr->index_count    = idx_count;
    dr->is_clear       = 0;
    dr->fp_addr        = st ? st->shader_program : 0;
    dr->fp_exp32       = st ? ((st->shader_control & 0x40) != 0) : 1;
    dr->cull           = vk_cull_key(st);
    dr->begin_epoch    = st ? st->begin_epoch : 0;
    dr->cmask          = 0xFu;
    if (st) {
        u32 cm = st->color_mask;
        dr->cmask = ((cm & 0x00010000) ? 1u : 0u) | ((cm & 0x00000100) ? 2u : 0u) |
                    ((cm & 0x00000001) ? 4u : 0u) | ((cm & 0x01000000) ? 8u : 0u);
    }
    for (int u = 0; u < VK_MAX_TEX_UNITS; u++) {
        dr->tex[u] = s_vk.cur_texs[u];
        dr->tex_rt[u] = -1; dr->tex_slot[u] = -1;
    }
    for (int vu = 0; vu < VK_MAX_VTEX_UNITS; vu++) {
        dr->vtex[vu].set = 0; dr->vtex[vu].off = 0; dr->vtex_slot[vu] = -1;
        if (!st) continue;
        const rsx_texture_state* vt = &st->vertex_textures[vu];
        if (!((vt->control0 >> 31) & 1u)) continue;
        u32 vw = (vt->image_rect >> 16) & 0xFFFFu, vh = vt->image_rect & 0xFFFFu;
        if (!vw || !vh) continue;
        u32 voff = cellGcmResolveLocated((vt->format & 3u) != 2u, vt->offset);
        if (!voff) continue;
        dr->vtex[vu].off   = voff;
        dr->vtex[vu].raw   = vt->offset;
        dr->vtex[vu].w     = vw;
        dr->vtex[vu].h     = vh;
        dr->vtex[vu].fmt   = ((vt->format >> 8) & 0xFFu) | 0x20u;
        dr->vtex[vu].pitch = vt->control3 & 0xFFFFFu;
        dr->vtex[vu].set   = 1;
    }
    dr->vs_idx    = vk_get_vs(st);
    dr->blend     = st ? st->blend_enable : 0;
    dr->blend_key = vk_blend_key(st, dr->blend);
    dr->rt_off    = vk_current_rt_off(&dr->rt_w, &dr->rt_h, dr->rt_mrt);
    dr->rt_fmt    = st ? st->surface_format : 0;
    if (st) { dr->vp_x = st->viewport_x; dr->vp_y = st->viewport_y; dr->vp_w = st->viewport_w; dr->vp_h = st->viewport_h; }
    else    { dr->vp_x = dr->vp_y = dr->vp_w = dr->vp_h = 0; }
    dr->cb_slot   = s_vk.draw_count;
    vk_record_cb(s_vk.draw_count, dr);
    s_vk.draw_count++;
}

static void vk_render_frame(int present_swap);

static void vk_draw_arrays(void* ud, u32 primitive, u32 first, u32 count)
{
    (void)ud;
    if (!s_vk.initialized || !s_vk.vp_vb_mapped || count == 0 || count > VK_MAX_VERTICES) return;
    const rsx_state* st = s_vk.current_rsx_state;
    if (!st || !st->vertex_attribs[0].enabled || st->vp_ucode_bytes < 16) return;

    if (s_vk.draw_count >= VK_MAX_DRAWS - 4 ||
        (u64)s_vk.vp_vb_offset + (u64)count * 3u * VK_VERT_STRIDE >= (u64)VK_MAX_VERTICES * VK_VERT_STRIDE)
        vk_render_frame(0);

    u32 rec = s_vk.vp_vb_offset;
    VkVPSlot* out = (VkVPSlot*)((u8*)s_vk.vp_vb_mapped + (u64)s_vk.parity * VK_MAX_VERTICES * VK_VERT_STRIDE + rec);
    u32 maxv = (VK_MAX_VERTICES * VK_VERT_STRIDE - rec) / VK_VERT_STRIDE;
    u32 emitted = 0;

    if (primitive == RSX_PRIMITIVE_QUADS) {
        u32 quads = count / 4u;
        if (quads * 6u > maxv) quads = maxv / 6u;
        VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, first, quads ? first + quads * 4u - 1u : first);
        static const int qi[6] = {0, 1, 2, 0, 2, 3};
        for (u32 q = 0; q < quads; q++) {
            VkVPSlot c[4][16];
            for (u32 k = 0; k < 4; k++) vk_fast_vtx_fetch(&plan, first + q*4 + k, c[k]);
            for (int t = 0; t < 6; t++) { memcpy(&out[emitted*16], c[qi[t]], sizeof(c[0])); emitted++; }
        }
        s_vk.merge_prev_draw = 0;
    } else if (primitive == RSX_PRIMITIVE_TRIANGLES) {
        if (count > maxv) count = maxv - (maxv % 3u);
        VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, first, count ? first + count - 1u : first);
        for (u32 k = 0; k < count; k++) vk_fast_vtx_fetch(&plan, first + k, &out[k*16]);
        emitted = count;
    } else if (primitive == RSX_PRIMITIVE_TRIANGLE_STRIP || primitive == RSX_PRIMITIVE_TRIANGLE_FAN) {
        if (count < 3) return;
        int fan = (primitive == RSX_PRIMITIVE_TRIANGLE_FAN);
        u32 tris = count - 2u;
        if (tris * 3u > maxv) tris = maxv / 3u;
        VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, first, first + count - 1u);
        for (u32 t = 0; t < tris; t++) {
            u32 i0 = fan ? 0 : t, i1 = t + 1, i2 = t + 2;
            if (!fan && (t & 1)) { u32 tmp = i1; i1 = i2; i2 = tmp; }
            vk_fast_vtx_fetch(&plan, first + i0, &out[emitted*16]); emitted++;
            vk_fast_vtx_fetch(&plan, first + i1, &out[emitted*16]); emitted++;
            vk_fast_vtx_fetch(&plan, first + i2, &out[emitted*16]); emitted++;
        }
        s_vk.merge_prev_draw = 0;
    } else {
        return;
    }
    if (!emitted) return;
    s_vk.vp_vb_offset += emitted * VK_VERT_STRIDE;

    if (primitive == RSX_PRIMITIVE_TRIANGLES && s_vk.merge_prev_draw && s_vk.draw_count > 0 &&
        s_vk.merge_first_end == first) {
        VkDrawRecord* pv = &s_vk.draws[s_vk.draw_count - 1];
        if (!pv->is_clear && !pv->indexed && pv->fp_addr == st->shader_program &&
            pv->begin_epoch == st->begin_epoch && pv->vb_byte_offset + pv->vertex_count * VK_VERT_STRIDE == rec) {
            pv->vertex_count += emitted;
            s_vk.merge_first_end = first + count;
            return;
        }
    }
    vk_capture_draw_state(&s_vk.draws[s_vk.draw_count], rec, emitted, 0, 0, 0);
    s_vk.merge_prev_draw = (primitive == RSX_PRIMITIVE_TRIANGLES);
    s_vk.merge_first_end = first + count;
}

static inline u64 vk_vbc_sample_hash(const u8* p, u32 byte_len)
{
    u64 h = 14695981039346656037ull ^ (u64)byte_len;
    if (!p || byte_len == 0) return h;
    if (byte_len < 4u) {
        for (u32 i = 0; i < byte_len; i++) { h ^= p[i]; h *= 1099511628211ull; }
        return h;
    }
    u32 max_off = byte_len - 4u;
    u32 samples = (byte_len <= 64u) ? ((byte_len + 3u) / 4u) : 16u;
    u32 step = (samples > 1u) ? (max_off / (samples - 1u)) : 0u;
    for (u32 i = 0; i < samples; i++) {
        u32 off = (i + 1u == samples) ? max_off : (i * step);
        u32 w; memcpy(&w, p + off, 4);
        h ^= (u64)w; h *= 0x9E3779B97F4A7C15ull; h ^= h >> 32;
    }
    return h;
}

static u64 vk_vbc_compute_vb_csum(const rsx_state* st, u32 min_i, u32 span)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    u64 h = 0x517CC1B727220A95ull ^ ((u64)min_i << 32) ^ span;
    const rsx_vertex_attrib* a0 = &st->vertex_attribs[0];
    u32 a0_base = cellGcmResolveLocated(!(a0->offset & 0x80000000u), a0->offset & 0x7FFFFFFFu);
    u32 a0_stride = a0->stride ? a0->stride : 16u;
    h ^= vk_vbc_sample_hash(vm_base + a0_base + min_i * a0_stride, span * a0_stride);
    for (int a = 1; a < RSX_MAX_VERTEX_ATTRIBS; a++) {
        const rsx_vertex_attrib* va = &st->vertex_attribs[a];
        if (!va->enabled) continue;
        u32 off = va->offset;
        if (off == a0->offset || (off > a0->offset && off - a0->offset < a0_stride)) continue;
        u32 base = cellGcmResolveLocated(!(off & 0x80000000u), off & 0x7FFFFFFFu);
        u32 str = va->stride ? va->stride : 16u;
        u32 len = span * str;
        if (len >= 4u) {
            u32 w0, w1;
            memcpy(&w0, vm_base + base + min_i * str, 4);
            memcpy(&w1, vm_base + base + min_i * str + len - 4u, 4);
            h ^= ((u64)w0 << 32) | w1; h *= 0x9E3779B97F4A7C15ull;
        }
    }
    return h;
}

static int vk_vbc_try_indexed(const rsx_state* st, u32 primitive, u32 first, u32 count,
                              u32* out_ib_first, u32* out_idx_count, u32* out_span)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    if (!st || !vm_base || !s_vk.vbc_vb_mapped || !s_vk.vp_ib_mapped ||
        !s_vk.vbc_table || s_vk.vbc_need_reset || count < 3u) return 0;

    int is_local = ((st->index_array_dma & 0xF) == 0);
    int is_u16   = (((st->index_array_dma >> 4) & 0xF) == 1);
    u32 ib_ea    = cellGcmResolveLocated(is_local, st->index_array_offset);
    u32 idx_sz   = is_u16 ? 2u : 4u;
    const u8* ib_base = vm_base + ib_ea;

    u32 idx_need = (primitive == RSX_PRIMITIVE_TRIANGLES) ? count : ((count - 2u) * 3u);
    if (s_vk.vp_ib_offset + idx_need > VK_MAX_INDICES) return 0;

    u32 min_i = 0xFFFFFFFFu, max_i = 0;
    const u8* ps = ib_base + (u64)first * idx_sz;
    for (u32 k = 0; k < count; k++) {
        u32 ix = is_u16 ? (((u32)ps[0]<<8)|ps[1]) : (((u32)ps[0]<<24)|((u32)ps[1]<<16)|((u32)ps[2]<<8)|ps[3]);
        ps += idx_sz;
        if (ix < min_i) min_i = ix;
        if (ix > max_i) max_i = ix;
    }
    u32 span = (max_i >= min_i) ? (max_i - min_i + 1u) : 0u;
    if (span == 0 || span > idx_need || span > 65536u) return 0;

    u64 kh = 14695981039346656037ull;
    kh = (kh ^ min_i) * 1099511628211ull;
    kh = (kh ^ span) * 1099511628211ull;
    kh = (kh ^ st->frequency_divider_op) * 1099511628211ull;
    u32 emask = 0;
    for (int a = 0; a < RSX_MAX_VERTEX_ATTRIBS; a++) {
        const rsx_vertex_attrib* va = &st->vertex_attribs[a];
        if (va->enabled && va->stride > 0) {
            emask |= (1u << a);
            u64 v = ((u64)va->offset << 32) | ((u64)(va->stride & 0xFFFFu) << 16) |
                    ((u64)(va->type & 0xFFu) << 8) | ((u64)(va->size & 0xFFu));
            kh = (kh ^ v) * 1099511628211ull;
            if (va->frequency) kh = (kh ^ va->frequency) * 1099511628211ull;
        } else {
            const u32* d4 = (const u32*)st->vertex_data4f[a];
            if (d4[0] || d4[1] || d4[2] || d4[3] != 0x3F800000u) {
                kh = (kh ^ (((u64)d4[0] << 32) | d4[1])) * 1099511628211ull;
                kh = (kh ^ (((u64)d4[2] << 32) | d4[3])) * 1099511628211ull;
            }
        }
    }
    kh = (kh ^ emask) * 1099511628211ull;

    u64 vb_csum = vk_vbc_compute_vb_csum(st, min_i, span);
    u32 mask = VK_VBC_HASH_SIZE - 1u;
    u32 b0 = (u32)(kh ^ (kh >> 32)) & mask;
    int free_slot = -1;
    u32 vb_base_vert = 0;
    int hit = 0;
    for (u32 p = 0; p < 8u; p++) {
        u32 idx = (b0 + p) & mask;
        VkVBCEntry* e = &s_vk.vbc_table[idx];
        if (!e->valid) { if (free_slot < 0) free_slot = (int)idx; break; }
        if (e->key_hash == kh && e->min_i == min_i && e->span == span) {
            if (e->vb_csum == vb_csum) {
                vb_base_vert = e->vb_base_vert;
                hit = 1;
                s_vk.vbc_hits++;
                break;
            }
            free_slot = (int)idx;
            break;
        }
    }

    if (!hit) {
        if (s_vk.vbc_vb_cursor + span > VK_VBC_MAX_VERTS ||
            s_vk.vbc_used_slots >= (VK_VBC_HASH_SIZE * 3u) / 4u) {
            s_vk.vbc_need_reset = 1;
            return 0;
        }
        vb_base_vert = s_vk.vbc_vb_cursor;
        VkVPSlot* vout = (VkVPSlot*)((u8*)s_vk.vbc_vb_mapped + (u64)vb_base_vert * VK_VERT_STRIDE);
        VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, min_i, max_i);
        for (u32 v = 0; v < span; v++) vk_fast_vtx_fetch(&plan, min_i + v, &vout[v * 16]);
        s_vk.vbc_vb_cursor += span;

        if (free_slot < 0) free_slot = (int)b0;
        VkVBCEntry* e = &s_vk.vbc_table[free_slot];
        if (!e->valid) s_vk.vbc_used_slots++;
        e->key_hash = kh; e->vb_csum = vb_csum;
        e->min_i = min_i; e->span = span; e->vb_base_vert = vb_base_vert; e->valid = 1;
        s_vk.vbc_misses++;
    }

    u32 ib_start = s_vk.vp_ib_offset;
    u32* ib_dst = (u32*)s_vk.vp_ib_mapped + (u64)s_vk.parity * VK_MAX_INDICES + ib_start;
    if (primitive == RSX_PRIMITIVE_TRIANGLES) {
        u32 ib_tmp[1024], done = 0;
        const u8* p = ib_base + (u64)first * idx_sz;
        while (done < count) {
            u32 chunk = count - done; if (chunk > 1024) chunk = 1024;
            for (u32 k = 0; k < chunk; k++) {
                u32 ix = is_u16 ? (((u32)p[0]<<8)|p[1]) : (((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]);
                p += idx_sz; ib_tmp[k] = vb_base_vert + (ix - min_i);
            }
            memcpy(ib_dst + done, ib_tmp, chunk * sizeof(u32));
            done += chunk;
        }
    } else {
        int fan = (primitive == RSX_PRIMITIVE_TRIANGLE_FAN);
        u32 tris = count - 2u, ib_tmp[1023], ti = 0, opos = 0;
        for (u32 t = 0; t < tris; t++) {
            u32 i0 = fan ? 0 : t, i1 = t + 1, i2 = t + 2;
            if (!fan && (t & 1)) { u32 tmp = i1; i1 = i2; i2 = tmp; }
            u32 ids[3] = { i0, i1, i2 };
            for (int m = 0; m < 3; m++) {
                const u8* p = ib_base + (u64)(first + ids[m]) * idx_sz;
                u32 ix = is_u16 ? (((u32)p[0]<<8)|p[1]) : (((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]);
                ib_tmp[ti++] = vb_base_vert + (ix - min_i);
            }
            if (ti == 1023) { memcpy(ib_dst + opos, ib_tmp, ti * sizeof(u32)); opos += ti; ti = 0; }
        }
        if (ti) memcpy(ib_dst + opos, ib_tmp, ti * sizeof(u32));
    }

    s_vk.vp_ib_offset += idx_need;
    *out_ib_first = ib_start; *out_idx_count = idx_need; *out_span = span;
    return 1;
}

static void vk_draw_indexed(void* ud, u32 primitive, u32 first, u32 count)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    (void)ud;
    if (!s_vk.initialized || !s_vk.vp_vb_mapped || !s_vk.vp_ib_mapped || !vm_base || count == 0 || count > VK_MAX_VERTICES) return;
    const rsx_state* st = s_vk.current_rsx_state;
    if (!st || !st->vertex_attribs[0].enabled) return;

    if (s_vk.draw_count >= VK_MAX_DRAWS - 4 ||
        (u64)s_vk.vp_vb_offset + (u64)count * 3u * VK_VERT_STRIDE >= (u64)VK_MAX_VERTICES * VK_VERT_STRIDE ||
        (u64)s_vk.vp_ib_offset + (u64)count * 3u >= (u64)VK_MAX_INDICES)
        vk_render_frame(0);

    /* Fast path: persistent GPU Vertex Buffer Cache (with seamless vp_ib batch merging!) */
    if (primitive == RSX_PRIMITIVE_TRIANGLES ||
        primitive == RSX_PRIMITIVE_TRIANGLE_STRIP ||
        primitive == RSX_PRIMITIVE_TRIANGLE_FAN) {
        u32 vbc_ib_first = 0, vbc_idx_count = 0, vbc_span = 0;
        if (vk_vbc_try_indexed(st, primitive, first, count, &vbc_ib_first, &vbc_idx_count, &vbc_span)) {
            if (s_vk.merge_prev_draw && s_vk.draw_count > 0 && s_vk.merge_first_end == first &&
                primitive == RSX_PRIMITIVE_TRIANGLES) {
                VkDrawRecord* pv = &s_vk.draws[s_vk.draw_count - 1];
                if (!pv->is_clear && pv->indexed && pv->use_vbc &&
                    pv->fp_addr == st->shader_program && pv->begin_epoch == st->begin_epoch &&
                    pv->ib_first + pv->index_count == vbc_ib_first) {
                    pv->index_count += vbc_idx_count;
                    pv->vertex_count += vbc_span;
                    s_vk.merge_first_end = first + count;
                    return;
                }
            }
            VkDrawRecord* dr = &s_vk.draws[s_vk.draw_count];
            vk_capture_draw_state(dr, 0, vbc_span, 1, vbc_ib_first, vbc_idx_count);
            dr->use_vbc = 1;
            s_vk.merge_prev_draw = (primitive == RSX_PRIMITIVE_TRIANGLES);
            s_vk.merge_first_end = first + count;
            return;
        }
    }

    int is_local = ((st->index_array_dma & 0xF) == 0);
    int is_u16   = (((st->index_array_dma >> 4) & 0xF) == 1);
    const u8* ib_base = vm_base + cellGcmResolveLocated(is_local, st->index_array_offset);
    u32 rec = s_vk.vp_vb_offset;
    u32 maxv = (VK_MAX_VERTICES * VK_VERT_STRIDE - rec) / VK_VERT_STRIDE;
    VkVPSlot* out = (VkVPSlot*)((u8*)s_vk.vp_vb_mapped + (u64)s_vk.parity * VK_MAX_VERTICES * VK_VERT_STRIDE + rec);

    u32 min_i = 0xFFFFFFFFu, max_i = 0;
    if (is_u16) {
        const u8* p = ib_base + (u64)first * 2;
        for (u32 k = 0; k < count; k++) { u32 ix = ((u32)p[0] << 8) | p[1]; p += 2; if (ix < min_i) min_i = ix; if (ix > max_i) max_i = ix; }
    } else {
        const u8* p = ib_base + (u64)first * 4;
        for (u32 k = 0; k < count; k++) { u32 ix = ((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]; p += 4; if (ix < min_i) min_i = ix; if (ix > max_i) max_i = ix; }
    }
    u32 span = (max_i >= min_i) ? (max_i - min_i + 1u) : 0u;
    u32 emitted = 0, ib_first = 0, idx_count = 0;

    if (primitive == RSX_PRIMITIVE_TRIANGLES) {
        if (span > 0 && span <= count && span <= 65536u && span <= maxv && s_vk.vp_ib_offset + count <= VK_MAX_INDICES) {
            VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, min_i, max_i);
            for (u32 v = 0; v < span; v++) vk_fast_vtx_fetch(&plan, min_i + v, &out[v*16]);
            u32 vb_base_vert = rec / VK_VERT_STRIDE;
            ib_first = s_vk.vp_ib_offset;
            u32* ib_dst = (u32*)s_vk.vp_ib_mapped + (u64)s_vk.parity * VK_MAX_INDICES + ib_first;
            u32 ib_tmp[1024], done = 0;
            const u8* p = ib_base + (u64)first * (is_u16 ? 2u : 4u);
            while (done < count) {
                u32 chunk = count - done; if (chunk > 1024) chunk = 1024;
                for (u32 k = 0; k < chunk; k++) {
                    u32 ix = is_u16 ? (((u32)p[0]<<8)|p[1]) : (((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]);
                    p += is_u16 ? 2 : 4;
                    ib_tmp[k] = vb_base_vert + (ix - min_i);
                }
                memcpy(ib_dst + done, ib_tmp, chunk * sizeof(u32));
                done += chunk;
            }
            s_vk.vp_vb_offset += span * VK_VERT_STRIDE;
            s_vk.vp_ib_offset += count;
            emitted = span; idx_count = count;
        } else {
            if (count > maxv) count = maxv - (maxv % 3u);
            VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, min_i, max_i);
            const u8* p = ib_base + (u64)first * (is_u16 ? 2u : 4u);
            for (u32 k = 0; k < count; k++) {
                u32 ix = is_u16 ? (((u32)p[0]<<8)|p[1]) : (((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]);
                p += is_u16 ? 2 : 4;
                vk_fast_vtx_fetch(&plan, ix, &out[k*16]);
            }
            s_vk.vp_vb_offset += count * VK_VERT_STRIDE;
            emitted = count;
        }
    } else if (primitive == RSX_PRIMITIVE_TRIANGLE_STRIP || primitive == RSX_PRIMITIVE_TRIANGLE_FAN) {
        if (count < 3) return;
        int fan = (primitive == RSX_PRIMITIVE_TRIANGLE_FAN);
        u32 tris = count - 2u, idx_need = tris * 3u;
        if (span > 0 && span <= idx_need && span <= 65536u && span <= maxv && s_vk.vp_ib_offset + idx_need <= VK_MAX_INDICES) {
            VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, min_i, max_i);
            for (u32 v = 0; v < span; v++) vk_fast_vtx_fetch(&plan, min_i + v, &out[v*16]);
            u32 vb_base_vert = rec / VK_VERT_STRIDE;
            ib_first = s_vk.vp_ib_offset;
            u32* ib_dst = (u32*)s_vk.vp_ib_mapped + (u64)s_vk.parity * VK_MAX_INDICES + ib_first;
            u32 ib_tmp[1023], ti = 0, opos = 0;
            for (u32 t = 0; t < tris; t++) {
                u32 i0 = fan ? 0 : t, i1 = t + 1, i2 = t + 2;
                if (!fan && (t & 1)) { u32 tmp = i1; i1 = i2; i2 = tmp; }
                u32 idxs[3] = { i0, i1, i2 };
                for (int q = 0; q < 3; q++) {
                    const u8* p = ib_base + (u64)(first + idxs[q]) * (is_u16 ? 2u : 4u);
                    u32 ix = is_u16 ? (((u32)p[0]<<8)|p[1]) : (((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]);
                    ib_tmp[ti++] = vb_base_vert + (ix - min_i);
                }
                if (ti == 1023) { memcpy(ib_dst + opos, ib_tmp, ti * sizeof(u32)); opos += ti; ti = 0; }
            }
            if (ti) { memcpy(ib_dst + opos, ib_tmp, ti * sizeof(u32)); opos += ti; }
            s_vk.vp_vb_offset += span * VK_VERT_STRIDE;
            s_vk.vp_ib_offset += opos;
            emitted = span; idx_count = opos;
        } else return;
    } else if (primitive == RSX_PRIMITIVE_QUADS) {
        u32 quads = count / 4u;
        if (quads * 6u > maxv) quads = maxv / 6u;
        VkFastVtxPlan plan; vk_fast_vtx_init(&plan, st, min_i, max_i);
        static const int qi[6] = {0, 1, 2, 0, 2, 3};
        for (u32 q = 0; q < quads; q++) {
            VkVPSlot c[4][16];
            for (u32 k = 0; k < 4; k++) {
                const u8* p = ib_base + (u64)(first + q*4 + k) * (is_u16 ? 2u : 4u);
                u32 ix = is_u16 ? (((u32)p[0]<<8)|p[1]) : (((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]);
                vk_fast_vtx_fetch(&plan, ix, c[k]);
            }
            for (int t = 0; t < 6; t++) { memcpy(&out[emitted*16], c[qi[t]], sizeof(c[0])); emitted++; }
        }
        s_vk.vp_vb_offset += emitted * VK_VERT_STRIDE;
    } else return;

    if (!emitted) return;
    if (s_vk.merge_prev_draw && s_vk.draw_count > 0 && s_vk.merge_first_end == first && primitive == RSX_PRIMITIVE_TRIANGLES) {
        VkDrawRecord* pv = &s_vk.draws[s_vk.draw_count - 1];
        if (!pv->is_clear && !pv->use_vbc && pv->fp_addr == st->shader_program && pv->begin_epoch == st->begin_epoch) {
            if (idx_count > 0 && pv->indexed && pv->ib_first + pv->index_count == ib_first) {
                pv->index_count += idx_count; pv->vertex_count += emitted;
                s_vk.merge_first_end = first + count; return;
            } else if (idx_count == 0 && !pv->indexed && pv->vb_byte_offset + pv->vertex_count * VK_VERT_STRIDE == rec) {
                pv->vertex_count += emitted; s_vk.merge_first_end = first + count; return;
            }
        }
    }
    vk_capture_draw_state(&s_vk.draws[s_vk.draw_count], rec, emitted, idx_count > 0 ? 1 : 0, ib_first, idx_count);
    s_vk.merge_prev_draw = (primitive == RSX_PRIMITIVE_TRIANGLES);
    s_vk.merge_first_end = first + count;
}

static void vk_clear(void* ud, u32 mask, u32 color, float depth, u8 stencil)
{
    (void)ud;
    float cc[4] = {
        ((color >> 16) & 0xFF) / 255.0f,
        ((color >>  8) & 0xFF) / 255.0f,
        ((color >>  0) & 0xFF) / 255.0f,
        ((color >> 24) & 0xFF) / 255.0f,
    };
    u32 rw = 0, rh = 0, mrt[3] = {0};
    u32 rt = vk_current_rt_off(&rw, &rh, mrt);
    if (rt && s_vk.draw_count < VK_MAX_DRAWS) {
        VkDrawRecord* dr = &s_vk.draws[s_vk.draw_count++];
        memset(dr, 0, sizeof(*dr));
        dr->is_clear = 1; dr->rt_off = rt; memcpy(dr->rt_mrt, mrt, sizeof(mrt));
        dr->rt_w = rw; dr->rt_h = rh;
        dr->rt_fmt = s_vk.current_rsx_state ? s_vk.current_rsx_state->surface_format : 0;
        memcpy(dr->cc, cc, sizeof(cc));
        dr->clear_mask = mask; dr->clear_z = depth; dr->clear_s = stencil;
        s_vk.merge_prev_draw = 0;
        return;
    }
    memcpy(s_vk.clear_color, cc, sizeof(cc));
    if (s_vk.draw_count > 0 && s_vk.draw_count < VK_MAX_DRAWS) {
        VkDrawRecord* dr = &s_vk.draws[s_vk.draw_count++];
        memset(dr, 0, sizeof(*dr));
        dr->is_clear = 1; dr->rt_off = 0;
        dr->rt_w = s_vk.width; dr->rt_h = s_vk.height;
        memcpy(dr->cc, cc, sizeof(cc));
        dr->clear_mask = mask; dr->clear_z = depth; dr->clear_s = stencil;
        s_vk.merge_prev_draw = 0;
    }
}

static void vk_bind_texture(void* ud, u32 unit, const rsx_texture_state* tex)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    (void)ud;
    if (!vm_base || !tex || unit >= VK_MAX_TEX_UNITS) return;
    u32 w = (tex->image_rect >> 16) & 0xFFFFu, h = tex->image_rect & 0xFFFFu;
    if (!w || !h) return;
    u32 format = (tex->format >> 8) & 0xFFu;
    u32 base_fmt = format & 0x9Fu;
    if (base_fmt == 0x81 || base_fmt == 0x85 || base_fmt == 0x8B ||
        (base_fmt >= 0x86 && base_fmt <= 0x88) || base_fmt == 0x9A || base_fmt == 0x9B) {
        u32 off = cellGcmResolveLocated((tex->format & 3u) == 1u, tex->offset);
        s_vk.cur_texs[unit].off   = off;
        s_vk.cur_texs[unit].raw   = tex->offset;
        s_vk.cur_texs[unit].w     = w;
        s_vk.cur_texs[unit].h     = h;
        s_vk.cur_texs[unit].fmt   = format;
        s_vk.cur_texs[unit].pitch = tex->control3 & 0xFFFFFu;
        s_vk.cur_texs[unit].ctrl1 = tex->control1;
        s_vk.cur_texs[unit].cube  = (tex->format & 4u) ? 1 : 0;
        s_vk.cur_texs[unit].mips  = (tex->format >> 16) & 0xFFFFu;
        s_vk.cur_texs[unit].set   = 1;
    }
}

static void vk_set_state(void* ud, const rsx_state* st) { (void)ud; s_vk.current_rsx_state = st; }
static void vk_flip_cb(void* ud, u32 buf_id) { (void)ud; (void)buf_id; }

/* ---------------------------------------------------------------------------
 * Swapchain Creation / Recreation
 * -------------------------------------------------------------------------*/
static void vk_destroy_swapchain(void)
{
    for (int i = 0; i < s_vk.fb_n; i++) pvkDestroyFramebuffer(s_vk.device, s_vk.fb[i].fb, NULL);
    s_vk.fb_n = 0;
    for (u32 i = 0; i < s_vk.swap_img_count; i++) {
        if (s_vk.swap_views[i]) pvkDestroyImageView(s_vk.device, s_vk.swap_views[i], NULL);
        s_vk.swap_views[i] = VK_NULL_HANDLE;
        s_vk.swap_inited[i] = 0;
    }
    if (s_vk.swapchain) { pvkDestroySwapchainKHR(s_vk.device, s_vk.swapchain, NULL); s_vk.swapchain = VK_NULL_HANDLE; }
    s_vk.swap_img_count = 0;
}

static int vk_create_swapchain(void)
{
    VkSurfaceCapabilitiesKHR caps;
    if (pvkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_vk.phys, s_vk.surface, &caps) != VK_SUCCESS) return -1;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu || ext.width == 0 || ext.height == 0) {
        RECT cr; GetClientRect(s_vk.hwnd, &cr);
        ext.width  = (cr.right > cr.left) ? (u32)(cr.right - cr.left) : s_vk.width;
        ext.height = (cr.bottom > cr.top) ? (u32)(cr.bottom - cr.top) : s_vk.height;
    }
    if (ext.width == 0 || ext.height == 0) return -1;

    uint32_t nf = 0;
    pvkGetPhysicalDeviceSurfaceFormatsKHR(s_vk.phys, s_vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[32];
    if (nf > 32) nf = 32;
    pvkGetPhysicalDeviceSurfaceFormatsKHR(s_vk.phys, s_vk.surface, &nf, fmts);
    VkSurfaceFormatKHR chosen = { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
    for (uint32_t i = 0; i < nf; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM || fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen = fmts[i]; break;
        }
    }

    VkPresentModeKHR pmode = s_vk_cfg_vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (!s_vk_cfg_vsync) {
        uint32_t np = 0; VkPresentModeKHR pms[8];
        pvkGetPhysicalDeviceSurfacePresentModesKHR(s_vk.phys, s_vk.surface, &np, NULL);
        if (np > 8) np = 8;
        pvkGetPhysicalDeviceSurfacePresentModesKHR(s_vk.phys, s_vk.surface, &np, pms);
        int ok = 0;
        for (uint32_t i = 0; i < np; i++) {
            if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR) { pmode = VK_PRESENT_MODE_MAILBOX_KHR; ok = 1; break; }
            if (pms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) ok = 1;
        }
        if (!ok) pmode = VK_PRESENT_MODE_FIFO_KHR;
    }

    u32 nimgs = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && nimgs > caps.maxImageCount) nimgs = caps.maxImageCount;
    if (nimgs > VK_MAX_SWAP_IMGS) nimgs = VK_MAX_SWAP_IMGS;

    VkSwapchainCreateInfoKHR sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = s_vk.surface; sci.minImageCount = nimgs;
    sci.imageFormat = chosen.format; sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = ext; sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = pmode; sci.clipped = VK_TRUE;

    if (pvkCreateSwapchainKHR(s_vk.device, &sci, NULL, &s_vk.swapchain) != VK_SUCCESS) return -1;
    s_vk.swap_fmt = chosen.format; s_vk.swap_ext = ext;
    uint32_t ic = VK_MAX_SWAP_IMGS;
    pvkGetSwapchainImagesKHR(s_vk.device, s_vk.swapchain, &ic, s_vk.swap_imgs);
    s_vk.swap_img_count = ic;
    for (u32 i = 0; i < ic; i++) {
        VkImageViewCreateInfo vi = {0};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = s_vk.swap_imgs[i]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = chosen.format;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
        if (pvkCreateImageView(s_vk.device, &vi, NULL, &s_vk.swap_views[i]) != VK_SUCCESS) return -1;
        s_vk.swap_inited[i] = 0;
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * Frame Execution (ONE Batched VkCommandBuffer + ONE vkQueueSubmit!)
 * -------------------------------------------------------------------------*/
static void vk_save_bmp_rgba(const char* path, const u8* px, u32 w, u32 h, int bgra)
{
    FILE* f = fopen(path, "wb");
    if (!f) return;
    u32 row = (w * 3u + 3u) & ~3u, img_sz = row * h, file_sz = 54u + img_sz;
    u8 hdr[54] = { 'B', 'M' };
    memcpy(hdr + 2, &file_sz, 4); hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24; memcpy(hdr + 34, &img_sz, 4);
    fwrite(hdr, 1, 54, f);
    u8* line = (u8*)malloc(row);
    for (int y = (int)h - 1; y >= 0; y--) {
        const u8* s = px + (u64)y * w * 4u;
        for (u32 x = 0; x < w; x++) {
            if (bgra) { line[x*3+0] = s[x*4+0]; line[x*3+1] = s[x*4+1]; line[x*3+2] = s[x*4+2]; }
            else      { line[x*3+0] = s[x*4+2]; line[x*3+1] = s[x*4+1]; line[x*3+2] = s[x*4+0]; }
        }
        fwrite(line, 1, row, f);
    }
    free(line); fclose(f);
}

static void vk_render_frame(int present_swap)
{
    if (!s_vk.initialized) return;
    if (s_vk.need_swapchain_recreate) {
        pvkDeviceWaitIdle(s_vk.device);
        vk_destroy_swapchain();
        if (vk_create_swapchain() != 0) return;
        s_vk.need_swapchain_recreate = 0;
    }

    int p = s_vk.parity;
    pvkWaitForFences(s_vk.device, 1, &s_vk.fence[p], VK_TRUE, 2000000000ull);
    pvkResetFences(s_vk.device, 1, &s_vk.fence[p]);
    pvkResetDescriptorPool(s_vk.device, s_vk.dpool[p], 0);
    pvkResetCommandBuffer(s_vk.cmd_buf[p], 0);

    uint32_t img_idx = 0;
    if (present_swap) {
        VkResult ar = pvkAcquireNextImageKHR(s_vk.device, s_vk.swapchain, 2000000000ull,
                                             s_vk.sem_acq[p], VK_NULL_HANDLE, &img_idx);
        if (ar == VK_ERROR_OUT_OF_DATE_KHR) { s_vk.need_swapchain_recreate = 1; return; }
        if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) return;
    }

    VkCommandBuffer cb = s_vk.cmd_buf[p];
    VkCommandBufferBeginInfo cbi = {0};
    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    pvkBeginCommandBuffer(cb, &cbi);

    /* Pre-pass: allocate offscreen RTs and upload guest textures/vertex-textures */
    s_vk.staging_off = 0;
    for (int i = 0; i < VK_TEX_SLOTS; i++) s_vk.tex[i].used = 0;
    for (u32 d = 0; d < s_vk.draw_count; d++) {
        VkDrawRecord* dr = &s_vk.draws[d];
        if (dr->rt_off) vk_off_rt_get(cb, dr->rt_off, dr->rt_w, dr->rt_h, dr->rt_fmt);
        for (int m = 0; m < 3; m++)
            if (dr->rt_mrt[m]) vk_off_rt_get(cb, dr->rt_mrt[m], dr->rt_w, dr->rt_h, dr->rt_fmt);
        if (dr->is_clear) continue;
        for (int u = 0; u < VK_MAX_TEX_UNITS; u++) {
            if (!dr->tex[u].set) continue;
            int rt_i = vk_off_rt_find(dr->tex[u].raw);
            if (rt_i >= 0) { dr->tex_rt[u] = rt_i; continue; }
            dr->tex_slot[u] = vk_upload_tex_slot(cb, dr->tex[u].off, dr->tex[u].w, dr->tex[u].h,
                                                 dr->tex[u].fmt, dr->tex[u].pitch, dr->tex[u].ctrl1,
                                                 dr->tex[u].cube, dr->tex[u].mips);
        }
        for (int vu = 0; vu < VK_MAX_VTEX_UNITS; vu++) {
            if (!dr->vtex[vu].set) continue;
            dr->vtex_slot[vu] = vk_upload_tex_slot(cb, dr->vtex[vu].off, dr->vtex[vu].w, dr->vtex[vu].h,
                                                   dr->vtex[vu].fmt, dr->vtex[vu].pitch, 0, 0, 1);
        }
    }

    /* Transition swapchain image to COLOR_ATTACHMENT_OPTIMAL and clear it */
    if (present_swap) {
        vk_img_barrier(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_ASPECT_COLOR_BIT, 1,
                       VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       0, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue cv;
        memcpy(cv.float32, s_vk.clear_color, sizeof(cv.float32));
        VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        pvkCmdClearColorImage(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &sr);
        vk_img_barrier(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_ASPECT_COLOR_BIT, 1,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }

    /* Clear shared depth buffer at frame start */
    {
        VkFlags dasp = (s_vk.depth_fmt == VK_FORMAT_D32_SFLOAT)
                           ? VK_IMAGE_ASPECT_DEPTH_BIT
                           : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        vk_img_barrier(cb, s_vk.depth_img, dasp, 1,
                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearDepthStencilValue dv = { 1.0f, 0 };
        VkImageSubresourceRange drng = { dasp, 0, 1, 0, 1 };
        pvkCmdClearDepthStencilImage(cb, s_vk.depth_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dv, 1, &drng);
        vk_img_barrier(cb, s_vk.depth_img, dasp, 1,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
    }

    /* Replay all recorded draws in batched render passes */
    int in_rp = 0, cur_vbc = 0;
    int cur_rt = -2, cur_m[3] = { -1, -1, -1 };
    VkRenderPass cur_rp = VK_NULL_HANDLE;
    VkFormat cur_fmt = s_vk.swap_fmt;
    int cur_nrt = 1, cur_swap = 1;
    u32 cur_w = s_vk.swap_ext.width, cur_h = s_vk.swap_ext.height;

    VkDeviceSize vb_off = (VkDeviceSize)p * VK_MAX_VERTICES * VK_VERT_STRIDE;
    VkDeviceSize ib_off = (VkDeviceSize)p * VK_MAX_INDICES * sizeof(u32);

    for (u32 d = 0; d < s_vk.draw_count; d++) {
        const VkDrawRecord* dr = &s_vk.draws[d];
        int want = dr->rt_off ? vk_off_rt_find(dr->rt_off) : -1;
        if (dr->rt_off && want < 0) continue;
        if (want < 0 && !present_swap) continue;
        int wantm[3] = { -1, -1, -1 };
        int nrt = 1;
        for (int m = 0; m < 3; m++) {
            if (dr->rt_mrt[m]) {
                int mi = vk_off_rt_find(dr->rt_mrt[m]);
                if (mi >= 0) { wantm[m] = mi; nrt++; }
            }
        }

        if (!in_rp || want != cur_rt || wantm[0] != cur_m[0] || wantm[1] != cur_m[1] || wantm[2] != cur_m[2]) {
            if (in_rp) {
                pvkCmdEndRenderPass(cb);
                in_rp = 0;
                /* Ensure previous RT writes are visible to subsequent shader reads */
                if (cur_rt >= 0) {
                    vk_img_barrier(cb, s_vk.off_rt[cur_rt].img, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                                   VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                }
                for (int m = 0; m < 3; m++) {
                    if (cur_m[m] >= 0) {
                        vk_img_barrier(cb, s_vk.off_rt[cur_m[m]].img, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                                       VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    }
                }
            }
            cur_rt = want; memcpy(cur_m, wantm, sizeof(cur_m));
            cur_swap = (want < 0) ? 1 : 0;
            cur_nrt  = cur_swap ? 1 : nrt;
            cur_fmt  = cur_swap ? s_vk.swap_fmt : s_vk.off_rt[want].fmt;
            cur_w    = cur_swap ? s_vk.swap_ext.width : s_vk.off_rt[want].w;
            cur_h    = cur_swap ? s_vk.swap_ext.height : s_vk.off_rt[want].h;
            cur_rp   = vk_get_render_pass(cur_nrt, cur_fmt, cur_swap);
            if (!cur_rp) continue;

            VkImageView views[5];
            u32 nv = 0;
            views[nv++] = cur_swap ? s_vk.swap_views[img_idx] : s_vk.off_rt[want].view;
            if (!cur_swap) {
                for (int m = 0; m < 3; m++) if (wantm[m] >= 0) views[nv++] = s_vk.off_rt[wantm[m]].view;
            }
            views[nv++] = s_vk.depth_view;
            VkFramebuffer fb = vk_get_framebuffer(cur_rp, views, nv, cur_w, cur_h);
            if (!fb) continue;

            VkRenderPassBeginInfo rbi = {0};
            rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            rbi.renderPass = cur_rp; rbi.framebuffer = fb;
            rbi.renderArea.extent.width = cur_w; rbi.renderArea.extent.height = cur_h;
            pvkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
            in_rp = 1; cur_vbc = 0;
            pvkCmdBindVertexBuffers(cb, 0, 1, &s_vk.vp_vb, &vb_off);
            pvkCmdBindIndexBuffer(cb, s_vk.vp_ib, ib_off, VK_INDEX_TYPE_UINT32);
        }

        if (dr->is_clear) {
            VkClearAttachment ca[5]; u32 nca = 0;
            if (dr->clear_mask & 0xF0u) {
                for (int i = 0; i < cur_nrt; i++) {
                    ca[nca].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    ca[nca].colorAttachment = (uint32_t)i;
                    memcpy(ca[nca].clearValue.color.float32, dr->cc, 16);
                    nca++;
                }
            }
            if (dr->clear_mask & 0x03u) {
                ca[nca].aspectMask = ((dr->clear_mask & 1u) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) |
                                     ((dr->clear_mask & 2u) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
                ca[nca].colorAttachment = 0;
                ca[nca].clearValue.depthStencil.depth = dr->clear_z;
                ca[nca].clearValue.depthStencil.stencil = dr->clear_s;
                nca++;
            }
            if (nca) {
                VkClearRect cr = { {{0,0}, {cur_w, cur_h}}, 0, 1 };
                pvkCmdClearAttachments(cb, nca, ca, 1, &cr);
            }
            continue;
        }

        u32 cube_mask = 0;
        for (int u = 0; u < VK_MAX_TEX_UNITS; u++)
            if (dr->tex[u].set && dr->tex[u].cube) cube_mask |= 1u << u;

        VkPipeline pipe = vk_get_pso(dr->vs_idx, dr->fp_addr, dr->fp_exp32, cube_mask,
                                     dr->blend_key, cur_nrt, cur_fmt, dr->cmask, dr->cull, cur_swap, cur_rp);
        if (!pipe) continue;

        /* Allocate & update per-draw descriptor set */
        VkDescriptorSetLayout dsl = cube_mask ? s_vk.dsl_sep : s_vk.dsl_arr;
        VkDescriptorSetAllocateInfo dsai = {0};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = s_vk.dpool[p]; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &dsl;
        VkDescriptorSet dset = VK_NULL_HANDLE;
        if (pvkAllocateDescriptorSets(s_vk.device, &dsai, &dset) != VK_SUCCESS) continue;

        VkDescriptorBufferInfo bi_vp = { s_vk.vp_cb, (VkDeviceSize)p * VK_MAX_DRAWS * VK_CB_STRIDE, VK_CB_STRIDE };
        VkDescriptorBufferInfo bi_fp = { s_vk.vp_fpcb, (VkDeviceSize)p * VK_MAX_DRAWS * VK_FPCB_STRIDE, VK_FPCB_STRIDE };
        VkDescriptorImageInfo  ii_ps[VK_MAX_TEX_UNITS];
        VkDescriptorImageInfo  ii_vs[VK_MAX_VTEX_UNITS];
        for (int u = 0; u < VK_MAX_TEX_UNITS; u++) {
            int want_cube = (cube_mask >> u) & 1u;
            ii_ps[u].sampler = VK_NULL_HANDLE;
            if (dr->tex_rt[u] >= 0) {
                ii_ps[u].imageView   = s_vk.off_rt[dr->tex_rt[u]].view;
                ii_ps[u].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            } else if (dr->tex_slot[u] >= 0 && s_vk.tex[dr->tex_slot[u]].view) {
                ii_ps[u].imageView   = s_vk.tex[dr->tex_slot[u]].view;
                ii_ps[u].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            } else {
                ii_ps[u].imageView   = want_cube ? s_vk.dummy_cube_view : s_vk.dummy_view;
                ii_ps[u].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
        }
        for (int vu = 0; vu < VK_MAX_VTEX_UNITS; vu++) {
            ii_vs[vu].sampler = VK_NULL_HANDLE;
            if (dr->vtex_slot[vu] >= 0 && s_vk.tex[dr->vtex_slot[vu]].view) {
                ii_vs[vu].imageView   = s_vk.tex[dr->vtex_slot[vu]].view;
                ii_vs[vu].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            } else {
                ii_vs[vu].imageView   = s_vk.dummy_view;
                ii_vs[vu].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
        }

        VkWriteDescriptorSet writes[24];
        u32 nw = 0;
        memset(writes, 0, sizeof(writes));
        writes[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[nw].dstSet = dset;
        writes[nw].dstBinding = 0; writes[nw].descriptorCount = 1;
        writes[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; writes[nw].pBufferInfo = &bi_vp; nw++;
        writes[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[nw].dstSet = dset;
        writes[nw].dstBinding = 1; writes[nw].descriptorCount = 1;
        writes[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; writes[nw].pBufferInfo = &bi_fp; nw++;
        if (!cube_mask) {
            writes[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[nw].dstSet = dset;
            writes[nw].dstBinding = 16; writes[nw].descriptorCount = VK_MAX_TEX_UNITS;
            writes[nw].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[nw].pImageInfo = ii_ps; nw++;
        } else {
            for (int u = 0; u < VK_MAX_TEX_UNITS; u++) {
                writes[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[nw].dstSet = dset;
                writes[nw].dstBinding = 16u + (u32)u; writes[nw].descriptorCount = 1;
                writes[nw].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[nw].pImageInfo = &ii_ps[u]; nw++;
            }
        }
        for (int vu = 0; vu < VK_MAX_VTEX_UNITS; vu++) {
            writes[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[nw].dstSet = dset;
            writes[nw].dstBinding = 32u + (u32)vu; writes[nw].descriptorCount = 1;
            writes[nw].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[nw].pImageInfo = &ii_vs[vu]; nw++;
        }
        pvkUpdateDescriptorSets(s_vk.device, nw, writes, 0, NULL);

        VkViewport vp = { 0, 0, (float)cur_w, (float)cur_h, 0.0f, 1.0f };
        VkRect2D sc   = { {0, 0}, {cur_w, cur_h} };
        if (dr->vp_w && dr->vp_h && !cur_swap) {
            vp.x = (float)dr->vp_x; vp.y = (float)dr->vp_y; vp.width = (float)dr->vp_w; vp.height = (float)dr->vp_h;
            sc.offset.x = (int32_t)dr->vp_x; sc.offset.y = (int32_t)dr->vp_y;
            sc.extent.width = dr->vp_w; sc.extent.height = dr->vp_h;
        }
        pvkCmdSetViewport(cb, 0, 1, &vp);
        pvkCmdSetScissor(cb, 0, 1, &sc);
        pvkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        uint32_t dyn_offs[2] = { dr->cb_slot * VK_CB_STRIDE, dr->cb_slot * VK_FPCB_STRIDE };
        pvkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 cube_mask ? s_vk.pl_sep : s_vk.pl_arr, 0, 1, &dset, 2, dyn_offs);

        if (dr->use_vbc != cur_vbc) {
            cur_vbc = dr->use_vbc;
            if (cur_vbc && s_vk.vbc_vb) {
                VkDeviceSize z = 0;
                pvkCmdBindVertexBuffers(cb, 0, 1, &s_vk.vbc_vb, &z);
            } else {
                pvkCmdBindVertexBuffers(cb, 0, 1, &s_vk.vp_vb, &vb_off);
            }
        }
        if (dr->indexed)
            pvkCmdDrawIndexed(cb, dr->index_count, 1, dr->ib_first, 0, 0);
        else
            pvkCmdDraw(cb, dr->vertex_count, 1, dr->vb_byte_offset / VK_VERT_STRIDE, 0);
    }

    if (in_rp) pvkCmdEndRenderPass(cb);

    /* Optional RSX_CAP screenshot readback (for verification) */
    int want_cap = 0;
    static u32 s_cap_frame = 0xFFFFFFFFu;
    static int s_cap_done = 0;
    if (s_cap_frame == 0xFFFFFFFFu) {
        const char* e = getenv("RSX_CAP");
        s_cap_frame = (e && *e) ? (u32)atoi(e) : 0u;
    }
    if (present_swap && s_cap_frame > 0 && !s_cap_done && s_vk.frame_count >= s_cap_frame) {
        want_cap = 1;
        vk_img_barrier(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_ASPECT_COLOR_BIT, 1,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy bic = {0};
        bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bic.imageSubresource.layerCount = 1;
        bic.imageExtent.width = s_vk.swap_ext.width; bic.imageExtent.height = s_vk.swap_ext.height; bic.imageExtent.depth = 1;
        pvkCmdCopyImageToBuffer(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_vk.staging, 1, &bic);
        vk_img_barrier(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_ASPECT_COLOR_BIT, 1,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                       VK_ACCESS_TRANSFER_READ_BIT, 0,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    } else if (present_swap) {
        vk_img_barrier(cb, s_vk.swap_imgs[img_idx], VK_IMAGE_ASPECT_COLOR_BIT, 1,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }

    pvkEndCommandBuffer(cb);

    VkFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = present_swap ? 1u : 0u;
    si.pWaitSemaphores      = present_swap ? &s_vk.sem_acq[p] : NULL;
    si.pWaitDstStageMask    = present_swap ? &wait_stage : NULL;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &cb;
    si.signalSemaphoreCount = present_swap ? 1u : 0u;
    si.pSignalSemaphores    = present_swap ? &s_vk.sem_ren[p] : NULL;
    pvkQueueSubmit(s_vk.queue, 1, &si, s_vk.fence[p]);

    if (want_cap) {
        pvkWaitForFences(s_vk.device, 1, &s_vk.fence[p], VK_TRUE, 2000000000ull);
        const char* dir = getenv("RSX_CAP_DIR");
        char path[512];
        snprintf(path, sizeof(path), "%s\\vk_backbuffer.bmp", (dir && *dir) ? dir : ".");
        vk_save_bmp_rgba(path, (const u8*)s_vk.staging_mapped, s_vk.swap_ext.width, s_vk.swap_ext.height,
                         s_vk.swap_fmt == VK_FORMAT_B8G8R8A8_UNORM);
        printf("[VK_CAP] Saved %s (frame %llu, %u draws)\n", path, (unsigned long long)s_vk.frame_count, s_vk.draw_count);
        fflush(stdout);
        s_cap_done = 1;
    }

    if (present_swap) {
        VkPresentInfoKHR pi = {0};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &s_vk.sem_ren[p];
        pi.swapchainCount = 1; pi.pSwapchains = &s_vk.swapchain; pi.pImageIndices = &img_idx;
        VkResult pr = pvkQueuePresentKHR(s_vk.queue, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR)
            s_vk.need_swapchain_recreate = 1;
    }

    /* Update title bar FPS */
    if (present_swap) {
        s_vk.frame_count++;
        u64 now = GetTickCount64();
        if (now - s_vk.last_fps_time >= 500) {
            static u64 s_prev_f = 0;
            double dt = (double)(now - s_vk.last_fps_time) / 1000.0;
            double fps = (double)(s_vk.frame_count - s_prev_f) / (dt > 0.001 ? dt : 0.001);
            s_prev_f = s_vk.frame_count;
            s_vk.last_fps_time = now;
            if (s_vk_cfg_show_fps && s_vk.hwnd) {
                char t[256];
                snprintf(t, sizeof(t), "%s [Vulkan] | FPS: %.1f | draws: %u | %ux%u",
                         s_vk.title_base, fps, s_vk.draw_count, s_vk.swap_ext.width, s_vk.swap_ext.height);
                SetWindowTextA(s_vk.hwnd, t);
            }
        }
    }

    if (s_vk.vbc_need_reset && s_vk.vbc_table) {
        pvkDeviceWaitIdle(s_vk.device);
        s_vk.vbc_vb_cursor = 0; s_vk.vbc_ib_cursor = 0; s_vk.vbc_used_slots = 0;
        memset(s_vk.vbc_table, 0, VK_VBC_HASH_SIZE * sizeof(VkVBCEntry));
        s_vk.vbc_need_reset = 0;
    }

    s_vk.vp_vb_offset = 0;
    s_vk.vp_ib_offset = 0;
    s_vk.draw_count   = 0;
    s_vk.parity      ^= 1;
}

/* ---------------------------------------------------------------------------
 * Win32 Window & Public Entry Points
 * -------------------------------------------------------------------------*/
static LRESULT CALLBACK vk_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CLOSE:
        krbw_settings_ui_close();
        vk_settings_close();
        s_vk.window_closed = 1;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        krbw_settings_ui_close();
        PostQuitMessage(0);
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) s_vk.need_swapchain_recreate = 1;
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN && (lp & (1 << 29))) {
            s_vk_cfg_fullscreen = !s_vk_cfg_fullscreen;
            vk_settings_save(); vk_apply_window_mode(); return 0;
        }
        break;
    case WM_KEYDOWN:
        if (wp == VK_F1) { vk_settings_toggle(hwnd); return 0; }
        break;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int rsx_vulkan_win32_init(u32 width, u32 height, const char* title)
{
    memset(&s_vk, 0, sizeof(s_vk));
    s_vk.width = width; s_vk.height = height;
    snprintf(s_vk.title_base, sizeof(s_vk.title_base), "%s", title ? title : "ps3recomp");
    vk_settings_load();

    if (!dxc_spirv_available()) {
        fprintf(stderr, "[vk] dxcompiler.dll (SPIR-V) not available; falling back to D3D12\n");
        return -1;
    }
    s_vk_dll = LoadLibraryA("vulkan-1.dll");
    if (!s_vk_dll) { fprintf(stderr, "[vk] vulkan-1.dll not found\n"); return -1; }
    pvkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)GetProcAddress(s_vk_dll, "vkGetInstanceProcAddr");
    if (!pvkGetInstanceProcAddr) return -1;
    #define LOAD_G(fn) p##fn = (PFN_##fn)pvkGetInstanceProcAddr(NULL, #fn); if (!p##fn) return -1;
    VK_GLOBAL_FNS(LOAD_G)
    #undef LOAD_G

    const char* inst_exts[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkApplicationInfo app = {0};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "krbw"; app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2; ici.ppEnabledExtensionNames = inst_exts;
    if (pvkCreateInstance(&ici, NULL, &s_vk.instance) != VK_SUCCESS) return -1;

    #define LOAD_I(fn) p##fn = (PFN_##fn)pvkGetInstanceProcAddr(s_vk.instance, #fn); if (!p##fn) return -1;
    VK_INSTANCE_FNS(LOAD_I)
    #undef LOAD_I

    /* Create Win32 window */
    HINSTANCE hInst = GetModuleHandle(NULL);
    WNDCLASSEXA wc = {0};
    wc.cbSize = sizeof(wc); wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = vk_wndproc; wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.lpszClassName = "PS3RecompVulkan";
    RegisterClassExA(&wc);
    RECT wr = { 0, 0, (LONG)width, (LONG)height };
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
    s_vk.hwnd = CreateWindowExA(0, "PS3RecompVulkan", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top,
                                NULL, NULL, hInst, NULL);
    if (!s_vk.hwnd) return -1;

    VkWin32SurfaceCreateInfoKHR wsci = {0};
    wsci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    wsci.hinstance = hInst; wsci.hwnd = s_vk.hwnd;
    if (pvkCreateWin32SurfaceKHR(s_vk.instance, &wsci, NULL, &s_vk.surface) != VK_SUCCESS) return -1;

    /* Enumerate physical devices & pick user-selected GPU or discrete GPU */
    uint32_t ndev = 0;
    pvkEnumeratePhysicalDevices(s_vk.instance, &ndev, NULL);
    if (ndev == 0) return -1;
    VkPhysicalDevice devs[16]; if (ndev > 16) ndev = 16;
    pvkEnumeratePhysicalDevices(s_vk.instance, &ndev, devs);
    snprintf(s_vk_gpu_buf[0], sizeof(s_vk_gpu_buf[0]), "Auto (High Performance)");
    s_vk_gpu_ptrs[0] = s_vk_gpu_buf[0];
    s_vk_gpu_count = 1;
    s_vk.phys = devs[0];
    int found_discrete = 0;
    for (uint32_t i = 0; i < ndev; i++) {
        VkPhysicalDeviceProperties props;
        pvkGetPhysicalDeviceProperties(devs[i], &props);
        if (s_vk_gpu_count < KRBW_VK_MAX_GPUS) {
            snprintf(s_vk_gpu_buf[s_vk_gpu_count], sizeof(s_vk_gpu_buf[0]), "%s", props.deviceName);
            s_vk_gpu_ptrs[s_vk_gpu_count] = s_vk_gpu_buf[s_vk_gpu_count];
            s_vk_gpu_count++;
        }
        if (!found_discrete && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            s_vk.phys = devs[i];
            found_discrete = 1;
        }
    }
    if (s_vk_cfg_gpu_idx > 0 && (uint32_t)(s_vk_cfg_gpu_idx - 1) < ndev) {
        s_vk.phys = devs[s_vk_cfg_gpu_idx - 1];
    } else if (s_vk_cfg_gpu_idx < 0 || s_vk_cfg_gpu_idx >= s_vk_gpu_count) {
        s_vk_cfg_gpu_idx = 0;
    }
    VkPhysicalDeviceProperties pprops;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &pprops);
    snprintf(s_vk.gpu_name, sizeof(s_vk.gpu_name), "%s", pprops.deviceName);
    pvkGetPhysicalDeviceMemoryProperties(s_vk.phys, &s_vk.mem_props);

    uint32_t nqf = 0; VkQueueFamilyProperties qfs[16];
    pvkGetPhysicalDeviceQueueFamilyProperties(s_vk.phys, &nqf, NULL);
    if (nqf > 16) nqf = 16;
    pvkGetPhysicalDeviceQueueFamilyProperties(s_vk.phys, &nqf, qfs);
    s_vk.qfam = ~0u;
    for (uint32_t i = 0; i < nqf; i++) {
        VkBool32 sup = VK_FALSE;
        pvkGetPhysicalDeviceSurfaceSupportKHR(s_vk.phys, i, s_vk.surface, &sup);
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && sup) { s_vk.qfam = i; break; }
    }
    if (s_vk.qfam == ~0u) return -1;

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {0};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = s_vk.qfam; qci.queueCount = 1; qci.pQueuePriorities = &qprio;
    const char* dev_exts[] = { "VK_KHR_swapchain" };
    VkPhysicalDeviceFeatures feats = {0};
    VkPhysicalDeviceFeatures avail_feats = {0};
    pvkGetPhysicalDeviceFeatures(s_vk.phys, &avail_feats);
    feats.features[19] = avail_feats.features[19]; /* samplerAnisotropy */
    feats.features[22] = avail_feats.features[22]; /* textureCompressionBC */
    VkDeviceCreateInfo dci = {0};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = dev_exts;
    dci.pEnabledFeatures = &feats;
    if (pvkCreateDevice(s_vk.phys, &dci, NULL, &s_vk.device) != VK_SUCCESS) return -1;

    #define LOAD_D(fn) p##fn = (PFN_##fn)pvkGetDeviceProcAddr(s_vk.device, #fn); if (!p##fn) return -1;
    VK_DEVICE_FNS(LOAD_D)
    #undef LOAD_D

    pvkGetDeviceQueue(s_vk.device, s_vk.qfam, 0, &s_vk.queue);
    if (vk_create_swapchain() != 0) return -1;

    /* Pick depth format */
    VkFormat dfmts[3] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D32_SFLOAT };
    s_vk.depth_fmt = VK_FORMAT_D32_SFLOAT;
    for (int i = 0; i < 3; i++) {
        VkFormatProperties fp;
        pvkGetPhysicalDeviceFormatProperties(s_vk.phys, dfmts[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) { s_vk.depth_fmt = dfmts[i]; break; }
    }
    VkFlags dasp = (s_vk.depth_fmt == VK_FORMAT_D32_SFLOAT) ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                            : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (vk_create_image_2d(2048, 2048, s_vk.depth_fmt,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                           0, &s_vk.depth_img, &s_vk.depth_mem, &s_vk.depth_view, dasp, NULL) != 0)
        return -1;

    /* Samplers + Dummy 1x1 2D and Cube textures */
    VkSamplerCreateInfo sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR; sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if (s_vk_cfg_aniso_level > 0 && s_vk_cfg_aniso_level <= 4 && avail_feats.features[19]) {
        sci.anisotropyEnable = VK_TRUE;
        sci.maxAnisotropy = (float)(1u << s_vk_cfg_aniso_level);
    } else {
        sci.anisotropyEnable = VK_FALSE;
        sci.maxAnisotropy = 1.0f;
    }
    sci.maxLod = VK_LOD_CLAMP_NONE;
    pvkCreateSampler(s_vk.device, &sci, NULL, &s_vk.samp_linear);
    sci.anisotropyEnable = VK_FALSE;
    sci.maxAnisotropy = 1.0f;
    sci.magFilter = VK_FILTER_NEAREST; sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    pvkCreateSampler(s_vk.device, &sci, NULL, &s_vk.samp_point);

    vk_create_image_2d(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                       0, &s_vk.dummy_img, &s_vk.dummy_mem, &s_vk.dummy_view, VK_IMAGE_ASPECT_COLOR_BIT, NULL);
    vk_create_image_2d(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                       1, &s_vk.dummy_cube_img, &s_vk.dummy_cube_mem, &s_vk.dummy_cube_view, VK_IMAGE_ASPECT_COLOR_BIT, NULL);

    /* Descriptor Set Layouts (arr for cube_mask==0, sep for cube_mask!=0) */
    VkSampler lin16[16];
    for (int i = 0; i < 16; i++) lin16[i] = s_vk.samp_linear;
    {
        VkDescriptorSetLayoutBinding b[12]; memset(b, 0, sizeof(b));
        int nb = 0;
        b[nb].binding = 0; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT; nb++;
        b[nb].binding = 1; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; nb++;
        b[nb].binding = 16; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; b[nb].descriptorCount = 16; b[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; nb++;
        for (int vu = 0; vu < 4; vu++) {
            b[nb].binding = 32u + (u32)vu; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT; nb++;
        }
        b[nb].binding = 48; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; b[nb].descriptorCount = 16; b[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; b[nb].pImmutableSamplers = lin16; nb++;
        for (int vu = 0; vu < 4; vu++) {
            b[nb].binding = 64u + (u32)vu; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT; b[nb].pImmutableSamplers = &s_vk.samp_point; nb++;
        }
        VkDescriptorSetLayoutCreateInfo dlci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, (uint32_t)nb, b };
        pvkCreateDescriptorSetLayout(s_vk.device, &dlci, NULL, &s_vk.dsl_arr);
        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &s_vk.dsl_arr, 0, NULL };
        pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_vk.pl_arr);
    }
    {
        VkDescriptorSetLayoutBinding b[28]; memset(b, 0, sizeof(b));
        int nb = 0;
        b[nb].binding = 0; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT; nb++;
        b[nb].binding = 1; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; nb++;
        for (int u = 0; u < 16; u++) {
            b[nb].binding = 16u + (u32)u; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; nb++;
        }
        for (int vu = 0; vu < 4; vu++) {
            b[nb].binding = 32u + (u32)vu; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT; nb++;
        }
        b[nb].binding = 48; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; b[nb].descriptorCount = 16; b[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; b[nb].pImmutableSamplers = lin16; nb++;
        for (int vu = 0; vu < 4; vu++) {
            b[nb].binding = 64u + (u32)vu; b[nb].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; b[nb].descriptorCount = 1; b[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT; b[nb].pImmutableSamplers = &s_vk.samp_point; nb++;
        }
        VkDescriptorSetLayoutCreateInfo dlci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, (uint32_t)nb, b };
        pvkCreateDescriptorSetLayout(s_vk.device, &dlci, NULL, &s_vk.dsl_sep);
        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &s_vk.dsl_sep, 0, NULL };
        pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_vk.pl_sep);
    }

    /* Per-frame descriptor pools, command buffers, fences, semaphores */
    VkDescriptorPoolSize psizes[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_MAX_DRAWS * 2u },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          VK_MAX_DRAWS * 20u },
        { VK_DESCRIPTOR_TYPE_SAMPLER,                VK_MAX_DRAWS * 20u },
    };
    for (int f = 0; f < VK_MAX_FRAMES; f++) {
        VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, VK_MAX_DRAWS, 3, psizes };
        pvkCreateDescriptorPool(s_vk.device, &dpci, NULL, &s_vk.dpool[f]);
        VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, s_vk.qfam };
        pvkCreateCommandPool(s_vk.device, &cpci, NULL, &s_vk.cmd_pool[f]);
        VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s_vk.cmd_pool[f], VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
        pvkAllocateCommandBuffers(s_vk.device, &cbai, &s_vk.cmd_buf[f]);
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
        pvkCreateFence(s_vk.device, &fci, NULL, &s_vk.fence[f]);
        VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
        pvkCreateSemaphore(s_vk.device, &smci, NULL, &s_vk.sem_acq[f]);
        pvkCreateSemaphore(s_vk.device, &smci, NULL, &s_vk.sem_ren[f]);
    }

    /* Transition depth + dummy textures once */
    {
        VkCommandBuffer cb = s_vk.cmd_buf[0];
        VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        pvkBeginCommandBuffer(cb, &cbi);
        vk_img_barrier(cb, s_vk.depth_img, dasp, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                       0, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
        vk_img_barrier(cb, s_vk.dummy_img, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       0, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        vk_img_barrier(cb, s_vk.dummy_cube_img, VK_IMAGE_ASPECT_COLOR_BIT, 6, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       0, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        pvkEndCommandBuffer(cb);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
        pvkQueueSubmit(s_vk.queue, 1, &si, VK_NULL_HANDLE);
        pvkDeviceWaitIdle(s_vk.device);
    }

    /* Allocate double-buffered host-visible streams */
    VkFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (vk_create_buffer((VkDeviceSize)VK_MAX_VERTICES * VK_VERT_STRIDE * 2, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, hv, &s_vk.vp_vb, &s_vk.vp_vb_mem, &s_vk.vp_vb_mapped) != 0) return -1;
    if (vk_create_buffer((VkDeviceSize)VK_MAX_INDICES * sizeof(u32) * 2,     VK_BUFFER_USAGE_INDEX_BUFFER_BIT,  hv, &s_vk.vp_ib, &s_vk.vp_ib_mem, &s_vk.vp_ib_mapped) != 0) return -1;
    if (vk_create_buffer((VkDeviceSize)VK_MAX_DRAWS * VK_CB_STRIDE * 2,      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,hv, &s_vk.vp_cb, &s_vk.vp_cb_mem, &s_vk.vp_cb_mapped) != 0) return -1;
    if (vk_create_buffer((VkDeviceSize)VK_MAX_DRAWS * VK_FPCB_STRIDE * 2,    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,hv, &s_vk.vp_fpcb, &s_vk.vp_fpcb_mem, &s_vk.vp_fpcb_mapped) != 0) return -1;
    if (vk_create_buffer(VK_STAGING_SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, hv, &s_vk.staging, &s_vk.staging_mem, &s_vk.staging_mapped) != 0) return -1;
    if (vk_create_buffer((VkDeviceSize)VK_VBC_MAX_VERTS * VK_VERT_STRIDE, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, hv, &s_vk.vbc_vb, &s_vk.vbc_vb_mem, &s_vk.vbc_vb_mapped) == 0 &&
        vk_create_buffer((VkDeviceSize)VK_VBC_MAX_INDICES * sizeof(u32),  VK_BUFFER_USAGE_INDEX_BUFFER_BIT,  hv, &s_vk.vbc_ib, &s_vk.vbc_ib_mem, &s_vk.vbc_ib_mapped) == 0) {
        s_vk.vbc_table = (VkVBCEntry*)calloc(VK_VBC_HASH_SIZE, sizeof(VkVBCEntry));
    }

    vk_sc_preload();
    if (s_vk_cfg_fullscreen || s_vk_cfg_res_idx != 0) vk_apply_window_mode();

    static rsx_backend vk_be;
    memset(&vk_be, 0, sizeof(vk_be));
    vk_be.draw_arrays        = vk_draw_arrays;
    vk_be.draw_indexed       = vk_draw_indexed;
    vk_be.clear              = vk_clear;
    vk_be.bind_texture       = vk_bind_texture;
    vk_be.set_render_target  = vk_set_state;
    vk_be.set_vertex_attribs = vk_set_state;
    vk_be.set_viewport       = vk_set_state;
    vk_be.set_blend          = vk_set_state;
    vk_be.set_depth_stencil  = vk_set_state;
    vk_be.set_color_mask     = vk_set_state;
    vk_be.set_alpha_test     = vk_set_state;
    vk_be.set_shader         = vk_set_state;
    vk_be.present            = vk_flip_cb;
    rsx_set_backend(&vk_be);

    s_vk.last_fps_time = GetTickCount64();
    s_vk.initialized = 1;
    printf("[Vulkan] Initialized (%ux%u, GPU: %s)\n", width, height, s_vk.gpu_name);
    fflush(stdout);
    return 0;
}

void rsx_vulkan_win32_shutdown(void)
{
    if (!s_vk.initialized) return;
    s_vk.initialized = 0;
    vk_settings_close();
    pvkDeviceWaitIdle(s_vk.device);
    vk_destroy_swapchain();
    pvkDestroyDevice(s_vk.device, NULL);
    pvkDestroySurfaceKHR(s_vk.instance, s_vk.surface, NULL);
    pvkDestroyInstance(s_vk.instance, NULL);
    if (s_vk.hwnd) DestroyWindow(s_vk.hwnd);
    if (s_vk_dll) { FreeLibrary(s_vk_dll); s_vk_dll = NULL; }
}

int rsx_vulkan_win32_pump_messages(void)
{
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { s_vk.window_closed = 1; return -1; }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_F1) {
            vk_settings_toggle(s_vk.hwnd);
            continue;
        }
        if (msg.message == WM_MOUSEWHEEL && krbw_settings_ui_is_open()) {
            krbw_settings_ui_mouse_wheel(GET_WHEEL_DELTA_WPARAM(msg.wParam));
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return s_vk.window_closed ? -1 : 0;
}

void rsx_vulkan_win32_present(void)
{
    vk_render_frame(1);
}

#endif /* _WIN32 */
