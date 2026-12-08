/*
 * sail_video.cpp - Native PAMF (H.264 + ATRAC3plus) movie playback for
 *                  Kamen Rider: Battride War
 *
 * Bridges Sony cellSail URI/stream lifecycle to:
 *  1) A background FFmpeg process decoding 1280x720 RGBA H.264 frames at
 *     29.97 fps directly into the D3D12 presentation overlay.
 *  2) A streaming PAMF MPEG-PS (0xBD private stream) -> OMA ATRAC3plus
 *     demuxer piped into a second FFmpeg process decoding 48 kHz stereo
 *     float32 PCM, mixed directly into cellAudio's WASAPI output.
 */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>

extern "C" {
void rsx_d3d12_set_video_frame(const uint8_t* rgba, uint32_t w, uint32_t h);
typedef void (*cellAudio_ext_mix_fn)(float* stereo_out, uint32_t frames);
void cellAudio_set_ext_mix_callback(cellAudio_ext_mix_fn cb);
typedef int (*cellPad_suppress_fn)(void);
void cellPad_set_suppress_callback(cellPad_suppress_fn cb);
}

static constexpr uint32_t VID_W = 1280;
static constexpr uint32_t VID_H = 720;
static constexpr size_t   VID_FRAME_BYTES = (size_t)VID_W * VID_H * 4;

/* Stereo float32 ring buffer for decoded PAMF audio (power-of-two floats).
 * 262144 floats = 131072 stereo frames = ~2.73 seconds at 48 kHz. */
static constexpr uint32_t AUD_RB_FLOATS = 262144;
static constexpr uint32_t AUD_RB_MASK   = AUD_RB_FLOATS - 1;

#ifdef _WIN32

static CRITICAL_SECTION g_sail_cs;
static int              g_sail_cs_inited = 0;
static char             g_sail_path[512] = {0};

/* Video pipeline state */
static HANDLE           g_sail_thread    = NULL;
static HANDLE           g_sail_proc      = NULL;
static HANDLE           g_sail_pipe_rd   = NULL;

/* Audio pipeline state */
static HANDLE           g_aud_demux_th   = NULL;
static HANDLE           g_aud_read_th    = NULL;
static HANDLE           g_aud_proc       = NULL;
static HANDLE           g_aud_pipe_wr    = NULL; /* demuxer -> ffmpeg stdin  */
static HANDLE           g_aud_pipe_rd    = NULL; /* ffmpeg stdout -> reader  */

static float            g_aud_rb[AUD_RB_FLOATS];
static volatile LONG    g_aud_rd         = 0; /* monotonic float index */
static volatile LONG    g_aud_wr         = 0; /* monotonic float index */
static volatile LONG    g_aud_active     = 0;
static volatile LONG    g_aud_ready      = 0;

/* Shared lifecycle flags */
static volatile LONG    g_sail_stop_req  = 0;
static volatile LONG    g_sail_playing   = 0;
static volatile LONG    g_sail_eof       = 0;
static volatile LONG    g_sail_frames    = 0;
static ULONGLONG        g_sail_start_ms  = 0;
static volatile LONG64  g_sail_pad_suppress_until = 0;

static void sail_lock_init(void)
{
    if (!g_sail_cs_inited) {
        InitializeCriticalSection(&g_sail_cs);
        g_sail_cs_inited = 1;
    }
}

/* Called on cellAudio's 48 kHz mixing thread once per 256-frame block. */
static void krbw_sail_mix_audio(float* stereo_out, uint32_t frames)
{
    if (!InterlockedCompareExchange(&g_aud_active, 0, 0)) return;

    LONG rd = InterlockedCompareExchange(&g_aud_rd, 0, 0);
    LONG wr = InterlockedCompareExchange(&g_aud_wr, 0, 0);
    uint32_t avail = (uint32_t)(wr - rd);
    uint32_t want  = frames * 2;
    uint32_t take  = (avail < want) ? avail : want;

    for (uint32_t i = 0; i < take; i++) {
        stereo_out[i] += g_aud_rb[(uint32_t)(rd + (LONG)i) & AUD_RB_MASK];
    }
    if (take > 0) {
        InterlockedExchange(&g_aud_rd, rd + (LONG)take);
    }
}

static bool resolve_sail_uri(const char* uri, char* out, size_t out_sz)
{
    if (!uri || !*uri) return false;
    const char* p = uri;
    if (strncmp(p, "x-cell-fs://", 12) == 0) {
        p += 12;
    }
    const char* vfs_root  = getenv("PS3_VFS_ROOT");
    const char* hdd0_root = getenv("PS3_HDD0_ROOT");
    if (!vfs_root  || !*vfs_root)  vfs_root  = "game/disc";
    if (!hdd0_root || !*hdd0_root) hdd0_root = "game/hdd0";

    if (strncmp(p, "/dev_bdvd/", 10) == 0) {
        snprintf(out, out_sz, "%s/%s", vfs_root, p + 10);
    } else if (strncmp(p, "/dev_hdd0/", 10) == 0) {
        snprintf(out, out_sz, "%s/%s", hdd0_root, p + 10);
    } else {
        snprintf(out, out_sz, "%s", p);
    }
    DWORD attr = GetFileAttributesA(out);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static bool find_ffmpeg_exe(char* out, size_t out_sz)
{
    const char* env_ff = getenv("KRBW_FFMPEG");
    if (env_ff && *env_ff && GetFileAttributesA(env_ff) != INVALID_FILE_ATTRIBUTES) {
        snprintf(out, out_sz, "%s", env_ff);
        return true;
    }
    static const char* candidates[] = {
        "C:\\ffmpeg\\bin\\ffmpeg.exe",
        "ffmpeg.exe",
    };
    for (const char* c : candidates) {
        if (strchr(c, '\\') || strchr(c, '/')) {
            if (GetFileAttributesA(c) != INVALID_FILE_ATTRIBUTES) {
                snprintf(out, out_sz, "%s", c);
                return true;
            }
        } else {
            char found[MAX_PATH] = {0};
            if (SearchPathA(NULL, c, NULL, MAX_PATH, found, NULL) > 0) {
                snprintf(out, out_sz, "%s", found);
                return true;
            }
        }
    }
    return false;
}

static bool read_exact(HANDLE h, uint8_t* dst, size_t total)
{
    size_t got = 0;
    while (got < total) {
        if (InterlockedCompareExchange(&g_sail_stop_req, 0, 0)) return false;
        DWORD n = 0;
        DWORD want = (DWORD)((total - got) > 65536 ? 65536 : (total - got));
        if (!ReadFile(h, dst + got, want, &n, NULL) || n == 0) {
            return false;
        }
        got += n;
    }
    return true;
}

static bool write_all(HANDLE h, const uint8_t* src, size_t total)
{
    size_t sent = 0;
    while (sent < total) {
        if (InterlockedCompareExchange(&g_sail_stop_req, 0, 0)) return false;
        DWORD n = 0;
        if (!WriteFile(h, src + sent, (DWORD)(total - sent), &n, NULL) || n == 0) {
            return false;
        }
        sent += n;
    }
    return true;
}

/* Streams PAMF 0xBD private-stream ATRAC3plus frames wrapped in a 96-byte
 * Sony EA3 OMA header into the audio ffmpeg process's stdin pipe. */
static DWORD WINAPI sail_audio_demux_thread(LPVOID)
{
    char path[512] = {0};
    EnterCriticalSection(&g_sail_cs);
    snprintf(path, sizeof(path), "%s", g_sail_path);
    HANDLE hWr = g_aud_pipe_wr;
    LeaveCriticalSection(&g_sail_cs);

    FILE* fp = fopen(path, "rb");
    if (!fp || !hWr) {
        if (fp) fclose(fp);
        return 0;
    }

    /* Find first MPEG-2 PS pack start code (00 00 01 BA) after PAMF header */
    uint8_t scan[4096];
    size_t nread = fread(scan, 1, sizeof(scan), fp);
    long start_off = -1;
    for (size_t i = 0; i + 4 <= nread; i++) {
        if (scan[i] == 0x00 && scan[i + 1] == 0x00 && scan[i + 2] == 0x01 && scan[i + 3] == 0xBA) {
            start_off = (long)i;
            break;
        }
    }
    if (start_off < 0) {
        fclose(fp);
        return 0;
    }
    fseek(fp, start_off, SEEK_SET);

    uint8_t* pes_buf = (uint8_t*)malloc(65536);
    uint8_t* acc     = (uint8_t*)malloc(65536);
    size_t   acc_len = 0;
    bool     wrote_oma_hdr = false;

    if (!pes_buf || !acc) {
        free(pes_buf);
        free(acc);
        fclose(fp);
        return 0;
    }

    while (!InterlockedCompareExchange(&g_sail_stop_req, 0, 0)) {
        uint8_t sc[4];
        if (fread(sc, 1, 4, fp) != 4) break;
        if (sc[0] != 0x00 || sc[1] != 0x00 || sc[2] != 0x01) {
            /* Resync byte-by-byte */
            fseek(fp, -3, SEEK_CUR);
            continue;
        }
        uint8_t id = sc[3];
        if (id == 0xB9) {
            break; /* MPEG program end */
        }
        if (id == 0xBA) {
            uint8_t pack[10];
            if (fread(pack, 1, 10, fp) != 10) break;
            int stuff = pack[9] & 0x07;
            if (stuff > 0) fseek(fp, stuff, SEEK_CUR);
            continue;
        }
        uint8_t len_b[2];
        if (fread(len_b, 1, 2, fp) != 2) break;
        uint32_t pes_len = ((uint32_t)len_b[0] << 8) | len_b[1];
        if (id != 0xBD) {
            if (pes_len > 0) fseek(fp, (long)pes_len, SEEK_CUR);
            continue;
        }
        if (pes_len == 0 || pes_len > 65536) {
            if (pes_len > 0) fseek(fp, (long)pes_len, SEEK_CUR);
            continue;
        }
        if (fread(pes_buf, 1, pes_len, fp) != pes_len) break;
        if (pes_len < 3) continue;
        uint32_t hdr_len = pes_buf[2];
        uint32_t pay_off = 3 + hdr_len + 4; /* PES header + 4-byte PAMF substream header */
        if (pay_off >= pes_len) continue;
        size_t pay_len = pes_len - pay_off;

        if (acc_len + pay_len > 65536) {
            acc_len = 0; /* overflow guard */
        }
        memcpy(acc + acc_len, pes_buf + pay_off, pay_len);
        acc_len += pay_len;

        /* Extract ATRAC3plus frames: 0F D0 <cfg:2> 00 00 00 00 + <frame_size> payload */
        size_t pos = 0;
        bool pipe_ok = true;
        while (pos + 8 <= acc_len) {
            if (acc[pos] != 0x0F || acc[pos + 1] != 0xD0) {
                pos++;
                continue;
            }
            uint16_t cfg = ((uint16_t)acc[pos + 2] << 8) | acc[pos + 3];
            size_t frame_size = (size_t)((cfg & 0x03FFu) + 1u) * 8u;
            if (pos + 8 + frame_size > acc_len) {
                break; /* wait for next PES packet */
            }
            if (!wrote_oma_hdr) {
                uint8_t oma_hdr[96];
                memset(oma_hdr, 0, sizeof(oma_hdr));
                oma_hdr[0] = 'E'; oma_hdr[1] = 'A'; oma_hdr[2] = '3'; oma_hdr[3] = 0x03;
                oma_hdr[4] = 0x00; oma_hdr[5] = 0x60; /* 96-byte header */
                oma_hdr[6] = 0xFF; oma_hdr[7] = 0xFF; /* unencrypted */
                oma_hdr[32] = 0x01;                   /* ATRAC3plus codec id */
                oma_hdr[33] = 0x00;
                oma_hdr[34] = acc[pos + 2];           /* config high byte */
                oma_hdr[35] = acc[pos + 3];           /* config low byte  */
                if (!write_all(hWr, oma_hdr, sizeof(oma_hdr))) { pipe_ok = false; break; }
                wrote_oma_hdr = true;
            }
            if (!write_all(hWr, acc + pos + 8, frame_size)) { pipe_ok = false; break; }
            pos += 8 + frame_size;
        }
        if (!pipe_ok) break;
        if (pos > 0) {
            memmove(acc, acc + pos, acc_len - pos);
            acc_len -= pos;
        }
    }

    free(pes_buf);
    free(acc);
    fclose(fp);

    /* Close write end of stdin pipe so ffmpeg flushes and exits cleanly */
    EnterCriticalSection(&g_sail_cs);
    if (g_aud_pipe_wr) {
        CloseHandle(g_aud_pipe_wr);
        g_aud_pipe_wr = NULL;
    }
    LeaveCriticalSection(&g_sail_cs);
    return 0;
}

/* Reads decoded 48 kHz stereo f32le PCM from ffmpeg stdout into g_aud_rb. */
static DWORD WINAPI sail_audio_reader_thread(LPVOID param)
{
    HANDLE hAudRd = (HANDLE)param;
    if (!hAudRd) return 0;
    float chunk[2048]; /* 1024 stereo frames (~21.3 ms) */
    while (!InterlockedCompareExchange(&g_sail_stop_req, 0, 0)) {
        DWORD n = 0;
        if (!ReadFile(hAudRd, chunk, sizeof(chunk), &n, NULL) || n == 0) {
            break;
        }
        uint32_t nfloats = n / sizeof(float);
        uint32_t pushed  = 0;
        while (pushed < nfloats && !InterlockedCompareExchange(&g_sail_stop_req, 0, 0)) {
            LONG rd = InterlockedCompareExchange(&g_aud_rd, 0, 0);
            LONG wr = InterlockedCompareExchange(&g_aud_wr, 0, 0);
            uint32_t used = (uint32_t)(wr - rd);
            uint32_t free_space = (used < AUD_RB_FLOATS) ? (AUD_RB_FLOATS - used) : 0;
            if (free_space < 512) {
                Sleep(2);
                continue;
            }
            uint32_t take = nfloats - pushed;
            if (take > free_space) take = free_space;
            for (uint32_t i = 0; i < take; i++) {
                g_aud_rb[(uint32_t)(wr + (LONG)i) & AUD_RB_MASK] = chunk[pushed + i];
            }
            InterlockedExchange(&g_aud_wr, wr + (LONG)take);
            InterlockedExchange(&g_aud_ready, 1);
            pushed += take;
        }
    }
    return 0;
}

static DWORD WINAPI sail_reader_thread(LPVOID param)
{
    HANDLE hVidRd = (HANDLE)param;
    uint8_t* frame = (uint8_t*)malloc(VID_FRAME_BYTES);
    if (!frame || !hVidRd) {
        if (frame) free(frame);
        InterlockedExchange(&g_sail_eof, 1);
        InterlockedExchange(&g_sail_playing, 0);
        return 0;
    }

    /* Wait briefly for first decoded audio chunk so A/V start in sync */
    for (int w = 0; w < 25 && !InterlockedCompareExchange(&g_aud_ready, 0, 0) &&
                    !InterlockedCompareExchange(&g_sail_stop_req, 0, 0); w++) {
        Sleep(10);
    }

    LARGE_INTEGER freq = {0}, t0 = {0}, tnow = {0};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    const double frame_period = (double)freq.QuadPart / 29.97;
    double next_frame_qpc = (double)t0.QuadPart;

    while (!InterlockedCompareExchange(&g_sail_stop_req, 0, 0)) {
        if (!read_exact(hVidRd, frame, VID_FRAME_BYTES)) {
            break;
        }
        rsx_d3d12_set_video_frame(frame, VID_W, VID_H);
        InterlockedIncrement(&g_sail_frames);

        next_frame_qpc += frame_period;
        QueryPerformanceCounter(&tnow);
        double rem_sec = (next_frame_qpc - (double)tnow.QuadPart) / (double)freq.QuadPart;
        if (rem_sec > 0.002) {
            DWORD ms = (DWORD)(rem_sec * 1000.0);
            if (ms > 100) ms = 100;
            Sleep(ms);
        } else if (rem_sec < -0.1) {
            /* Catch up if stalled */
            next_frame_qpc = (double)tnow.QuadPart;
        }
    }

    free(frame);
    rsx_d3d12_set_video_frame(NULL, 0, 0);
    InterlockedExchange(&g_aud_active, 0);
    InterlockedExchange64(&g_sail_pad_suppress_until, (LONGLONG)(GetTickCount64() + 1500));
    InterlockedExchange(&g_sail_eof, 1);
    InterlockedExchange(&g_sail_playing, 0);
    return 0;
}

static bool user_pressed_skip(void)
{
    HWND fg = GetForegroundWindow();
    if (fg) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId()) {
            if ((GetAsyncKeyState(VK_RETURN) & 0x8000) ||
                (GetAsyncKeyState(VK_SPACE)  & 0x8000) ||
                (GetAsyncKeyState(VK_ESCAPE) & 0x8000) ||
                (GetAsyncKeyState('X')       & 0x8000) ||
                (GetAsyncKeyState('Z')       & 0x8000)) {
                return true;
            }
        }
    }
    XINPUT_STATE xs;
    memset(&xs, 0, sizeof(xs));
    if (XInputGetState(0, &xs) == ERROR_SUCCESS) {
        WORD b = xs.Gamepad.wButtons;
        if (b & (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B)) {
            return true;
        }
    }
    return false;
}

static int krbw_sail_suppress_pad(void)
{
    if (InterlockedCompareExchange(&g_sail_playing, 0, 0)) {
        return 1;
    }
    LONGLONG until_ms = InterlockedCompareExchange64(&g_sail_pad_suppress_until, 0, 0);
    if (until_ms > 0) {
        ULONGLONG now = GetTickCount64();
        if ((LONGLONG)now < until_ms) {
            return 1;
        }
        if (user_pressed_skip()) {
            /* Keep suppressing until the user releases the skip button */
            return 1;
        }
        InterlockedExchange64(&g_sail_pad_suppress_until, 0);
    }
    return 0;
}

extern "C" void krbw_sail_stop(void)
{
    sail_lock_init();
    LONG was_playing = InterlockedCompareExchange(&g_sail_playing, 0, 0);
    if (was_playing) {
        /* Suppress cellPad for 1.5s after movie stops so the skip keypress
         * cannot trigger dual teardown in cMovieScene or leak into the next
         * scene while its UI resources (e.g. ptse/Title) are still loading. */
        InterlockedExchange64(&g_sail_pad_suppress_until, (LONGLONG)(GetTickCount64() + 1500));
    }
    EnterCriticalSection(&g_sail_cs);

    InterlockedExchange(&g_sail_stop_req, 1);
    InterlockedExchange(&g_aud_active, 0);

    /* Detach all handles under the lock and release g_sail_cs BEFORE
     * terminating processes, cancelling I/O, waiting on worker threads, or
     * closing pipes. Closing a pipe while another thread is blocked in
     * ReadFile/WriteFile can deadlock in NtClose, and holding g_sail_cs while
     * waiting on sail_audio_demux_thread (which acquires g_sail_cs on exit)
     * causes an ABBA deadlock. */
    HANDLE proc_vid    = g_sail_proc;    g_sail_proc    = NULL;
    HANDLE proc_aud    = g_aud_proc;     g_aud_proc     = NULL;
    HANDLE pipe_vid_rd = g_sail_pipe_rd; g_sail_pipe_rd = NULL;
    HANDLE pipe_aud_wr = g_aud_pipe_wr;  g_aud_pipe_wr  = NULL;
    HANDLE pipe_aud_rd = g_aud_pipe_rd;  g_aud_pipe_rd  = NULL;
    HANDLE th_vid      = g_sail_thread;  g_sail_thread  = NULL;
    HANDLE th_ad       = g_aud_demux_th; g_aud_demux_th = NULL;
    HANDLE th_ar       = g_aud_read_th;  g_aud_read_th  = NULL;

    LeaveCriticalSection(&g_sail_cs);

    if (proc_vid) TerminateProcess(proc_vid, 0);
    if (proc_aud) TerminateProcess(proc_aud, 0);

    /* Wait briefly for child ffmpeg processes to exit so their pipe ends close
     * and unblock any pending ReadFile/WriteFile in our worker threads. */
    if (proc_vid) { WaitForSingleObject(proc_vid, 500); CloseHandle(proc_vid); }
    if (proc_aud) { WaitForSingleObject(proc_aud, 500); CloseHandle(proc_aud); }

    /* Cancel any remaining synchronous pipe I/O on worker threads before join. */
    if (th_vid) CancelSynchronousIo(th_vid);
    if (th_ad)  CancelSynchronousIo(th_ad);
    if (th_ar)  CancelSynchronousIo(th_ar);

    if (th_vid) { WaitForSingleObject(th_vid, 1000); CloseHandle(th_vid); }
    if (th_ad)  { WaitForSingleObject(th_ad,  1000); CloseHandle(th_ad);  }
    if (th_ar)  { WaitForSingleObject(th_ar,  1000); CloseHandle(th_ar);  }

    if (pipe_vid_rd) CloseHandle(pipe_vid_rd);
    if (pipe_aud_wr) CloseHandle(pipe_aud_wr);
    if (pipe_aud_rd) CloseHandle(pipe_aud_rd);

    InterlockedExchange(&g_aud_rd, 0);
    InterlockedExchange(&g_aud_wr, 0);
    InterlockedExchange(&g_aud_ready, 0);
    rsx_d3d12_set_video_frame(NULL, 0, 0);
    InterlockedExchange(&g_sail_playing, 0);
}

extern "C" void krbw_sail_on_uri(const char* uri)
{
    sail_lock_init();
    char resolved[512] = {0};
    if (resolve_sail_uri(uri, resolved, sizeof(resolved))) {
        EnterCriticalSection(&g_sail_cs);
        snprintf(g_sail_path, sizeof(g_sail_path), "%s", resolved);
        LeaveCriticalSection(&g_sail_cs);
        fprintf(stderr, "[sail_video] Registered PAMF movie: %s\n", resolved);
    }
}

extern "C" void krbw_sail_start(void)
{
    sail_lock_init();
    cellAudio_set_ext_mix_callback(krbw_sail_mix_audio);
    cellPad_set_suppress_callback(krbw_sail_suppress_pad);

    if (getenv("KRBW_SKIP_MOVIE")) {
        InterlockedExchange(&g_sail_eof, 1);
        return;
    }

    krbw_sail_stop();

    EnterCriticalSection(&g_sail_cs);
    if (!g_sail_path[0]) {
        LeaveCriticalSection(&g_sail_cs);
        return;
    }

    char ff_exe[MAX_PATH] = {0};
    if (!find_ffmpeg_exe(ff_exe, sizeof(ff_exe))) {
        fprintf(stderr, "[sail_video] ffmpeg.exe not found -- falling back to instant movie skip\n");
        InterlockedExchange(&g_sail_eof, 1);
        LeaveCriticalSection(&g_sail_cs);
        return;
    }

    SECURITY_ATTRIBUTES sa = {0};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    /* 1) Spawn video ffmpeg: PAMF -> 1280x720 RGBA */
    HANDLE hRd = NULL, hWr = NULL;
    if (!CreatePipe(&hRd, &hWr, &sa, 4 * 1024 * 1024)) {
        InterlockedExchange(&g_sail_eof, 1);
        LeaveCriticalSection(&g_sail_cs);
        return;
    }
    SetHandleInformation(hRd, HANDLE_FLAG_INHERIT, 0);

    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -hide_banner -loglevel quiet -f mpeg -i \"%s\" -f rawvideo -pix_fmt rgba -s %ux%u -",
             ff_exe, g_sail_path, VID_W, VID_H);

    STARTUPINFOA si = {0};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWr;
    si.hStdError  = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput  = NULL;

    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(hWr);

    if (!ok) {
        CloseHandle(hRd);
        fprintf(stderr, "[sail_video] Failed to spawn video ffmpeg (err=%lu)\n", (unsigned long)GetLastError());
        InterlockedExchange(&g_sail_eof, 1);
        LeaveCriticalSection(&g_sail_cs);
        return;
    }

    CloseHandle(pi.hThread);
    g_sail_proc     = pi.hProcess;
    g_sail_pipe_rd  = hRd;
    g_sail_start_ms = GetTickCount64();
    InterlockedExchange(&g_sail_stop_req, 0);
    InterlockedExchange(&g_sail_eof, 0);
    InterlockedExchange(&g_sail_frames, 0);
    InterlockedExchange(&g_sail_playing, 1);
    InterlockedExchange(&g_aud_rd, 0);
    InterlockedExchange(&g_aud_wr, 0);
    InterlockedExchange(&g_aud_ready, 0);

    /* 2) Spawn audio ffmpeg: OMA (ATRAC3plus) stdin -> 48kHz stereo f32le stdout */
    HANDLE hAudInRd = NULL, hAudInWr = NULL;
    HANDLE hAudOutRd = NULL, hAudOutWr = NULL;
    if (CreatePipe(&hAudInRd, &hAudInWr, &sa, 512 * 1024) &&
        CreatePipe(&hAudOutRd, &hAudOutWr, &sa, 512 * 1024)) {
        SetHandleInformation(hAudInWr, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(hAudOutRd, HANDLE_FLAG_INHERIT, 0);

        char acmd[1024];
        snprintf(acmd, sizeof(acmd),
                 "\"%s\" -hide_banner -loglevel quiet -f oma -i pipe:0 -f f32le -ar 48000 -ac 2 pipe:1",
                 ff_exe);

        STARTUPINFOA asi = {0};
        asi.cb = sizeof(asi);
        asi.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        asi.wShowWindow = SW_HIDE;
        asi.hStdInput  = hAudInRd;
        asi.hStdOutput = hAudOutWr;
        asi.hStdError  = GetStdHandle(STD_ERROR_HANDLE);

        PROCESS_INFORMATION api = {0};
        BOOL aok = CreateProcessA(NULL, acmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &asi, &api);
        CloseHandle(hAudInRd);
        CloseHandle(hAudOutWr);

        if (aok) {
            CloseHandle(api.hThread);
            g_aud_proc    = api.hProcess;
            g_aud_pipe_wr = hAudInWr;
            g_aud_pipe_rd = hAudOutRd;
            InterlockedExchange(&g_aud_active, 1);
            g_aud_demux_th = CreateThread(NULL, 0, sail_audio_demux_thread, NULL, 0, NULL);
            g_aud_read_th  = CreateThread(NULL, 0, sail_audio_reader_thread, (LPVOID)hAudOutRd, 0, NULL);
        } else {
            CloseHandle(hAudInWr);
            CloseHandle(hAudOutRd);
            fprintf(stderr, "[sail_video] Warning: failed to spawn audio ffmpeg (err=%lu)\n",
                    (unsigned long)GetLastError());
        }
    } else {
        if (hAudInRd)  CloseHandle(hAudInRd);
        if (hAudInWr)  CloseHandle(hAudInWr);
        if (hAudOutRd) CloseHandle(hAudOutRd);
        if (hAudOutWr) CloseHandle(hAudOutWr);
    }

    g_sail_thread = CreateThread(NULL, 0, sail_reader_thread, (LPVOID)hRd, 0, NULL);
    fprintf(stderr, "[sail_video] Playback started: %s (1280x720 @ 29.97 fps + ATRAC3+ 48kHz audio)\n", g_sail_path);
    LeaveCriticalSection(&g_sail_cs);
}

extern "C" int krbw_sail_movie_poll(void)
{
    static int s_idle_checks = 0;

    if (getenv("KRBW_SKIP_MOVIE")) {
        krbw_sail_stop();
        return -2;
    }

    if (InterlockedCompareExchange(&g_sail_playing, 0, 0)) {
        s_idle_checks = 0;
        ULONGLONG elapsed = GetTickCount64() - g_sail_start_ms;
        const char* auto_skip_env = getenv("KRBW_SKIP_MOVIE_MS");
        ULONGLONG auto_skip_ms = auto_skip_env ? (ULONGLONG)_atoi64(auto_skip_env) : 0;
        if ((auto_skip_ms > 0 && elapsed >= auto_skip_ms) ||
            (elapsed >= 600 && user_pressed_skip())) {
            fprintf(stderr, "[sail_video] User skipped movie after %llu ms (%ld frames)\n",
                    (unsigned long long)elapsed, (long)g_sail_frames);
            krbw_sail_stop();
            return -2;
        }
        return 0; /* Keep playing movie */
    }

    if (InterlockedCompareExchange(&g_sail_eof, 0, 0)) {
        fprintf(stderr, "[sail_video] Movie finished (%ld frames), transitioning from cMovieScene\n",
                (long)g_sail_frames);
        krbw_sail_stop();
        InterlockedExchange(&g_sail_eof, 0);
        return -2;
    }

    /* Fallback if no movie stream was started (safety net) */
    if (++s_idle_checks > 15) {
        s_idle_checks = 0;
        return -2;
    }
    return 0;
}

#else

extern "C" void krbw_sail_on_uri(const char*) {}
extern "C" void krbw_sail_start(void) {}
extern "C" void krbw_sail_stop(void) {}
extern "C" int  krbw_sail_movie_poll(void) { return -2; }

#endif
