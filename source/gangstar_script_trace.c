/* Diagnostic (non-release builds, and the stall timing build): which script commands cost main-thread
 * time. Script::update runs the active command's update and, when it finishes,
 * Script::nextCommand starts the next one, possibly several per call. The time
 * between those points is charged to the command running at that moment,
 * named by its vtable (an offset in libgl2jni.so; symbolize _ZTV + 8).
 * Behaviour is unchanged: both hooks call the original functions. */
#if !defined(GANGSTAR_RELEASE_BUILD) || (defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5)
#include "gangstar_startup_trampoline.h"
#include "gangstar_wait_perf.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
extern so_module so_mod;

typedef uint32_t (*Fn2)(uint32_t, uint32_t);
static uintptr_t update_original, next_original;
static unsigned frame_id;

// Per-command totals for the report window, keyed by vtable.
#define CMD_SLOTS 128u
static struct { uint32_t vtable, calls; uint64_t us, max; } commands[CMD_SLOTS];
static uint64_t window_us, window_max_update;
static unsigned window_updates, window_slow, logged;

static void charge(uint32_t vtable, uint64_t us) {
    if (!vtable || !us) return;
    uint32_t slot = (vtable >> 2) * 2654435761u >> 25;
    for (unsigned probe = 0; probe < CMD_SLOTS; ++probe, slot = (slot + 1) & (CMD_SLOTS - 1)) {
        if (commands[slot].vtable && commands[slot].vtable != vtable) continue;
        commands[slot].vtable = vtable; commands[slot].calls++; commands[slot].us += us;
        if (us > commands[slot].max) commands[slot].max = us;
        return;
    }
}

// The command at the script's current index: [+4] count, [+8] index, [+20] array.
static uint32_t current_vtable(uint32_t script) {
    const int32_t *s = (const int32_t *)script;
    int32_t count = s[1], index = s[2];
    if (index < 0 || index >= count || !s[5]) return 0;
    uint32_t command = ((const uint32_t *)(uintptr_t)s[5])[index];
    return command ? *(const uint32_t *)(uintptr_t)command : 0;
}
static inline uint32_t offset_of(uint32_t vtable) { return vtable ? vtable - (uint32_t)so_mod.load_addr : 0; }

#define DEPTH 4u
#define SEGMENTS 12u
static struct Active {
    uint32_t script, vtable;
    uint64_t began, last;
    unsigned segments, steps;
    struct { uint32_t vtable; uint32_t us; } segment[SEGMENTS];
} active[DEPTH];
static unsigned depth;

static void close_segment(struct Active *a, uint64_t now) {
    uint64_t us = now - a->last;
    charge(a->vtable, us);
    if (a->segments < SEGMENTS && us >= 200) {
        a->segment[a->segments].vtable = a->vtable;
        a->segment[a->segments].us = (uint32_t)us;
        a->segments++;
    }
    a->last = now;
}

static uint32_t h_next(uint32_t script, uint32_t a1) {
    struct Active *a = depth && depth <= DEPTH && active[depth - 1].script == script ? &active[depth - 1] : NULL;
    if (a) close_segment(a, sceKernelGetProcessTimeWide());
    uint32_t result = ((Fn2)next_original)(script, a1);
    if (a) {
        // The new command's start runs inside nextCommand: charge it to that command.
        a->vtable = current_vtable(script);
        close_segment(a, sceKernelGetProcessTimeWide());
        a->steps++;
    }
    return result;
}

static uint32_t h_update(uint32_t script, uint32_t dt) {
    if (!gangstar_wait_is_main()) return ((Fn2)update_original)(script, dt);
    unsigned level = depth++;
    struct Active *a = level < DEPTH ? &active[level] : NULL;
    uint64_t began = sceKernelGetProcessTimeWide();
    if (a) { memset(a, 0, sizeof(*a)); a->script = script; a->vtable = current_vtable(script); a->began = a->last = began; }
    uint32_t result = ((Fn2)update_original)(script, dt);
    uint64_t now = sceKernelGetProcessTimeWide(), total = now - began;
    if (a) close_segment(a, now);
    --depth;
    if (level) return result;          // nested runs are part of the outer call
    window_us += total; window_updates++;
    if (total > window_max_update) window_max_update = total;
    if (total >= 3000) {
        window_slow++;
        if (a && logged < 200) {
            char line[256]; int n = 0;
            for (unsigned i = 0; i < a->segments && n < (int)sizeof(line) - 24; ++i)
                n += snprintf(line + n, sizeof(line) - (size_t)n, " %x:%u", (unsigned)offset_of(a->segment[i].vtable), (unsigned)a->segment[i].us);
            ++logged;
            l_warn("RIO_SCRIPT_SLOW frame=%u script=%x us=%llu steps=%u now=%x%s", frame_id, (unsigned)script,
                (unsigned long long)total, a->steps, (unsigned)offset_of(current_vtable(script)), n ? line : "");
        }
    }
    return result;
}

static uintptr_t trampoline(uintptr_t address) {
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    if (!rio_startup_trampoline(code, address, words, literals)) return 0;
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) return 0;
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    return target;
}

void gangstar_script_trace_install(void) {
    static const uint32_t update_head[2] = {0xe92d41f0, 0xe1a04000}, next_head[2] = {0xe92d4010, 0xe9900006};
    uintptr_t update = so_symbol(&so_mod, "_ZN6Script6updateEi"), next = so_symbol(&so_mod, "_ZN6Script11nextCommandEv");
    if (!update || !next || memcmp((void *)update, update_head, 8) || memcmp((void *)next, next_head, 8)) {
        l_warn("RIO_SCRIPT trace not installed: unexpected code"); return;
    }
    uintptr_t u = trampoline(update), x = trampoline(next);
    if (!u || !x) { l_warn("RIO_SCRIPT trace not installed: no trampoline"); return; }
    update_original = u; next_original = x;
    hook_addr(next, (uintptr_t)h_next);
    hook_addr(update, (uintptr_t)h_update);
    l_info("RIO_SCRIPT trace installed");
}

void gangstar_script_trace_frame(unsigned frame) { frame_id = frame; }

void gangstar_script_trace_report(unsigned frames) {
    if (!window_updates) return;
#ifdef GANGSTAR_SCRIPT_PACING
    extern unsigned gangstar_script_pace_deferred;
    unsigned held = gangstar_script_pace_deferred; gangstar_script_pace_deferred = 0;
#else
    unsigned held = 0;
#endif
    l_info("RIO_SCRIPT frames=%u updates=%u us=%llu per_frame_us=%llu max_update_us=%llu slow=%u held=%u", frames, window_updates,
        (unsigned long long)window_us, (unsigned long long)(frames ? window_us / frames : 0),
        (unsigned long long)window_max_update, window_slow, held);
    for (unsigned rank = 0; rank < 8; ++rank) {
        unsigned best = CMD_SLOTS;
        for (unsigned i = 0; i < CMD_SLOTS; ++i)
            if (commands[i].vtable && commands[i].us && (best == CMD_SLOTS || commands[i].us > commands[best].us)) best = i;
        if (best == CMD_SLOTS) break;
        l_info("RIO_SCRIPT_CMD vt=%x calls=%u us=%llu max_us=%llu", (unsigned)offset_of(commands[best].vtable), commands[best].calls,
            (unsigned long long)commands[best].us, (unsigned long long)commands[best].max);
        commands[best].us = 0;
    }
    memset(commands, 0, sizeof(commands));
    window_us = window_max_update = 0; window_updates = window_slow = 0;
}
#endif
