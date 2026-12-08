import os

base_dir = os.path.dirname(os.path.abspath(__file__))

# 1. Patch ps3recomp/libs/codec/cellSail.c
sail_c = os.path.join(base_dir, '..', 'ps3recomp', 'libs', 'codec', 'cellSail.c')
with open(sail_c, 'r', encoding='utf-8') as f:
    c = f.read()

if 'krbw_sail_on_uri' not in c:
    anchor = 'static int s_initialized = 0;'
    decls = (
        'extern void krbw_sail_on_uri(const char* uri);\n'
        'extern void krbw_sail_start(void);\n'
        'extern void krbw_sail_stop(void);\n\n'
        + anchor
    )
    assert anchor in c, 'anchor not found in cellSail.c'
    c = c.replace(anchor, decls, 1)

    t_cd = 'snprintf(s_descs[i].uri, sizeof(s_descs[i].uri), "%s", uri_host);'
    assert t_cd in c, 'CreateDescriptor anchor not found'
    c = c.replace(t_cd, t_cd + '\n            krbw_sail_on_uri(uri_host);', 1)

    t_os = 'sail_call(_sp, SAIL_CALL_OPEN_STREAM, SAIL_ST_OPEN_TRANSITION, SAIL_ST_OPENED, 0);'
    assert t_os in c, 'OpenStream anchor not found'
    c = c.replace(t_os, t_os + '\n    krbw_sail_start();', 1)

    t_cs = 'sail_call(_sp, SAIL_CALL_CLOSE_STREAM, SAIL_ST_CLOSE_TRANSITION, SAIL_ST_CLOSED, 0);'
    assert t_cs in c, 'CloseStream anchor not found'
    c = c.replace(t_cs, 'krbw_sail_stop();\n    ' + t_cs, 1)

    t_st = 'sail_call(_sp, SAIL_CALL_STOP, SAIL_ST_STOP_TRANSITION, SAIL_ST_OPENED, 0);'
    assert t_st in c, 'Stop anchor not found'
    c = c.replace(t_st, 'krbw_sail_stop();\n    ' + t_st, 1)

if 'cellSailGraphicsAdapterFinalize' not in c:
    c += (
        '\ns32 cellSailGraphicsAdapterFinalize(u32 pSelf)\n'
        '{\n'
        '    (void)pSelf;\n'
        '    krbw_sail_stop();\n'
        '    return CELL_OK;\n'
        '}\n'
    )

with open(sail_c, 'w', encoding='utf-8', newline='') as f:
    f.write(c)
print('Patched cellSail.c successfully')

# 2. Patch recompiled/ppu_hle_nids.cpp
path = os.path.join(base_dir, '..', 'recompiled', 'ppu_hle_nids.cpp')
with open(path, 'r', encoding='utf-8') as f:
    c = f.read()

decl = """    void cellSailSoundAdapterGetFrame(void);
    void cellSailSoundAdapterGetFormat(void);
    void cellSailPlayerSetParameter(void);
    void cellSailGraphicsAdapterFinalize(void);
"""

reg = """    ps3_hle_register(0x7EB8D6B5u, "cellSailSoundAdapterGetFrame", (void*)cellSailSoundAdapterGetFrame);
    ps3_hle_register(0xF25F197Du, "cellSailSoundAdapterGetFormat", (void*)cellSailSoundAdapterGetFormat);
    ps3_hle_register(0x5F7C7A6Fu, "cellSailPlayerSetParameter", (void*)cellSailPlayerSetParameter);
    ps3_hle_register(0x76488BB1u, "cellSailGraphicsAdapterFinalize", (void*)cellSailGraphicsAdapterFinalize);
    ps3_hle_register(0x752F8585u, "cellSail_752F8585", (void*)cellSailPlayerSetParameter);
    ps3_hle_register(0x1C9D5E5Au, "cellSail_1C9D5E5A", (void*)cellSailPlayerSetParameter);
"""

if 'cellSailSoundAdapterGetFrame' not in c:
    target_decl = '    void cellSailMemAllocatorInitialize(void);'
    c = c.replace(target_decl, target_decl + '\n' + decl)
    target_reg = '    ps3_hle_register(0x346EBBA3u, "cellSailMemAllocatorInitialize", (void*)cellSailMemAllocatorInitialize);'
    c = c.replace(target_reg, target_reg + '\n' + reg)
    print('Added all cellSail NIDs to ppu_hle_nids.cpp')
elif 'cellSailGraphicsAdapterFinalize' not in c:
    c = c.replace(
        '    void cellSailPlayerSetParameter(void);',
        '    void cellSailPlayerSetParameter(void);\n    void cellSailGraphicsAdapterFinalize(void);',
        1
    )
    c = c.replace(
        '    ps3_hle_register(0x5F7C7A6Fu, "cellSailPlayerSetParameter", (void*)cellSailPlayerSetParameter);',
        '    ps3_hle_register(0x5F7C7A6Fu, "cellSailPlayerSetParameter", (void*)cellSailPlayerSetParameter);\n    ps3_hle_register(0x76488BB1u, "cellSailGraphicsAdapterFinalize", (void*)cellSailGraphicsAdapterFinalize);',
        1
    )
    print('Added cellSailGraphicsAdapterFinalize to ppu_hle_nids.cpp')
else:
    print('ppu_hle_nids.cpp already up to date')

with open(path, 'w', encoding='utf-8', newline='') as f:
    f.write(c)
