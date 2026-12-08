import os
import sys

base_dir = os.path.dirname(os.path.abspath(__file__))
recomp_dir = os.path.join(base_dir, "..", "ps3recomp")

# 1. Patch sys_event.h
h_path = os.path.join(recomp_dir, "runtime", "syscalls", "sys_event.h")
with open(h_path, "r", encoding="utf-8") as f:
    h_content = f.read()

if "sys_event_find_surmixer_queue" not in h_content:
    target = "uint32_t sys_event_find_queue_by_key(uint64_t key);"
    replacement = target + "\nuint32_t sys_event_find_surmixer_queue(uint64_t* out_key);"
    h_content = h_content.replace(target, replacement)
    with open(h_path, "w", encoding="utf-8", newline="") as f:
        f.write(h_content)
    print("Patched sys_event.h")
else:
    print("sys_event.h already patched")

# 2. Patch sys_event.c
c_path = os.path.join(recomp_dir, "runtime", "syscalls", "sys_event.c")
with open(c_path, "r", encoding="utf-8") as f:
    c_content = f.read()

if "sys_event_find_surmixer_queue" not in c_content:
    target = "uint32_t sys_event_find_queue_by_key(uint64_t key)\n{"
    func_code = """uint32_t sys_event_find_surmixer_queue(uint64_t* out_key)
{
    evt_table_lock();
    for (int i = 0; i < SYS_EVENT_QUEUE_MAX; i++) {
        if (g_sys_event_queues[i].active) {
            uint64_t k = g_sys_event_queues[i].key;
            if ((k >> 32) == 0x8000CAFEu) {
                if (out_key) *out_key = k;
                evt_table_unlock();
                return (uint32_t)(i + 1);
            }
        }
    }
    evt_table_unlock();
    return 0;
}

uint32_t sys_event_find_queue_by_key(uint64_t key)
{"""
    c_content = c_content.replace(target, func_code)
    with open(c_path, "w", encoding="utf-8", newline="") as f:
        f.write(c_content)
    print("Patched sys_event.c")
else:
    print("sys_event.c already patched")

# 3. Patch cellAudio.c
audio_path = os.path.join(recomp_dir, "libs", "audio", "cellAudio.c")
with open(audio_path, "r", encoding="utf-8") as f:
    a_content = f.read()

old_notify = """static void audio_notify_event_queues(void)
{
    /* Push the audio-period event (data1 = CELL_AUDIO_EVENT_MIX = 0) to each
     * registered notify queue, so the game's audio loop (blocked on
     * sys_event_queue_receive) wakes once per block and writes the next one.
     * Resolve the queue by its ipc_key (set via cellAudioSetNotifyEventQueue). */
    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) continue;
        uint32_t qid = sys_event_find_queue_by_key(s_notify_queues[i].key);
        if (qid)
            sys_event_queue_push_by_id(qid, s_notify_queues[i].key,
                                       0 /*CELL_AUDIO_EVENT_MIX*/, 0, 0);
    }
}"""

new_notify = """static void audio_notify_event_queues(void)
{
    extern uint32_t sys_event_find_surmixer_queue(uint64_t* out_key);
    int notified = 0;
    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) continue;
        uint64_t k = s_notify_queues[i].key;
        uint32_t qid = sys_event_find_queue_by_key(k);
        if (!qid && k == 0) {
            qid = sys_event_find_surmixer_queue(&k);
        }
        if (qid) {
            sys_event_queue_push_by_id(qid, k, 0 /*CELL_AUDIO_EVENT_MIX*/, 0, 0);
            notified = 1;
        }
    }
    if (!notified) {
        uint64_t k = 0;
        uint32_t qid = sys_event_find_surmixer_queue(&k);
        if (qid) {
            sys_event_queue_push_by_id(qid, k, 0, 0, 0);
        }
    }
}"""

if "sys_event_find_surmixer_queue" not in a_content:
    if old_notify in a_content:
        a_content = a_content.replace(old_notify, new_notify)
        print("Patched cellAudio.c notify")
    else:
        print("Warning: old_notify not matched in cellAudio.c")

# Note: read_idx_addr on PS3 is strictly a 64-bit big-endian uint64_t (0..nBlock-1).
# Do NOT overwrite the high 32 bits with vm_write32.

with open(audio_path, "w", encoding="utf-8", newline="") as f:
    f.write(a_content)

# 4. Patch rsx_d3d12_backend.c
d3d_path = os.path.join(recomp_dir, "libs", "video", "rsx_d3d12_backend.c")
with open(d3d_path, "r", encoding="utf-8") as f:
    d_content = f.read()

old_accum = 'accum = e ? atoi(e) : 0;'
new_accum = 'accum = e ? atoi(e) : 1;'
if old_accum in d_content:
    d_content = d_content.replace(old_accum, new_accum)
    print("Patched accum default to 1 in rsx_d3d12_backend.c")

old_comp = """    int i;
    if (want == 2u) {
        if (s_last_drawn_off != 0) {
            i = s_last_drawn_slot; want = s_last_drawn_off;
        } else if (s_last_offscreen_slot >= 0) {
            i = s_last_offscreen_slot; want = s_last_offscreen_off;
        } else {
            return; /* no draws targeted any surface */
        }
    }"""

new_comp = """    int i;
    if (want == 2u) {
        int drew_onscreen = 0;
        for (u32 d = 0; d < s_d3d.draw_count && d < MAX_DRAWS; d++) {
            if (!s_d3d.draws[d].is_clear && s_d3d.draws[d].rt_off == 0) {
                drew_onscreen = 1;
                break;
            }
        }
        if (drew_onscreen || s_d3d.draw_count == 0) return; /* Backbuffer already has real content or empty frame! */

        if (s_last_drawn_off != 0) {
            i = s_last_drawn_slot; want = s_last_drawn_off;
        } else if (s_last_offscreen_slot >= 0) {
            i = s_last_offscreen_slot; want = s_last_offscreen_off;
        } else {
            return; /* no draws targeted any surface */
        }
    }"""

if "drew_onscreen" not in d_content:
    if old_comp in d_content:
        d_content = d_content.replace(old_comp, new_comp)
        print("Patched composite_present in rsx_d3d12_backend.c")
    else:
        print("Warning: old_comp not found in rsx_d3d12_backend.c")
elif "s_d3d.draw_count == 0" not in d_content:
    d_content = d_content.replace("if (drew_onscreen) return;", "if (drew_onscreen || s_d3d.draw_count == 0) return;")
    print("Updated composite_present in rsx_d3d12_backend.c to gate on draw_count == 0")

target_tex = """            /* Display-sized sampler source -> the rendered frame. */
            if (dr->tex[_u].set && s_screen_copy &&
                dr->tex[_u].w == s_d3d.width && dr->tex[_u].h == s_d3d.height) {
                static int en = -1;
                if (en < 0) { const char* e = getenv("SCREEN_AS_TEX"); en = e ? atoi(e) : 1; }"""

repl_tex = """            /* Prioritize offscreen RT: if this texture is an actual render target, sample it directly */
            if (dr->tex[_u].set) {
                int rt = off_rt_find(dr->tex[_u].raw);
                if (rt >= 0) {
                    dr->tex_rt[_u] = rt;
                    srv_write(wslot, s_d3d.off_rt[rt].res, (DXGI_FORMAT)s_d3d.off_rt[rt].dxgi,
                              D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING);
                    continue;
                }
            }
            /* Display-sized sampler source -> the rendered frame. */
            if (dr->tex[_u].set && s_screen_copy &&
                dr->tex[_u].w == s_d3d.width && dr->tex[_u].h == s_d3d.height) {
                static int en = -1;
                if (en < 0) { const char* e = getenv("SCREEN_AS_TEX"); en = e ? atoi(e) : 0; }"""

if target_tex in d_content:
    d_content = d_content.replace(target_tex, repl_tex)
    print("Patched off_rt prioritization in rsx_d3d12_backend.c")

with open(d3d_path, "w", encoding="utf-8", newline="") as f:
    f.write(d_content)

# 5. Patch sys_cond.c
cond_path = os.path.join(recomp_dir, "runtime", "syscalls", "sys_cond.c")
with open(cond_path, "r", encoding="utf-8") as f:
    c_content = f.read()

target1 = """#ifdef _WIN32
    const char* spurious = getenv("PS3_COND_SPURIOUS_MS");
    long probe_ms = spurious ? atol(spurious) : 0;
    if (probe_ms > 0 && !timeout) timeout = (uint64_t)probe_ms * 1000;
#endif"""

repl1 = """#ifdef _WIN32
    const char* spurious = getenv("PS3_COND_SPURIOUS_MS");
    long probe_ms = spurious ? atol(spurious) : 20;
    int is_spurious = 0;
    if (probe_ms > 0 && !timeout) {
        timeout = (uint64_t)probe_ms * 1000;
        is_spurious = 1;
    }
#endif"""

target2 = """    cond_unlock(c);
    for (int i = 0; i < depth; ++i) guest_lock(m);
    m->owner_tid = ctx->thread_id;
    m->lock_count = depth;
    return result;"""

repl2 = """    cond_unlock(c);
    for (int i = 0; i < depth; ++i) guest_lock(m);
    m->owner_tid = ctx->thread_id;
    m->lock_count = depth;
#ifdef _WIN32
    if (is_spurious && result == (int32_t)CELL_ETIMEDOUT) {
        result = CELL_OK;
    }
#endif
    return result;"""

if target1 in c_content:
    c_content = c_content.replace(target1, repl1)
    print("Patched sys_cond.c target1")

if target2 in c_content:
    c_content = c_content.replace(target2, repl2)
    print("Patched sys_cond.c target2")

with open(cond_path, "w", encoding="utf-8", newline="") as f:
    f.write(c_content)

print("All patches completed.")
