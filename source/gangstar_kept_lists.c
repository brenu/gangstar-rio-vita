/* The city's triangle lists stay in GPU memory while they do not change.
 *
 * vitaGL copies every list the engine hands it and looks for its highest
 * vertex, for every draw. A city batch only rewrites its list when a building
 * is added, removed, shown or hidden, and always through one memcpy
 * (SBatch::indexReorder), so that is where a kept copy is dropped. */
#ifdef GANGSTAR_KEPT_LISTS
#include "gangstar_kept_lists.h"
#include "gangstar_redirect.h"
#include "utils/logger.h"
#include "../lib/vitagl/source/utils/index_copy_max.h"
#ifdef GANGSTAR_GL_QUEUE
#include "gangstar_glq.h"
#endif
extern void *vglRioTakeFromPool(uint32_t bytes);

static RioKeptLists kept;
static uint8_t *memory;                   // from vitaGL's per-frame pool, which has far more than it uses
static uint32_t frame = 1;
static uintptr_t city_at;                 // the list flushBatch is drawing now
static uint32_t city_count;
static struct { uint32_t reused, copied, other, dropped, same, kindices, wrong; } seen;
#ifdef GANGSTAR_AB
extern int gangstar_ab_off;
#endif

static int (*engine_draw)(uintptr_t, uintptr_t, const uint32_t *);
static int city_draw(uintptr_t driver, uintptr_t streams, const uint32_t *primitive) {   // buffer, offset, count
    city_at = *(const uintptr_t *)(primitive[0] + 8) + primitive[1]; city_count = primitive[2];
    const int r = engine_draw(driver, streams, primitive);
    city_at = 0;
    return r;
}
static void *list_copy(void *to, const void *from, size_t bytes) {
    rio_kept_written(&kept, (uintptr_t)to, (uintptr_t)to + bytes, frame);
    ++seen.dropped;
    return memcpy(to, from, bytes);
}
/* vitaGL asks before copying a list; NULL = copy it. */
const uint16_t *gangstar_kept_list(const uint16_t *from, unsigned count, uint32_t *highest) {
#ifdef GANGSTAR_GL_QUEUE
    if (gangstar_glq_is_worker()) return gangstar_glq_replay_list(highest);
#endif
    if (!city_at || (uintptr_t)from != city_at || count != city_count) { ++seen.other; return NULL; }
#ifdef GANGSTAR_AB
    if (gangstar_ab_off) return NULL;
#endif
    if (!memory) {
        static int refused;   // asking again would empty the queue at every draw
        if (refused) return NULL;
#ifdef GANGSTAR_GL_QUEUE
        gangstar_glq_drain();   // the pool is vitaGL's
#endif
        if (!(memory = vglRioTakeFromPool(RIO_KEPT_PAGE * RIO_KEPT_PAGES))) { refused = 1; return NULL; }
    }
    RioKeptList *l;
    const int what = rio_kept_draw(&kept, city_at, count, frame, &l);
    if (!what) { ++seen.copied; return NULL; }
    uint16_t *to = (uint16_t *)(memory + l->page * RIO_KEPT_PAGE);
    if (what == 2) { l->highest = rio_index_copy_max16(to, from, count); ++seen.copied; }
    else {
        ++seen.reused; seen.kindices += count;
#ifdef GANGSTAR_KEPT_LISTS_VERIFY
        if (memcmp(to, from, count * 2u)) { ++seen.wrong; return NULL; }
#endif
    }
    *highest = l->highest;
    return to;
}
void gangstar_kept_lists_frame_end(void) { ++frame; }
void gangstar_kept_lists_install(void) {
    engine_draw = (void *)(so_mod.text_base + 0x41a0b8u);
    // The writes first: without them nothing may be kept.
    if (!gangstar_redirect(0x402958u, 0xebfdb97au, list_copy, 1) || !gangstar_redirect(0x417664u, 0xeb000a93u, city_draw, 1))
        l_warn("RIO_KEPT city batches not recognised: every list is copied");
}
void gangstar_kept_lists_report(unsigned frames) {
    if (!frames) return;
    unsigned pages = 0; for (unsigned i = 0; i < RIO_KEPT_LISTS; ++i) pages += kept.list[i].pages;
    l_warn("RIO_KEPT per_frame_x10 reused=%u copied=%u other=%u rewritten=%u indices_saved_per_frame=%u kept_kb=%u wrong=%u", seen.reused * 10 / frames, seen.copied * 10 / frames,
        seen.other * 10 / frames, seen.dropped * 10 / frames, seen.kindices / frames, pages * RIO_KEPT_PAGE / 1024, seen.wrong);
    memset(&seen, 0, sizeof(seen));
}
#endif
