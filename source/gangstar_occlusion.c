/* Leaves out people, cars and other separate objects that the city covers:
 * not animated for drawing, not drawn. They still move and act as before.
 * See gangstar_occlusion_math.h for the rule.
 *
 * The engine collects objects three times a frame: solid ones, the sky, and
 * see-through ones. The tests go in when the sky starts: everything solid is
 * drawn by then. The near world has the front half of the depth range to itself
 * (the sky and far city use the back half): vitaGL remembers it for the tests. */
#if defined(GANGSTAR_OCCLUSION) && defined(__vita__)
#include "gangstar_occlusion_math.h"
#include "gangstar_redirect.h"
#include "utils/logger.h"
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <string.h>
extern so_module so_mod;
extern void vglRioVisBegin(void), vglRioVisEnd(void);
extern void vglRioVisTest(unsigned slot, float x0, float x1, float y0, float y1, float depth);
extern unsigned vglRioVisFence(void), vglRioVisPixels(unsigned slot);
extern int vglRioVisReady(unsigned fence);

#ifdef GANGSTAR_GL_QUEUE
#include "gangstar_glq.h"
#include <stdatomic.h>
#endif
#define OBJECTS 512u
#define SLOTS 160u      // tests in one frame
#define MESH_REGISTER 0x7cb2a4u
static RioOccObject objects[OBJECTS];
static uint16_t seen[2][OBJECTS]; static unsigned seen_count[2];   // this frame and the one before
static struct { uint32_t frame, fence; unsigned count; uint16_t object[SLOTS]; } asked[4];
static uint32_t frame = 1; static unsigned pass;
static float view[16], eye[3], eye_moved[3], last_eye[3]; static int have_view, on = 1;
static struct { uint32_t looked, left_out, tests, seen, no_room, age[4]; uint64_t us; } total;

#ifdef GANGSTAR_OCCLUSION_VERIFY
static struct { uint32_t frame[8]; unsigned pixels[8]; } history[OBJECTS];
uint32_t gangstar_occlusion_frame(void) { return frame; }
/* Was the object covered once everything solid of that frame was drawn? What is
 * drawn early in a frame has pixels at first even if something covers it later. */
int gangstar_occlusion_covered(uintptr_t node, uint32_t then) {
    for (unsigned k = 0; k < OBJECTS; ++k) if (objects[k].object == node) return history[k].frame[then & 7] == then && !history[k].pixels[then & 7];
    return 0;
}
#endif
static RioOccObject *object_for(uintptr_t node) {
    unsigned at = (unsigned)(node >> 3) * 2654435761u >> 23;
    RioOccObject *old = 0;
    for (unsigned i = 0; i < 8; ++i, at = (at + 1) & (OBJECTS - 1)) {
        if (objects[at].object == node) return &objects[at];
        if (!old && (!objects[at].object || objects[at].seen + 4 < frame)) old = &objects[at];
    }
    if (old) { memset(old, 0, sizeof(*old)); old->object = node; } else ++total.no_room;
    return old;
}

#ifdef GANGSTAR_GL_QUEUE
/* The tests go to the GL worker in one piece, in order with the draws. */
static struct Tests { unsigned at, count; unsigned fence; _Atomic int done; struct { float x0, x1, y0, y1, depth; } test[SLOTS]; } queued[4];
static void run_tests(void *p) {
    struct Tests *t = p;
    vglRioVisBegin();
    for (unsigned n = 0; n < t->count; ++n) vglRioVisTest(t->at + n, t->test[n].x0, t->test[n].x1, t->test[n].y0, t->test[n].y1, t->test[n].depth);
    vglRioVisEnd();
    t->fence = vglRioVisFence();
    atomic_store_explicit(&t->done, 1, memory_order_release);
}
#define ANSWERED(i) (atomic_load_explicit(&queued[i].done, memory_order_acquire) && vglRioVisReady(queued[i].fence))
#else
#define ANSWERED(i) vglRioVisReady(asked[i].fence)
#endif
static void take_answers(void) {
    for (uint32_t f = frame > 3 ? frame - 3 : 1; f < frame; ++f) {   // oldest first
        const unsigned i = f & 3;
        if (asked[i].frame != f || !ANSWERED(i)) continue;
        for (unsigned s = 0; s < asked[i].count; ++s) {
            const unsigned pixels = vglRioVisPixels(i * SLOTS + s);
            total.seen += pixels != 0;
#ifdef GANGSTAR_OCCLUSION_VERIFY
            history[asked[i].object[s]].frame[f & 7] = f; history[asked[i].object[s]].pixels[f & 7] = pixels;
#endif
            rio_occ_answer(&objects[asked[i].object[s]], f, pixels);
        }
        ++total.age[frame - f]; asked[i].frame = 0;
    }
}
static void ask(void) {
    const unsigned i = frame & 3; unsigned n = 0;
    asked[i].frame = 0;
    if (!have_view) return;
    // See-through objects of this frame come later: their last place is used.
    for (unsigned s = 0; s < seen_count[0] + seen_count[1]; ++s) {
        const unsigned k = s < seen_count[0] ? seen[0][s] : seen[1][s - seen_count[0]];
        RioOccObject *o = &objects[k]; RioOccRect r;
        if (o->asked_frame[i] == frame) continue;   // in both lists
        // What is in view is asked about now and then; what may be hidden, every frame.
        if (!o->object || (!o->hidden && ((frame + k) & 3))) continue;
        if (o->seen + 1 < frame || !rio_occ_rect(view, o->box, eye, eye_moved, o->moved, &r)) continue;
        if (n == SLOTS) { ++total.no_room; break; }
#ifdef GANGSTAR_GL_QUEUE
        queued[i].test[n].x0 = r.x0; queued[i].test[n].x1 = r.x1; queued[i].test[n].y0 = r.y0; queued[i].test[n].y1 = r.y1; queued[i].test[n].depth = r.depth;
#else
        if (!n) vglRioVisBegin();
        vglRioVisTest(i * SLOTS + n, r.x0, r.x1, r.y0, r.y1, r.depth);
#endif
        rio_occ_asked(o, frame, n, &r); asked[i].object[n++] = (uint16_t)k;
    }
    if (!n) return;
#ifdef GANGSTAR_GL_QUEUE
    queued[i].at = i * SLOTS; queued[i].count = n; atomic_store_explicit(&queued[i].done, 0, memory_order_relaxed);
    gangstar_glq_call(run_tests, &queued[i]);
#else
    vglRioVisEnd(); asked[i].fence = vglRioVisFence();
#endif
    asked[i].frame = frame; asked[i].count = n; total.tests += n;
}

// Each collection of objects, before it starts.
void gangstar_occlusion_pass(uintptr_t camera) {
    const uint64_t began = sceKernelGetProcessTimeWide();
    if (pass == 0) {
        take_answers();
        memcpy(view, (const void *)(camera + 656), sizeof(view)); memcpy(eye, (const void *)(camera + 320), sizeof(eye));
        for (unsigned k = 0; k < 3; ++k) { eye_moved[k] = have_view ? eye[k] - last_eye[k] : 1e6f; last_eye[k] = eye[k]; }
        have_view = 1;
    } else if (pass == 1) ask();
    ++pass;
    total.us += sceKernelGetProcessTimeWide() - began;
}
// The object is about to be put on the list of things to draw: 1 leaves it out.
static int leave_out(uintptr_t node) {
    if (pass != 1 && pass != 3) return 0;
    RioOccObject *o = object_for(node);
    if (!o) return 0;
    RioOccRect r;
    const float *box = ((const float *(*)(uintptr_t))(*(uintptr_t *)(*(uintptr_t *)node + 72)))(node);
    if (o->seen != frame && seen_count[frame & 1] < OBJECTS) seen[frame & 1][seen_count[frame & 1]++] = (uint16_t)(o - objects);
    rio_occ_see(o, frame, box);
    ++total.looked;
    if (o->hidden < RIO_OCC_STREAK || !rio_occ_hidden(o, frame, rio_occ_rect(view, o->box, eye, eye_moved, o->moved, &r) ? &r : 0)) return 0;
    ++total.left_out;
#ifdef GANGSTAR_OCCLUSION_VERIFY
    { void gangstar_hidden_check_expect(uintptr_t); gangstar_hidden_check_expect(node); }
    return 0;
#else
    return on;
#endif
}
// CMeshSceneNode::onRegisterSceneNode: only objects in the camera's view get here.
static uintptr_t engine_register;
static int mesh_register(uintptr_t node, uintptr_t part) {
    return leave_out(node) ? 1 : ((int (*)(uintptr_t, uintptr_t))engine_register)(node, part);
}
void gangstar_occlusion_install(void) {
    if (!(engine_register = gangstar_wrap(MESH_REGISTER, 0xe92d4ff0u, mesh_register))) l_warn("RIO_OCCLUSION no hook: everything is drawn");
}
#ifdef GANGSTAR_OCCLUSION_VERIFY
// The object's rectangle now, in pixels from the bottom left.
int gangstar_occlusion_pixels(uintptr_t node, int out[4]) {
    for (unsigned k = 0; k < OBJECTS; ++k) if (objects[k].object == node) {
        RioOccRect r;
        if (!rio_occ_rect(view, objects[k].box, eye, eye_moved, objects[k].moved, &r)) return 0;
        out[0] = (int)((r.x0 + 1) * 480); out[1] = (int)((r.y0 + 1) * 272); out[2] = (int)((r.x1 - r.x0) * 480) + 1; out[3] = (int)((r.y1 - r.y0) * 272) + 1;
        return 1;
    }
    return 0;
}
void gangstar_occlusion_describe(uintptr_t node) {
    for (unsigned k = 0; k < OBJECTS; ++k) if (objects[k].object == node) {
        const RioOccObject *o = &objects[k]; const RioOccRect *r = &o->answer;
        l_warn("RIO_OCCLUSION_WHY class=%06x eye=%d,%d,%d box=%d,%d,%d..%d,%d,%d rect_x1000=%d..%d,%d..%d depth_x100000=%d clipped=%d hidden=%u", (unsigned)(*(uintptr_t *)node - so_mod.text_base),
            (int)eye[0], (int)eye[1], (int)eye[2], (int)o->box[0], (int)o->box[1], (int)o->box[2], (int)o->box[3], (int)o->box[4], (int)o->box[5],
            (int)(r->x0 * 1000), (int)(r->x1 * 1000), (int)(r->y0 * 1000), (int)(r->y1 * 1000), (int)(r->depth * 100000), r->clipped, o->hidden);
        const char *name = ((const char *(*)(uintptr_t))(*(uintptr_t *)(*(uintptr_t *)node + 56)))(node);
        const uintptr_t parent = *(uintptr_t *)(node + 216);
        const char *above = parent ? ((const char *(*)(uintptr_t))(*(uintptr_t *)(*(uintptr_t *)parent + 56)))(parent) : 0;
        const float *at = ((const float *(*)(uintptr_t))(*(uintptr_t *)(*(uintptr_t *)node + 80)))(node);
        const float *own = ((const float *(*)(uintptr_t))(*(uintptr_t *)(*(uintptr_t *)node + 68)))(node);
        const float *now = ((const float *(*)(uintptr_t))(*(uintptr_t *)(*(uintptr_t *)node + 72)))(node);
        l_warn("RIO_OCCLUSION_WHY name=%s parent=%s flags=%x pos=%d,%d,%d own=%d,%d,%d..%d,%d,%d now=%d,%d,%d..%d,%d,%d", name ? name : "-", above ? above : "-", (unsigned)*(uint32_t *)(node + 248), (int)at[12], (int)at[13], (int)at[14],
            (int)own[0], (int)own[1], (int)own[2], (int)own[3], (int)own[4], (int)own[5], (int)now[0], (int)now[1], (int)now[2], (int)now[3], (int)now[4], (int)now[5]);
    }
}
#endif
#ifdef GANGSTAR_OCCLUSION_COMPARE
#define SWITCH_US 2000000u
static struct { uint64_t us; unsigned frames; } side[2];
static void compare(void) {
    static uint64_t last, turned; const uint64_t now = sceKernelGetProcessTimeWide();
    static unsigned skip;
    if (last && now - last < 250000) { if (skip) --skip; else { side[on].us += now - last; ++side[on].frames; } }
    last = now;
    if (now - turned >= SWITCH_US) {
        turned = now; on = !on; skip = 6;
        if (on && side[0].frames && side[1].frames) {
            l_warn("RIO_OCCLUSION_COMPARE off_us=%u on_us=%u off_frames=%u on_frames=%u", (unsigned)(side[0].us / side[0].frames), (unsigned)(side[1].us / side[1].frames), side[0].frames, side[1].frames);
            memset(side, 0, sizeof(side));
        }
    }
}
#endif
void gangstar_occlusion_frame_end(void) {
    if (!pass) have_view = 0;
    pass = 0; ++frame; seen_count[frame & 1] = 0;
#ifdef GANGSTAR_OCCLUSION_COMPARE
    compare();
#endif
}
void gangstar_occlusion_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_OCCLUSION per_frame_x10 looked=%u left_out=%u tests=%u seen=%u own_us=%u no_room=%u answers_age=%u,%u,%u", (unsigned)(total.looked * 10 / frames), (unsigned)(total.left_out * 10 / frames),
        (unsigned)(total.tests * 10 / frames), (unsigned)(total.seen * 10 / frames), (unsigned)(total.us / frames), (unsigned)total.no_room, (unsigned)total.age[1], (unsigned)total.age[2], (unsigned)total.age[3]);
    memset(&total, 0, sizeof(total));
}
#endif
