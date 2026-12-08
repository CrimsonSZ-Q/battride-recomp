import os

# 1. Patch cellSaveData.h
hpath = 'ps3recomp/libs/system/cellSaveData.h'
hcontent = open(hpath, 'r', encoding='utf-8').read()
h_target = '''s32 cellSaveDataListAutoLoad(u32 version, u32 errDialog,
                            CellSaveDataSetList* setList, CellSaveDataSetBuf* setBuf,
                            CellSaveDataFixedCallback funcFixed,
                            CellSaveDataStatCallback funcStat,
                            CellSaveDataFileCallback funcFile,
                            u32 container, void* userdata);'''
h_repl = h_target + '''\n\ns32 cellSaveDataListAutoSave(u32 version, u32 errDialog,
                            CellSaveDataSetList* setList, CellSaveDataSetBuf* setBuf,
                            CellSaveDataFixedCallback funcFixed,
                            CellSaveDataStatCallback funcStat,
                            CellSaveDataFileCallback funcFile,
                            u32 container, void* userdata);
void ps3_savedata_list_auto_save(struct ppu_context* ctx);'''

if 'cellSaveDataListAutoSave' not in hcontent:
    assert h_target in hcontent, 'h_target not found in cellSaveData.h'
    hcontent = hcontent.replace(h_target, h_repl, 1)
    open(hpath, 'w', encoding='utf-8', newline='').write(hcontent)
    print('Patched cellSaveData.h')
else:
    print('cellSaveData.h already patched')

# 2. Patch cellSaveData.c
cpath = 'ps3recomp/libs/system/cellSaveData.c'
ccontent = open(cpath, 'r', encoding='utf-8').read()
c_target = '''    printf("[cellSaveData] ListAutoLoad(version=%u)\\n", version);
    return savedata_fixed(0, setList, setBuf, funcFixed, funcStat, funcFile, userdata);
}'''
c_repl = c_target + '''\n\ns32 cellSaveDataListAutoSave(u32 version, u32 errDialog,
                            CellSaveDataSetList* setList, CellSaveDataSetBuf* setBuf,
                            CellSaveDataFixedCallback funcFixed,
                            CellSaveDataStatCallback funcStat,
                            CellSaveDataFileCallback funcFile,
                            u32 container, void* userdata)
{
    (void)container;
    if (errDialog > 2) return CELL_SAVEDATA_ERROR_PARAM;
    printf("[cellSaveData] ListAutoSave(version=%u)\\n", version);
    return savedata_fixed(1, setList, setBuf, funcFixed, funcStat, funcFile, userdata);
}'''

if 's32 cellSaveDataListAutoSave' not in ccontent:
    assert c_target in ccontent, 'c_target not found in cellSaveData.c'
    ccontent = ccontent.replace(c_target, c_repl, 1)

c_target2 = 'void ps3_savedata_list_auto_load(ppu_context* ctx)\n{'
c_repl2 = '''void ps3_savedata_list_auto_save(ppu_context* ctx)
{
    ctx->gpr[3] = (uint64_t)(int64_t)cellSaveDataListAutoSave(
        (u32)ctx->gpr[3], (u32)ctx->gpr[4],
        (CellSaveDataSetList*)(uintptr_t)(u32)ctx->gpr[5],
        (CellSaveDataSetBuf*)(uintptr_t)(u32)ctx->gpr[6],
        (CellSaveDataFixedCallback)(uintptr_t)(u32)ctx->gpr[7],
        (CellSaveDataStatCallback)(uintptr_t)(u32)ctx->gpr[8],
        (CellSaveDataFileCallback)(uintptr_t)(u32)ctx->gpr[9],
        (u32)ctx->gpr[10], (void*)(uintptr_t)savedata_arg9(ctx));
}

void ps3_savedata_list_auto_load(ppu_context* ctx)
{'''

if 'ps3_savedata_list_auto_save' not in ccontent:
    assert c_target2 in ccontent, 'c_target2 not found in cellSaveData.c'
    ccontent = ccontent.replace(c_target2, c_repl2, 1)

open(cpath, 'w', encoding='utf-8', newline='').write(ccontent)
print('Patched cellSaveData.c')
