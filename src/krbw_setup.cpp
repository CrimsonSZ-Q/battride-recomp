/*
 * krbw_setup.cpp - Native Windows Installer for Kamen Rider: Battride War PC Port
 *
 * Features (zero external dependencies):
 *  - Native ISO 9660 / Joliet extractor (reads decrypted PS3 ISO -> game/disc/)
 *    or copies from an already-extracted PS3_GAME folder.
 *  - Native PS3 Retail/Debug PKG extractor via Windows BCrypt AES-128-CTR
 *    (extracts Update v1.02 .pkg -> game/hdd0/game/BLJS10219/).
 *  - Installs decrypted EBOOT_102.ELF -> elf/EBOOT_102.ELF.
 *  - Optional PS3 dev_flash font folder copy -> dev_flash/data/font/.
 *  - Modern Win32 GUI with progress bar, live log, and Launch Game button.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <bcrypt.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "bcrypt.lib")

/* Control IDs */
#define IDC_EDIT_ISO       101
#define IDC_BTN_ISO_FILE   102
#define IDC_BTN_ISO_DIR    103
#define IDC_EDIT_PKG       104
#define IDC_BTN_PKG_FILE   105
#define IDC_EDIT_ELF       106
#define IDC_BTN_ELF_FILE   107
#define IDC_EDIT_FLASH     108
#define IDC_BTN_FLASH_DIR  109
#define IDC_PROGRESS       110
#define IDC_LOG            111
#define IDC_BTN_INSTALL    112
#define IDC_BTN_LAUNCH     113
#define IDC_BTN_CLOSE      114

#define WM_SETUP_LOG       (WM_USER + 1)
#define WM_SETUP_PROGRESS  (WM_USER + 2)
#define WM_SETUP_DONE      (WM_USER + 3)

static HWND  g_hwnd      = NULL;
static HWND  g_edit_iso  = NULL;
static HWND  g_edit_pkg  = NULL;
static HWND  g_edit_elf  = NULL;
static HWND  g_edit_fls  = NULL;
static HWND  g_prog      = NULL;
static HWND  g_log       = NULL;
static HWND  g_btn_inst  = NULL;
static HWND  g_btn_play  = NULL;
static HFONT g_font_ui   = NULL;
static HFONT g_font_hdr  = NULL;
static HFONT g_font_sub  = NULL;
static HFONT g_font_log  = NULL;
static volatile LONG g_installing = 0;

/* ---------------------------------------------------------------------------
 * UI Logging & Progress Helpers (Thread-safe via PostMessage)
 * -------------------------------------------------------------------------*/
static void ui_log(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    char* copy = _strdup(buf);
    if (copy && g_hwnd) PostMessageA(g_hwnd, WM_SETUP_LOG, 0, (LPARAM)copy);
    else free(copy);
}

static void ui_progress(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (g_hwnd) PostMessageA(g_hwnd, WM_SETUP_PROGRESS, (WPARAM)pct, 0);
}

/* ---------------------------------------------------------------------------
 * Filesystem Utilities
 * -------------------------------------------------------------------------*/
static void ensure_dirs(const std::string& path)
{
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        char c = path[i];
        cur.push_back(c == '/' ? '\\' : c);
        if ((c == '\\' || c == '/') && cur.size() > 3) {
            CreateDirectoryA(cur.c_str(), NULL);
        }
    }
    if (!cur.empty()) CreateDirectoryA(cur.c_str(), NULL);
}

static void ensure_parent_dirs(const std::string& filepath)
{
    size_t pos = filepath.find_last_of("\\/");
    if (pos != std::string::npos) ensure_dirs(filepath.substr(0, pos));
}

static bool copy_file_checked(const std::string& src, const std::string& dst)
{
    ensure_parent_dirs(dst);
    return CopyFileA(src.c_str(), dst.c_str(), FALSE) != 0;
}

static bool copy_dir_recursive(const std::string& src, const std::string& dst, int& count)
{
    ensure_dirs(dst);
    WIN32_FIND_DATAA fd;
    std::string pat = src + "\\*";
    HANDLE h = FindFirstFileA(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        std::string sp = src + "\\" + fd.cFileName;
        std::string dp = dst + "\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            copy_dir_recursive(sp, dp, count);
        } else {
            if (CopyFileA(sp.c_str(), dp.c_str(), FALSE)) {
                count++;
                if ((count % 40) == 0) ui_log("  Copied %d files...", count);
            }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return true;
}

/* ---------------------------------------------------------------------------
 * Native ISO 9660 / Joliet Extractor
 * -------------------------------------------------------------------------*/
static uint32_t rd_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd_be16(const uint8_t* p) {
    return ((uint16_t)p[0] << 8) | p[1];
}
static uint32_t rd_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t rd_be64(const uint8_t* p) {
    return ((uint64_t)rd_be32(p) << 32) | rd_be32(p + 4);
}

static bool iso_read_at(HANDLE hf, uint64_t off, void* buf, DWORD sz)
{
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(hf, li, NULL, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(hf, buf, sz, &got, NULL) && got == sz;
}

static std::string decode_iso_name(const uint8_t* p, uint8_t len, bool joliet)
{
    std::string out;
    if (joliet) {
        for (uint8_t i = 0; i + 1 < len; i += 2) {
            uint16_t ch = ((uint16_t)p[i] << 8) | p[i + 1];
            if (ch == 0) break;
            out.push_back((ch < 128) ? (char)ch : '_');
        }
    } else {
        out.assign((const char*)p, len);
    }
    size_t semi = out.find(';');
    if (semi != std::string::npos) out.resize(semi);
    while (!out.empty() && out.back() == '.') out.pop_back();
    return out;
}

static bool iso_extract_dir(HANDLE hf, uint32_t dir_lba, uint32_t dir_size,
                            const std::string& out_dir, bool joliet, int& files_done)
{
    ensure_dirs(out_dir);
    std::vector<uint8_t> buf(dir_size);
    if (!iso_read_at(hf, (uint64_t)dir_lba * 2048ull, buf.data(), dir_size)) return false;

    uint32_t pos = 0;
    while (pos < dir_size) {
        uint8_t rec_len = buf[pos];
        if (rec_len == 0) {
            /* Advance to next 2048-byte sector boundary */
            pos = ((pos / 2048u) + 1u) * 2048u;
            continue;
        }
        if (pos + rec_len > dir_size) break;
        const uint8_t* r = &buf[pos];
        uint32_t ext_lba  = rd_le32(r + 2);
        uint32_t ext_size = rd_le32(r + 10);
        uint8_t  flags    = r[25];
        uint8_t  id_len   = r[32];
        const uint8_t* id = r + 33;

        /* Skip '.' (0x00) and '..' (0x01) */
        if (!(id_len == 1 && (id[0] == 0x00 || id[0] == 0x01))) {
            std::string name = decode_iso_name(id, id_len, joliet);
            if (!name.empty()) {
                std::string full = out_dir + "\\" + name;
                if (flags & 0x02) {
                    iso_extract_dir(hf, ext_lba, ext_size, full, joliet, files_done);
                } else {
                    ensure_parent_dirs(full);
                    HANDLE of = CreateFileA(full.c_str(), GENERIC_WRITE, 0, NULL,
                                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                    if (of != INVALID_HANDLE_VALUE) {
                        std::vector<uint8_t> chunk(1024 * 1024);
                        uint64_t rem = ext_size;
                        uint64_t cur = (uint64_t)ext_lba * 2048ull;
                        while (rem > 0) {
                            DWORD take = (rem > chunk.size()) ? (DWORD)chunk.size() : (DWORD)rem;
                            if (!iso_read_at(hf, cur, chunk.data(), take)) break;
                            DWORD wr = 0;
                            WriteFile(of, chunk.data(), take, &wr, NULL);
                            cur += take; rem -= take;
                        }
                        CloseHandle(of);
                        files_done++;
                        if ((files_done % 25) == 0)
                            ui_log("  Extracted %d ISO files (latest: %s)...", files_done, name.c_str());
                    }
                }
            }
        }
        pos += rec_len;
    }
    return true;
}

static bool extract_ps3_iso(const std::string& iso_path, const std::string& out_dir)
{
    HANDLE hf = CreateFileA(iso_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        ui_log("[ERROR] Cannot open ISO file: %s", iso_path.c_str());
        return false;
    }

    uint8_t sec[2048];
    uint32_t root_lba = 0, root_size = 0;
    bool joliet = false;

    for (uint32_t s = 16; s < 32; s++) {
        if (!iso_read_at(hf, (uint64_t)s * 2048ull, sec, 2048)) break;
        if (memcmp(sec + 1, "CD001", 5) != 0) continue;
        uint8_t vtype = sec[0];
        if (vtype == 255) break;
        if (vtype == 2 && sec[88] == 0x25 && sec[89] == 0x2F &&
            (sec[90] == 0x40 || sec[90] == 0x43 || sec[90] == 0x45)) {
            /* Joliet Supplementary Volume Descriptor (preserves mixed-case filenames!) */
            root_lba  = rd_le32(sec + 156 + 2);
            root_size = rd_le32(sec + 156 + 10);
            joliet    = true;
            break;
        }
        if (vtype == 1 && root_lba == 0) {
            root_lba  = rd_le32(sec + 156 + 2);
            root_size = rd_le32(sec + 156 + 10);
        }
    }

    if (root_lba == 0 || root_size == 0) {
        CloseHandle(hf);
        ui_log("[ERROR] Not a valid decrypted ISO 9660 image (if Redump encrypted, decrypt ISO first).");
        return false;
    }

    ui_log("[ISO] Found %s root at LBA %u (%u bytes). Extracting to %s...",
           joliet ? "Joliet" : "ISO-9660", root_lba, root_size, out_dir.c_str());
    int files_done = 0;
    bool ok = iso_extract_dir(hf, root_lba, root_size, out_dir, joliet, files_done);
    CloseHandle(hf);
    ui_log("[ISO] Done! Extracted %d files.", files_done);
    return ok && files_done > 0;
}

/* ---------------------------------------------------------------------------
 * Native PS3 Retail/Debug PKG Extractor (BCrypt AES-128-CTR)
 * -------------------------------------------------------------------------*/
static void inc_be128(uint8_t ctr[16], uint64_t add)
{
    uint64_t lo = rd_be64(ctr + 8);
    uint64_t hi = rd_be64(ctr);
    uint64_t nlo = lo + add;
    if (nlo < lo) hi++;
    for (int i = 7; i >= 0; i--) { ctr[i] = (uint8_t)(hi & 0xFF); hi >>= 8; }
    for (int i = 15; i >= 8; i--) { ctr[i] = (uint8_t)(nlo & 0xFF); nlo >>= 8; }
}

static bool aes128_ctr_crypt(BCRYPT_KEY_HANDLE hKey, const uint8_t base_iv[16],
                             uint64_t stream_off, uint8_t* data, size_t len)
{
    uint8_t ctr[16], ks[16];
    uint64_t blk = stream_off / 16u;
    size_t   rem_in_blk = (size_t)(stream_off % 16u);
    size_t   pos = 0;

    while (pos < len) {
        memcpy(ctr, base_iv, 16);
        inc_be128(ctr, blk);
        ULONG out_len = 0;
        if (!BCRYPT_SUCCESS(BCryptEncrypt(hKey, ctr, 16, NULL, NULL, 0, ks, 16, &out_len, 0)))
            return false;
        size_t take = 16u - rem_in_blk;
        if (take > len - pos) take = len - pos;
        for (size_t i = 0; i < take; i++) data[pos + i] ^= ks[rem_in_blk + i];
        pos += take;
        rem_in_blk = 0;
        blk++;
    }
    return true;
}

static bool extract_ps3_pkg(const std::string& pkg_path, const std::string& out_dir)
{
    HANDLE hf = CreateFileA(pkg_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        ui_log("[ERROR] Cannot open PKG file: %s", pkg_path.c_str());
        return false;
    }

    uint8_t hdr[0xC0];
    if (!iso_read_at(hf, 0, hdr, sizeof(hdr))) {
        CloseHandle(hf);
        ui_log("[ERROR] PKG file too small.");
        return false;
    }
    if (hdr[0] != 0x7F || hdr[1] != 'P' || hdr[2] != 'K' || hdr[3] != 'G') {
        CloseHandle(hf);
        ui_log("[ERROR] Invalid PKG magic (expected 0x7F 'P' 'K' 'G').");
        return false;
    }

    uint16_t pkg_rev    = rd_be16(hdr + 0x04);
    uint32_t item_count = rd_be32(hdr + 0x14);
    uint64_t data_off   = rd_be64(hdr + 0x20);
    uint64_t data_size  = rd_be64(hdr + 0x28);
    char content_id[48] = {0};
    memcpy(content_id, hdr + 0x30, 36);
    uint8_t data_iv[16];
    memcpy(data_iv, hdr + 0x70, 16);

    bool is_retail = ((pkg_rev & 0x8000u) != 0);
    ui_log("[PKG] ContentID: %s | Type: %s | Items: %u | Data: %llu KB",
           content_id, is_retail ? "Retail (AES-128-CTR)" : "Debug",
           item_count, (unsigned long long)(data_size / 1024));

    if (!is_retail) {
        CloseHandle(hf);
        ui_log("[ERROR] Only retail PS3 update PKGs are supported natively.");
        return false;
    }

    /* Public PS3 Retail PKG AES-128 Key */
    static const uint8_t PS3_PKG_KEY[16] = {
        0x2E, 0x7B, 0x71, 0xD7, 0xC9, 0xC9, 0xA1, 0x4E,
        0xA3, 0x22, 0x1F, 0x18, 0x88, 0x28, 0xB8, 0xF8
    };

    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, NULL, 0))) {
        CloseHandle(hf); return false;
    }
    BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
                      sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
    if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(hAlg, &hKey, NULL, 0,
                                                   (PUCHAR)PS3_PKG_KEY, 16, 0))) {
        BCryptCloseAlgorithmProvider(hAlg, 0); CloseHandle(hf); return false;
    }

    size_t tbl_bytes = (size_t)item_count * 32u;
    std::vector<uint8_t> tbl(tbl_bytes);
    if (!iso_read_at(hf, data_off, tbl.data(), (DWORD)tbl_bytes) ||
        !aes128_ctr_crypt(hKey, data_iv, 0, tbl.data(), tbl_bytes)) {
        BCryptDestroyKey(hKey); BCryptCloseAlgorithmProvider(hAlg, 0); CloseHandle(hf);
        ui_log("[ERROR] Failed to decrypt PKG item table.");
        return false;
    }

    ensure_dirs(out_dir);
    int extracted = 0;
    std::vector<uint8_t> chunk(512 * 1024);

    for (uint32_t i = 0; i < item_count; i++) {
        const uint8_t* it = &tbl[i * 32u];
        uint32_t name_off  = rd_be32(it + 0);
        uint32_t name_sz   = rd_be32(it + 4);
        uint64_t f_off     = rd_be64(it + 8);
        uint64_t f_sz      = rd_be64(it + 16);
        uint32_t flags     = rd_be32(it + 24);
        uint32_t ftype     = flags & 0xFFu;

        if (name_sz == 0 || name_sz > 512) continue;
        std::vector<uint8_t> nbuf(name_sz);
        if (!iso_read_at(hf, data_off + name_off, nbuf.data(), name_sz)) continue;
        aes128_ctr_crypt(hKey, data_iv, name_off, nbuf.data(), name_sz);
        std::string rel((const char*)nbuf.data(), name_sz);
        for (char& c : rel) if (c == '/') c = '\\';
        std::string dst = out_dir + "\\" + rel;

        if (ftype == 4) {
            ensure_dirs(dst);
        } else {
            ensure_parent_dirs(dst);
            HANDLE of = CreateFileA(dst.c_str(), GENERIC_WRITE, 0, NULL,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (of != INVALID_HANDLE_VALUE) {
                uint64_t rem = f_sz, cur = 0;
                while (rem > 0) {
                    DWORD take = (rem > chunk.size()) ? (DWORD)chunk.size() : (DWORD)rem;
                    if (!iso_read_at(hf, data_off + f_off + cur, chunk.data(), take)) break;
                    aes128_ctr_crypt(hKey, data_iv, f_off + cur, chunk.data(), take);
                    DWORD wr = 0;
                    WriteFile(of, chunk.data(), take, &wr, NULL);
                    cur += take; rem -= take;
                }
                CloseHandle(of);
                extracted++;
                ui_log("  [PKG] %s (%llu KB)", rel.c_str(), (unsigned long long)((f_sz + 1023) / 1024));
            }
        }
    }

    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(hf);
    ui_log("[PKG] Done! Extracted %d files to %s.", extracted, out_dir.c_str());
    return extracted > 0;
}

/* ---------------------------------------------------------------------------
 * Background Install Thread
 * -------------------------------------------------------------------------*/
struct InstallArgs {
    std::string iso_src;
    std::string pkg_src;
    std::string elf_src;
    std::string flash_src;
};

static DWORD WINAPI install_thread_fn(LPVOID param)
{
    InstallArgs* a = (InstallArgs*)param;
    bool any_ok = false;

    ui_progress(5);
    ui_log("=== Starting Kamen Rider: Battride War Setup ===");

    /* 1. Disc / ISO -> game/disc/ */
    if (!a->iso_src.empty()) {
        DWORD attr = GetFileAttributesA(a->iso_src.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            ui_log("[1/4] Copying game disc folder -> game\\disc\\ ...");
            int cnt = 0;
            /* If user selected the PS3_GAME folder directly, copy into game\disc\PS3_GAME */
            std::string dst = "game\\disc";
            size_t sl = a->iso_src.find_last_of("\\/");
            std::string base = (sl != std::string::npos) ? a->iso_src.substr(sl + 1) : a->iso_src;
            if (_stricmp(base.c_str(), "PS3_GAME") == 0) dst = "game\\disc\\PS3_GAME";
            if (copy_dir_recursive(a->iso_src, dst, cnt)) {
                ui_log("[1/4] Copied %d disc files.", cnt);
                any_ok = true;
            }
        } else {
            ui_log("[1/4] Extracting PS3 ISO -> game\\disc\\ ...");
            if (extract_ps3_iso(a->iso_src, "game\\disc")) any_ok = true;
        }
    } else {
        ui_log("[1/4] Game ISO/Disc skipped (not selected).");
    }
    ui_progress(45);

    /* 2. Update v1.02 PKG -> game/hdd0/game/BLJS10219/ */
    if (!a->pkg_src.empty()) {
        DWORD attr = GetFileAttributesA(a->pkg_src.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            ui_log("[2/4] Copying Update v1.02 folder -> game\\hdd0\\game\\BLJS10219\\ ...");
            int cnt = 0;
            if (copy_dir_recursive(a->pkg_src, "game\\hdd0\\game\\BLJS10219", cnt)) any_ok = true;
        } else {
            ui_log("[2/4] Extracting Update v1.02 PKG -> game\\hdd0\\game\\BLJS10219\\ ...");
            if (extract_ps3_pkg(a->pkg_src, "game\\hdd0\\game\\BLJS10219")) any_ok = true;
        }
    } else {
        ui_log("[2/4] Update v1.02 PKG skipped (not selected).");
    }
    ui_progress(75);

    /* 3. Decrypted EBOOT_102.ELF -> elf/EBOOT_102.ELF */
    if (!a->elf_src.empty()) {
        ui_log("[3/4] Installing decrypted ELF -> elf\\EBOOT_102.ELF ...");
        if (copy_file_checked(a->elf_src, "elf\\EBOOT_102.ELF")) {
            ui_log("[3/4] Installed elf\\EBOOT_102.ELF successfully.");
            any_ok = true;
        } else {
            ui_log("[ERROR] Failed to copy %s -> elf\\EBOOT_102.ELF", a->elf_src.c_str());
        }
    } else if (GetFileAttributesA("elf\\EBOOT_102.ELF") != INVALID_FILE_ATTRIBUTES) {
        ui_log("[3/4] Existing elf\\EBOOT_102.ELF detected -- keeping.");
        any_ok = true;
    } else {
        /* Check if extracted PKG EBOOT.BIN is already an unencrypted ELF */
        FILE* f = fopen("game\\hdd0\\game\\BLJS10219\\USRDIR\\EBOOT.BIN", "rb");
        if (f) {
            uint8_t m[4] = {0};
            fread(m, 1, 4, f);
            fclose(f);
            if (m[0] == 0x7F && m[1] == 'E' && m[2] == 'L' && m[3] == 'F') {
                copy_file_checked("game\\hdd0\\game\\BLJS10219\\USRDIR\\EBOOT.BIN", "elf\\EBOOT_102.ELF");
                ui_log("[3/4] Copied plain ELF from update EBOOT.BIN -> elf\\EBOOT_102.ELF.");
                any_ok = true;
            } else {
                ui_log("[NOTE] Update EBOOT.BIN is retail-encrypted (SELF). Decrypt it via RPCS3");
                ui_log("       (Utilities -> Decrypt PS3 Binaries) and select EBOOT_102.ELF above.");
            }
        }
    }
    ui_progress(88);

    /* 4. Optional dev_flash -> dev_flash/ */
    if (!a->flash_src.empty()) {
        ui_log("[4/4] Copying PS3 dev_flash fonts -> dev_flash\\ ...");
        int cnt = 0;
        std::string font_src = a->flash_src + "\\data\\font";
        if (GetFileAttributesA(font_src.c_str()) != INVALID_FILE_ATTRIBUTES) {
            copy_dir_recursive(font_src, "dev_flash\\data\\font", cnt);
            ui_log("[4/4] Copied %d system font files.", cnt);
        } else {
            copy_dir_recursive(a->flash_src, "dev_flash", cnt);
            ui_log("[4/4] Copied %d dev_flash files.", cnt);
        }
    } else {
        ui_log("[4/4] PS3 dev_flash skipped (optional).");
    }

    ensure_dirs("game\\hdd0\\game\\BLJS10219DATA\\USRDIR");
    ui_progress(100);
    ui_log("=== Setup Complete! Click 'Launch Game' or run krbw.exe to play. ===");

    delete a;
    InterlockedExchange(&g_installing, 0);
    PostMessageA(g_hwnd, WM_SETUP_DONE, any_ok ? 1 : 0, 0);
    return 0;
}

/* ---------------------------------------------------------------------------
 * File / Folder Browse Dialogs
 * -------------------------------------------------------------------------*/
static void browse_file(HWND owner, HWND target_edit, const char* filter, const char* title)
{
    char path[MAX_PATH] = {0};
    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = path;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrTitle  = title;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameA(&ofn)) SetWindowTextA(target_edit, path);
}

static void browse_folder(HWND owner, HWND target_edit, const char* title)
{
    BROWSEINFOA bi;
    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = owner;
    bi.lpszTitle = title;
    bi.ulFlags   = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderA(&bi);
    if (pidl) {
        char path[MAX_PATH] = {0};
        if (SHGetPathFromIDListA(pidl, path)) SetWindowTextA(target_edit, path);
        CoTaskMemFree(pidl);
    }
}

/* ---------------------------------------------------------------------------
 * Main Window Procedure
 * -------------------------------------------------------------------------*/
static LRESULT CALLBACK setup_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT cr; GetClientRect(hwnd, &cr);
        /* Dark Battride War header banner */
        RECT hdr = { 0, 0, cr.right, 68 };
        HBRUSH b_bg = CreateSolidBrush(RGB(11, 16, 26));
        FillRect(hdc, &hdr, b_bg);
        DeleteObject(b_bg);
        /* Top Crimson + Cyan accent stripe */
        RECT r1 = { 0, 0, (cr.right * 65) / 100, 3 };
        RECT r2 = { (cr.right * 65) / 100, 0, cr.right, 3 };
        HBRUSH b_cr = CreateSolidBrush(RGB(224, 34, 52));
        HBRUSH b_cy = CreateSolidBrush(RGB(54, 198, 255));
        FillRect(hdc, &r1, b_cr); FillRect(hdc, &r2, b_cy);
        DeleteObject(b_cr); DeleteObject(b_cy);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_font_hdr);
        SetTextColor(hdc, RGB(242, 246, 252));
        RECT rt = { 20, 12, cr.right - 20, 42 };
        DrawTextA(hdc, "KAMEN RIDER: BATTRIDE WAR  --  PC SETUP", -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, g_font_sub);
        SetTextColor(hdc, RGB(148, 170, 200));
        RECT rs = { 20, 40, cr.right - 20, 62 };
        DrawTextA(hdc, "Install PS3 Game ISO + Update v1.02 PKG into portable game folder", -1, &rs, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SETUP_LOG: {
        char* txt = (char*)lp;
        if (txt && g_log) {
            int len = GetWindowTextLengthA(g_log);
            SendMessageA(g_log, EM_SETSEL, len, len);
            std::string line = std::string(txt) + "\r\n";
            SendMessageA(g_log, EM_REPLACESEL, FALSE, (LPARAM)line.c_str());
        }
        free(txt);
        return 0;
    }
    case WM_SETUP_PROGRESS:
        if (g_prog) SendMessageA(g_prog, PBM_SETPOS, wp, 0);
        return 0;
    case WM_SETUP_DONE:
        EnableWindow(g_btn_inst, TRUE);
        if (GetFileAttributesA("krbw.exe") != INVALID_FILE_ATTRIBUTES)
            EnableWindow(g_btn_play, TRUE);
        return 0;
    case WM_COMMAND: {
        WORD id = LOWORD(wp);
        if (id == IDC_BTN_ISO_FILE)
            browse_file(hwnd, g_edit_iso, "PS3 ISO Image (*.iso)\0*.iso\0All Files (*.*)\0*.*\0", "Select BLJS10219 PS3 ISO");
        else if (id == IDC_BTN_ISO_DIR)
            browse_folder(hwnd, g_edit_iso, "Select Extracted PS3 Game Disc Folder (contains PS3_GAME)");
        else if (id == IDC_BTN_PKG_FILE)
            browse_file(hwnd, g_edit_pkg, "PS3 Update Package (*.pkg)\0*.pkg\0All Files (*.*)\0*.*\0", "Select BLJS10219 Update v1.02 PKG");
        else if (id == IDC_BTN_ELF_FILE)
            browse_file(hwnd, g_edit_elf, "Decrypted ELF (*.elf;*.ELF)\0*.elf;*.ELF\0All Files (*.*)\0*.*\0", "Select Decrypted EBOOT_102.ELF");
        else if (id == IDC_BTN_FLASH_DIR)
            browse_folder(hwnd, g_edit_fls, "Select PS3 dev_flash Folder (Optional)");
        else if (id == IDC_BTN_INSTALL) {
            if (InterlockedCompareExchange(&g_installing, 1, 0) != 0) return 0;
            char b1[MAX_PATH], b2[MAX_PATH], b3[MAX_PATH], b4[MAX_PATH];
            GetWindowTextA(g_edit_iso, b1, MAX_PATH);
            GetWindowTextA(g_edit_pkg, b2, MAX_PATH);
            GetWindowTextA(g_edit_elf, b3, MAX_PATH);
            GetWindowTextA(g_edit_fls, b4, MAX_PATH);
            if (!b1[0] && !b2[0] && !b3[0] && !b4[0]) {
                InterlockedExchange(&g_installing, 0);
                MessageBoxA(hwnd, "Please select at least one source (ISO/Disc, Update PKG, or EBOOT_102.ELF).",
                            "Nothing Selected", MB_ICONINFORMATION);
                return 0;
            }
            SetWindowTextA(g_log, "");
            EnableWindow(g_btn_inst, FALSE);
            EnableWindow(g_btn_play, FALSE);
            InstallArgs* args = new InstallArgs{ b1, b2, b3, b4 };
            CreateThread(NULL, 0, install_thread_fn, args, 0, NULL);
        } else if (id == IDC_BTN_LAUNCH) {
            STARTUPINFOA si; PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof(si)); memset(&pi, 0, sizeof(pi)); si.cb = sizeof(si);
            if (CreateProcessA("krbw.exe", (LPSTR)"\"krbw.exe\"", NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
                CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
                PostQuitMessage(0);
            } else {
                MessageBoxA(hwnd, "Could not launch krbw.exe. Make sure krbw.exe is in the same folder.",
                            "Launch Error", MB_ICONERROR);
            }
        } else if (id == IDC_BTN_CLOSE) {
            PostQuitMessage(0);
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&icc);

    /* Ensure working directory is the folder containing krbw_setup.exe */
    char exe_dir[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, exe_dir, MAX_PATH);
    char* sl = strrchr(exe_dir, '\\');
    if (sl) { *sl = '\0'; SetCurrentDirectoryA(exe_dir); }

    g_font_hdr = CreateFontA(-20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    g_font_sub = CreateFontA(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    g_font_ui  = CreateFontA(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    g_font_log = CreateFontA(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");

    WNDCLASSEXA wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = setup_wndproc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "krbw_setup_wnd";
    RegisterClassExA(&wc);

    const int W = 680, H = 475;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - H) / 2;

    g_hwnd = CreateWindowExA(0, "krbw_setup_wnd", "Kamen Rider: Battride War - Setup Installer",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             sx, sy, W, H, NULL, NULL, hInst, NULL);

    auto add_ctrl = [&](DWORD ex, const char* cls, const char* txt, DWORD style, int x, int y, int w, int h, int id, HFONT f) {
        HWND hw = CreateWindowExA(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_hwnd, (HMENU)(INT_PTR)id, hInst, NULL);
        SendMessageA(hw, WM_SETFONT, (WPARAM)f, TRUE);
        return hw;
    };

    int y = 84;
    add_ctrl(0, "STATIC", "1. Game Disc (Decrypted ISO or Folder):", 0, 20, y, 360, 20, 0, g_font_ui);
    y += 22;
    g_edit_iso = add_ctrl(WS_EX_CLIENTEDGE, "EDIT", "", ES_AUTOHSCROLL, 20, y, 456, 24, IDC_EDIT_ISO, g_font_ui);
    add_ctrl(0, "BUTTON", "ISO...", BS_PUSHBUTTON, 484, y, 76, 24, IDC_BTN_ISO_FILE, g_font_ui);
    add_ctrl(0, "BUTTON", "Folder...", BS_PUSHBUTTON, 566, y, 80, 24, IDC_BTN_ISO_DIR, g_font_ui);

    y += 34;
    add_ctrl(0, "STATIC", "2. Update v1.02 Package (BLJS10219 .pkg):", 0, 20, y, 360, 20, 0, g_font_ui);
    y += 22;
    g_edit_pkg = add_ctrl(WS_EX_CLIENTEDGE, "EDIT", "", ES_AUTOHSCROLL, 20, y, 538, 24, IDC_EDIT_PKG, g_font_ui);
    add_ctrl(0, "BUTTON", "Browse...", BS_PUSHBUTTON, 566, y, 80, 24, IDC_BTN_PKG_FILE, g_font_ui);

    y += 34;
    add_ctrl(0, "STATIC", "3. Decrypted v1.02 EBOOT_102.ELF (from RPCS3 Decrypt):", 0, 20, y, 420, 20, 0, g_font_ui);
    y += 22;
    g_edit_elf = add_ctrl(WS_EX_CLIENTEDGE, "EDIT", "", ES_AUTOHSCROLL, 20, y, 538, 24, IDC_EDIT_ELF, g_font_ui);
    add_ctrl(0, "BUTTON", "Browse...", BS_PUSHBUTTON, 566, y, 80, 24, IDC_BTN_ELF_FILE, g_font_ui);

    y += 34;
    add_ctrl(0, "STATIC", "4. PS3 dev_flash Folder (Optional, for PS3 System Fonts):", 0, 20, y, 420, 20, 0, g_font_ui);
    y += 22;
    g_edit_fls = add_ctrl(WS_EX_CLIENTEDGE, "EDIT", "", ES_AUTOHSCROLL, 20, y, 538, 24, IDC_EDIT_FLASH, g_font_ui);
    add_ctrl(0, "BUTTON", "Folder...", BS_PUSHBUTTON, 566, y, 80, 24, IDC_BTN_FLASH_DIR, g_font_ui);

    y += 36;
    g_prog = add_ctrl(0, PROGRESS_CLASSA, "", PBS_SMOOTH, 20, y, 626, 16, IDC_PROGRESS, g_font_ui);
    SendMessageA(g_prog, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    y += 24;
    g_log = add_ctrl(WS_EX_CLIENTEDGE, "EDIT",
                     "Select your BLJS10219 ISO + Update v1.02 PKG + EBOOT_102.ELF, then click Install.\r\n",
                     ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL, 20, y, 626, 86, IDC_LOG, g_font_log);

    y += 96;
    g_btn_inst = add_ctrl(0, "BUTTON", "Install", BS_DEFPUSHBUTTON, 20, y, 130, 30, IDC_BTN_INSTALL, g_font_ui);
    g_btn_play = add_ctrl(0, "BUTTON", "Launch Game", BS_PUSHBUTTON, 160, y, 130, 30, IDC_BTN_LAUNCH, g_font_ui);
    add_ctrl(0, "BUTTON", "Close", BS_PUSHBUTTON, 546, y, 100, 30, IDC_BTN_CLOSE, g_font_ui);

    if (GetFileAttributesA("krbw.exe") == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesA("elf\\EBOOT_102.ELF") == INVALID_FILE_ATTRIBUTES) {
        EnableWindow(g_btn_play, FALSE);
    }

    ShowWindow(g_hwnd, nCmdShow);
    UpdateWindow(g_hwnd);

    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    CoUninitialize();
    return 0;
}
