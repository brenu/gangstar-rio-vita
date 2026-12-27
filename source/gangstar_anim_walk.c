/* The walk that animates every object of the scene and places it, about 900 nodes a
 * frame, with the same result. Most have nothing to animate and did not move: for the
 * engine's own two functions that is seen here from the flags, without the calls, and
 * the nodes are fetched into the cache a little ahead, in last frame's order. */
#if defined(GANGSTAR_ANIM_WALK) && defined(__vita__)
#include "gangstar_redirect.h"
#include "utils/logger.h"
static float now;                       // the time given to every onAnimate
static uintptr_t base; static unsigned visits, animated, updated, walks;
static inline uint32_t aw_load(uint32_t at) { return *(const volatile uint32_t *)at; }
static inline void aw_store(uint32_t at, uint32_t value) { *(volatile uint32_t *)at = value; }
static inline void aw_fetch(uint32_t at) { __builtin_prefetch((const void *)at); }
#define NODE_ANIMATE 0x6976a0u          // ISceneNode::onAnimate: runs the animators at +228, unless flag 0x1000 is off
#define MESH_ANIMATE 0x7cb154u          // collada CMeshSceneNode::onAnimate: the same, then the mesh's own (slot 52)
#define EMPTY_MESH_ANIMATE 0x81b240u    // IMesh::onAnimate: returns
#define NODE_UPDATE 0x698d18u           // ISceneNode::updateAbsolutePositionInternal
static inline void aw_animate(uint32_t node) {
    const uint32_t to = aw_load(aw_load(node) + 24);
    if (to == base + NODE_ANIMATE || to == base + MESH_ANIMATE) {
        if (!(aw_load(node + 248) & 0x1000)) return;
        if (aw_load(node + 228) == node + 228) {        // no animators
            if (to == base + NODE_ANIMATE) return;
            const uint32_t mesh = aw_load(node + 268);
            if (mesh && aw_load(aw_load(mesh) + 52) == base + EMPTY_MESH_ANIMATE) return;
        }
    }
    ++animated;
    ((void (*)(uint32_t, float))to)(node, now);
}
static inline uint32_t aw_update(uint32_t node) {
    const uint32_t to = aw_load(aw_load(node) + 192);
    if (to == base + NODE_UPDATE) {
        const uint32_t parent = aw_load(node + 216);
        if (!(((parent ? aw_load(parent + 248) : 0) | aw_load(node + 248)) & 0x100)) return 0;   // neither moved
    }
    ++updated;
    return ((uint32_t (*)(uint32_t))to)(node);
}
#include "gangstar_anim_walk.h"

#define ORDERS 4u
static struct { uint32_t root; unsigned count; uint32_t node[AW_ORDER_MAX]; } orders[ORDERS];
__attribute__((used)) uint32_t gangstar_anim_walk(uint32_t root_hook, uint32_t end, const float *time) {
    static unsigned next; unsigned i = 0;
    while (i < ORDERS && orders[i].root != root_hook) ++i;
    if (i == ORDERS) { i = next++ % ORDERS; orders[i].root = root_hook; orders[i].count = 0; }
    const float outer = now; now = *time;
    const uint32_t count = aw_walk(root_hook, end, orders[i].node, &orders[i].count);
    now = outer; visits += count; ++walks;
    return count;
}
__attribute__((used)) static uint32_t leave;
// In place of the loop: r5 the first hook, r8 its parent, [sp, #12] the time, sl the visits.
__attribute__((naked, target("arm"))) static void walk_thunk(void) {
    __asm__ volatile(
        "mov r0, r5\n" "mov r1, r8\n" "ldr r2, [sp, #12]\n"
        "bl gangstar_anim_walk\n"
        "mov sl, r0\n" "movw ip, #:lower16:leave\n" "movt ip, #:upper16:leave\n" "ldr pc, [ip]\n");
}
void gangstar_anim_walk_install(void) {
    base = so_mod.text_base; leave = base + 0x67a504u;
    if (aw_load(leave) != 0xe59d3010u || !gangstar_redirect(0x67a4c8u, 0xe3550000u, walk_thunk, 0))
        l_warn("RIO_ANIM_WALK engine code not recognised");
}
void gangstar_anim_walk_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_ANIM_WALK per_frame_x10 walks=%u nodes=%u animate_calls=%u update_calls=%u", walks * 10 / frames, visits * 10 / frames, animated * 10 / frames, updated * 10 / frames);
    walks = visits = animated = updated = 0;
}
#endif
