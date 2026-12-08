with open('ps3recomp/runtime/ppu/ppu_loader.cpp', 'rb') as fp:
    content = fp.read()

target = b'const uint32_t fn = ppu_prof_resolve_host(ra);\r\n    fprintf(stderr, "[null-read] guest read%d from 0x%08X (NULL+0x%X) by guest-fn=0x%08X%s" "\\n",\r\n            width * 8, a, a, fn, s_n == 16 ? "  [further NULL reads not reported]" : "");'

replacement = b'''const uint32_t fn = ppu_prof_resolve_host(ra);
    fprintf(stderr, "[null-read] guest read%d from 0x%08X (NULL+0x%X) by guest-fn=0x%08X%s" "\\n",
            width * 8, a, a, fn, s_n == 16 ? "  [further NULL reads not reported]" : "");
    if (fn == 0x0029F1F0 && g_active_ctx) {
        uint32_t q = (uint32_t)g_active_ctx->gpr[30];
        fprintf(stderr, "[QUEUE_DIAG] q=0x%08X map=0x%08X r_idx=%d w_idx=%d r3=0x%08X r4=0x%08X r5=0x%08X r31=0x%08X\\n",
                q, vm_read32(q+4), (int)vm_read32(q+0x14), (int)vm_read32(q+0x18),
                (uint32_t)g_active_ctx->gpr[3], (uint32_t)g_active_ctx->gpr[4],
                (uint32_t)g_active_ctx->gpr[5], (uint32_t)g_active_ctx->gpr[31]);
    }'''.replace(b'\n', b'\r\n')

if target in content:
    content = content.replace(target, replacement, 1)
    with open('ps3recomp/runtime/ppu/ppu_loader.cpp', 'wb') as fp:
        fp.write(content)
    print('Successfully patched ppu_loader.cpp')
else:
    print('Target not found')
