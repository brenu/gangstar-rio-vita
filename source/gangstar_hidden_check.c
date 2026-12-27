/* Diagnostic (GANGSTAR_HIDDEN_CHECK): how many animated body pieces reach the
 * screen. Each skinning run notes its output; the draw that reads it gets a
 * GPU pixel count, collected some frames later without waiting. One in four of
 * the other draws is counted too. What is drawn does not change. A piece drawn
 * before the wall that covers it still counts as visible, so `hidden` is a
 * lower bound; the detail lines carry the draw order. */
#ifdef GANGSTAR_HIDDEN_CHECK
#include "utils/logger.h"
#include <stdint.h>
#include <vitaGL.h>
#ifdef __vita__
#include "gangstar_redirect.h"
/* Which kind of node asked for the draw: the engine's render functions note it. */
static uintptr_t node_now; static unsigned kind_now;
#define KINDS 7u
static uintptr_t original[KINDS];
static const struct { uint32_t offset, first; const char *name; } kinds[KINDS] = {
    {0x7cb704, 0xe92d4ff0, "mesh"}, {0x6844e8, 0xe92d4ff0, "plainmesh"}, {0x7c9dd4, 0xe92d4070, "lodmesh"},
    {0x680470, 0xe92d4ff0, "billboard"}, {0x7c5858, 0xe92d4ff0, "corona"}, {0x7c76cc, 0xe92d47f0, "particles"}, {0x473118, 0xe92d4ff0, "sky"}};
#define RENDER(n) static uintptr_t render##n(uintptr_t node, uintptr_t part) { \
    const uintptr_t n0 = node_now; const unsigned k0 = kind_now; node_now = node; kind_now = n + 1; \
    const uintptr_t r = ((uintptr_t (*)(uintptr_t, uintptr_t))original[n])(node, part); node_now = n0; kind_now = k0; return r; }
/* IVideoDriver::drawPendingBatch: small meshes are gathered, and drawn later, often while
 * the next node is being prepared. Such draws belong to no single node. */
static uintptr_t engine_flush, batch_driver; static int only_one;
static uintptr_t flush_batch(uintptr_t driver) {
    const uintptr_t n0 = node_now; const unsigned k0 = kind_now;
    batch_driver = driver;
    if (!only_one) { node_now = 0; kind_now = 0; }
    const uintptr_t r = ((uintptr_t (*)(uintptr_t))engine_flush)(driver); node_now = n0; kind_now = k0; return r;
}
#ifdef GANGSTAR_SKY_VIEW_VERIFY
extern int gangstar_sky_state; static struct { unsigned drawn, seen, out, out_seen, pixels; } sky;
#endif
#if defined(GANGSTAR_OCCLUSION_VERIFY) || defined(GANGSTAR_SKY_VIEW_VERIFY)
static int is_expected(uintptr_t node);
// What the occlusion would leave out is drawn on its own, so that its pixels can be told apart.
static uintptr_t render0(uintptr_t node, uintptr_t part) {
#ifdef GANGSTAR_SKY_VIEW_VERIFY
    const int alone = batch_driver && gangstar_sky_state;
#else
    const int alone = batch_driver && is_expected(node);
#endif
    if (alone) flush_batch(batch_driver);
    node_now = node; kind_now = 1;
    const uintptr_t r = ((uintptr_t (*)(uintptr_t, uintptr_t))original[0])(node, part);
    if (alone) { only_one = 1; flush_batch(batch_driver); only_one = 0; }
    node_now = 0; kind_now = 0; return r;
}
#else
RENDER(0)
#endif
RENDER(1) RENDER(2) RENDER(3) RENDER(4) RENDER(5) RENDER(6)
void gangstar_hidden_check_install(void) {
    static void *const to[KINDS] = {render0, render1, render2, render3, render4, render5, render6};
    if (!(engine_flush = gangstar_wrap(0x779534, 0xe92d45f0u, flush_batch))) l_warn("RIO_HIDDEN no hook for batches");
    for (unsigned i = 0; i < KINDS; ++i)
        if (!(original[i] = gangstar_wrap(kinds[i].offset, kinds[i].first, to[i]))) l_warn("RIO_HIDDEN no hook for %s", kinds[i].name);
}
static unsigned detail; static unsigned order;
void gangstar_hidden_check_event(const char *what, unsigned a, unsigned b) { if (detail == 2) l_warn("RIO_ORDER at=%u %s %x %x", order, what, a, b); }
static unsigned by_kind[KINDS + 1][2];
// Occlusion check: objects it would have left out this frame, and how that turned out.
static uintptr_t expected[128]; static unsigned expected_count;
static struct { unsigned right, wrong, wrong_pixels, worst, later; } verdict;
void gangstar_hidden_check_expect(uintptr_t node) { if (expected_count < 128) expected[expected_count++] = node; }
static int is_expected(uintptr_t node) { for (unsigned i = 0; i < expected_count; ++i) if (expected[i] == node) return 1; return 0; }
#endif

#define PER_FRAME 80u
#define FRAMES 3u        // 240 of vitaGL's 250 queries
#define RUNS 64u
typedef struct { GLuint query; uint16_t order, verts, count; uint8_t used, skinned, kind, expected; uint32_t node, seen; } Slot;
uint32_t gangstar_occlusion_frame(void); int gangstar_occlusion_covered(uintptr_t node, uint32_t then);
static Slot slots[FRAMES][PER_FRAME];
static struct { uintptr_t begin, end; unsigned verts; } runs[RUNS];
static unsigned run_count, frame, used, ready;
static struct { unsigned skin, skin_hidden, verts, verts_hidden, other, other_hidden, late, full, runs; } total;

void gangstar_hidden_check_skin(const void *output, unsigned stride, unsigned verts) {
    ++total.runs;
    if (run_count == RUNS || !verts) return;
    runs[run_count].begin = (uintptr_t)output;
    runs[run_count].end = (uintptr_t)output + stride * verts;
    runs[run_count++].verts = verts;
}

static int skinned_run(void) {
    if (!run_count) return -1;
    for (GLuint a = 0; a < 8; ++a) {
        GLint on = 0; void *at = 0;
        glGetVertexAttribiv(a, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &on);
        if (!on) continue;
        glGetVertexAttribPointerv(a, GL_VERTEX_ATTRIB_ARRAY_POINTER, &at);
        for (unsigned i = run_count; i--;)
            if ((uintptr_t)at >= runs[i].begin && (uintptr_t)at < runs[i].end) return (int)i;
    }
    return -1;
}

// Returns 1 when a count was opened: the caller draws, then calls _end.
int gangstar_hidden_check_begin(int count) {
    ++order;
    if (!ready) {
        for (unsigned i = 0; i < FRAMES * PER_FRAME; ++i) glGenQueries(1, &slots[i / PER_FRAME][i % PER_FRAME].query);
        ready = 1;
    }
    const int run = skinned_run();
    if (detail == 2) {
        GLboolean mask = 0; GLint fb = 0, func = 0; glGetBooleanv(GL_DEPTH_WRITEMASK, &mask); glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb); glGetIntegerv(GL_DEPTH_FUNC, &func);
        extern float z_port, z_scale;
        l_warn("RIO_ORDER at=%u z=%d..%d draw %s node=%08x class=%06x skin=%d depth=%d write=%d func=%x blend=%d fb=%x indices=%d", order, (int)((z_port - z_scale) * 100000), (int)((z_port + z_scale) * 100000), kind_now ? kinds[kind_now - 1].name : "other", (unsigned)node_now,
            node_now ? (unsigned)(*(uintptr_t *)node_now - so_mod.text_base) : 0, run, glIsEnabled(GL_DEPTH_TEST), mask, (unsigned)func, glIsEnabled(GL_BLEND), (unsigned)fb, count);
    }
#ifdef GANGSTAR_SKY_VIEW_VERIFY
    if (kind_now != 1 || !gangstar_sky_state) return 0;
#elif defined(GANGSTAR_OCCLUSION_VERIFY)
    if (kind_now != 1) return 0;
#else
    if (run < 0 && ((order + frame) & 3)) return 0;
#endif
    if (used == PER_FRAME) { ++total.full; return 0; }
    Slot *s = &slots[frame % FRAMES][used++];
    s->order = (uint16_t)order; s->count = (uint16_t)count; s->skinned = run >= 0; s->used = 1; s->kind = (uint8_t)kind_now; s->node = (uint32_t)node_now; 
#ifdef GANGSTAR_OCCLUSION_VERIFY
    s->seen = gangstar_occlusion_frame();
#endif
#ifdef GANGSTAR_SKY_VIEW_VERIFY
    s->expected = gangstar_sky_state == 2; s->verts = 0;
    glBeginQuery(GL_SAMPLES_PASSED, s->query); return 1;
#endif
    s->expected = kind_now == 1 && is_expected(node_now);
    s->verts = run >= 0 ? (uint16_t)runs[run].verts : 0;
    glBeginQuery(GL_SAMPLES_PASSED, s->query);
    return s->expected ? 2 : 1;
}
void gangstar_hidden_check_end(void) { glEndQuery(GL_SAMPLES_PASSED); }
// Suspects are drawn a second time and counted on their own: what is really in view shows up twice.
#define ECHO(f, i) (700 + ((f) % FRAMES) * PER_FRAME + (i))
extern void vglRioVisWatch(unsigned), vglRioVisWatchEnd(void); extern unsigned vglRioVisPixels(unsigned);
int gangstar_occlusion_pixels(uintptr_t node, int out[4]);
extern void vglRioClip(int, int, int, int);
void gangstar_hidden_check_echo(void) {
    int p[4];
#ifdef GANGSTAR_OCCLUSION_VERIFY
    if (gangstar_occlusion_pixels(node_now, p)) vglRioClip(p[0], 544 - p[1] - p[3], p[0] + p[2], 544 - p[1]);
#else
    (void)p; (void)vglRioClip; (void)gangstar_occlusion_pixels;
#endif
    vglRioVisWatch(ECHO(frame, used - 1));
}

void gangstar_hidden_check_frame_end(void) {
    ++frame; order = used = run_count = expected_count = 0;
    // This frame's slots were last used FRAMES frames ago.
    for (unsigned i = 0; i < PER_FRAME; ++i) {
        Slot *s = &slots[frame % FRAMES][i];
        if (!s->used) continue;
        s->used = 0;
        GLint done = 0, pixels = 0;
        glGetQueryObjectiv(s->query, GL_QUERY_RESULT_AVAILABLE, &done);
        if (!done) { ++total.late; continue; }
        glGetQueryObjectiv(s->query, GL_QUERY_RESULT_NO_WAIT, &pixels);
#ifdef GANGSTAR_SKY_VIEW_VERIFY
        if (s->expected) { ++sky.out; if (pixels) { ++sky.out_seen; sky.pixels += (unsigned)pixels; } } else { ++sky.drawn; if (pixels) ++sky.seen; }
        continue;
#endif
        const unsigned echo = s->expected ? vglRioVisPixels(ECHO(frame, i)) : 0;
        if (s->expected && pixels && gangstar_occlusion_covered(s->node, s->seen)) {
            ++verdict.later;
        } else if (s->expected) {
            if (!pixels) ++verdict.right;
            else {
                ++verdict.wrong; verdict.wrong_pixels += (unsigned)pixels; if ((unsigned)pixels > verdict.worst) verdict.worst = (unsigned)pixels;
                static uint32_t last_told[4]; static unsigned at_told; int again = 0;   // each object once in a while
                for (unsigned t = 0; t < 4; ++t) again |= last_told[t] == s->node;
                static unsigned told;
                if (told++ < 200) {
                    last_told[at_told++ & 3] = s->node;
                    l_warn("RIO_OCCLUSION_WRONG node=%08x indices=%u skinned=%u pixels=%d inside_rect=%u frame=%u slot=%u", (unsigned)s->node, s->count, s->skinned, (int)pixels, echo, frame, i);
                    void gangstar_occlusion_describe(uintptr_t); gangstar_occlusion_describe(s->node);
                }
            }
        }
        ++by_kind[s->kind][0]; if (!pixels) ++by_kind[s->kind][1];
        if (s->skinned) { ++total.skin; total.verts += s->verts; if (!pixels) { ++total.skin_hidden; total.verts_hidden += s->verts; } }
        else { ++total.other; if (!pixels) ++total.other_hidden; }
    }
    detail = detail == 1 ? 2 : 0;   // one whole frame
}

void gangstar_hidden_check_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_HIDDEN per_frame_x10 runs=%u skin=%u skin_hidden=%u other_x4=%u other_hidden_x4=%u per_frame verts=%u verts_hidden=%u late=%u full=%u",
        total.runs * 10 / frames, total.skin * 10 / frames, total.skin_hidden * 10 / frames, total.other * 40 / frames, total.other_hidden * 40 / frames,
        total.verts / frames, total.verts_hidden / frames, total.late, total.full);
    for (unsigned k = 0; k <= KINDS; ++k) if (by_kind[k][0]) l_warn("RIO_HIDDEN_KIND %s counted=%u hidden=%u", k ? kinds[k - 1].name : "other", by_kind[k][0], by_kind[k][1]);
    __builtin_memset(by_kind, 0, sizeof(by_kind));
    l_warn("RIO_OCCLUSION_VERIFY right=%u wrong=%u wrong_pixels=%u worst=%u covered_later=%u", verdict.right, verdict.wrong, verdict.wrong_pixels, verdict.worst, verdict.later);
    __builtin_memset(&verdict, 0, sizeof(verdict));
    __builtin_memset(&total, 0, sizeof(total));
#ifdef GANGSTAR_SKY_VIEW_VERIFY
    l_warn("RIO_SKY_VERIFY draws: kept=%u of_these_visible=%u would_leave_out=%u of_these_visible=%u pixels=%u", sky.drawn, sky.seen, sky.out, sky.out_seen, sky.pixels);
    __builtin_memset(&sky, 0, sizeof(sky));
#endif
    static unsigned reports; if (++reports % 8 == 0) detail = 1;
}
#endif
