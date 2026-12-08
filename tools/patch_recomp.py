import os
import sys

def apply_patches():
    recomp_file = 'recompiled/ppu_recomp_005.cpp'
    if not os.path.exists(recomp_file):
        print(f"File {recomp_file} not found!")
        return False

    with open(recomp_file, 'r', encoding='latin1') as fp:
        content = fp.read()

    # Fix func_0029F1F0: Prevent infinite busy-loop when queue is empty or w_idx <= r_idx
    target = 'void func_0029F1F0(ppu_context* ctx) {\n'
    crlf = False
    if target not in content:
        target = 'void func_0029F1F0(ppu_context* ctx) {\r\n'
        crlf = True
        if target not in content:
            print("Target signature for func_0029F1F0 not found!")
            return False

    replacement_code = """void func_0029F1F0(ppu_context* ctx) {
    /* [PATCH] KRBW TaskManager empty queue early exit:
     * When task queue (this + 0x98) is empty or w_idx <= r_idx, return 0 remaining tasks immediately.
     * Prevents runaway r_idx increments and caller busy-wait hang.
     */
    if (ctx->gpr[3] != 0) {
        uint32_t _q = (uint32_t)ctx->gpr[3] + 0x98;
        int32_t _r_idx = (int32_t)vm_read32(_q + 0x14);
        int32_t _w_idx = (int32_t)vm_read32(_q + 0x18);
        if (_w_idx <= _r_idx) {
            vm_write32(_q + 0x14, 0);
            vm_write32(_q + 0x18, 0);
            ctx->gpr[3] = 0;
            return;
        }
    } else {
        ctx->gpr[3] = 0;
        return;
    }
"""
    if crlf:
        replacement_code = replacement_code.replace('\n', '\r\n')

    if '[PATCH] KRBW TaskManager empty queue early exit' not in content:
        content = content.replace(target, replacement_code, 1)
        with open(recomp_file, 'w', encoding='latin1') as fp:
            fp.write(content)
        print("Successfully patched func_0029F1F0 in recompiled/ppu_recomp_005.cpp")
    else:
        print("Patch already applied to func_0029F1F0.")

    # Fix func_003AE4B4: Signal EOF to cMovieScene when PAMF is not running
    recomp_file_10 = 'recompiled/ppu_recomp_010.cpp'
    if not os.path.exists(recomp_file_10):
        print(f"File {recomp_file_10} not found!")
        return False

    with open(recomp_file_10, 'r', encoding='latin1') as fp:
        c10 = fp.read()

    target10 = 'void func_003AE4B4(ppu_context* ctx) {\n'
    crlf10 = False
    if target10 not in c10:
        target10 = 'void func_003AE4B4(ppu_context* ctx) {\r\n'
        crlf10 = True
        if target10 not in c10:
            print("Target signature for func_003AE4B4 not found!")
            return False

    replacement_code10 = """extern "C" int krbw_sail_movie_poll(void);
void func_003AE4B4(ppu_context* ctx) {
    /* [PATCH] KRBW Movie playback poll hook:
     * Polls native FFmpeg PAMF playback (sail_video.cpp). Returns 0 while
     * the cutscene is playing, and -2 (EOF) when the movie finishes or the
     * user skips it so cMovieScene transitions cleanly to Title / Main Menu.
     */
    int _mp = krbw_sail_movie_poll();
    if (_mp != 0) {
        ctx->gpr[3] = (int64_t)(int32_t)(_mp);
        return;
    }
"""
    if crlf10:
        replacement_code10 = replacement_code10.replace('\n', '\r\n')

    if 'krbw_sail_movie_poll' in c10:
        print("Patch already applied to func_003AE4B4.")
        return True

    old_hook = """    /* [PATCH] KRBW Movie playback EOF hook:
     * While PAMF video decoding is stubbed, signal EOF (-2) after a brief
     * warmup so cMovieScene transitions to Title / Main Menu instead of
     * waiting indefinitely on a black screen.
     */
    static int s_movie_checks = 0;
    if (++s_movie_checks > 10) {
        printf("[movie] func_003AE4B4: signaling movie EOF (-2), transitioning from cMovieScene\\n");
        ctx->gpr[3] = (int64_t)(int32_t)(-2);
        return;
    }
"""
    if crlf10:
        old_hook = old_hook.replace('\n', '\r\n')

    if old_hook in c10:
        new_body = replacement_code10.split('{', 1)[1].lstrip('\r\n')
        c10 = c10.replace(old_hook, new_body, 1)
    else:
        c10 = c10.replace(target10, replacement_code10, 1)
    with open(recomp_file_10, 'w', encoding='latin1') as fp:
        fp.write(c10)

    print("Successfully patched func_003AE4B4 in recompiled/ppu_recomp_010.cpp")
    return True

if __name__ == '__main__':
    if apply_patches():
        sys.exit(0)
    else:
        sys.exit(1)
