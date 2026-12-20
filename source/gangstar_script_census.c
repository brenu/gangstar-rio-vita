/* Diagnostic census of ScriptCommands::ObjectFindRandom::update.
 *
 * Route sampling (1 Dec 2026) put this script step at 5.9% of the main thread.
 * Each call walks every game object of a kind, asks each for its position and
 * compares the distance; it appears to return 0 when nothing is in range, so
 * the script polls it again next frame. This counts calls, empty results and
 * time per command instance, to confirm before changing anything. */
#if defined(__vita__) && !defined(GANGSTAR_RELEASE_BUILD)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <string.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
extern so_module so_mod;

#define RIO_FIND_SLOTS 8u
typedef struct { uintptr_t self; unsigned calls, empty, us, worst_us; } RioFindSlot;
typedef uint32_t (*FindUpdateFn)(uintptr_t, uint32_t);
static uintptr_t original_update;
static RioFindSlot slots[RIO_FIND_SLOTS];
static unsigned calls, empty, total_us, worst_us, other_calls;

static uint32_t h_find_update(uintptr_t self, uint32_t dt) {
    uint32_t begin = sceKernelGetProcessTimeLow();
    uint32_t result = ((FindUpdateFn)original_update)(self, dt);
    uint32_t us = sceKernelGetProcessTimeLow() - begin;
    ++calls; empty += result == 0; total_us += us; if (us > worst_us) worst_us = us;
    RioFindSlot *slot = NULL;
    for (unsigned i = 0; i < RIO_FIND_SLOTS && !slot; ++i)
        if (slots[i].self == self || !slots[i].self) slot = &slots[i];
    if (!slot) { ++other_calls; return result; }
    slot->self = self; ++slot->calls; slot->empty += result == 0; slot->us += us;
    if (us > slot->worst_us) slot->worst_us = us;
    return result;
}

void gangstar_script_census_report(void) {
    if (!original_update) return;
    l_info("RIO_FIND_RANDOM calls=%u empty=%u total_us=%u worst_us=%u instances_other_calls=%u",
        calls, empty, total_us, worst_us, other_calls);
    for (unsigned i = 0; i < RIO_FIND_SLOTS; ++i) {
        RioFindSlot *s = &slots[i];
        if (!s->self || !s->calls) continue;
        // Fields read by update(): radius at +20, alias filter at +24, object type at +28.
        float radius; memcpy(&radius, (const void *)(s->self + 20), 4);
        const char *alias = *(const char *const *)(s->self + 24);
        l_info("RIO_FIND_RANDOM_CMD self=0x%x calls=%u empty=%u us=%u worst_us=%u type=%u radius=%d alias=%s",
            (unsigned)s->self, s->calls, s->empty, s->us, s->worst_us, *(const unsigned *)(s->self + 28),
            (int)radius, alias ? "yes" : "no");
    }
    // Instances come and go with missions: start each interval with fresh slots.
    memset(slots, 0, sizeof(slots));
    calls = empty = total_us = worst_us = other_calls = 0;
}

/* Diagnostic: a streamed LOD mesh read a segment count of 0x01000000 and the
 * resize asked for 872 MB (19 Dec 2026 freeze). Catch an absurd resize before
 * it runs, with the calling thread's recent archive reads, then let it proceed
 * unchanged (this hook only reports). */
#define RIO_LOD_RESIZE_LIMIT 0x100000u   // 1M segments = 52 MB: never legitimate
typedef void (*FillInsertFn)(uintptr_t, uintptr_t, uint32_t, uintptr_t);
static uintptr_t original_fill_insert;
void gangstar_read_history_dump(const char *reason);
static void h_fill_insert(uintptr_t self, uintptr_t position, uint32_t count, uintptr_t value) {
    if (count > RIO_LOD_RESIZE_LIMIT) {
        uintptr_t caller = (uintptr_t)__builtin_return_address(0);
        sceClibPrintf("RIO_LOD_BAD_RESIZE count=%u size=%u caller=so+0x%x thread=0x%x\n", count,
            (unsigned)((*(uintptr_t *)(self + 4) - *(uintptr_t *)self) / 52), (unsigned)(caller - so_mod.load_addr),
            sceKernelGetThreadId());
        l_warn("RIO_LOD_BAD_RESIZE count=%u caller=so+0x%x thread=0x%x", count,
            (unsigned)(caller - so_mod.load_addr), sceKernelGetThreadId());
        gangstar_read_history_dump("lod_bad_resize");
    }
    ((FillInsertFn)original_fill_insert)(self, position, count, value);
}

// Trampoline for a prologue rio_startup_trampoline accepts; the second word may be a literal load.
static uintptr_t census_hook(const char *symbol, uint32_t first, uintptr_t replacement, const char *label) {
    uintptr_t address = so_symbol(&so_mod, symbol);
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    if (!address || (address & 3)) { l_warn("%s not installed: symbol missing", label); return 0; }
    memcpy(words, (void *)address, 8);
    if (words[0] != first) { l_warn("%s not installed: prologue 0x%08x", label, (unsigned)words[0]); return 0; }
    if ((words[1] & 0xffff0000) == 0xe59f0000) memcpy(&literals[1], (void *)(address + 12 + (words[1] & 0xfff)), 4);
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, address, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) {
        l_warn("%s not installed: prologue 0x%08x or no room", label, (unsigned)words[1]);
        return 0;
    }
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    hook_addr(address, replacement);
    kuKernelFlushCaches((void *)address, 8);
    l_info("%s installed", label);
    return target;
}

void gangstar_script_census_install(void) {
    // ObjectFindRandom: push {r4-r11,lr}; ldr r6,[pc,#imm]
    original_update = census_hook("_ZN14ScriptCommands16ObjectFindRandom6updateEi", 0xe92d4ff0,
        (uintptr_t)h_find_update, "RIO_FIND_RANDOM");
    // vector<SLodSegmentInfo>::_M_fill_insert: push {r4-r11,lr}; vpush {d8-d10}
    original_fill_insert = census_hook("_ZNSt6vectorIN6glitch5scene15SLodSegmentInfoENS0_4core10SAllocatorIS2_LNS0_6memory13E_MEMORY_HINTE0EEEE14_M_fill_insertEN9__gnu_cxx17__normal_iteratorIPS2_S8_EEjRKS2_",
        0xe92d4ff0, (uintptr_t)h_fill_insert, "RIO_LOD_RESIZE_GUARD");
}
#endif
