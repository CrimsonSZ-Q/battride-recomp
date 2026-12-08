/*
 * HLSL -> SPIR-V runtime compiler using Microsoft DirectX Shader Compiler
 * (dxcompiler.dll loaded dynamically at runtime).
 */
#ifndef KRBW_DXC_SPIRV_H
#define KRBW_DXC_SPIRV_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if dxcompiler.dll with SPIR-V codegen is available, 0 otherwise. */
int dxc_spirv_available(void);

/* Compile HLSL source to Vulkan 1.0 SPIR-V words.
 *   is_vs: 1 = vertex shader (vs_6_0, invert-Y, s-shift 64), 0 = pixel shader (ps_6_0, s-shift 48)
 *   Caller frees *out_words with free(). Returns 0 on success, -1 on error. */
int dxc_hlsl_to_spirv(const char* hlsl, int is_vs,
                      uint32_t** out_words, uint32_t* out_word_count,
                      char* err, size_t err_sz);

#ifdef __cplusplus
}
#endif
#endif /* KRBW_DXC_SPIRV_H */
