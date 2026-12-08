/*
 * HLSL -> Vulkan 1.0 SPIR-V compiler via dxcompiler.dll (IDxcCompiler3).
 */
#include "dxc_spirv.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <unknwn.h>
#include "../third_party/dxc/inc/dxcapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HMODULE        s_dxc_mod     = NULL;
static IDxcCompiler3* s_dxc_comp    = NULL;
static int            s_dxc_checked = 0;

static int dxc_ensure_init(void)
{
    if (s_dxc_checked) return s_dxc_comp ? 1 : 0;
    s_dxc_checked = 1;

    /* Prefer dxcompiler.dll next to krbw.exe (our SPIR-V-enabled build), then
     * third_party/dxc/bin/x64/dxcompiler.dll. Avoid system32/WinSDK inbox DLL
     * because Microsoft's WinSDK build disables SPIR-V codegen. */
    char exe_dir[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, exe_dir, MAX_PATH);
    char* slash = strrchr(exe_dir, '\\');
    if (slash) *(slash + 1) = '\0';

    char paths[3][MAX_PATH];
    snprintf(paths[0], MAX_PATH, "%sdxcompiler.dll", exe_dir);
    snprintf(paths[1], MAX_PATH, "%s..\\third_party\\dxc\\bin\\x64\\dxcompiler.dll", exe_dir);
    snprintf(paths[2], MAX_PATH, "third_party\\dxc\\bin\\x64\\dxcompiler.dll");

    for (int i = 0; i < 3 && !s_dxc_mod; i++) {
        s_dxc_mod = LoadLibraryA(paths[i]);
    }
    if (!s_dxc_mod) {
        fprintf(stderr, "[vk-dxc] Could not load SPIR-V dxcompiler.dll\n");
        return 0;
    }

    DxcCreateInstanceProc pCreate =
        (DxcCreateInstanceProc)GetProcAddress(s_dxc_mod, "DxcCreateInstance");
    if (!pCreate) {
        fprintf(stderr, "[vk-dxc] DxcCreateInstance not found in dxcompiler.dll\n");
        return 0;
    }

    HRESULT hr = pCreate(CLSID_DxcCompiler, IID_PPV_ARGS(&s_dxc_comp));
    if (FAILED(hr) || !s_dxc_comp) {
        fprintf(stderr, "[vk-dxc] DxcCreateInstance(CLSID_DxcCompiler) failed: 0x%08lX\n",
                (unsigned long)hr);
        s_dxc_comp = NULL;
        return 0;
    }
    return 1;
}

extern "C" int dxc_spirv_available(void)
{
    return dxc_ensure_init();
}

extern "C" int dxc_hlsl_to_spirv(const char* hlsl, int is_vs,
                                 uint32_t** out_words, uint32_t* out_word_count,
                                 char* err, size_t err_sz)
{
    if (out_words) *out_words = NULL;
    if (out_word_count) *out_word_count = 0;
    if (!hlsl || !out_words || !out_word_count) return -1;
    if (!dxc_ensure_init()) {
        if (err && err_sz) snprintf(err, err_sz, "dxcompiler.dll unavailable");
        return -1;
    }

    DxcBuffer src = {};
    src.Ptr      = hlsl;
    src.Size     = strlen(hlsl);
    src.Encoding = DXC_CP_UTF8;

    /* Uniform Vulkan Set 0 binding contract:
     *   b0..b1  -> binding 0..1   (Dynamic UBOs: VP constants, FP constants)
     *   t0..t15 -> binding 16..31 (PS sampled images)
     *   t16..19 -> binding 32..35 (VS vertex texture sampled images)
     *   PS s0..15 -> binding 48..63 (Immutable LINEAR+WRAP samplers)
     *   VS s0..3  -> binding 64..67 (Immutable POINT+CLAMP samplers) */
    const wchar_t* vs_args[] = {
        L"-T", L"vs_6_0",
        L"-E", L"main",
        L"-HV", L"2018",
        L"-spirv",
        L"-fspv-target-env=vulkan1.0",
        L"-fvk-invert-y",
        L"-fvk-use-dx-layout",
        L"-fvk-b-shift", L"0", L"0",
        L"-fvk-t-shift", L"16", L"0",
        L"-fvk-s-shift", L"64", L"0",
    };
    const wchar_t* ps_args[] = {
        L"-T", L"ps_6_0",
        L"-E", L"main",
        L"-HV", L"2018",
        L"-spirv",
        L"-fspv-target-env=vulkan1.0",
        L"-fvk-use-dx-position-w",
        L"-fvk-use-dx-layout",
        L"-fvk-b-shift", L"0", L"0",
        L"-fvk-t-shift", L"16", L"0",
        L"-fvk-s-shift", L"48", L"0",
    };

    const wchar_t** args = is_vs ? vs_args : ps_args;
    UINT32 argc = is_vs ? (UINT32)(sizeof(vs_args) / sizeof(vs_args[0]))
                        : (UINT32)(sizeof(ps_args) / sizeof(ps_args[0]));

    IDxcResult* res = NULL;
    HRESULT hr = s_dxc_comp->Compile(&src, args, argc, NULL, IID_PPV_ARGS(&res));
    if (FAILED(hr) || !res) {
        if (err && err_sz) snprintf(err, err_sz, "IDxcCompiler3::Compile failed (0x%08lX)", (unsigned long)hr);
        return -1;
    }

    HRESULT status = E_FAIL;
    res->GetStatus(&status);
    if (FAILED(status)) {
        IDxcBlobUtf8* errs = NULL;
        if (SUCCEEDED(res->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errs), NULL)) && errs) {
            if (err && err_sz)
                snprintf(err, err_sz, "%.*s", (int)errs->GetStringLength(), errs->GetStringPointer());
            errs->Release();
        }
        res->Release();
        return -1;
    }

    IDxcBlob* obj = NULL;
    if (FAILED(res->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), NULL)) || !obj ||
        obj->GetBufferSize() == 0 || (obj->GetBufferSize() & 3u) != 0) {
        if (obj) obj->Release();
        res->Release();
        if (err && err_sz) snprintf(err, err_sz, "empty SPIR-V output");
        return -1;
    }

    size_t sz = obj->GetBufferSize();
    uint32_t* words = (uint32_t*)malloc(sz);
    if (!words) {
        obj->Release();
        res->Release();
        return -1;
    }
    memcpy(words, obj->GetBufferPointer(), sz);
    *out_words      = words;
    *out_word_count = (uint32_t)(sz / 4u);

    obj->Release();
    res->Release();
    return 0;
}
