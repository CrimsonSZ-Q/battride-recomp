/*
 * ps3recomp - cellPad HLE implementation
 *
 * Reads real gamepad input from the host and translates to PS3 pad format.
 *
 * Backend selection:
 *   - Windows default: XInput (no extra dependencies)
 *   - Everywhere else / if PS3RECOMP_PAD_USE_SDL2 is defined: SDL2 GameController
 *
 * Define PS3RECOMP_PAD_USE_SDL2 to force SDL2 backend on Windows.
 */

#include <time.h>
#include "cellPad.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../../runtime/platform/win32_compat.h"   /* GetTickCount64 on POSIX */
#include "../../runtime/ppu/ppu_memory.h"   /* GUEST_PTR, vm_write*: guest EA -> host */
#include "ps3emu/log_first.h"

/* PAD_CLOCK=flips: PAD_SCRIPT and PAD_STICK times count guest flips instead of
 * wall-clock seconds. A loaded machine runs a title at a third of its usual
 * frame rate, and a wall-clock schedule then presses START on the logos; a
 * flip schedule replays the same screens however slow the run is. */
extern u32 cellGcm_flip_request_count(void);
static double pad_clock(unsigned long long t0_ms)
{
    static int flips = -1;
    if (flips < 0) { const char* e = getenv("PAD_CLOCK"); flips = e && !strcmp(e, "flips"); }
    return flips ? (double)cellGcm_flip_request_count()
                 : (double)(GetTickCount64() - t0_ms) / 1000.0;
}

/* ---------------------------------------------------------------------------
 * Backend selection
 * -----------------------------------------------------------------------*/

#if defined(PS3RECOMP_PAD_USE_SDL2)
  #define PAD_BACKEND_SDL2  1
  #define PAD_BACKEND_XINPUT 0
#elif defined(_WIN32)
  #define PAD_BACKEND_SDL2  0
  #define PAD_BACKEND_XINPUT 1
#else
  #define PAD_BACKEND_SDL2  1
  #define PAD_BACKEND_XINPUT 0
#endif

#if PAD_BACKEND_XINPUT
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <xinput.h>
  #include <mmsystem.h>
  #pragma comment(lib, "xinput.lib")
  #pragma comment(lib, "winmm.lib")
#endif

#if PAD_BACKEND_SDL2
  #include <SDL2/SDL.h>
#endif

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

#define PAD_MAX_HOST_PORTS  4  /* XInput supports max 4; SDL may support more */

typedef struct {
    int  connected;
    u16  buttons;           /* CELL_PAD_CTRL_* bitmask */
    u8   analog_lx;         /* 0-255, center=128 */
    u8   analog_ly;
    u8   analog_rx;
    u8   analog_ry;
    u8   trigger_l2;        /* 0-255 */
    u8   trigger_r2;        /* 0-255 */
    /* Pressure-sensitive face buttons (0-255) */
    u8   press_right;
    u8   press_left;
    u8   press_up;
    u8   press_down;
    u8   press_triangle;
    u8   press_circle;
    u8   press_cross;
    u8   press_square;
    u8   press_l1;
    u8   press_r1;
} PadHostState;

static int           s_pad_initialized = 0;
static u32           s_max_connect = 0;
static u32           s_port_setting[CELL_PAD_MAX_PORT_NUM];
static PadHostState  s_host_state[PAD_MAX_HOST_PORTS];

/* Optional host callback to suppress pad button presses (e.g. while a native
 * cellSail movie overlay is active and briefly after user skip so the skip
 * key does not trigger dual-teardown or leak into the next scene's loader). */
typedef int (*cellPad_suppress_fn)(void);
static cellPad_suppress_fn s_pad_suppress_cb = NULL;
void cellPad_set_suppress_callback(cellPad_suppress_fn cb)
{
    s_pad_suppress_cb = cb;
}
/* Per-port "a report has arrived since your last read" flag; see cellPadGetData. */
static int s_data_fresh[PAD_MAX_HOST_PORTS];

#if PAD_BACKEND_SDL2
static SDL_GameController* s_sdl_controllers[PAD_MAX_HOST_PORTS];
static int s_sdl_inited = 0;
#endif

/* ---------------------------------------------------------------------------
 * Rumble (cellPadSetActDirect)
 *
 * A DualShock 3 has two motors: the small one (motor[0]) is on or off, the
 * large one (motor[1]) takes 0-255. A title sets them and they stay that way
 * until it sets them again; some titles only call when the value changes.
 * SDL's rumble runs for a duration instead, so the last request per port is
 * kept and renewed from the pad poll while it is non-zero. If the title stops
 * polling (a hang, a closed window), the motors stop within
 * PAD_RUMBLE_HOLD_MS. Large -> the host's low-frequency motor, small -> the
 * high-frequency one, which is how DualShock 4, DualSense and Xbox pads are
 * laid out too.
 * -------------------------------------------------------------------------*/

#define PAD_RUMBLE_HOLD_MS     1000   /* one SDL request lasts this long ... */
#define PAD_RUMBLE_RENEW_MS     400   /* ... and is renewed this often */

typedef struct {
    u16 lo, hi;                 /* what the host motors were last asked for */
    unsigned long long sent_ms; /* when (pad_now_ms), 0 = nothing to renew */
} PadRumble;
static PadRumble s_rumble[PAD_MAX_HOST_PORTS];

static unsigned long long pad_now_ms(void);

/* The two host motor levels (0-65535) for a PS3 actuator request. */
static void pad_rumble_levels(u8 small_on, u8 large, u16* lo, u16* hi)
{
    *lo = (u16)(large * 257u);
    *hi = small_on ? 0xFFFFu : 0u;
}

/* ---------------------------------------------------------------------------
 * XInput backend
 * -----------------------------------------------------------------------*/

#if PAD_BACKEND_XINPUT

/* Deadzone for analog sticks (same as XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE) */
#define PAD_STICK_DEADZONE  7849
#define PAD_TRIGGER_THRESHOLD 30

static u8 pad_xinput_stick_to_u8(short raw, short deadzone)
{
    float normalized;
    if (raw > deadzone)
        normalized = (float)(raw - deadzone) / (float)(32767 - deadzone);
    else if (raw < -deadzone)
        normalized = (float)(raw + deadzone) / (float)(32767 - deadzone);
    else
        normalized = 0.0f;

    /* Map -1.0..1.0 to 0..255 with center at 128 */
    int val = (int)(normalized * 127.0f) + 128;
    if (val < 0) val = 0;
    if (val > 255) val = 255;
    return (u8)val;
}

/* Keyboard fallback for port 0.
 *
 * The only backend here is XInput, so on a machine with no controller plugged
 * in a title gets a pad that is reported present and never presses anything --
 * it can be watched but not played. That is what The Simpsons Arcade Game hit:
 * it reached its attract loop and no input existed to start a game.
 *
 * Only fills in for port 0, only when XInput found nothing there, so a real
 * controller always wins and nothing changes for a port that has one. Keys are
 * read only while a window of THIS process is in the foreground, so typing in
 * another application does not drive the game. Set PAD_NO_KEYBOARD=1 to
 * disable it entirely.
 *
 * Arrows = d-pad, Z/X/A/S = cross/circle/square/triangle, Q/W = L1/R1,
 * 1/2 = L2/R2, Enter = START, Tab = SELECT. The left stick mirrors the d-pad
 * so a title that reads the stick instead is playable too. */
#ifdef _WIN32
/* ---------------------------------------------------------------------------
 * Custom Keybind Mapping + Controller Mode + Native DS4/DualSense HID Driver
 * -------------------------------------------------------------------------*/

typedef struct {
    const char* key_id;      /* INI key name (e.g. "kb_cross") */
    const char* label;       /* Display name in F1 menu */
    u16         ps3_btn;     /* CELL_PAD_CTRL_* or 0 for analog stick */
    int         stick_axis;  /* 0=none, 1=LS_UP, 2=LS_DN, 3=LS_LT, 4=LS_RT,
                                5=RS_UP, 6=RS_DN, 7=RS_LT, 8=RS_RT */
    int         default_vk;
    int         vk;          /* Current Win32 VK code (0 = unbound) */
} PadKeyBind;

static PadKeyBind s_keybinds[] = {
    { "kb_up",       "D-Pad Up",          CELL_PAD_CTRL_UP,       0, VK_UP,     VK_UP     },
    { "kb_down",     "D-Pad Down",        CELL_PAD_CTRL_DOWN,     0, VK_DOWN,   VK_DOWN   },
    { "kb_left",     "D-Pad Left",        CELL_PAD_CTRL_LEFT,     0, VK_LEFT,   VK_LEFT   },
    { "kb_right",    "D-Pad Right",       CELL_PAD_CTRL_RIGHT,    0, VK_RIGHT,  VK_RIGHT  },
    { "kb_cross",    "Cross (X)",         CELL_PAD_CTRL_CROSS,    0, 'Z',       'Z'       },
    { "kb_circle",   "Circle (O)",        CELL_PAD_CTRL_CIRCLE,   0, 'X',       'X'       },
    { "kb_square",   "Square ([])",       CELL_PAD_CTRL_SQUARE,   0, 'A',       'A'       },
    { "kb_triangle", "Triangle (/\\)",    CELL_PAD_CTRL_TRIANGLE, 0, 'S',       'S'       },
    { "kb_l1",       "L1",                CELL_PAD_CTRL_L1,       0, 'Q',       'Q'       },
    { "kb_r1",       "R1",                CELL_PAD_CTRL_R1,       0, 'E',       'E'       },
    { "kb_l2",       "L2",                CELL_PAD_CTRL_L2,       0, '1',       '1'       },
    { "kb_r2",       "R2",                CELL_PAD_CTRL_R2,       0, '2',       '2'       },
    { "kb_l3",       "L3 (Left Click)",   CELL_PAD_CTRL_L3,       0, '3',       '3'       },
    { "kb_r3",       "R3 (Right Click)",  CELL_PAD_CTRL_R3,       0, '4',       '4'       },
    { "kb_start",    "START",             CELL_PAD_CTRL_START,    0, VK_RETURN, VK_RETURN },
    { "kb_select",   "SELECT",            CELL_PAD_CTRL_SELECT,   0, VK_TAB,    VK_TAB    },
    { "kb_ls_up",    "Left Stick Up",     0,                      1, 0,         0         },
    { "kb_ls_down",  "Left Stick Down",   0,                      2, 0,         0         },
    { "kb_ls_left",  "Left Stick Left",   0,                      3, 0,         0         },
    { "kb_ls_right", "Left Stick Right",  0,                      4, 0,         0         },
    { "kb_rs_up",    "Right Stick Up",    0,                      5, 'I',       'I'       },
    { "kb_rs_down",  "Right Stick Down",  0,                      6, 'K',       'K'       },
    { "kb_rs_left",  "Right Stick Left",  0,                      7, 'J',       'J'       },
    { "kb_rs_right", "Right Stick Right", 0,                      8, 'L',       'L'       },
};
#define PAD_KEYBIND_COUNT ((int)(sizeof(s_keybinds) / sizeof(s_keybinds[0])))

static int  s_ctrl_mode       = CELL_PAD_CTRL_MODE_AUTO;
static int  s_ui_capturing    = 0;
static char s_active_dev[96]  = "Keyboard";

static const char* pad_vk_to_name(int vk, char* buf, size_t bsz)
{
    if (vk <= 0) return "(Unbound)";
    switch (vk) {
    case VK_UP:       return "Up Arrow";
    case VK_DOWN:     return "Down Arrow";
    case VK_LEFT:     return "Left Arrow";
    case VK_RIGHT:    return "Right Arrow";
    case VK_RETURN:   return "Enter";
    case VK_TAB:      return "Tab";
    case VK_SPACE:    return "Space";
    case VK_BACK:     return "Backspace";
    case VK_SHIFT:    return "Shift";
    case VK_LSHIFT:   return "L-Shift";
    case VK_RSHIFT:   return "R-Shift";
    case VK_CONTROL:  return "Ctrl";
    case VK_LCONTROL: return "L-Ctrl";
    case VK_RCONTROL: return "R-Ctrl";
    case VK_MENU:     return "Alt";
    case VK_LMENU:    return "L-Alt";
    case VK_RMENU:    return "R-Alt";
    case VK_ESCAPE:   return "Esc";
    case VK_INSERT:   return "Insert";
    case VK_DELETE:   return "Delete";
    case VK_HOME:     return "Home";
    case VK_END:      return "End";
    case VK_PRIOR:    return "Page Up";
    case VK_NEXT:     return "Page Down";
    default: break;
    }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        snprintf(buf, bsz, "%c", (char)vk);
        return buf;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        snprintf(buf, bsz, "Num %d", vk - VK_NUMPAD0);
        return buf;
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        snprintf(buf, bsz, "F%d", vk - VK_F1 + 1);
        return buf;
    }
    UINT sc = MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
    if (sc && GetKeyNameTextA((LONG)(sc << 16), buf, (int)bsz) > 0)
        return buf;
    snprintf(buf, bsz, "VK 0x%02X", vk);
    return buf;
}

int cellPad_get_bind_count(void) { return PAD_KEYBIND_COUNT; }
const char* cellPad_get_bind_label(int idx)
{
    if (idx < 0 || idx >= PAD_KEYBIND_COUNT) return "";
    return s_keybinds[idx].label;
}
const char* cellPad_get_bind_key_name(int idx)
{
    static char bufs[8][32];
    static int ring = 0;
    if (idx < 0 || idx >= PAD_KEYBIND_COUNT) return "";
    char* b = bufs[(ring++) & 7];
    return pad_vk_to_name(s_keybinds[idx].vk, b, 32);
}
int cellPad_get_bind_vk(int idx)
{
    if (idx < 0 || idx >= PAD_KEYBIND_COUNT) return 0;
    return s_keybinds[idx].vk;
}
void cellPad_set_bind_vk(int idx, int vk)
{
    if (idx < 0 || idx >= PAD_KEYBIND_COUNT) return;
    if (vk != 0) {
        /* Clear any conflicting bind that was already using this key */
        for (int i = 0; i < PAD_KEYBIND_COUNT; i++) {
            if (i != idx && s_keybinds[i].vk == vk)
                s_keybinds[i].vk = 0;
        }
    }
    s_keybinds[idx].vk = vk;
}
void cellPad_reset_default_binds(void)
{
    for (int i = 0; i < PAD_KEYBIND_COUNT; i++)
        s_keybinds[i].vk = s_keybinds[i].default_vk;
}
void cellPad_set_controller_mode(int mode)
{
    if (mode >= CELL_PAD_CTRL_MODE_AUTO && mode <= CELL_PAD_CTRL_MODE_KEYBOARD)
        s_ctrl_mode = mode;
}
int cellPad_get_controller_mode(void) { return s_ctrl_mode; }
const char* cellPad_get_active_device_name(void) { return s_active_dev; }
void cellPad_set_ui_capture(int capturing) { s_ui_capturing = capturing ? 1 : 0; }

void cellPad_load_config_file(const char* path)
{
    if (!path) return;
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        int val = 0;
        if (sscanf(line, "controller_mode = %d", &val) == 1 ||
            sscanf(line, "controller_mode=%d", &val) == 1) {
            cellPad_set_controller_mode(val);
            continue;
        }
        char kname[64];
        if (sscanf(line, "%63[^= \t\r\n] = %d", kname, &val) == 2 ||
            sscanf(line, "%63[^= \t\r\n]=%d", kname, &val) == 2) {
            for (int i = 0; i < PAD_KEYBIND_COUNT; i++) {
                if (strcmp(kname, s_keybinds[i].key_id) == 0) {
                    s_keybinds[i].vk = val;
                    break;
                }
            }
        }
    }
    fclose(f);
}

void cellPad_save_config_section(void* fp_stdio)
{
    FILE* f = (FILE*)fp_stdio;
    if (!f) return;
    fprintf(f, "\n[controls]\n");
    fprintf(f, "controller_mode=%d\n", s_ctrl_mode);
    for (int i = 0; i < PAD_KEYBIND_COUNT; i++)
        fprintf(f, "%s=%d\n", s_keybinds[i].key_id, s_keybinds[i].vk);
}

/* ---------------------------------------------------------------------------
 * Native Windows HID Driver for Sony DualShock 4 & DualSense (USB + Bluetooth)
 * Uses dynamic LoadLibrary of hid.dll & setupapi.dll (zero extra link deps).
 * -------------------------------------------------------------------------*/
typedef struct {
    ULONG  Size;
    USHORT VendorID;
    USHORT ProductID;
    USHORT VersionNumber;
} KrbwHidAttrs;

typedef struct {
    DWORD     cbSize;
    GUID      InterfaceClassGuid;
    DWORD     Flags;
    ULONG_PTR Reserved;
} KrbwSpDevIfaceData;

typedef struct {
    DWORD cbSize;
    char  DevicePath[512];
} KrbwSpDevIfaceDetailA;

typedef void   (WINAPI *PFN_HidD_GetHidGuid)(GUID*);
typedef BOOLEAN(WINAPI *PFN_HidD_GetAttributes)(HANDLE, KrbwHidAttrs*);
typedef HANDLE (WINAPI *PFN_SetupDiGetClassDevsA)(const GUID*, PCSTR, HWND, DWORD);
typedef BOOL   (WINAPI *PFN_SetupDiEnumDeviceInterfaces)(HANDLE, void*, const GUID*, DWORD, KrbwSpDevIfaceData*);
typedef BOOL   (WINAPI *PFN_SetupDiGetDeviceInterfaceDetailA)(HANDLE, KrbwSpDevIfaceData*, KrbwSpDevIfaceDetailA*, DWORD, DWORD*, void*);
typedef BOOL   (WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HANDLE);

typedef struct {
    HANDLE     handle;
    OVERLAPPED ov;
    int        pending;
    int        is_ds5;      /* 0 = DualShock 4, 1 = DualSense */
    int        is_bt;
    u8         buf[128];
    u8         last_report[128];
    DWORD      last_len;
    int        has_report;
    char       name[64];
} SonyHidPad;

static SonyHidPad s_sony_pad;
static ULONGLONG  s_sony_last_scan_ms = 0;

static void sony_hid_close(void)
{
    if (s_sony_pad.handle && s_sony_pad.handle != INVALID_HANDLE_VALUE) {
        CancelIo(s_sony_pad.handle);
        CloseHandle(s_sony_pad.handle);
    }
    if (s_sony_pad.ov.hEvent) CloseHandle(s_sony_pad.ov.hEvent);
    memset(&s_sony_pad, 0, sizeof(s_sony_pad));
}

static void sony_hid_try_open(void)
{
    static int s_loaded = 0;
    static PFN_HidD_GetHidGuid pGetHidGuid = NULL;
    static PFN_HidD_GetAttributes pGetAttrs = NULL;
    static PFN_SetupDiGetClassDevsA pGetClassDevs = NULL;
    static PFN_SetupDiEnumDeviceInterfaces pEnumIface = NULL;
    static PFN_SetupDiGetDeviceInterfaceDetailA pGetDetail = NULL;
    static PFN_SetupDiDestroyDeviceInfoList pDestroyList = NULL;

    if (!s_loaded) {
        s_loaded = 1;
        HMODULE hHid = LoadLibraryA("hid.dll");
        HMODULE hSup = LoadLibraryA("setupapi.dll");
        if (hHid && hSup) {
            pGetHidGuid   = (PFN_HidD_GetHidGuid)GetProcAddress(hHid, "HidD_GetHidGuid");
            pGetAttrs     = (PFN_HidD_GetAttributes)GetProcAddress(hHid, "HidD_GetAttributes");
            pGetClassDevs = (PFN_SetupDiGetClassDevsA)GetProcAddress(hSup, "SetupDiGetClassDevsA");
            pEnumIface    = (PFN_SetupDiEnumDeviceInterfaces)GetProcAddress(hSup, "SetupDiEnumDeviceInterfaces");
            pGetDetail    = (PFN_SetupDiGetDeviceInterfaceDetailA)GetProcAddress(hSup, "SetupDiGetDeviceInterfaceDetailA");
            pDestroyList  = (PFN_SetupDiDestroyDeviceInfoList)GetProcAddress(hSup, "SetupDiDestroyDeviceInfoList");
        }
    }
    if (!pGetHidGuid || !pGetAttrs || !pGetClassDevs || !pEnumIface || !pGetDetail || !pDestroyList)
        return;

    GUID hidGuid;
    pGetHidGuid(&hidGuid);
    /* DIGCF_PRESENT (0x02) | DIGCF_DEVICEINTERFACE (0x10) = 0x12 */
    HANDLE devInfo = pGetClassDevs(&hidGuid, NULL, NULL, 0x12u);
    if (!devInfo || devInfo == INVALID_HANDLE_VALUE) return;

    KrbwSpDevIfaceData ifData;
    ifData.cbSize = sizeof(ifData);
    for (DWORD idx = 0; pEnumIface(devInfo, NULL, &hidGuid, idx, &ifData); idx++) {
        KrbwSpDevIfaceDetailA detail;
        memset(&detail, 0, sizeof(detail));
        detail.cbSize = (sizeof(void*) == 8) ? 8u : 5u;
        if (!pGetDetail(devInfo, &ifData, &detail, sizeof(detail), NULL, NULL))
            continue;

        HANDLE h = CreateFileA(detail.DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileA(detail.DevicePath, GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        KrbwHidAttrs attrs;
        attrs.Size = sizeof(attrs);
        if (pGetAttrs(h, &attrs) && attrs.VendorID == 0x054Cu) {
            int is_ds4 = (attrs.ProductID == 0x05C4u || attrs.ProductID == 0x09CCu ||
                          attrs.ProductID == 0x0BA0u);
            int is_ds5 = (attrs.ProductID == 0x0CE6u || attrs.ProductID == 0x0DF2u);
            if (is_ds4 || is_ds5) {
                memset(&s_sony_pad, 0, sizeof(s_sony_pad));
                s_sony_pad.handle    = h;
                s_sony_pad.is_ds5    = is_ds5;
                s_sony_pad.ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
                snprintf(s_sony_pad.name, sizeof(s_sony_pad.name), "%s (HID)",
                         is_ds5 ? "DualSense" : "DualShock 4");
                printf("[cellPad] Connected Sony %s (VID=0x%04X PID=0x%04X)\n",
                       s_sony_pad.name, attrs.VendorID, attrs.ProductID);
                fflush(stdout);
                pDestroyList(devInfo);
                return;
            }
        }
        CloseHandle(h);
    }
    pDestroyList(devInfo);
}

static u8 pad_apply_u8_deadzone(u8 v, int dz)
{
    int d = (int)v - 128;
    if (d > -dz && d < dz) return 128;
    return v;
}

static void pad_apply_hat(u8 hat, u16* btns)
{
    switch (hat & 0x0Fu) {
    case 0: *btns |= CELL_PAD_CTRL_UP; break;
    case 1: *btns |= CELL_PAD_CTRL_UP | CELL_PAD_CTRL_RIGHT; break;
    case 2: *btns |= CELL_PAD_CTRL_RIGHT; break;
    case 3: *btns |= CELL_PAD_CTRL_DOWN | CELL_PAD_CTRL_RIGHT; break;
    case 4: *btns |= CELL_PAD_CTRL_DOWN; break;
    case 5: *btns |= CELL_PAD_CTRL_DOWN | CELL_PAD_CTRL_LEFT; break;
    case 6: *btns |= CELL_PAD_CTRL_LEFT; break;
    case 7: *btns |= CELL_PAD_CTRL_UP | CELL_PAD_CTRL_LEFT; break;
    default: break;
    }
}

static int pad_poll_sony_hid(PadHostState* hs)
{
    ULONGLONG now = GetTickCount64();
    if (!s_sony_pad.handle) {
        if (now - s_sony_last_scan_ms < 2000ull) return 0;
        s_sony_last_scan_ms = now;
        sony_hid_try_open();
        if (!s_sony_pad.handle) return 0;
    }

    /* Drain any queued overlapped HID reports (non-blocking). */
    for (int tries = 0; tries < 8; tries++) {
        if (s_sony_pad.pending) {
            DWORD nread = 0;
            if (!GetOverlappedResult(s_sony_pad.handle, &s_sony_pad.ov, &nread, FALSE)) {
                DWORD err = GetLastError();
                if (err == ERROR_IO_INCOMPLETE) break;
                sony_hid_close();
                return 0;
            }
            s_sony_pad.pending = 0;
            if (nread >= 10) {
                memcpy(s_sony_pad.last_report, s_sony_pad.buf, nread > 128 ? 128 : nread);
                s_sony_pad.last_len   = nread;
                s_sony_pad.has_report = 1;
            }
        }
        ResetEvent(s_sony_pad.ov.hEvent);
        DWORD nread = 0;
        BOOL ok = ReadFile(s_sony_pad.handle, s_sony_pad.buf, sizeof(s_sony_pad.buf),
                           &nread, &s_sony_pad.ov);
        if (ok) {
            if (nread >= 10) {
                memcpy(s_sony_pad.last_report, s_sony_pad.buf, nread > 128 ? 128 : nread);
                s_sony_pad.last_len   = nread;
                s_sony_pad.has_report = 1;
            }
        } else {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                s_sony_pad.pending = 1;
                break;
            }
            sony_hid_close();
            return 0;
        }
    }

    if (!s_sony_pad.has_report) return 0;
    const u8* r = s_sony_pad.last_report;
    u8 rid = r[0];
    u8 lx = 128, ly = 128, rx = 128, ry = 128, l2 = 0, r2 = 0;
    u8 b0 = 0, b1 = 0, b2 = 0;

    if (!s_sony_pad.is_ds5) {
        /* DualShock 4: USB Report 0x01 (offset 1) or BT Report 0x11 (offset 3) */
        int o = (rid == 0x11 && s_sony_pad.last_len >= 12) ? 3 : 1;
        lx = r[o + 0]; ly = r[o + 1]; rx = r[o + 2]; ry = r[o + 3];
        b0 = r[o + 4]; b1 = r[o + 5]; b2 = r[o + 6];
        l2 = (s_sony_pad.last_len > (DWORD)(o + 7)) ? r[o + 7] : ((b1 & 0x04) ? 255 : 0);
        r2 = (s_sony_pad.last_len > (DWORD)(o + 8)) ? r[o + 8] : ((b1 & 0x08) ? 255 : 0);
    } else {
        /* DualSense: USB Report 0x01 (offset 1) or BT Report 0x31 (offset 2) */
        int o = (rid == 0x31 && s_sony_pad.last_len >= 12) ? 2 : 1;
        lx = r[o + 0]; ly = r[o + 1]; rx = r[o + 2]; ry = r[o + 3];
        l2 = r[o + 4]; r2 = r[o + 5];
        b0 = r[o + 7]; b1 = r[o + 8]; b2 = r[o + 9];
    }

    u16 btns = 0;
    pad_apply_hat(b0, &btns);
    if (b0 & 0x10) btns |= CELL_PAD_CTRL_SQUARE;
    if (b0 & 0x20) btns |= CELL_PAD_CTRL_CROSS;
    if (b0 & 0x40) btns |= CELL_PAD_CTRL_CIRCLE;
    if (b0 & 0x80) btns |= CELL_PAD_CTRL_TRIANGLE;
    if (b1 & 0x01) btns |= CELL_PAD_CTRL_L1;
    if (b1 & 0x02) btns |= CELL_PAD_CTRL_R1;
    if ((b1 & 0x04) || l2 > PAD_TRIGGER_THRESHOLD) btns |= CELL_PAD_CTRL_L2;
    if ((b1 & 0x08) || r2 > PAD_TRIGGER_THRESHOLD) btns |= CELL_PAD_CTRL_R2;
    if ((b1 & 0x10) || (b2 & 0x02)) btns |= CELL_PAD_CTRL_SELECT; /* Share / Touchpad */
    if (b1 & 0x20) btns |= CELL_PAD_CTRL_START;  /* Options */
    if (b1 & 0x40) btns |= CELL_PAD_CTRL_L3;
    if (b1 & 0x80) btns |= CELL_PAD_CTRL_R3;

    hs->connected  = 1;
    hs->buttons    = btns;
    hs->analog_lx  = pad_apply_u8_deadzone(lx, 12);
    hs->analog_ly  = pad_apply_u8_deadzone(ly, 12);
    hs->analog_rx  = pad_apply_u8_deadzone(rx, 12);
    hs->analog_ry  = pad_apply_u8_deadzone(ry, 12);
    hs->trigger_l2 = l2;
    hs->trigger_r2 = r2;
    hs->press_up       = (btns & CELL_PAD_CTRL_UP)       ? 255 : 0;
    hs->press_down     = (btns & CELL_PAD_CTRL_DOWN)     ? 255 : 0;
    hs->press_left     = (btns & CELL_PAD_CTRL_LEFT)     ? 255 : 0;
    hs->press_right    = (btns & CELL_PAD_CTRL_RIGHT)    ? 255 : 0;
    hs->press_triangle = (btns & CELL_PAD_CTRL_TRIANGLE) ? 255 : 0;
    hs->press_circle   = (btns & CELL_PAD_CTRL_CIRCLE)   ? 255 : 0;
    hs->press_cross    = (btns & CELL_PAD_CTRL_CROSS)    ? 255 : 0;
    hs->press_square   = (btns & CELL_PAD_CTRL_SQUARE)   ? 255 : 0;
    hs->press_l1       = (btns & CELL_PAD_CTRL_L1)       ? 255 : 0;
    hs->press_r1       = (btns & CELL_PAD_CTRL_R1)       ? 255 : 0;
    snprintf(s_active_dev, sizeof(s_active_dev), "%s", s_sony_pad.name);
    return 1;
}

/* Generic DirectInput / WinMM joystick fallback (for non-XInput, non-Sony pads) */
static int pad_poll_winmm(PadHostState* hs)
{
    JOYINFOEX ji;
    memset(&ji, 0, sizeof(ji));
    ji.dwSize  = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;
    if (joyGetPosEx(JOYSTICKID1, &ji) != JOYERR_NOERROR)
        return 0;

    u16 btns = 0;
    DWORD b = ji.dwButtons;
    if (b & 0x0001) btns |= CELL_PAD_CTRL_SQUARE;
    if (b & 0x0002) btns |= CELL_PAD_CTRL_CROSS;
    if (b & 0x0004) btns |= CELL_PAD_CTRL_CIRCLE;
    if (b & 0x0008) btns |= CELL_PAD_CTRL_TRIANGLE;
    if (b & 0x0010) btns |= CELL_PAD_CTRL_L1;
    if (b & 0x0020) btns |= CELL_PAD_CTRL_R1;
    if (b & 0x0040) btns |= CELL_PAD_CTRL_L2;
    if (b & 0x0080) btns |= CELL_PAD_CTRL_R2;
    if (b & 0x0100) btns |= CELL_PAD_CTRL_SELECT;
    if (b & 0x0200) btns |= CELL_PAD_CTRL_START;
    if (b & 0x0400) btns |= CELL_PAD_CTRL_L3;
    if (b & 0x0800) btns |= CELL_PAD_CTRL_R3;

    if (ji.dwPOV != JOY_POVCENTERED && ji.dwPOV <= 35900) {
        DWORD deg = ji.dwPOV / 100;
        if (deg >= 315 || deg <= 45)  btns |= CELL_PAD_CTRL_UP;
        if (deg >= 45  && deg <= 135) btns |= CELL_PAD_CTRL_RIGHT;
        if (deg >= 135 && deg <= 225) btns |= CELL_PAD_CTRL_DOWN;
        if (deg >= 225 && deg <= 315) btns |= CELL_PAD_CTRL_LEFT;
    }

    hs->connected  = 1;
    hs->buttons    = btns;
    hs->analog_lx  = pad_apply_u8_deadzone((u8)(ji.dwXpos >> 8), 14);
    hs->analog_ly  = pad_apply_u8_deadzone((u8)(ji.dwYpos >> 8), 14);
    hs->analog_rx  = pad_apply_u8_deadzone((u8)(ji.dwZpos >> 8), 14);
    hs->analog_ry  = pad_apply_u8_deadzone((u8)(ji.dwRpos >> 8), 14);
    hs->trigger_l2 = (btns & CELL_PAD_CTRL_L2) ? 255 : 0;
    hs->trigger_r2 = (btns & CELL_PAD_CTRL_R2) ? 255 : 0;
    hs->press_up       = (btns & CELL_PAD_CTRL_UP)       ? 255 : 0;
    hs->press_down     = (btns & CELL_PAD_CTRL_DOWN)     ? 255 : 0;
    hs->press_left     = (btns & CELL_PAD_CTRL_LEFT)     ? 255 : 0;
    hs->press_right    = (btns & CELL_PAD_CTRL_RIGHT)    ? 255 : 0;
    hs->press_triangle = (btns & CELL_PAD_CTRL_TRIANGLE) ? 255 : 0;
    hs->press_circle   = (btns & CELL_PAD_CTRL_CIRCLE)   ? 255 : 0;
    hs->press_cross    = (btns & CELL_PAD_CTRL_CROSS)    ? 255 : 0;
    hs->press_square   = (btns & CELL_PAD_CTRL_SQUARE)   ? 255 : 0;
    hs->press_l1       = (btns & CELL_PAD_CTRL_L1)       ? 255 : 0;
    hs->press_r1       = (btns & CELL_PAD_CTRL_R1)       ? 255 : 0;
    snprintf(s_active_dev, sizeof(s_active_dev), "Generic Gamepad (WinMM)");
    return 1;
}

static int pad_host_window_focused(void)
{
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

static void pad_poll_keyboard(int merge_with_controller)
{
    static int off = -1;
    if (off < 0) off = getenv("PAD_NO_KEYBOARD") ? 1 : 0;
    if (off) return;

    PadHostState* hs = &s_host_state[0];
    if (s_ui_capturing || !pad_host_window_focused()) {
        if (!merge_with_controller) {
            hs->buttons = 0;
            hs->analog_lx = hs->analog_ly = 128;
            hs->analog_rx = hs->analog_ry = 128;
            hs->trigger_l2 = hs->trigger_r2 = 0;
            hs->connected = 1;
        }
        return;
    }

    u16 btns = 0;
    int ls_bound = 0;
    int ls_u = 0, ls_d = 0, ls_l = 0, ls_r = 0;
    int rs_u = 0, rs_d = 0, rs_l = 0, rs_r = 0;

    for (int i = 0; i < PAD_KEYBIND_COUNT; i++) {
        int vk = s_keybinds[i].vk;
        if (s_keybinds[i].stick_axis >= 1 && s_keybinds[i].stick_axis <= 4 && vk > 0)
            ls_bound = 1;
        if (vk <= 0) continue;
        if (GetAsyncKeyState(vk) & 0x8000) {
            if (s_keybinds[i].ps3_btn)
                btns |= s_keybinds[i].ps3_btn;
            switch (s_keybinds[i].stick_axis) {
            case 1: ls_u = 1; break;
            case 2: ls_d = 1; break;
            case 3: ls_l = 1; break;
            case 4: ls_r = 1; break;
            case 5: rs_u = 1; break;
            case 6: rs_d = 1; break;
            case 7: rs_l = 1; break;
            case 8: rs_r = 1; break;
            default: break;
            }
        }
    }

    if (merge_with_controller) {
        hs->buttons |= btns;
        if (btns & CELL_PAD_CTRL_L2) hs->trigger_l2 = 255;
        if (btns & CELL_PAD_CTRL_R2) hs->trigger_r2 = 255;
        if (ls_l) hs->analog_lx = 0; else if (ls_r) hs->analog_lx = 255;
        if (ls_u) hs->analog_ly = 0; else if (ls_d) hs->analog_ly = 255;
        if (rs_l) hs->analog_rx = 0; else if (rs_r) hs->analog_rx = 255;
        if (rs_u) hs->analog_ry = 0; else if (rs_d) hs->analog_ry = 255;
        return;
    }

    hs->buttons   = btns;
    hs->connected = 1;
    if (ls_bound) {
        hs->analog_lx = (u8)(ls_l ? 0 : (ls_r ? 255 : 128));
        hs->analog_ly = (u8)(ls_u ? 0 : (ls_d ? 255 : 128));
    } else {
        hs->analog_lx = (u8)((btns & CELL_PAD_CTRL_LEFT) ? 0 :
                             (btns & CELL_PAD_CTRL_RIGHT) ? 255 : 128);
        hs->analog_ly = (u8)((btns & CELL_PAD_CTRL_UP) ? 0 :
                             (btns & CELL_PAD_CTRL_DOWN) ? 255 : 128);
    }
    hs->analog_rx = (u8)(rs_l ? 0 : (rs_r ? 255 : 128));
    hs->analog_ry = (u8)(rs_u ? 0 : (rs_d ? 255 : 128));
    hs->trigger_l2 = (u8)((btns & CELL_PAD_CTRL_L2) ? 255 : 0);
    hs->trigger_r2 = (u8)((btns & CELL_PAD_CTRL_R2) ? 255 : 0);
    hs->press_up       = (btns & CELL_PAD_CTRL_UP)       ? 255 : 0;
    hs->press_down     = (btns & CELL_PAD_CTRL_DOWN)     ? 255 : 0;
    hs->press_left     = (btns & CELL_PAD_CTRL_LEFT)     ? 255 : 0;
    hs->press_right    = (btns & CELL_PAD_CTRL_RIGHT)    ? 255 : 0;
    hs->press_triangle = (btns & CELL_PAD_CTRL_TRIANGLE) ? 255 : 0;
    hs->press_circle   = (btns & CELL_PAD_CTRL_CIRCLE)   ? 255 : 0;
    hs->press_cross    = (btns & CELL_PAD_CTRL_CROSS)    ? 255 : 0;
    hs->press_square   = (btns & CELL_PAD_CTRL_SQUARE)   ? 255 : 0;
    hs->press_l1       = (btns & CELL_PAD_CTRL_L1)       ? 255 : 0;
    hs->press_r1       = (btns & CELL_PAD_CTRL_R1)       ? 255 : 0;
    snprintf(s_active_dev, sizeof(s_active_dev), "Keyboard");
}
#endif

static void pad_poll_xinput(void)
{
    for (int i = 0; i < PAD_MAX_HOST_PORTS; i++) {
        XINPUT_STATE state;
        memset(&state, 0, sizeof(state));

        DWORD result = XInputGetState((DWORD)i, &state);
        if (result != ERROR_SUCCESS) {
            s_host_state[i].connected = 0;
            continue;
        }

        s_host_state[i].connected = 1;
        XINPUT_GAMEPAD* gp = &state.Gamepad;

        /* Map XInput buttons to PS3 CELL_PAD_CTRL_* */
        u16 btns = 0;
        if (gp->wButtons & XINPUT_GAMEPAD_BACK)           btns |= CELL_PAD_CTRL_SELECT;
        if (gp->wButtons & XINPUT_GAMEPAD_LEFT_THUMB)     btns |= CELL_PAD_CTRL_L3;
        if (gp->wButtons & XINPUT_GAMEPAD_RIGHT_THUMB)    btns |= CELL_PAD_CTRL_R3;
        if (gp->wButtons & XINPUT_GAMEPAD_START)          btns |= CELL_PAD_CTRL_START;
        if (gp->wButtons & XINPUT_GAMEPAD_DPAD_UP)        btns |= CELL_PAD_CTRL_UP;
        if (gp->wButtons & XINPUT_GAMEPAD_DPAD_RIGHT)     btns |= CELL_PAD_CTRL_RIGHT;
        if (gp->wButtons & XINPUT_GAMEPAD_DPAD_DOWN)      btns |= CELL_PAD_CTRL_DOWN;
        if (gp->wButtons & XINPUT_GAMEPAD_DPAD_LEFT)      btns |= CELL_PAD_CTRL_LEFT;
        if (gp->bLeftTrigger > PAD_TRIGGER_THRESHOLD)     btns |= CELL_PAD_CTRL_L2;
        if (gp->bRightTrigger > PAD_TRIGGER_THRESHOLD)    btns |= CELL_PAD_CTRL_R2;
        if (gp->wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER)  btns |= CELL_PAD_CTRL_L1;
        if (gp->wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) btns |= CELL_PAD_CTRL_R1;
        if (gp->wButtons & XINPUT_GAMEPAD_Y)              btns |= CELL_PAD_CTRL_TRIANGLE;
        if (gp->wButtons & XINPUT_GAMEPAD_B)              btns |= CELL_PAD_CTRL_CIRCLE;
        if (gp->wButtons & XINPUT_GAMEPAD_A)              btns |= CELL_PAD_CTRL_CROSS;
        if (gp->wButtons & XINPUT_GAMEPAD_X)              btns |= CELL_PAD_CTRL_SQUARE;

        s_host_state[i].buttons = btns;

        /* Analog sticks. PS3 Y axis is inverted vs XInput (up = 0). Reflect about
         * 128 (256 - x), NOT 255 - x: the latter turns a centered stick into 127,
         * whose bits (0x7F) alias SELECT+START and can make the guest self-exit.
         * (via sagemono, PR #42) */
        s_host_state[i].analog_lx = pad_xinput_stick_to_u8(gp->sThumbLX, PAD_STICK_DEADZONE);
        { int iy = 256 - (int)pad_xinput_stick_to_u8(gp->sThumbLY, PAD_STICK_DEADZONE);
          s_host_state[i].analog_ly = (u8)(iy > 255 ? 255 : iy); }
        s_host_state[i].analog_rx = pad_xinput_stick_to_u8(gp->sThumbRX, PAD_STICK_DEADZONE);
        { int iy = 256 - (int)pad_xinput_stick_to_u8(gp->sThumbRY, PAD_STICK_DEADZONE);
          s_host_state[i].analog_ry = (u8)(iy > 255 ? 255 : iy); }

        /* Triggers */
        s_host_state[i].trigger_l2 = gp->bLeftTrigger;
        s_host_state[i].trigger_r2 = gp->bRightTrigger;

        /* Pressure-sensitive buttons: XInput has digital only, so 0 or 255 */
        s_host_state[i].press_up       = (btns & CELL_PAD_CTRL_UP)       ? 255 : 0;
        s_host_state[i].press_down     = (btns & CELL_PAD_CTRL_DOWN)     ? 255 : 0;
        s_host_state[i].press_left     = (btns & CELL_PAD_CTRL_LEFT)     ? 255 : 0;
        s_host_state[i].press_right    = (btns & CELL_PAD_CTRL_RIGHT)    ? 255 : 0;
        s_host_state[i].press_triangle = (btns & CELL_PAD_CTRL_TRIANGLE) ? 255 : 0;
        s_host_state[i].press_circle   = (btns & CELL_PAD_CTRL_CIRCLE)   ? 255 : 0;
        s_host_state[i].press_cross    = (btns & CELL_PAD_CTRL_CROSS)    ? 255 : 0;
        s_host_state[i].press_square   = (btns & CELL_PAD_CTRL_SQUARE)   ? 255 : 0;
        s_host_state[i].press_l1       = (btns & CELL_PAD_CTRL_L1)       ? 255 : 0;
        s_host_state[i].press_r1       = (btns & CELL_PAD_CTRL_R1)       ? 255 : 0;
        if (i == 0) snprintf(s_active_dev, sizeof(s_active_dev), "XInput Controller (Port 1)");
    }
}

static void pad_init_backend(void)
{
    /* XInput needs no explicit init */
}

static void pad_shutdown_backend(void)
{
#ifdef _WIN32
    sony_hid_close();
#endif
}

#endif /* PAD_BACKEND_XINPUT */

/* ---------------------------------------------------------------------------
 * SDL2 backend
 * -----------------------------------------------------------------------*/

#if PAD_BACKEND_SDL2

static u8 pad_sdl_axis_to_u8(int raw)
{
    /* SDL axis: -32768..32767 -> 0..255 with center at 128 */
    int val = ((raw + 32768) * 255) / 65535;
    if (val < 0) val = 0;
    if (val > 255) val = 255;
    return (u8)val;
}

static u8 pad_sdl_trigger_to_u8(int raw)
{
    /* SDL trigger: 0..32767 -> 0..255 */
    int val = (raw * 255) / 32767;
    if (val < 0) val = 0;
    if (val > 255) val = 255;
    return (u8)val;
}

/* Send port i's rumble state to its controller, with a fresh duration. */
static void pad_sdl_rumble_send(int i)
{
    SDL_GameController* gc = s_sdl_controllers[i];
    if (!gc) return;
    PadRumble* r = &s_rumble[i];
    const int on = r->lo || r->hi;
    SDL_GameControllerRumble(gc, r->lo, r->hi, on ? PAD_RUMBLE_HOLD_MS : 0);
    r->sent_ms = on ? pad_now_ms() : 0;
}

static void pad_poll_sdl2(void)
{
    SDL_GameControllerUpdate();

    for (int i = 0; i < PAD_MAX_HOST_PORTS; i++) {
        if (!s_sdl_controllers[i]) {
            /* Try to open newly connected controllers */
            if (SDL_IsGameController(i)) {
                s_sdl_controllers[i] = SDL_GameControllerOpen(i);
            }
        }

        SDL_GameController* gc = s_sdl_controllers[i];
        if (!gc || !SDL_GameControllerGetAttached(gc)) {
            s_host_state[i].connected = 0;
            if (gc) {
                SDL_GameControllerClose(gc);
                s_sdl_controllers[i] = NULL;
            }
            memset(&s_rumble[i], 0, sizeof s_rumble[i]);
            continue;
        }

        s_host_state[i].connected = 1;

        /* Keep a rumble the title set going (see PAD_RUMBLE_HOLD_MS). */
        if (s_rumble[i].sent_ms && pad_now_ms() - s_rumble[i].sent_ms >= PAD_RUMBLE_RENEW_MS)
            pad_sdl_rumble_send(i);

        u16 btns = 0;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_BACK))          btns |= CELL_PAD_CTRL_SELECT;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSTICK))     btns |= CELL_PAD_CTRL_L3;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSTICK))    btns |= CELL_PAD_CTRL_R3;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_START))         btns |= CELL_PAD_CTRL_START;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP))       btns |= CELL_PAD_CTRL_UP;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT))    btns |= CELL_PAD_CTRL_RIGHT;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN))     btns |= CELL_PAD_CTRL_DOWN;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT))     btns |= CELL_PAD_CTRL_LEFT;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  btns |= CELL_PAD_CTRL_L1;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) btns |= CELL_PAD_CTRL_R1;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_Y))             btns |= CELL_PAD_CTRL_TRIANGLE;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B))             btns |= CELL_PAD_CTRL_CIRCLE;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A))             btns |= CELL_PAD_CTRL_CROSS;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_X))             btns |= CELL_PAD_CTRL_SQUARE;

        /* Triggers via axis */
        int lt = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        int rt = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        if (lt > 3000) btns |= CELL_PAD_CTRL_L2;
        if (rt > 3000) btns |= CELL_PAD_CTRL_R2;

        s_host_state[i].buttons = btns;

        /* Analog sticks */
        s_host_state[i].analog_lx = pad_sdl_axis_to_u8(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX));
        s_host_state[i].analog_ly = pad_sdl_axis_to_u8(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY));
        s_host_state[i].analog_rx = pad_sdl_axis_to_u8(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX));
        s_host_state[i].analog_ry = pad_sdl_axis_to_u8(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY));

        /* Triggers */
        s_host_state[i].trigger_l2 = pad_sdl_trigger_to_u8(lt);
        s_host_state[i].trigger_r2 = pad_sdl_trigger_to_u8(rt);

        /* Pressure: SDL has digital buttons, so 0 or 255 */
        s_host_state[i].press_up       = (btns & CELL_PAD_CTRL_UP)       ? 255 : 0;
        s_host_state[i].press_down     = (btns & CELL_PAD_CTRL_DOWN)     ? 255 : 0;
        s_host_state[i].press_left     = (btns & CELL_PAD_CTRL_LEFT)     ? 255 : 0;
        s_host_state[i].press_right    = (btns & CELL_PAD_CTRL_RIGHT)    ? 255 : 0;
        s_host_state[i].press_triangle = (btns & CELL_PAD_CTRL_TRIANGLE) ? 255 : 0;
        s_host_state[i].press_circle   = (btns & CELL_PAD_CTRL_CIRCLE)   ? 255 : 0;
        s_host_state[i].press_cross    = (btns & CELL_PAD_CTRL_CROSS)    ? 255 : 0;
        s_host_state[i].press_square   = (btns & CELL_PAD_CTRL_SQUARE)   ? 255 : 0;
        s_host_state[i].press_l1       = (btns & CELL_PAD_CTRL_L1)       ? 255 : 0;
        s_host_state[i].press_r1       = (btns & CELL_PAD_CTRL_R1)       ? 255 : 0;
    }
}

static void pad_init_backend(void)
{
    if (!s_sdl_inited) {
        if (SDL_WasInit(SDL_INIT_GAMECONTROLLER) == 0) {
            SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
        }
        s_sdl_inited = 1;
    }
    memset(s_sdl_controllers, 0, sizeof(s_sdl_controllers));

    /* Open any controllers already connected */
    int num = SDL_NumJoysticks();
    for (int i = 0; i < num && i < PAD_MAX_HOST_PORTS; i++) {
        if (SDL_IsGameController(i)) {
            s_sdl_controllers[i] = SDL_GameControllerOpen(i);
        }
    }
}

static void pad_shutdown_backend(void)
{
    for (int i = 0; i < PAD_MAX_HOST_PORTS; i++) {
        if (s_sdl_controllers[i]) {
            SDL_GameControllerRumble(s_sdl_controllers[i], 0, 0, 0);
            SDL_GameControllerClose(s_sdl_controllers[i]);
            s_sdl_controllers[i] = NULL;
        }
    }
    memset(s_rumble, 0, sizeof s_rumble);
}

#endif /* PAD_BACKEND_SDL2 */

/* ---------------------------------------------------------------------------
 * Poll dispatcher
 * -----------------------------------------------------------------------*/

/* Re-poll the host at most every PAD_POLL_INTERVAL_MS; serve cached state in
 * between.
 *
 * XInputGetState is a driver call, and on a slot with nothing plugged in it is
 * an expensive one: measured at 97.6 us for a sweep of the 7 host ports on a
 * machine with no controller attached. cellPadGetData ran that sweep on EVERY
 * call, and a guest that polls the pad from a spin loop -- The Simpsons Arcade
 * Game does, in its input stage -- therefore spends its whole main thread
 * inside the input driver.
 *
 * 4 ms is 250 Hz, well above the 60 Hz a title can actually observe (and above
 * a real DualShock 3's own report rate), so no game can tell the difference,
 * including one sampling for button-press edges. */
#define PAD_POLL_INTERVAL_MS 4

static unsigned long long pad_now_ms(void)
{
#ifdef _WIN32
    return (unsigned long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull +
           (unsigned long long)ts.tv_nsec / 1000000ull;
#endif
}

static void pad_poll_backend(void)
{
    /* Benign race: two threads may poll in the same tick. That costs one extra
     * sweep, never a missed or stale-forever read. */
    static unsigned long long s_last_ms = 0;
    unsigned long long now = pad_now_ms();
    if (s_last_ms && now - s_last_ms < PAD_POLL_INTERVAL_MS) return;
    s_last_ms = now;
    /* A real pad streams reports at roughly this rate whether or not anything
     * changed, and libpad buffers them; a fresh sweep is a fresh report for
     * every port. cellPadGetData hands each one out exactly once. */
    for (int _i = 0; _i < PAD_MAX_HOST_PORTS; _i++) s_data_fresh[_i] = 1;

#if PAD_BACKEND_XINPUT
    for (int _p = 0; _p < PAD_MAX_HOST_PORTS; _p++) s_host_state[_p].connected = 0;
    if (s_ctrl_mode == CELL_PAD_CTRL_MODE_AUTO || s_ctrl_mode == CELL_PAD_CTRL_MODE_XINPUT) {
        pad_poll_xinput();
    }
    if (!s_host_state[0].connected &&
        (s_ctrl_mode == CELL_PAD_CTRL_MODE_AUTO || s_ctrl_mode == CELL_PAD_CTRL_MODE_DS4_HID)) {
        if (!pad_poll_sony_hid(&s_host_state[0])) {
            if (s_ctrl_mode == CELL_PAD_CTRL_MODE_AUTO)
                pad_poll_winmm(&s_host_state[0]);
        }
    }
    if (s_host_state[0].connected) {
        pad_poll_keyboard(1); /* merge keyboard with active controller */
    } else {
        pad_poll_keyboard(0); /* keyboard primary */
    }
#elif PAD_BACKEND_SDL2
    pad_poll_sdl2();
#endif
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

s32 cellPadInit(u32 max_connect)
{
    printf("[cellPad] Init(max_connect=%u)\n", max_connect);

    if (s_pad_initialized)
        return CELL_PAD_ERROR_ALREADY_OPENED;

    /* The bound is the 127-slot pad table, not the 7 ports: larger requests
     * are accepted and clamped. Resistance: Fall of Man asks for 8; rejected,
     * the library stayed closed, every GetInfo failed and the title never
     * polled the pad -- stuck on "Press the START button". */
    if (max_connect == 0 || max_connect > 127)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    s_pad_initialized = 1;
    s_max_connect = max_connect > CELL_PAD_MAX_PORT_NUM ? CELL_PAD_MAX_PORT_NUM : max_connect;
    memset(s_port_setting, 0, sizeof(s_port_setting));
    memset(s_host_state, 0, sizeof(s_host_state));

    pad_init_backend();

    /* Do an initial poll to detect connected controllers */
    pad_poll_backend();

    return CELL_OK;
}

s32 cellPadEnd(void)
{
    printf("[cellPad] End()\n");

    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    pad_shutdown_backend();

    s_pad_initialized = 0;
    s_max_connect = 0;
    return CELL_OK;
}

void cellPad_poll(void)
{
    if (s_pad_initialized) {
        pad_poll_backend();
    }
}

/* HLE args are GUEST effective addresses; guest structs are BIG-ENDIAN. The
 * vm_write helpers from ppu_memory.h translate + byte-swap. (cellPad was
 * written for host pointers and was never actually invoked until its NIDs
 * were fixed.) These used to be redeclared here with a 64-bit address
 * parameter, which conflicts with the header now that it is included. */

s32 cellPadGetData(u32 port_no, CellPadData* data_guest)
{
    { static int _once = 0;
      if (!_once++) printf("[cellPad] GetData polling begins (port %u)\n", port_no); }
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    if (port_no >= s_max_connect || !data_guest)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    /* Build in a local host struct, then copy to guest memory big-endian. */
    CellPadData _d; CellPadData* data = &_d;
    memset(data, 0, sizeof(CellPadData));

    /* Poll fresh state */
    pad_poll_backend();

    /* YDKJ_INJECT_PAD: the game's wait loop polls the pad (cellPadSetActDirect /
     * GetData) -- if it's parked on a "press button" prompt after loading, no
     * host input means it waits forever. Inject a real button PULSE (CROSS+START+
     * CIRCLE) so it advances. Legit input simulation, not forged pixels. */
    /* NOTE: cache getenv() -- this runs on every poll from multiple threads, and the
     * uncached version crashed deterministically (varying fault address = race). Every
     * other probe in this tree uses the cached `static int x=-1` pattern; match it. */
    static int  s_inj   = -1;
    static u16  s_btn   = 0x0008u;   /* default START */
    static long s_delay = 3000;
    if (s_inj < 0) {
        s_inj = getenv("YDKJ_INJECT_PAD") ? 1 : 0;
        const char* be = getenv("YDKJ_PAD_BTN");   if (be) s_btn   = (u16)strtoul(be,0,0);
        const char* de = getenv("YDKJ_PAD_DELAY"); if (de) s_delay = strtol(de,0,0);
    }
    /* Gate on WALL-CLOCK, not poll count: the game polls the pad hundreds of thousands
     * of times inside an early wait loop, so any count-based delay fires during init
     * (crash: guest ctr=0x0005F8A0 r3=0 -- button handler on an unconstructed object).
     * YDKJ_PAD_DELAY is now SECONDS to wait before the first injected press. */
    if (s_inj && port_no < PAD_MAX_HOST_PORTS) {
        static long _pc = 0; _pc++;
        /* Cheap counter gate FIRST: clock() is a slow call and this poll loop is hammered
         * by the guest from multiple threads; sampling it every poll perturbs timing. Only
         * consult the clock once every 256 polls, and never after arming. */
        static int     s_armed = 0;
        static clock_t s_t0    = 0;
        if (!s_armed) {
            if ((_pc & 0xFF) == 0) {
                if (!s_t0) s_t0 = clock();
                else if ((double)(clock() - s_t0) / (double)CLOCKS_PER_SEC >= (double)s_delay) s_armed = 1;
            }
            goto skip_inject;
        }
        u16 btn = s_btn; long delay = 0;
        /* Delay past init, then a single clean pulse every ~180 calls (press 15, release 165). */
        if (_pc > delay) {
            long ph = (_pc - delay) % 180;
            if (ph < 15) s_host_state[port_no].buttons |= btn;
            else         s_host_state[port_no].buttons &= ~btn;
            s_host_state[port_no].connected = 1;
        }
    }
skip_inject: ;

    if (port_no >= PAD_MAX_HOST_PORTS || (!s_host_state[port_no].connected && port_no != 0)) {
        goto emit;   /* data stays zeroed -> len=0 */
    }
    /* port 0 is always a valid (virtual) pad; s_host_state[0] is neutral if no
     * physical device, which yields no-buttons-pressed data below. */

    {
    PadHostState* hs = &s_host_state[port_no];
    u32 setting = s_port_setting[port_no];

    /* Determine data length based on port settings */
    s32 len = CELL_PAD_LEN_CHANGE_DEFAULT;
    if (setting & CELL_PAD_SETTING_SENSOR_ON)
        len = CELL_PAD_LEN_CHANGE_SENSOR_ON;
    else if (setting & CELL_PAD_SETTING_PRESS_ON)
        len = CELL_PAD_LEN_CHANGE_PRESS_ON;

    data->len = len;
    /* button[0] is reserved and 0 on hardware; button[1] carries the pad mode
     * in its high nibble (0x7) and len/2 in its low one. GH3 drops any packet
     * whose button[0] is non-zero -- with len (8) there, every press was
     * received and thrown away, and "Press any button" never advanced. */
    data->button[0] = 0;
    data->button[1] = (u16)(0x70 | ((len / 2) & 0xF));

    /* Digital buttons. hs->buttons packs both halves into one 16-bit mask
     * (SELECT=bit0..LEFT=bit7 = DIGITAL1; L2=bit8..SQUARE=bit15 = DIGITAL2).
     * Split correctly — writing the whole value into DIGITAL1 with DIGITAL2=0
     * left every face button (cross/circle/triangle/square, L1/L2/R1/R2) dead.
     * (via sagemono, PR #42) */
    data->button[CELL_PAD_BTN_OFFSET_DIGITAL1] = (u16)(hs->buttons & 0xFF);
    data->button[CELL_PAD_BTN_OFFSET_DIGITAL2] = (u16)((hs->buttons >> 8) & 0xFF);

    /* PAD_AUTOPRESS: headless bring-up input -- pulse CROSS then START every few
     * seconds of polling so boot screens that wait for input advance without a
     * human at the pad. Env-gated test scaffolding, off by default. */
    { static int s_ap = -1; static unsigned s_apn = 0;
      if (s_ap < 0) s_ap = getenv("PAD_AUTOPRESS") ? 1 : 0;
      if (s_ap && port_no == 0) {
          unsigned ph = s_apn++ % 240;
          if (ph < 12)
              data->button[CELL_PAD_BTN_OFFSET_DIGITAL2] |= 0x40;   /* CROSS */
          else if (ph >= 120 && ph < 132)
              data->button[CELL_PAD_BTN_OFFSET_DIGITAL1] |= 0x08;   /* START */
      } }

    /* PAD_SCRIPT="<sec>:<mask>,<sec>:<mask>,..." -- press a NAMED button at a
     * given wall-clock second (or flip, under PAD_CLOCK=flips), each held ~250 ms. PAD_AUTOPRESS only pulses
     * CROSS and START, which is enough to clear a "press start" screen but not
     * to navigate a menu: You Don't Know Jack needs DOWN to move off its name
     * field before CROSS means anything. Masks are CELL_PAD_CTRL_* packed as
     * (DIGITAL2 << 8) | DIGITAL1: START 0x0008, UP 0x0010, DOWN 0x0040,
     * LEFT 0x0080, RIGHT 0x0020, CROSS 0x4000, CIRCLE 0x2000, TRIANGLE 0x1000.
     * Legit input simulation on the same footing as PAD_AUTOPRESS/PAD_STICK. */
    { static int s_sc = -1;
      static struct { double t; unsigned mask; } ev[256]; static int n_ev = 0;
      static unsigned long long t0 = 0;   /* not ULONGLONG: this builds on POSIX too */
      if (s_sc < 0) {
          s_sc = 0;
          const char* e = getenv("PAD_SCRIPT");
          if (e && *e) {
              s_sc = 1; t0 = GetTickCount64();
              const char* p = e;
              while (*p && n_ev < 256) {
                  double t = strtod(p, (char**)&p);
                  if (*p == ':') p++;
                  unsigned m = (unsigned)strtoul(p, (char**)&p, 0);
                  ev[n_ev].t = t; ev[n_ev].mask = m; n_ev++;
                  while (*p == ',' || *p == ' ') p++;
              }
              printf("[cellPad] PAD_SCRIPT: %d event(s)%s\n", n_ev,
                     *p ? " -- TRUNCATED at 256, the rest are ignored" : "");
          }
      }
      if (s_sc && port_no == 0) {
          double now = pad_clock(t0);
          /* Latch, do not window. A fixed time window is missed whenever the
           * title stops polling the pad for longer than the window (it does
           * exactly that on a loading screen), so the press silently never
           * happens. Fire on the first poll at or after the event time and
           * hold it for a fixed number of polls, which is what a real press
           * looks like regardless of poll rate. */
          static int fired[256], held[256];
          for (int i = 0; i < n_ev; i++) {
              if (!fired[i] && now >= ev[i].t) { fired[i] = 1; held[i] = 40; }
              if (held[i] > 0) {
                  held[i]--;
                  data->button[CELL_PAD_BTN_OFFSET_DIGITAL1] |= (u16)(ev[i].mask & 0xFF);
                  data->button[CELL_PAD_BTN_OFFSET_DIGITAL2] |= (u16)((ev[i].mask >> 8) & 0xFF);
                  static int said[256];
                  if (!said[i]) { said[i] = 1;
                      printf("[cellPad] PAD_SCRIPT t=%.1fs press 0x%04X\n", ev[i].t, ev[i].mask); }
              }
          }
      } }

    /* PAD_FILE=<path> -- closed-loop input. Each poll, if the file holds a
     * button mask (same encoding as PAD_SCRIPT), press it for a fixed number
     * of polls and empty the file. A driver outside the process can then look
     * at the log or a frame dump, decide which screen the title is on, and
     * write the next button -- which a fixed time schedule cannot do, because
     * a menu system with several screens wanders when driven blind.
     *
     *   echo 0x0008 > pad.txt    # START
     *   echo 0x4000 > pad.txt    # CROSS
     *   echo 0x0040 4 > pad.txt  # DOWN for 4 polls (menus auto-repeat a
     *                            # long hold; the default is 40)
     */
    { static int s_pf = -1; static char pf_path[512];
      static unsigned held_mask = 0; static int held_n = 0;
      if (s_pf < 0) { const char* e = getenv("PAD_FILE");
                      s_pf = (e && *e) ? 1 : 0;
                      if (s_pf) { strncpy(pf_path, e, sizeof pf_path - 1); pf_path[sizeof pf_path - 1] = 0; } }
      if (s_pf && port_no == 0) {
          if (held_n <= 0) {
              FILE* f = fopen(pf_path, "rb");
              if (f) {
                  char buf[64]; buf[0] = 0;
                  if (fgets(buf, sizeof buf, f)) {
                      char* rest;
                      unsigned m = (unsigned)strtoul(buf, &rest, 0);
                      int n = (int)strtol(rest, 0, 0);
                      if (m) { held_mask = m; held_n = n > 0 ? n : 40;
                               printf("[cellPad] PAD_FILE press 0x%04X\n", m); fflush(stdout); }
                  }
                  fclose(f);
                  if (held_n > 0) { FILE* w = fopen(pf_path, "wb"); if (w) fclose(w); }
              }
          }
          if (held_n > 0) { held_n--;
              data->button[CELL_PAD_BTN_OFFSET_DIGITAL1] |= (u16)(held_mask & 0xFF);
              data->button[CELL_PAD_BTN_OFFSET_DIGITAL2] |= (u16)((held_mask >> 8) & 0xFF); }
      } }

    /* Analog sticks */
    /* PAD_STICK="lx,ly,rx,ry" (0-255, 128 = centred): hold the analog sticks at
     * fixed positions. Rubber Ducky drives its camera from the sticks and never
     * moves on its own, so with no host pad the view is frozen wherever it
     * started -- which can leave the subject of the demo off-screen or too far
     * away to make out. Legit input simulation, same footing as YDKJ_INJECT_PAD. */
    { static int s_st = -1;
      static unsigned char s_v[4] = {128,128,128,128};
      /* Optional 5th/6th fields: the seconds the hold starts and ends, so the menus
       * before gameplay are not driven by it (PAD_STICK="128,0,128,128,300,320"). */
      static double s_from = 0, s_until = 1e30; static unsigned long long s_t0 = 0;
      if (!s_t0) s_t0 = GetTickCount64();
      if (s_st < 0) { const char* e = getenv("PAD_STICK");
        s_st = e ? 1 : 0;
        if (e) { int a=128,b=128,c=128,d=128;
                 sscanf(e, "%d,%d,%d,%d,%lf,%lf", &a,&b,&c,&d,&s_from,&s_until);
                 s_v[0]=(unsigned char)a; s_v[1]=(unsigned char)b;
                 s_v[2]=(unsigned char)c; s_v[3]=(unsigned char)d; } }
      if (s_st && pad_clock(s_t0) >= s_from && pad_clock(s_t0) < s_until) { hs->analog_lx = s_v[0]; hs->analog_ly = s_v[1];
                  hs->analog_rx = s_v[2]; hs->analog_ry = s_v[3];
                  hs->connected = 1; }
      /* PAD_SWEEP=<seconds per step>: walk the sticks through a fixed set of
       * deflections instead of holding one. Guessing a single stick position and
       * re-running costs ~5 minutes a try; a sweep answers "can input move the
       * camera anywhere useful" in one run, and the frame dumps say which step
       * paid off. Steps: centre, each left-stick direction, then each right. */
      { static int sw = -1; static clock_t t0 = 0;
        if (sw < 0) { const char* e = getenv("PAD_SWEEP");
                      sw = e ? atoi(e) : 0; if (sw < 0) sw = 0; }
        if (sw) {
            static const unsigned char steps[9][4] = {
                {128,128,128,128},
                {128,  0,128,128}, {128,255,128,128},
                {  0,128,128,128}, {255,128,128,128},
                {128,128,128,  0}, {128,128,128,255},
                {128,128,  0,128}, {128,128,255,128},
            };
            if (!t0) t0 = clock();
            long el = (long)((double)(clock() - t0) / (double)CLOCKS_PER_SEC);
            int k = (int)((el / (sw > 0 ? sw : 1)) % 9);
            hs->analog_lx = steps[k][0]; hs->analog_ly = steps[k][1];
            hs->analog_rx = steps[k][2]; hs->analog_ry = steps[k][3];
            hs->connected = 1;
            { static int lastk = -1;
              if (k != lastk) { lastk = k;
                fprintf(stderr, "[PADSWEEP] step %d: l=(%u,%u) r=(%u,%u)%c", k,
                        steps[k][0], steps[k][1], steps[k][2], steps[k][3], 10); } }
        } } }
    data->button[CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_X] = hs->analog_rx;
    data->button[CELL_PAD_BTN_OFFSET_ANALOG_RIGHT_Y] = hs->analog_ry;
    data->button[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_X]  = hs->analog_lx;
    data->button[CELL_PAD_BTN_OFFSET_ANALOG_LEFT_Y]  = hs->analog_ly;

    /* Pressure-sensitive buttons (only meaningful if PRESS_ON) */
    if (setting & CELL_PAD_SETTING_PRESS_ON) {
        data->button[CELL_PAD_BTN_OFFSET_PRESS_RIGHT]    = hs->press_right;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_LEFT]     = hs->press_left;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_UP]       = hs->press_up;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_DOWN]     = hs->press_down;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_TRIANGLE] = hs->press_triangle;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_CIRCLE]   = hs->press_circle;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_CROSS]    = hs->press_cross;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_SQUARE]   = hs->press_square;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_L1]       = hs->press_l1;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_R1]       = hs->press_r1;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_L2]       = hs->trigger_l2;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_R2]       = hs->trigger_r2;
        /* A button whose digital bit is set reads full pressure. Injected
         * input (PAD_FILE/PAD_SCRIPT/PAD_AUTOPRESS, keyboard) only sets the
         * digital bits, and the host values above zeroed any pressure it had
         * written -- so a title keying its menus off the pressure words (GH3,
         * Tornado Outbreak's title screen) never saw the press. */
        static const struct { u8 word; u8 bit; u8 off; } pm[] = {
            { CELL_PAD_BTN_OFFSET_DIGITAL1, 0x20, CELL_PAD_BTN_OFFSET_PRESS_RIGHT },
            { CELL_PAD_BTN_OFFSET_DIGITAL1, 0x80, CELL_PAD_BTN_OFFSET_PRESS_LEFT },
            { CELL_PAD_BTN_OFFSET_DIGITAL1, 0x10, CELL_PAD_BTN_OFFSET_PRESS_UP },
            { CELL_PAD_BTN_OFFSET_DIGITAL1, 0x40, CELL_PAD_BTN_OFFSET_PRESS_DOWN },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x10, CELL_PAD_BTN_OFFSET_PRESS_TRIANGLE },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x20, CELL_PAD_BTN_OFFSET_PRESS_CIRCLE },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x40, CELL_PAD_BTN_OFFSET_PRESS_CROSS },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x80, CELL_PAD_BTN_OFFSET_PRESS_SQUARE },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x04, CELL_PAD_BTN_OFFSET_PRESS_L1 },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x08, CELL_PAD_BTN_OFFSET_PRESS_R1 },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x01, CELL_PAD_BTN_OFFSET_PRESS_L2 },
            { CELL_PAD_BTN_OFFSET_DIGITAL2, 0x02, CELL_PAD_BTN_OFFSET_PRESS_R2 } };
        for (unsigned k = 0; k < sizeof pm / sizeof pm[0]; k++)
            if ((data->button[pm[k].word] & pm[k].bit) && data->button[pm[k].off] < 255)
                data->button[pm[k].off] = 255;
    }

    if (s_pad_suppress_cb && s_pad_suppress_cb()) {
        data->button[CELL_PAD_BTN_OFFSET_DIGITAL1]       = 0;
        data->button[CELL_PAD_BTN_OFFSET_DIGITAL2]       = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_RIGHT]    = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_LEFT]     = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_UP]       = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_DOWN]     = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_TRIANGLE] = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_CIRCLE]   = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_CROSS]    = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_SQUARE]   = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_L1]       = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_R1]       = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_L2]       = 0;
        data->button[CELL_PAD_BTN_OFFSET_PRESS_R2]       = 0;
    }

    /* Sensor data (only meaningful if SENSOR_ON) */
    if (setting & CELL_PAD_SETTING_SENSOR_ON) {
        /* Default sensor values: accelerometer at rest (512 = 1g center) */
        data->button[CELL_PAD_BTN_OFFSET_SENSOR_X] = 512;
        data->button[CELL_PAD_BTN_OFFSET_SENSOR_Y] = 399; /* gravity */
        data->button[CELL_PAD_BTN_OFFSET_SENSOR_Z] = 512;
        data->button[CELL_PAD_BTN_OFFSET_SENSOR_G] = 512;
    }
    }  /* end connected block */

emit:
    /* A non-zero len means "here is a CHANGE packet" -- the constant is literally
     * named CELL_PAD_LEN_CHANGE_DEFAULT. Hardware reports len = 0 once the port
     * has nothing new, and titles DRAIN on that: The Simpsons Arcade Game's
     * input stage is
     *
     *     while (cellPadGetData(port, &d) == CELL_OK && d.len > 0) { ... }
     *
     * (func_0013CFA8, loop 0x13D648 -> 0x13D040). Reporting a change on every
     * call made that loop infinite: the main thread pegged one core inside
     * libpad and the title never got past its first rendered screen.
     *
     * So hand out one packet per host report and report len = 0 for any read
     * after that until the next one arrives (pad_poll_backend sets the flag when
     * it actually re-polls, every PAD_POLL_INTERVAL_MS). That is what the
     * hardware does: a pad streams reports at a fixed rate whether or not
     * anything changed, and libpad buffers them.
     *
     * Reporting only on CHANGE instead is wrong and was tried: a HELD button
     * produces exactly one packet, so a title that reads button[] only when
     * len > 0 sees the press for a single frame and then sees nothing. In this
     * game that came out as jump being the only control that seemed to work and
     * attack firing once.
     *
     * PAD_ALWAYS_CHANGE=1 restores the old always-a-packet behaviour. */
    {
        static int always = -1;
        if (always < 0) always = getenv("PAD_ALWAYS_CHANGE") ? 1 : 0;
        if (!always && port_no < PAD_MAX_HOST_PORTS && data->len) {
            if (!s_data_fresh[port_no]) data->len = 0;   /* nothing new: end the drain */
            else                        s_data_fresh[port_no] = 0;
        }
    }
    {
        unsigned int ea = (unsigned int)(uintptr_t)data_guest;
        vm_write32((unsigned long long)ea + 0, (unsigned int)data->len);   /* len (s32) */
        for (int _i = 0; _i < CELL_PAD_MAX_CODES; _i++)                    /* button[] u16 */
            vm_write16((unsigned long long)ea + 4 + (unsigned int)_i * 2, data->button[_i]);
    }
    return CELL_OK;
}

/* cellPadGetInfo (v1 API, NID 0x3AAAD464) — used by PSL1GHT's ioPadGetInfo.
 * Layout (RPCS3 cellPad.h CellPadInfo, all big-endian):
 *   +0x00 u32 max_connect        +0x04 u32 now_connect   +0x08 u32 system_info
 *   +0x0C u16 vendor_id[127]     +0x10A u16 product_id[127] +0x208 u8 status[127]
 *   (CELL_MAX_PADS / PSL1GHT MAX_PADS = 127 -- NOT 7; see below)
 * Leaving this unimplemented let the guest read stack garbage as pad state and
 * run off into the weeds before ever reaching gcm init. */
s32 cellPadGetInfo(CellPadInfo2* info)
{
    uint32_t gaddr = (uint32_t)(uintptr_t)info;
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;
    if (!gaddr)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    pad_poll_backend();

    /* Present a virtual pad on port 0 when nothing physical is attached, the
     * same as cellPadGetInfo2 does.
     *
     * The two entry points disagreed: GetInfo2 carried the fallback and GetInfo
     * did not, so which one a title imports decided whether it believed a
     * controller existed. The Orange Box's chooser imports GetInfo (v1) and
     * never GetInfo2, so it saw zero pads, opened "SIXAXIS wireless controller
     * not detected", took the auto-OK, and opened it again -- forever, before
     * it ever finished booting. Both entry points describe the same hardware
     * and have to answer the same way. */
    u32 connected = 0;
    for (u32 i = 0; i < s_max_connect && i < PAD_MAX_HOST_PORTS; i++)
        if (s_host_state[i].connected || i == 0) connected++;

    vm_write32(gaddr + 0x00, s_max_connect);
    vm_write32(gaddr + 0x04, connected);
    vm_write32(gaddr + 0x08, 0);                       /* system_info */
    /* CellPadInfo (v1) sizes its arrays by CELL_MAX_PADS = 127, not by the 7
     * ports: vendor_id[127] @0x0C, product_id[127] @0x10A, status[127] @0x208.
     * Packed for 7 ports, status landed at 0x28 and GH3 -- which reads
     * info+0x208+port -- saw port 0 disconnected and never polled the pad. */
    for (u32 i = 0; i < CELL_PAD_MAX_PORT_NUM; i++) {
        int on = (i < s_max_connect && i < PAD_MAX_HOST_PORTS &&
                  (s_host_state[i].connected || i == 0));
        vm_write16(gaddr + 0x00C + i * 2, on ? 0x054C : 0);   /* vendor: Sony  */
        vm_write16(gaddr + 0x10A + i * 2, on ? 0x0268 : 0);   /* product: DS3  */
        vm_write8(gaddr + 0x208 + i, on ? CELL_PAD_STATUS_CONNECTED : 0);
    }
    return CELL_OK;
}

s32 cellPadGetInfo2(CellPadInfo2* info_guest)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    if (!info_guest)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    /* Poll to get latest connection state */
    pad_poll_backend();

    /* Build in a local host struct, then copy to guest memory big-endian. */
    CellPadInfo2 _in; CellPadInfo2* info = &_in;
    memset(info, 0, sizeof(CellPadInfo2));
    info->max_connect = s_max_connect;

    u32 connected = 0;
    for (u32 i = 0; i < s_max_connect && i < PAD_MAX_HOST_PORTS; i++) {
        /* Always present a virtual pad on port 0 (standard emulator behavior) so
         * boot flows that block until a controller is connected can proceed even
         * with no physical device attached. */
        if (s_host_state[i].connected || i == 0) {
            info->port_status[i]       = CELL_PAD_STATUS_CONNECTED;
            info->port_setting[i]      = s_port_setting[i];
            info->device_capability[i] = CELL_PAD_CAPABILITY_PS3_CONFORMITY
                                       | CELL_PAD_CAPABILITY_PRESS_MODE
                                       | CELL_PAD_CAPABILITY_SENSOR_MODE
                                       | CELL_PAD_CAPABILITY_HP_ANALOG_STICK
                                       | CELL_PAD_CAPABILITY_ACTUATOR;
            info->device_type[i]       = CELL_PAD_DEV_TYPE_STANDARD;
            connected++;
        } else {
            info->port_status[i] = CELL_PAD_STATUS_DISCONNECTED;
        }
    }
    info->now_connect = connected;

    /* copy to guest big-endian (CellPadInfo2 is all u32 fields) */
    {
        unsigned int ea = (unsigned int)(uintptr_t)info_guest;
        for (unsigned int _o = 0; _o < sizeof(CellPadInfo2); _o += 4)
            vm_write32((unsigned long long)ea + _o, *(u32*)((char*)info + _o));
    }
    return CELL_OK;
}

/* cellPadPeriphGetInfo -- the peripheral-class view of the pad ports (NID
 * 0x4CC9B68D). LBP polls this during boot; leaving it unresolved returned
 * CELL_OK with the caller's CellPadPeriphInfo left as uninitialised stack
 * garbage, so the game read junk port_status/pclass_type for all 7 ports.
 *
 * Layout (SDK cell/pad/pad_codes.h) -- all u32, so the whole struct marshals
 * big-endian in one sweep like cellPadGetInfo2:
 *   max_connect, now_connect, system_info,
 *   port_status[7], port_setting[7], device_capability[7],
 *   device_type[7], pclass_type[7], pclass_profile[7]
 * We report a standard DUALSHOCK-class pad (pclass_type STANDARD = 0, no
 * profile bits) mirroring the ports cellPadGetInfo2 already reports. */
s32 cellPadPeriphGetInfo(CellPadPeriphInfo* info_guest)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;
    if (!info_guest)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    pad_poll_backend();

    CellPadPeriphInfo _in; CellPadPeriphInfo* info = &_in;
    memset(info, 0, sizeof(CellPadPeriphInfo));
    info->max_connect = s_max_connect;
    info->system_info = 0;

    u32 connected = 0;
    for (u32 i = 0; i < s_max_connect && i < CELL_PAD_MAX_PORT_NUM; i++) {
        /* Same virtual-pad-on-port-0 rule as cellPadGetInfo2, so both views of
         * the ports agree (a game that cross-checks them must see one truth). */
        if ((i < PAD_MAX_HOST_PORTS && s_host_state[i].connected) || i == 0) {
            info->port_status[i]       = CELL_PAD_STATUS_CONNECTED;
            info->port_setting[i]      = s_port_setting[i];
            info->device_capability[i] = CELL_PAD_CAPABILITY_PS3_CONFORMITY
                                       | CELL_PAD_CAPABILITY_PRESS_MODE
                                       | CELL_PAD_CAPABILITY_SENSOR_MODE
                                       | CELL_PAD_CAPABILITY_HP_ANALOG_STICK
                                       | CELL_PAD_CAPABILITY_ACTUATOR;
            info->device_type[i]       = CELL_PAD_DEV_TYPE_STANDARD;
            info->pclass_type[i]       = CELL_PAD_PCLASS_TYPE_STANDARD;
            info->pclass_profile[i]    = 0;
            connected++;
        } else {
            info->port_status[i] = CELL_PAD_STATUS_DISCONNECTED;
        }
    }
    info->now_connect = connected;

    { unsigned int ea = (unsigned int)(uintptr_t)info_guest;
      for (unsigned int _o = 0; _o < sizeof(CellPadPeriphInfo); _o += 4)
          vm_write32((unsigned long long)ea + _o, *(u32*)((char*)info + _o)); }

    { static int _n = 0;
      if (PS3_LOG_FIRST(_n, 2))
          printf("[cellPad] PeriphGetInfo(max=%u now=%u) -> STANDARD class\n",
                 info->max_connect, connected); }
    return CELL_OK;
}

s32 cellPadSetPortSetting(u32 port_no, u32 port_setting)
{
    printf("[cellPad] SetPortSetting(port=%u, setting=0x%X)\n",
           port_no, port_setting);

    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    if (port_no >= CELL_PAD_MAX_PORT_NUM)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    s_port_setting[port_no] = port_setting;
    return CELL_OK;
}

/* cellPadInfoPressMode (NID 0x0E2DFAAD) / cellPadSetPressMode (NID 0xF83F8182)
 *
 * Press mode makes the digital buttons report an analog 0..255 pressure in the
 * extended part of CellPadData. A DS3 supports it, and the virtual pad reported
 * by cellPadGetInfo/GetInfo2 already advertises CELL_PAD_CAPABILITY_PRESS_MODE,
 * so these have to agree with that claim rather than fall through to the
 * unresolved-NID path.
 *
 * Info returns 1 when the port supports press mode; Set toggles it, recorded in
 * the same s_port_setting word cellPadSetPortSetting uses so a title that reads
 * the setting back sees what it asked for. */
s32 cellPadInfoPressMode(u32 port_no)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;
    if (port_no >= CELL_PAD_MAX_PORT_NUM)
        return CELL_PAD_ERROR_INVALID_PARAMETER;
    return 1;                                  /* supported */
}

s32 cellPadSetPressMode(u32 port_no, u32 mode)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;
    if (port_no >= CELL_PAD_MAX_PORT_NUM)
        return CELL_PAD_ERROR_INVALID_PARAMETER;
    if (mode)
        s_port_setting[port_no] |= CELL_PAD_SETTING_PRESS_ON;
    else
        s_port_setting[port_no] &= ~(u32)CELL_PAD_SETTING_PRESS_ON;
    return CELL_OK;
}

s32 cellPadGetCapabilityInfo(u32 port_no, CellPadCapabilityInfo* info)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    if (port_no >= CELL_PAD_MAX_PORT_NUM || !info)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    u32 info_ea = (u32)(uintptr_t)info;
    for (u32 i = 0; i < CELL_PAD_MAX_CODES; i++)
        vm_write32(info_ea + i * 4, 0);

    /* Report standard DualShock 3 capabilities */
    vm_write32(info_ea, CELL_PAD_CAPABILITY_PS3_CONFORMITY
                        | CELL_PAD_CAPABILITY_PRESS_MODE
                        | CELL_PAD_CAPABILITY_SENSOR_MODE
                        | CELL_PAD_CAPABILITY_HP_ANALOG_STICK
                        | CELL_PAD_CAPABILITY_ACTUATOR);

    return CELL_OK;
}

s32 cellPadSetActDirect(u32 port_no, CellPadActParam* param)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    if (port_no >= CELL_PAD_MAX_PORT_NUM || !param)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    param = GUEST_PTR(param, CellPadActParam*);

    if (port_no >= PAD_MAX_HOST_PORTS)
        return CELL_OK;

    u16 lo, hi;
    pad_rumble_levels(param->motor[CELL_PAD_ACTUATOR_PARAM_SMALL],
                      param->motor[CELL_PAD_ACTUATOR_PARAM_LARGE], &lo, &hi);
    s_rumble[port_no].lo = lo;
    s_rumble[port_no].hi = hi;

#if PAD_BACKEND_XINPUT
    /* XInput keeps the motors at what they were last set to: no renewal. */
    if (s_host_state[port_no].connected) {
        XINPUT_VIBRATION vib;
        vib.wLeftMotorSpeed  = (WORD)lo;
        vib.wRightMotorSpeed = (WORD)hi;
        XInputSetState((DWORD)port_no, &vib);
    }
#endif

#if PAD_BACKEND_SDL2
    pad_sdl_rumble_send((int)port_no);
#endif

    return CELL_OK;
}

s32 cellPadClearBuf(u32 port_no)
{
    if (!s_pad_initialized)
        return CELL_PAD_ERROR_NOT_OPENED;

    if (port_no >= CELL_PAD_MAX_PORT_NUM)
        return CELL_PAD_ERROR_INVALID_PARAMETER;

    /* Nothing to clear in our implementation -- state is polled fresh */
    return CELL_OK;
}
