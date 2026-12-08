import os

path = 'battride-recomp/ps3recomp/runtime/syscalls/sys_ppu_thread.c'
content = open(path, 'r', encoding='utf-8').read()
func = '''
void sys_ppu_thread_dump_active(void)
{
    printf("[THREAD_DUMP] Active PPU threads:\\n");
    for (int ti = 0; ti < PPU_THREAD_MAX; ti++) {
        if (g_ppu_threads[ti].state == PPU_THREAD_STATE_RUNNING) {
            printf("  slot=%d name='%s' entry=0x%llX prof_pc=0x%X lr=0x%llX sp=0x%llX\\n",
                   ti, g_ppu_threads[ti].name,
                   (unsigned long long)g_ppu_threads[ti].entry_addr,
                   g_ppu_threads[ti].prof_pc,
                   (unsigned long long)g_ppu_threads[ti].ctx.lr,
                   (unsigned long long)g_ppu_threads[ti].ctx.gpr[1]);
        }
    }
}
'''
if 'sys_ppu_thread_dump_active' not in content:
    open(path, 'w', encoding='utf-8').write(content + func)
    print('Appended')
else:
    print('Already present')
