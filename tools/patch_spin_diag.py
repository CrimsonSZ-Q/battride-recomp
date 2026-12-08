with open('ps3recomp/runtime/ppu/ppu_loader.cpp', 'r', encoding='latin1') as fp:
    content = fp.read()

target = '''              fprintf(stderr, "[HOTREAD] GCM control spin: put=0x%08X get=0x%08X "
                      "ref=0x%08X (addr 0x%08X)\\n", pu, ge, rf, (uint32_t)a);'''

replacement = '''              fprintf(stderr, "[HOTREAD] GCM control spin: put=0x%08X get=0x%08X ref=0x%08X (addr 0x%08X) lr=0x%08X r3=0x%llX r4=0x%llX r5=0x%llX r9=0x%llX r10=0x%llX r31=0x%llX\\n",
                      pu, ge, rf, (uint32_t)a,
                      g_active_ctx ? (uint32_t)g_active_ctx->lr : 0,
                      g_active_ctx ? g_active_ctx->gpr[3] : 0,
                      g_active_ctx ? g_active_ctx->gpr[4] : 0,
                      g_active_ctx ? g_active_ctx->gpr[5] : 0,
                      g_active_ctx ? g_active_ctx->gpr[9] : 0,
                      g_active_ctx ? g_active_ctx->gpr[10] : 0,
                      g_active_ctx ? g_active_ctx->gpr[31] : 0);'''

assert target in content, 'Target not found'
content = content.replace(target, replacement, 1)
content = content.replace('if (++n==200000)', 'if (++n==5000)')

with open('ps3recomp/runtime/ppu/ppu_loader.cpp', 'w', encoding='latin1') as fp:
    fp.write(content)

print('Successfully updated ppu_loader.cpp')
