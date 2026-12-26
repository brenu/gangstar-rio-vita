/* Splits the per-bone loops of character animation across cores:
 *  - CSceneNodeAnimatorBlender::applyAnimationValues (0x7e00ac): blend the keys
 *    already read by every animation playing, and store the result in the bone;
 *  - CSceneNodeAnimatorSet::applyAnimationValuesEx (0x7fc778): one animation
 *    playing, read its keys and store the result in the bone (three loops).
 *
 * Each channel is still computed by the engine's own functions. Everything
 * those can reach was followed in the disassembly: no locks, allocation or
 * buffer mapping, only math, reads of the clip, and writes to the bone, to the
 * channel's own key hint and to a small "same time as last channel" cache,
 * which each piece gets a copy of. Anything not recognised is left to the
 * engine's loop. */
#if defined(GANGSTAR_POSE_SPLIT) && defined(__vita__)
#include "gangstar_fork.h"
#include "gangstar_pose_split.h"
#include "gangstar_redirect.h"
#include "utils/logger.h"
#include <string.h>

#define SET_POSITION 0x698834u
#define SET_ROTATION 0x6987fcu
#define SET_SCALE    0x6987ccu
#define MAX_ITEMS 256u
#define MIN_ITEMS 16u
#define PIECES 6u

// Every channel type that moves, turns or scales a bone, by its
// applyKeyBasedValue() (slot 52), which is different in each.
static const uint32_t bone_channels[] = {
    0x7ed7c4, 0x7edbc8, 0x7edff0, 0x7ee408, 0x7ee80c, 0x7eeb8c, 0x7eef24, 0x7ef328,
    0x7ef74c, 0x7efb20, 0x7efeac, 0x7f0220, 0x7f05d4, 0x7f09d8, 0x7f0e00, 0x7f1218,
    0x7f161c, 0x7f199c, 0x7f1d34, 0x7f2138, 0x7f255c, 0x7f2930, 0x7f2cbc, 0x7f3030,
    0x7f33e0, 0x7f3838, 0x7f3bf0, 0x7f3f70, 0x7f4344, 0x7f4758,
};
enum { BLEND, TIMED, BETWEEN_KEYS, ON_KEY, LOOPS };
static const struct { uint32_t entry, branch, body, exit; } loops[LOOPS] = {
    [BLEND]        = {0x7e02a8, 0xea000004, 0x7e02c0, 0x7e0424},
    [TIMED]        = {0x7fc8b4, 0xea000002, 0x7fc8c4, 0x7fc9a8},
    [BETWEEN_KEYS] = {0x7fcb0c, 0xea000018, 0x7fcb74, 0x7fc9a8},
    [ON_KEY]       = {0x7fcd14, 0xea000004, 0x7fcd2c, 0x7fc9a8},
};
typedef struct { uintptr_t track, data, cache; } Accessor;
typedef void (*ApplyBlended)(uintptr_t channel, uintptr_t values, uintptr_t weights, uint32_t count, uintptr_t bone, uintptr_t info);
typedef void (*ApplyTimed)(uintptr_t channel, const Accessor *, uint32_t time, uintptr_t bone, uintptr_t info, uintptr_t hint, uint32_t interpolate);
typedef void (*ApplyBetween)(uintptr_t channel, const Accessor *, uint32_t key, uint32_t next, uint32_t fraction, uintptr_t bone, uintptr_t info);
typedef void (*ApplyOnKey)(uintptr_t channel, const Accessor *, uint32_t key, uintptr_t bone, uintptr_t info);
typedef void (*ApplyConstant)(uintptr_t channel, uintptr_t value, uintptr_t bone, uintptr_t info);
typedef uintptr_t (*Get0)(uintptr_t self);
typedef uintptr_t (*Get1)(uintptr_t self, uint32_t index);

static RioPoseItem items[MAX_ITEMS];
static unsigned item_count, kind, runs[LOOPS], channels, small, small_channels, unknown;
static uint32_t fpscr;
static uintptr_t weights, clip; static uint32_t weight_count;          // BLEND; clip data for the others
static uint32_t time_now, interpolate, key, fraction, time_cache[4];

static inline uint32_t w(uintptr_t address) { return *(const uint32_t *)address; }

static int is_bone_channel(uint32_t function) {
    static uint32_t known[4];   // the few types a skeleton uses
    const uint32_t offset = function - so_mod.text_base;
    for (unsigned i = 0; i < 4; ++i) if (known[i] == offset && offset) return 1;
    for (unsigned i = 0; i < sizeof(bone_channels) / sizeof(bone_channels[0]); ++i) if (bone_channels[i] == offset) {
        static unsigned next; known[next++ & 3] = offset; return 1; }
    return 0;
}
static int is_plain_bone(uintptr_t target) {
    static uint32_t plain; const uint32_t table = w(target);
    if (table == plain) return 1;
    if (w(table + 168) != so_mod.text_base + SET_POSITION || w(table + 160) != so_mod.text_base + SET_ROTATION ||
        w(table + 152) != so_mod.text_base + SET_SCALE) return 0;
    plain = table; return 1;
}

static inline uintptr_t slot(uintptr_t object, uint32_t offset) { return w(w(object) + offset); }

static void run_item(const RioPoseItem *it, uint32_t *cache) {
    if (kind == BLEND) { ((ApplyBlended)slot(it->channel, 32))(it->channel, it->source, weights, weight_count, it->target, it->info); return; }
    if (it->constant) { ((ApplyConstant)slot(it->channel, 76))(it->channel, it->source, it->target, it->info); return; }
    const Accessor a = {it->source, clip, (uintptr_t)cache};
    if (kind == TIMED) ((ApplyTimed)slot(it->channel, 72))(it->channel, &a, time_now, it->target, it->info, it->hint, interpolate);
    else if (kind == BETWEEN_KEYS) ((ApplyBetween)slot(it->channel, 52))(it->channel, &a, key, key + 1, fraction, it->target, it->info);
    else ((ApplyOnKey)slot(it->channel, 56))(it->channel, &a, key, it->target, it->info);
}
static void run_piece(const void *first, unsigned piece) {
    uint32_t saved; __asm__ volatile("vmrs %0, fpscr" : "=r"(saved));
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr));   // round exactly like the game thread
    uint32_t cache[4]; memcpy(cache, time_cache, sizeof(cache));
    for (unsigned i = *(const unsigned *)first; i < item_count; ++i) if (items[i].piece == piece) run_item(&items[i], cache);
    __asm__ volatile("vmsr fpscr, %0" : : "r"(saved));
}
static void run_all(void) {
    // The engine finds the key once, from the first timed channel, and the rest
    // reuse it: do the same before handing out copies of that cache.
    unsigned first = 0;
    if (kind == TIMED) while (first < item_count) { const RioPoseItem *it = &items[first++]; run_item(it, time_cache); if (!it->constant) break; }
    gangstar_fork_run(run_piece, &first, PIECES);
}

#ifdef GANGSTAR_POSE_SPLIT_VERIFY
#define BONE_FIRST 148u
#define BONE_WORDS 11u   // position, rotation, scale; then the change flags at 248
typedef struct { uint32_t bone[BONE_WORDS], flags, hint; } Snapshot;
static Snapshot before[MAX_ITEMS], mine[MAX_ITEMS], engine[MAX_ITEMS];
static unsigned checking, checked, mismatched;
static void copy_out(Snapshot *to) {
    for (unsigned i = 0; i < item_count; ++i) {
        memcpy(to[i].bone, (const void *)(items[i].target + BONE_FIRST), sizeof(to[i].bone));
        to[i].flags = w(items[i].target + 248);
        to[i].hint = items[i].hint ? w(items[i].hint) : 0;
    }
}
static void compare(void) {
    if (!checking) return;
    copy_out(engine); checking = 0; checked += item_count;
    for (unsigned i = 0; i < item_count; ++i) if (memcmp(&engine[i], &mine[i], sizeof(engine[i])) && mismatched++ < 4)
        for (unsigned k = 0; k < sizeof(engine[i]) / 4; ++k) if (((uint32_t *)&engine[i])[k] != ((uint32_t *)&mine[i])[k])
            l_warn("RIO_POSE_SPLIT mismatch loop=%u item=%u word=%u engine=%08x split=%08x", kind, i, k,
                (unsigned)((uint32_t *)&engine[i])[k], (unsigned)((uint32_t *)&mine[i])[k]);
}
#endif

static inline int is_enabled(const uint32_t *enabled, uint32_t i) { return !enabled || (enabled[i >> 5] >> (i & 31) & 1); }

/* Fills items[] from the engine's registers and frame at a loop's entry.
 * Returns 0, with nothing written yet, if the engine should run the loop. */
static int collect(unsigned loop, const uint32_t *r, const uint32_t *frame) {
    static const uint8_t self_register[LOOPS] = {7, 9, 8, 8}, targets_register[LOOPS] = {11, 7, 7, 6};
    const uintptr_t self = r[self_register[loop]], targets = r[targets_register[loop]];
    const uintptr_t cookie = w(loop == BLEND ? r[8] : r[10]);
    const uint32_t count = (loop == BLEND ? frame[16 / 4] : r[11]) / 2;
    if (!cookie || count > MAX_ITEMS) { ++unknown; return 0; }
    if (count < MIN_ITEMS) { ++small; small_channels += count; return 0; }
    const uint16_t *index = (const uint16_t *)w(targets + 8);
    const uint32_t *bones = (const uint32_t *)w(cookie + 24), *infos = (const uint32_t *)w(cookie + 36);
    const uintptr_t filter = w(cookie + 52);
    const uint32_t *enabled = filter ? (const uint32_t *)w(filter + 8) : NULL;

    const uint16_t *offsets = NULL; uintptr_t buffer = 0, set, tracks = 0, hints = 0; const uint32_t *constants = NULL;
    if (loop == BLEND) {
        const uintptr_t first = w(w(self + 72));
        // Per-bone callbacks and added (not blended) layers stay with the engine.
        if (r[10] || w(self + 68) || !first || !(set = w(((Get0)slot(first, 84))(first)))) { ++unknown; return 0; }
        offsets = (const uint16_t *)w(w(cookie + 16));
        buffer = frame[24 / 4]; weight_count = frame[28 / 4]; weights = w(self + 52);
    } else {
        if (!(set = w(self + 40))) { ++unknown; return 0; }
        tracks = w(set + 80) + w(self + 56) * 8; constants = (const uint32_t *)w(set + 24);
        clip = frame[28 / 4];
        if (loop == TIMED) {
            hints = w(self + 44); time_now = frame[32 / 4]; interpolate = frame[36 / 4];
            memcpy(time_cache, &frame[68 / 4], sizeof(time_cache));
        } else { fraction = frame[96 / 4]; key = frame[100 / 4]; }
    }
    unsigned n = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t i = index[k];
        RioPoseItem it = {.target = bones[i]};
        if (!it.target || !is_enabled(enabled, i)) continue;
        if (loop == BLEND) {
            it.channel = ((Get1)slot(set, 20))(set, i); it.source = buffer + weight_count * offsets[i];
        } else {
            const uint32_t type = w(tracks + i * 8);
            it.source = w(tracks + i * 8 + 4);
            if (type == 2) { it.channel = w(it.source + 20); it.hint = loop == TIMED ? hints + i * 4 : 0; }
            else if (type == 1) { it.channel = constants[i]; it.constant = 1; }
            else continue;
        }
        if (!it.channel || !is_bone_channel(slot(it.channel, 52)) || !is_plain_bone(it.target)) { ++unknown; return 0; }
        it.info = infos[i];
        items[n++] = it;
    }
    item_count = n; kind = loop;
    gangstar_pose_assign(items, n, PIECES);
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    ++runs[loop]; channels += n;
    return 1;
}

// r: r0-r12 and lr at the loop's entry, then the engine's frame. Returns where to continue.
static uint32_t enter(unsigned loop, const uint32_t *r) {
    if (!collect(loop, r, r + 14)) return so_mod.text_base + loops[loop].body;
#ifdef GANGSTAR_POSE_SPLIT_VERIFY
    copy_out(before);
    run_all();
    copy_out(mine);
    for (unsigned i = 0; i < item_count; ++i) {
        memcpy((void *)(items[i].target + BONE_FIRST), before[i].bone, sizeof(before[i].bone));
        *(uint32_t *)(items[i].target + 248) = before[i].flags;
        if (items[i].hint) *(uint32_t *)items[i].hint = before[i].hint;
    }
    checking = 1;
    return so_mod.text_base + loops[loop].body;   // compared at the loop's exit
#else
    run_all();
    return so_mod.text_base + loops[loop].exit;
#endif
}
uint32_t gangstar_pose_blend(const uint32_t *r) { return enter(BLEND, r); }
uint32_t gangstar_pose_timed(const uint32_t *r) { return enter(TIMED, r); }
uint32_t gangstar_pose_between(const uint32_t *r) { return enter(BETWEEN_KEYS, r); }
uint32_t gangstar_pose_on_key(const uint32_t *r) { return enter(ON_KEY, r); }

/* Reached from inside the engine's functions, which keep no live value in lr
 * or the caller-saved float registers at these places. */
#define POSE_THUNK(name, handler, before_leaving) \
__attribute__((naked, target("arm"))) static void name(void) { \
    __asm__ volatile( \
        "push   {r0-r12, lr}\n" \
        "mov    r0, sp\n" \
        "bl     " #handler "\n" \
        "mov    lr, r0\n" \
        "pop    {r0-r12}\n" \
        "add    sp, sp, #4\n" \
        before_leaving \
        "bx     lr\n"); }
POSE_THUNK(blend_thunk, gangstar_pose_blend, "")
POSE_THUNK(timed_thunk, gangstar_pose_timed, "")
POSE_THUNK(between_thunk, gangstar_pose_between, "")
POSE_THUNK(on_key_thunk, gangstar_pose_on_key, "")
#ifdef GANGSTAR_POSE_SPLIT_VERIFY
uint32_t gangstar_pose_blend_exit(const uint32_t *r) { (void)r; compare(); return so_mod.text_base + loops[BLEND].exit + 4; }
uint32_t gangstar_pose_set_exit(const uint32_t *r) { (void)r; compare(); return so_mod.text_base + loops[TIMED].exit + 4; }
// Each repeats the instruction its jump replaced.
POSE_THUNK(blend_exit_thunk, gangstar_pose_blend_exit, "cmp r10, #0\n")
POSE_THUNK(set_exit_thunk, gangstar_pose_set_exit, "ldr r2, [sp, #24]\n")
#endif

void gangstar_pose_split_install(void) {
    static void (*const thunks[LOOPS])(void) = {blend_thunk, timed_thunk, between_thunk, on_key_thunk};
    if (!gangstar_fork_start()) { l_warn("RIO_POSE_SPLIT no helper threads: left on the engine's loops"); return; }
#ifdef GANGSTAR_POSE_SPLIT_VERIFY
    if (!gangstar_redirect(loops[BLEND].exit, 0xe35a0000u, blend_exit_thunk, 0) || !gangstar_redirect(loops[TIMED].exit, 0xe59d2018u, set_exit_thunk, 0)) {
        l_warn("RIO_POSE_SPLIT exits not recognised: not checking"); return; }
#endif
    for (unsigned i = 0; i < LOOPS; ++i)
        if (!gangstar_redirect(loops[i].entry, loops[i].branch, thunks[i], 0)) l_warn("RIO_POSE_SPLIT loop %u not recognised: left on the engine's", i);
}

void gangstar_pose_split_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_POSE_SPLIT runs_per_frame_x10 blend=%u timed=%u between=%u on_key=%u channels_per_frame=%u small_x10=%u small_channels=%u unknown=%u",
        runs[0] * 10 / frames, runs[1] * 10 / frames, runs[2] * 10 / frames, runs[3] * 10 / frames, channels / frames,
        small * 10 / frames, small_channels / frames, unknown);
#ifdef GANGSTAR_POSE_SPLIT_VERIFY
    l_warn("RIO_POSE_SPLIT verify channels=%u mismatched=%u", checked, mismatched);
#endif
    for (unsigned i = 0; i < LOOPS; ++i) runs[i] = 0;
    channels = small = small_channels = unknown = 0;
}
#endif
