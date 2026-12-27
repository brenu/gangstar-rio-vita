/* Turns on the text cache the engine has but never uses.
 *
 * EditTextCharacter::display (0xa0d3d0) places every letter of a text again each
 * frame, three times over with a shadow: a mission's hint box alone is 440
 * letters, about 2 ms. With the player's "render caching" flag (byte 168) set, it
 * records the letters and then draws the record.
 *
 * The record alone does not look the same: it rounds each corner to a pixel
 * instead of moving the whole letter, and leaves out the second pass that makes
 * small text bolder. So the letters are taken from the drawing itself, in the
 * frame that records them, and put in the record in place of its own (`put_right`).
 * A text that moved, changed colour, is masked, or has parts that are not recorded
 * is drawn as before. */
#if defined(GANGSTAR_TEXT_CACHE) && defined(__vita__)
#include <stdlib.h>
#include <string.h>
#include "gangstar_redirect.h"
#include "utils/logger.h"
typedef struct { float u, v; uint32_t colour; float x, y; } corner;
typedef struct { corner c[4]; } letter;
typedef struct { uintptr_t cache; unsigned count; letter *letters; } taken;
enum { MOST = 1024, SLOTS = 64 };
static letter now[MOST];                 // letters drawn by the text being displayed
static unsigned drawn, recorded, bad, inside, next_slot;
static taken slots[SLOTS];               // letters waiting for the record's first use
static uintptr_t display, draw_kept, draw_bitmap, record, handler;
static unsigned texts, kept, redone, refused, lost, same, different;
int gangstar_text_cache_off;             // test builds: 1 as it was, 2 in turns, 3 compare
static unsigned frame_count;
#ifdef GANGSTAR_TEST_SPOT
#include <psp2/kernel/processmgr.h>
static unsigned turn_us[2], turn_frames[2];
void gangstar_text_cache_frame(void) { ++frame_count; ++turn_frames[(frame_count >> 5) & 1]; }
#endif
static inline uint32_t w(uintptr_t at) { return *(const uint32_t *)at; }
static inline uint8_t *b(uintptr_t at) { return (uint8_t *)at; }

static taken *find(uintptr_t cache) {
    for (unsigned i = 0; i < SLOTS; ++i) if (slots[i].cache == cache) return slots + i;
    return NULL;
}
static void let_go(taken *t) { free(t->letters); t->letters = NULL; t->cache = 0; t->count = 0; }
static int keep_letters(uintptr_t cache) {
    taken *t = find(cache);
    if (!t) t = find(0);
    if (!t) t = slots + next_slot++ % SLOTS;
    let_go(t);
    if (!drawn || !(t->letters = malloc(drawn * sizeof(letter)))) return !drawn;
    memcpy(t->letters, now, drawn * sizeof(letter));
    t->cache = cache; t->count = drawn;
    return 1;
}
static void bitmap(uintptr_t h, uintptr_t matrix, uintptr_t image, uintptr_t rect, uintptr_t uv, uint32_t colour) {
    ((void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t))draw_bitmap)(h, matrix, image, rect, uv, colour);
    if (!inside) return;
    handler = h;
    if (drawn == MOST) { bad = 1; return; }
    const uint8_t *const quad = (const uint8_t *)w(h + 1372);   // where it built the four corners, 24 bytes each
    for (unsigned i = 0; i < 4; ++i) memcpy(&now[drawn].c[i], quad + i * 24, sizeof(corner));
    ++drawn;
}
static void record_letter(uintptr_t cache, uintptr_t image, uintptr_t at, uintptr_t uv, uint32_t colour, int n, uintptr_t order, int m) {
    // Small text is drawn twice, the second time at half strength, and recorded once.
    const unsigned passes = drawn - recorded;
    if (!inside || passes < 1 || passes > 2) { bad = 1; if (inside) recorded = drawn; }
    for (unsigned i = 0; i < (passes == 2 ? 2 : 1); ++i)
        ((void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t, int, uintptr_t, int))record)(cache, image, at, uv, colour, n, order, m);
    recorded = drawn;
}
/* Underlines and letters drawn as shapes are not recorded. */
static int has_other_parts(uintptr_t text) {
    const uintptr_t lines = w(text + 168); const int count = (int)w(text + 172);
    for (int i = 0; i < count; ++i) {
        const uintptr_t line = lines + (unsigned)i * 48, glyphs = w(line + 32); const int n = (int)w(line + 36);
        if (*b(line + 12)) return 1;
        for (int g = 0; g < n; ++g) if (!w(glyphs + (unsigned)g * 36 + 4)) return 1;
    }
    return 0;
}
/* In draw(RenderCache*), once its corners are filled in and before they are sent. */
__attribute__((used)) static void put_right(uintptr_t cache) {
    taken *const t = find(cache);
    if (!t) return;
    if (w(cache + 52) != t->count * 4) { *b(cache + 96) = 1; ++lost; let_go(t); return; }
    const uintptr_t out = w(cache + 48);
    for (unsigned i = 0; i < t->count * 4; ++i) memcpy((void *)(out + i * 24), &t->letters[i / 4].c[i % 4], sizeof(corner));
    let_go(t);
}
extern void gangstar_text_put_right(void);
__asm__(".arm\n.align 2\n.global gangstar_text_put_right\n.type gangstar_text_put_right, %function\ngangstar_text_put_right:\n"
        "push {r12, lr}\nmov r0, r4\nbl put_right\npop {r12, lr}\nldr r3, [r4, #52]\nbx lr\n");

static uintptr_t display_text(uintptr_t text) {
    const uintptr_t player = w(text + 48), alive = w(text + 44), cache = text + 216;   // a weak pointer: the byte says whether it still stands
    int on = !gangstar_text_cache_off;
#ifdef GANGSTAR_TEST_SPOT
    const uint64_t began = sceKernelGetProcessTimeWide();
    if (gangstar_text_cache_off == 2) on = (frame_count >> 5) & 1;
    if (gangstar_text_cache_off == 3) on = 1;
#endif
    ++texts;
    if (player && alive && *b(alive + 4)) *b(player + 168) = (uint8_t)on; else on = 0;
    if (on) {
        // 157/158: moved, recoloured. 313/314: the record has not been used yet, or needs its own (wrong) corners made again.
        taken *const t = find(cache);
        if (*b(text + 157) || *b(text + 158) || (!t && (*b(text + 313) || *b(text + 314))) ||
            (handler && ((int)w(handler + 32) > 0 || (int)w(handler + 1324) > 0))) *b(text + 312) = 1;
    }
#ifdef GANGSTAR_TEST_SPOT
    static letter before[MOST]; unsigned had = 0; int compare = 0;
    if (gangstar_text_cache_off == 3 && on && !*b(text + 312)) {
        const taken *const t = find(cache);
        if (t && ((int (*)(uintptr_t, uintptr_t))(so_mod.text_base + 0x9dd404))(cache, text)) {
            compare = 1; had = t->count; memcpy(before, t->letters, had * sizeof(letter));
        }
        *b(text + 312) = 1;
    }
#endif
    drawn = recorded = bad = 0; inside = (unsigned)on;
    const uintptr_t r = ((uintptr_t (*)(uintptr_t))display)(text);
    inside = 0;
    if (on && drawn) {
        ++redone;
#ifdef GANGSTAR_TEST_SPOT
        if (compare) {
            if (had == drawn && !memcmp(before, now, had * sizeof(letter))) ++same;
            else {
                if (different++ < 8) l_warn("RIO_TEXT_DIFFERS had=%u drawn=%u x=%.3f/%.3f y=%.3f/%.3f colour=%08x/%08x", had, drawn,
                    (double)before[0].c[0].x, (double)now[0].c[0].x, (double)before[0].c[0].y, (double)now[0].c[0].y, before[0].c[0].colour, now[0].c[0].colour);
            }
        }
#endif
        if (bad || recorded != drawn || has_other_parts(text) || !keep_letters(cache)) { *b(text + 312) = 1; ++refused; }
    }
#ifdef GANGSTAR_TEST_SPOT
    turn_us[(frame_count >> 5) & 1] += (unsigned)(sceKernelGetProcessTimeWide() - began);
#endif
    return r;
}
static uintptr_t count_kept(uintptr_t h, uintptr_t cache, uintptr_t text) { ++kept; return ((uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t))draw_kept)(h, cache, text); }
void gangstar_text_cache_install(void) {
    // The flag's own setter, to be sure byte 168 is what it is here. `display` is last: without it nothing is recorded.
    if (w(so_mod.text_base + 0xa1e3f8) != 0xe5c310a8u ||
        !gangstar_redirect(0x9e55d0, 0xe5943034u, (const void *)gangstar_text_put_right, 1) ||
        !(draw_kept = gangstar_wrap(0x9e52d4, 0xe92d4ff0u, count_kept)) ||
        !(draw_bitmap = gangstar_wrap(0x9e5b50, 0xe92d4ff0u, bitmap)) ||
        !(record = gangstar_wrap(0x9dcfa8, 0xe92d4ff0u, record_letter)) ||
        !(display = gangstar_wrap(0xa0d3d0, 0xe92d4ff0u, display_text))) l_warn("RIO_TEXT_CACHE engine code not recognised");
}
void gangstar_text_cache_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_TEXT_CACHE per_frame_x10 texts=%u kept=%u redone=%u refused=%u lost=%u same=%u different=%u", texts * 10 / frames, kept * 10 / frames,
           redone * 10 / frames, refused * 10 / frames, lost, same, different);
    texts = kept = redone = refused = lost = same = different = 0;
#ifdef GANGSTAR_TEST_SPOT
    if (gangstar_text_cache_off == 2 && turn_frames[0] && turn_frames[1])
        l_warn("RIO_TEXT_TURNS us_per_frame old=%u kept=%u", turn_us[0] / turn_frames[0], turn_us[1] / turn_frames[1]);
    turn_us[0] = turn_us[1] = turn_frames[0] = turn_frames[1] = 0;
#endif
}
#endif
