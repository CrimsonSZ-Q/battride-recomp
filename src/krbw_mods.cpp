/*
 * krbw_mods.cpp - Native Mod Manager (Retail/Debug .pkg + .zip) & VFS Override Layer
 */
#ifdef _WIN32

#include "krbw_mods.h"

#include <bcrypt.h>
#include <commdlg.h>
#include <shellapi.h>

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

struct ModEntry {
    std::string name;
    std::string folder;
    std::string usrdir;     /* resolved host dir corresponding to USRDIR */
    std::string source;     /* "pkg", "zip", "folder" */
    int         enabled    = 1;
    int         file_count = 0;
};

static CRITICAL_SECTION       s_cs;
static volatile LONG          s_cs_init      = 0;
static int                    s_initialized  = 0;
static volatile LONG          s_enabled_cnt  = 0;
static std::vector<ModEntry>  s_mods;

static void ensure_cs()
{
    if (InterlockedCompareExchange(&s_cs_init, 1, 0) == 0) {
        InitializeCriticalSection(&s_cs);
        InterlockedExchange(&s_cs_init, 2);
    } else {
        while (InterlockedCompareExchange(&s_cs_init, 2, 2) != 2) {
            Sleep(0);
        }
    }
}

/* ---------------------------------------------------------------------------
 * String / Path Utilities
 * -------------------------------------------------------------------------*/
static bool ieq(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static bool ends_with_ci(const std::string& s, const char* suf)
{
    size_t sl = strlen(suf);
    if (s.size() < sl) return false;
    for (size_t i = 0; i < sl; i++) {
        if (tolower((unsigned char)s[s.size() - sl + i]) != tolower((unsigned char)suf[i]))
            return false;
    }
    return true;
}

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

static bool dir_exists(const std::string& path)
{
    DWORD a = GetFileAttributesA(path.c_str());
    return (a != INVALID_FILE_ATTRIBUTES) && ((a & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

static void delete_dir_recursive(const std::string& dir)
{
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            std::string p = dir + "\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                delete_dir_recursive(p);
            } else {
                SetFileAttributesA(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileA(p.c_str());
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

static int count_files_recursive(const std::string& dir)
{
    int count = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        std::string p = dir + "\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            count += count_files_recursive(p);
        } else {
            count++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return count;
}

/* Locate the directory corresponding to PS3 USRDIR inside an extracted mod folder.
 * Handles:
 *   mods/<mod>/USRDIR/...
 *   mods/<mod>/dev_hdd0/game/BLJS10219/USRDIR/...
 *   mods/<mod>/BLJS10219/USRDIR/...
 *   mods/<mod>/PS3_GAME/USRDIR/...
 *   mods/<mod>/nativePS/...  (returns mods/<mod>) */
static bool find_named_dir(const std::string& root, const char* target, int depth, std::string& out)
{
    if (depth < 0) return false;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((root + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<std::string> subdirs;
    bool found = false;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::string full = root + "\\" + fd.cFileName;
            if (ieq(fd.cFileName, target)) {
                out = full;
                found = true;
                break;
            }
            subdirs.push_back(full);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (found) return true;
    for (size_t i = 0; i < subdirs.size(); i++) {
        if (find_named_dir(subdirs[i], target, depth - 1, out)) return true;
    }
    return false;
}

static std::string detect_mod_usrdir(const std::string& mod_root)
{
    std::string found;
    if (find_named_dir(mod_root, "USRDIR", 4, found)) return found;
    if (find_named_dir(mod_root, "nativePS", 4, found)) {
        size_t pos = found.find_last_of("\\/");
        if (pos != std::string::npos) return found.substr(0, pos);
    }
    return mod_root;
}

static std::string sanitize_folder_name(const std::string& raw)
{
    std::string s;
    for (size_t i = 0; i < raw.size() && s.size() < 96; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (isalnum(c) || c == '_' || c == '-' || c == '.' || c == ' ')
            s.push_back((char)c);
        else
            s.push_back('_');
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    if (s.empty()) s = "mod";
    return s;
}

static std::string basename_no_ext(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
    return base;
}

/* ---------------------------------------------------------------------------
 * Persistence (mods/mods.ini)
 * -------------------------------------------------------------------------*/
static void recount_enabled_locked()
{
    LONG cnt = 0;
    for (size_t i = 0; i < s_mods.size(); i++) {
        if (s_mods[i].enabled) cnt++;
    }
    InterlockedExchange(&s_enabled_cnt, cnt);
}

static void save_mods_ini_locked()
{
    ensure_dirs("mods");
    FILE* f = fopen("mods\\mods.ini", "wb");
    if (!f) return;
    fprintf(f, "# Kamen Rider: Battride War - Mod Manager Configuration\n");
    for (size_t i = 0; i < s_mods.size(); i++) {
        const ModEntry& m = s_mods[i];
        fprintf(f, "\n[Mod_%zu]\n", i);
        fprintf(f, "name=%s\n", m.name.c_str());
        fprintf(f, "folder=%s\n", m.folder.c_str());
        fprintf(f, "usrdir=%s\n", m.usrdir.c_str());
        fprintf(f, "source=%s\n", m.source.c_str());
        fprintf(f, "enabled=%d\n", m.enabled ? 1 : 0);
        fprintf(f, "files=%d\n", m.file_count);
    }
    fclose(f);
    recount_enabled_locked();
}

static void load_mods_ini_locked()
{
    s_mods.clear();
    FILE* f = fopen("mods\\mods.ini", "rb");
    if (f) {
        char line[1024];
        ModEntry cur;
        bool in_mod = false;
        auto flush = [&]() {
            if (!in_mod || cur.folder.empty()) return;
            std::string root = "mods\\" + cur.folder;
            if (dir_exists(root)) {
                if (cur.usrdir.empty() || !dir_exists(cur.usrdir))
                    cur.usrdir = detect_mod_usrdir(root);
                if (cur.name.empty()) cur.name = cur.folder;
                if (cur.source.empty()) cur.source = "folder";
                s_mods.push_back(cur);
            }
        };
        while (fgets(line, sizeof(line), f)) {
            char* s = line;
            while (*s == ' ' || *s == '\t') s++;
            size_t len = strlen(s);
            while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || s[len - 1] == ' '))
                s[--len] = '\0';
            if (len == 0 || s[0] == '#' || s[0] == ';') continue;
            if (s[0] == '[') {
                flush();
                cur = ModEntry();
                in_mod = true;
                continue;
            }
            if (!in_mod) continue;
            char* eq = strchr(s, '=');
            if (!eq) continue;
            *eq = '\0';
            const char* k = s;
            const char* v = eq + 1;
            if (strcmp(k, "name") == 0)         cur.name = v;
            else if (strcmp(k, "folder") == 0)  cur.folder = v;
            else if (strcmp(k, "usrdir") == 0)  cur.usrdir = v;
            else if (strcmp(k, "source") == 0)  cur.source = v;
            else if (strcmp(k, "enabled") == 0) cur.enabled = atoi(v) ? 1 : 0;
            else if (strcmp(k, "files") == 0)   cur.file_count = atoi(v);
        }
        flush();
        fclose(f);
    }

    /* Also discover any manually-placed subfolders inside mods/ */
    if (dir_exists("mods")) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA("mods\\*", &fd);
        bool added = false;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                bool known = false;
                for (size_t i = 0; i < s_mods.size(); i++) {
                    if (ieq(s_mods[i].folder, fd.cFileName)) { known = true; break; }
                }
                if (!known) {
                    ModEntry m;
                    m.name       = fd.cFileName;
                    m.folder     = fd.cFileName;
                    m.usrdir     = detect_mod_usrdir(std::string("mods\\") + fd.cFileName);
                    m.source     = "folder";
                    m.enabled    = 1;
                    m.file_count = count_files_recursive(std::string("mods\\") + fd.cFileName);
                    s_mods.push_back(m);
                    added = true;
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        if (added) save_mods_ini_locked();
    }

    recount_enabled_locked();
}

/* ---------------------------------------------------------------------------
 * Native PS3 PKG Extractor (Retail AES-128-CTR + Debug SHA-1 CTR)
 * -------------------------------------------------------------------------*/
static uint16_t rd_be16(const uint8_t* p) {
    return ((uint16_t)p[0] << 8) | p[1];
}
static uint32_t rd_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t rd_be64(const uint8_t* p) {
    return ((uint64_t)rd_be32(p) << 32) | rd_be32(p + 4);
}

static bool file_read_at(HANDLE hf, uint64_t off, void* dst, DWORD len)
{
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(hf, li, NULL, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(hf, dst, len, &got, NULL) && got == len;
}

static void inc_be128(uint8_t ctr[16], uint64_t add)
{
    uint64_t carry = add;
    for (int i = 15; i >= 0 && carry > 0; i--) {
        uint64_t s = (uint64_t)ctr[i] + (carry & 0xFFu);
        ctr[i] = (uint8_t)(s & 0xFFu);
        carry = (carry >> 8) + (s >> 8);
    }
}

static bool pkg_retail_crypt(BCRYPT_KEY_HANDLE hKey, const uint8_t base_iv[16],
                             uint64_t stream_off, uint8_t* data, size_t len)
{
    uint8_t ctr[16], ks[16];
    uint64_t blk = stream_off / 16u;
    size_t rem_in_blk = (size_t)(stream_off % 16u);
    size_t pos = 0;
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

static bool pkg_debug_crypt(BCRYPT_ALG_HANDLE hSha1, const uint8_t key64_base[64],
                            uint64_t stream_off, uint8_t* data, size_t len)
{
    uint8_t key[64];
    memcpy(key, key64_base, 64);
    uint8_t digest[20];
    uint64_t blk = stream_off / 16u;
    size_t rem_in_blk = (size_t)(stream_off % 16u);
    size_t pos = 0;
    while (pos < len) {
        for (int b = 0; b < 8; b++)
            key[56 + b] = (uint8_t)((blk >> (56 - b * 8)) & 0xFFu);
        BCRYPT_HASH_HANDLE hHash = NULL;
        if (!BCRYPT_SUCCESS(BCryptCreateHash(hSha1, &hHash, NULL, 0, NULL, 0, 0)))
            return false;
        bool ok = BCRYPT_SUCCESS(BCryptHashData(hHash, key, 64, 0)) &&
                  BCRYPT_SUCCESS(BCryptFinishHash(hHash, digest, 20, 0));
        BCryptDestroyHash(hHash);
        if (!ok) return false;
        size_t take = 16u - rem_in_blk;
        if (take > len - pos) take = len - pos;
        for (size_t i = 0; i < take; i++) data[pos + i] ^= digest[rem_in_blk + i];
        pos += take;
        rem_in_blk = 0;
        blk++;
    }
    return true;
}

static bool extract_ps3_pkg(const std::string& pkg_path, const std::string& out_dir,
                            int& out_files, std::string& err)
{
    out_files = 0;
    HANDLE hf = CreateFileA(pkg_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        err = "Cannot open PKG file.";
        return false;
    }

    uint8_t hdr[0xC0];
    if (!file_read_at(hf, 0, hdr, sizeof(hdr))) {
        CloseHandle(hf);
        err = "PKG file is too small or unreadable.";
        return false;
    }
    if (hdr[0] != 0x7F || hdr[1] != 'P' || hdr[2] != 'K' || hdr[3] != 'G') {
        CloseHandle(hf);
        err = "Invalid PS3 PKG header.";
        return false;
    }

    uint16_t pkg_rev    = rd_be16(hdr + 0x04);
    uint32_t item_count = rd_be32(hdr + 0x14);
    uint64_t data_off   = rd_be64(hdr + 0x20);
    bool     is_retail  = ((pkg_rev & 0x8000u) != 0);

    if (item_count == 0 || item_count > 100000u) {
        CloseHandle(hf);
        err = "PKG contains invalid item count.";
        return false;
    }

    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    uint8_t data_iv[16];
    uint8_t dbg_key[64] = {0};

    if (is_retail) {
        static const uint8_t PS3_PKG_KEY[16] = {
            0x2E, 0x7B, 0x71, 0xD7, 0xC9, 0xC9, 0xA1, 0x4E,
            0xA3, 0x22, 0x1F, 0x18, 0x88, 0x28, 0xB8, 0xF8
        };
        memcpy(data_iv, hdr + 0x70, 16);
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, NULL, 0))) {
            CloseHandle(hf); err = "Failed to initialize AES provider."; return false;
        }
        BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
                          sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
        if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(hAlg, &hKey, NULL, 0,
                                                       (PUCHAR)PS3_PKG_KEY, 16, 0))) {
            BCryptCloseAlgorithmProvider(hAlg, 0); CloseHandle(hf);
            err = "Failed to initialize PKG AES key."; return false;
        }
    } else {
        memcpy(dbg_key +  0, hdr + 0x60, 8);
        memcpy(dbg_key +  8, hdr + 0x60, 8);
        memcpy(dbg_key + 16, hdr + 0x68, 8);
        memcpy(dbg_key + 24, hdr + 0x68, 8);
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, NULL, 0))) {
            CloseHandle(hf); err = "Failed to initialize SHA-1 provider."; return false;
        }
    }

    auto decrypt = [&](uint64_t off, uint8_t* buf, size_t len) -> bool {
        return is_retail ? pkg_retail_crypt(hKey, data_iv, off, buf, len)
                         : pkg_debug_crypt(hAlg, dbg_key, off, buf, len);
    };

    size_t tbl_bytes = (size_t)item_count * 32u;
    std::vector<uint8_t> tbl(tbl_bytes);
    if (!file_read_at(hf, data_off, tbl.data(), (DWORD)tbl_bytes) ||
        !decrypt(0, tbl.data(), tbl_bytes)) {
        if (hKey) BCryptDestroyKey(hKey);
        if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
        CloseHandle(hf);
        err = "Failed to decrypt PKG item table.";
        return false;
    }

    ensure_dirs(out_dir);
    std::vector<uint8_t> chunk(512 * 1024);

    for (uint32_t i = 0; i < item_count; i++) {
        const uint8_t* it = &tbl[i * 32u];
        uint32_t name_off = rd_be32(it + 0);
        uint32_t name_sz  = rd_be32(it + 4);
        uint64_t f_off    = rd_be64(it + 8);
        uint64_t f_sz     = rd_be64(it + 16);
        uint32_t flags    = rd_be32(it + 24);
        uint32_t ftype    = flags & 0xFFu;

        if (name_sz == 0 || name_sz > 512) continue;
        std::vector<uint8_t> nbuf(name_sz);
        if (!file_read_at(hf, data_off + name_off, nbuf.data(), name_sz)) continue;
        if (!decrypt(name_off, nbuf.data(), name_sz)) continue;

        std::string rel((const char*)nbuf.data(), name_sz);
        if (rel.find("..") != std::string::npos) continue;
        for (size_t k = 0; k < rel.size(); k++) if (rel[k] == '/') rel[k] = '\\';
        while (!rel.empty() && rel[0] == '\\') rel.erase(0, 1);
        if (rel.empty()) continue;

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
                    if (!file_read_at(hf, data_off + f_off + cur, chunk.data(), take)) break;
                    if (!decrypt(f_off + cur, chunk.data(), take)) break;
                    DWORD wr = 0;
                    WriteFile(of, chunk.data(), take, &wr, NULL);
                    cur += take;
                    rem -= take;
                }
                CloseHandle(of);
                out_files++;
            }
        }
    }

    if (hKey) BCryptDestroyKey(hKey);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(hf);
    if (out_files == 0) {
        err = "PKG contained no extractable files.";
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------------------
 * Native Windows ZIP Extractor (built-in bsdtar -> PowerShell fallback)
 * -------------------------------------------------------------------------*/
static bool run_hidden_cmd(std::string cmdline)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    std::vector<char> buf(cmdline.begin(), cmdline.end());
    buf.push_back('\0');
    if (!CreateProcessA(NULL, buf.data(), NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

static bool extract_zip_archive(const std::string& zip_path, const std::string& out_dir,
                                int& out_files, std::string& err)
{
    out_files = 0;
    ensure_dirs(out_dir);

    /* Fast path: Windows 10/11 built-in tar.exe supports .zip natively */
    std::string tar_cmd = "tar.exe -xf \"" + zip_path + "\" -C \"" + out_dir + "\"";
    bool ok = run_hidden_cmd(tar_cmd);
    if (!ok) {
        /* Fallback: PowerShell Expand-Archive */
        std::string ps_cmd =
            "powershell.exe -NoProfile -NonInteractive -Command "
            "\"Expand-Archive -LiteralPath '" + zip_path + "' -DestinationPath '" + out_dir + "' -Force\"";
        ok = run_hidden_cmd(ps_cmd);
    }
    if (!ok) {
        err = "Failed to extract ZIP archive.";
        return false;
    }
    out_files = count_files_recursive(out_dir);
    if (out_files == 0) {
        err = "ZIP archive contained no files.";
        return false;
    }
    return true;
}

} /* anonymous namespace */

/* ---------------------------------------------------------------------------
 * Public C API
 * -------------------------------------------------------------------------*/
extern "C" {

void krbw_mods_init(void)
{
    ensure_cs();
    EnterCriticalSection(&s_cs);
    if (!s_initialized) {
        load_mods_ini_locked();
        s_initialized = 1;
        printf("[mods] Loaded %zu mod(s) (%ld enabled)\n",
               s_mods.size(), (long)s_enabled_cnt);
    }
    LeaveCriticalSection(&s_cs);
}

void krbw_mods_refresh(void)
{
    ensure_cs();
    EnterCriticalSection(&s_cs);
    load_mods_ini_locked();
    s_initialized = 1;
    LeaveCriticalSection(&s_cs);
}

int krbw_mods_count(void)
{
    ensure_cs();
    EnterCriticalSection(&s_cs);
    int n = (int)s_mods.size();
    LeaveCriticalSection(&s_cs);
    return n;
}

int krbw_mods_enabled_count(void)
{
    return (int)InterlockedCompareExchange(&s_enabled_cnt, 0, 0);
}

int krbw_mods_get(int idx, KrbwModInfo* out)
{
    if (!out) return 0;
    ensure_cs();
    EnterCriticalSection(&s_cs);
    if (idx < 0 || idx >= (int)s_mods.size()) {
        LeaveCriticalSection(&s_cs);
        return 0;
    }
    const ModEntry& m = s_mods[(size_t)idx];
    snprintf(out->name,   sizeof(out->name),   "%s", m.name.c_str());
    snprintf(out->folder, sizeof(out->folder), "%s", m.folder.c_str());
    snprintf(out->source, sizeof(out->source), "%s", m.source.c_str());
    out->enabled    = m.enabled;
    out->file_count = m.file_count;
    LeaveCriticalSection(&s_cs);
    return 1;
}

int krbw_mods_toggle(int idx)
{
    ensure_cs();
    EnterCriticalSection(&s_cs);
    if (idx < 0 || idx >= (int)s_mods.size()) {
        LeaveCriticalSection(&s_cs);
        return -1;
    }
    s_mods[(size_t)idx].enabled = !s_mods[(size_t)idx].enabled;
    int state = s_mods[(size_t)idx].enabled;
    save_mods_ini_locked();
    LeaveCriticalSection(&s_cs);
    return state;
}

int krbw_mods_delete(int idx)
{
    ensure_cs();
    EnterCriticalSection(&s_cs);
    if (idx < 0 || idx >= (int)s_mods.size()) {
        LeaveCriticalSection(&s_cs);
        return 0;
    }
    std::string dir = "mods\\" + s_mods[(size_t)idx].folder;
    s_mods.erase(s_mods.begin() + idx);
    save_mods_ini_locked();
    LeaveCriticalSection(&s_cs);

    delete_dir_recursive(dir);
    return 1;
}

int krbw_mods_install_file(const char* filepath, char* msg, size_t msg_sz)
{
    if (!filepath || !*filepath) {
        if (msg && msg_sz) snprintf(msg, msg_sz, "No file selected.");
        return 0;
    }

    std::string src(filepath);
    bool is_pkg = ends_with_ci(src, ".pkg");
    bool is_zip = ends_with_ci(src, ".zip");
    if (!is_pkg && !is_zip) {
        if (msg && msg_sz) snprintf(msg, msg_sz, "Unsupported file type (use .pkg or .zip).");
        return 0;
    }

    std::string mod_name   = basename_no_ext(src);
    std::string folder     = sanitize_folder_name(mod_name);
    std::string target_dir = "mods\\" + folder;

    ensure_dirs("mods");
    if (dir_exists(target_dir)) {
        delete_dir_recursive(target_dir);
    }

    int files = 0;
    std::string err;
    bool ok = is_pkg ? extract_ps3_pkg(src, target_dir, files, err)
                     : extract_zip_archive(src, target_dir, files, err);
    if (!ok) {
        delete_dir_recursive(target_dir);
        if (msg && msg_sz) snprintf(msg, msg_sz, "Install failed: %s", err.c_str());
        return 0;
    }

    std::string usrdir = detect_mod_usrdir(target_dir);

    ensure_cs();
    EnterCriticalSection(&s_cs);
    bool updated = false;
    for (size_t i = 0; i < s_mods.size(); i++) {
        if (ieq(s_mods[i].folder, folder)) {
            s_mods[i].name       = mod_name;
            s_mods[i].usrdir     = usrdir;
            s_mods[i].source     = is_pkg ? "pkg" : "zip";
            s_mods[i].enabled    = 1;
            s_mods[i].file_count = files;
            updated = true;
            break;
        }
    }
    if (!updated) {
        ModEntry m;
        m.name       = mod_name;
        m.folder     = folder;
        m.usrdir     = usrdir;
        m.source     = is_pkg ? "pkg" : "zip";
        m.enabled    = 1;
        m.file_count = files;
        s_mods.push_back(m);
    }
    save_mods_ini_locked();
    LeaveCriticalSection(&s_cs);

    printf("[mods] Installed '%s' (%d files, usrdir=%s)\n",
           mod_name.c_str(), files, usrdir.c_str());
    if (msg && msg_sz) {
        snprintf(msg, msg_sz, "Installed '%s' (%d files) - Restart Game to apply!",
                 mod_name.c_str(), files);
    }
    return 1;
}

int krbw_mods_browse_and_install(HWND owner, char* msg, size_t msg_sz)
{
    char file_buf[MAX_PATH] = {0};
    /* Preserve current working directory (GetOpenFileNameA may change it otherwise) */
    char cwd[MAX_PATH] = {0};
    GetCurrentDirectoryA(MAX_PATH, cwd);

    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner;
    ofn.lpstrFilter = "Mod Archives (*.pkg;*.zip)\0*.pkg;*.zip\0PS3 Package (*.pkg)\0*.pkg\0ZIP Archive (*.zip)\0*.zip\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = file_buf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrTitle  = "Install Mod (.pkg or .zip)";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetOpenFileNameA(&ofn)) {
        if (cwd[0]) SetCurrentDirectoryA(cwd);
        return 0; /* user cancelled */
    }
    if (cwd[0]) SetCurrentDirectoryA(cwd);

    return krbw_mods_install_file(file_buf, msg, msg_sz) ? 1 : -1;
}

void krbw_mods_open_folder(void)
{
    ensure_dirs("mods");
    char full[MAX_PATH] = {0};
    if (GetFullPathNameA("mods", MAX_PATH, full, NULL)) {
        ShellExecuteA(NULL, "open", full, NULL, NULL, SW_SHOWNORMAL);
    }
}

int krbw_mod_resolve_override(const char* host_path, char* out_path, size_t out_cap)
{
    if (!host_path || !*host_path || !out_path || out_cap == 0) return 0;
    if (InterlockedCompareExchange(&s_enabled_cnt, 0, 0) == 0) return 0;

    /* Find "/USRDIR/" or "\USRDIR\" (case-insensitive) inside host_path */
    const char* p = host_path;
    const char* rel = NULL;
    while (*p) {
        if ((p[0] == '\\' || p[0] == '/') &&
            (p[1] == 'U' || p[1] == 'u') &&
            (p[2] == 'S' || p[2] == 's') &&
            (p[3] == 'R' || p[3] == 'r') &&
            (p[4] == 'D' || p[4] == 'd') &&
            (p[5] == 'I' || p[5] == 'i') &&
            (p[6] == 'R' || p[6] == 'r') &&
            (p[7] == '\\' || p[7] == '/')) {
            rel = p + 8;
            break;
        }
        p++;
    }
    if (!rel || !*rel) return 0;

    /* Never override EBOOT.BIN (statically recompiled into krbw.exe) */
    if (_stricmp(rel, "EBOOT.BIN") == 0) return 0;

    ensure_cs();
    EnterCriticalSection(&s_cs);
    int found = 0;
    for (size_t i = 0; i < s_mods.size(); i++) {
        const ModEntry& m = s_mods[i];
        if (!m.enabled || m.usrdir.empty()) continue;
        char cand[1024];
        int n = snprintf(cand, sizeof(cand), "%s\\%s", m.usrdir.c_str(), rel);
        if (n <= 0 || (size_t)n >= sizeof(cand)) continue;
        for (int k = 0; k < n; k++) if (cand[k] == '/') cand[k] = '\\';
        DWORD attr = GetFileAttributesA(cand);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if ((size_t)n + 1 <= out_cap) {
                memcpy(out_path, cand, (size_t)n + 1);
                found = 1;
                static int s_log = 0;
                if (s_log < 20) {
                    s_log++;
                    printf("[mods] override: %s -> %s\n", rel, m.name.c_str());
                }
            }
            break;
        }
    }
    LeaveCriticalSection(&s_cs);
    return found;
}

static bool overlay_eboot_file(const std::string& path, uint8_t* vm_base, const char* mod_name)
{
    HANDLE hf = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;

    uint8_t magic[4];
    if (!file_read_at(hf, 0, magic, 4)) { CloseHandle(hf); return false; }

    int applied_segs = 0;
    uint64_t total_bytes = 0;

    if (magic[0] == 0x7F && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
        /* Plain ELF64 BE */
        uint8_t ehdr[0x40];
        if (file_read_at(hf, 0, ehdr, sizeof(ehdr))) {
            uint64_t phoff = rd_be64(ehdr + 0x20);
            uint16_t phent = rd_be16(ehdr + 0x36);
            uint16_t phnum = rd_be16(ehdr + 0x38);
            for (uint16_t i = 0; i < phnum && i < 32; i++) {
                uint8_t ph[56];
                if (!file_read_at(hf, phoff + (uint64_t)i * phent, ph, sizeof(ph))) break;
                uint32_t ptype = rd_be32(ph + 0);
                uint64_t poff  = rd_be64(ph + 8);
                uint64_t pva   = rd_be64(ph + 16);
                uint64_t pfsz  = rd_be64(ph + 32);
                if (ptype == 1 && pfsz > 0 && pva >= 0x10000 && pva + pfsz <= 0x0E000000) {
                    if (file_read_at(hf, poff, vm_base + pva, (DWORD)pfsz)) {
                        applied_segs++;
                        total_bytes += pfsz;
                    }
                }
            }
        }
    } else if (magic[0] == 'S' && magic[1] == 'C' && magic[2] == 'E' && magic[3] == 0) {
        /* PS3 FSELF (unencrypted/uncompressed PT_LOAD segments) */
        uint8_t shdr[0x70];
        if (file_read_at(hf, 0, shdr, sizeof(shdr))) {
            uint64_t elf_off = rd_be64(shdr + 0x30);
            uint64_t ph_off  = rd_be64(shdr + 0x38);
            uint64_t sec_off = rd_be64(shdr + 0x48);
            uint8_t ehdr[0x40];
            if (file_read_at(hf, elf_off, ehdr, sizeof(ehdr)) &&
                ehdr[0] == 0x7F && ehdr[1] == 'E' && ehdr[2] == 'L' && ehdr[3] == 'F') {
                uint16_t phent = rd_be16(ehdr + 0x36);
                uint16_t phnum = rd_be16(ehdr + 0x38);
                for (uint16_t i = 0; i < phnum && i < 32; i++) {
                    uint8_t ph[56], sec[32];
                    if (!file_read_at(hf, ph_off + (uint64_t)i * phent, ph, sizeof(ph))) break;
                    if (!file_read_at(hf, sec_off + (uint64_t)i * 32u, sec, sizeof(sec))) break;
                    uint32_t ptype = rd_be32(ph + 0);
                    uint64_t pva   = rd_be64(ph + 16);
                    uint64_t pfsz  = rd_be64(ph + 32);
                    uint64_t soff  = rd_be64(sec + 0);
                    uint64_t ssz   = rd_be64(sec + 8);
                    uint32_t scomp = rd_be32(sec + 16);
                    uint32_t senc  = rd_be32(sec + 28);
                    if (ptype == 1 && pfsz > 0 && scomp == 1 && senc == 0 &&
                        ssz == pfsz && pva >= 0x10000 && pva + pfsz <= 0x0E000000) {
                        if (file_read_at(hf, soff, vm_base + pva, (DWORD)pfsz)) {
                            applied_segs++;
                            total_bytes += pfsz;
                        }
                    }
                }
            }
        }
    }

    CloseHandle(hf);
    if (applied_segs > 0) {
        printf("[mods] EBOOT overlay applied from '%s' (%d segments, %llu KB)\n",
               mod_name, applied_segs, (unsigned long long)(total_bytes / 1024));
        return true;
    }
    return false;
}

void krbw_mods_apply_eboot_overlay(void* vm_base_ptr)
{
    uint8_t* vm_base = (uint8_t*)vm_base_ptr;
    if (!vm_base) return;
    if (InterlockedCompareExchange(&s_enabled_cnt, 0, 0) == 0) return;

    ensure_cs();
    EnterCriticalSection(&s_cs);
    /* Apply lowest-priority to highest-priority so Mod_0 wins if multiple mods patch EBOOT */
    for (int i = (int)s_mods.size() - 1; i >= 0; i--) {
        const ModEntry& m = s_mods[(size_t)i];
        if (!m.enabled || m.usrdir.empty()) continue;
        std::string p_bin = m.usrdir + "\\EBOOT.BIN";
        if (GetFileAttributesA(p_bin.c_str()) != INVALID_FILE_ATTRIBUTES) {
            overlay_eboot_file(p_bin, vm_base, m.name.c_str());
        } else {
            std::string p_elf = m.usrdir + "\\EBOOT.ELF";
            if (GetFileAttributesA(p_elf.c_str()) != INVALID_FILE_ATTRIBUTES) {
                overlay_eboot_file(p_elf, vm_base, m.name.c_str());
            }
        }
    }
    LeaveCriticalSection(&s_cs);
}

} /* extern "C" */

#endif /* _WIN32 */
