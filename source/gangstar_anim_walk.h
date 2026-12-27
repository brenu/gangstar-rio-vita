#ifndef GANGSTAR_ANIM_WALK_H
#define GANGSTAR_ANIM_WALK_H
/* The loop of SAnimateAndUpdateAbsolutePositionTraversal::traverse (0x67a4c8 to
 * 0x67a504): same visits, same order, same reads after each call, because a call
 * may change the tree. The includer defines aw_load, aw_store, aw_fetch,
 * aw_animate (vtable slot 24) and aw_update (slot 192).
 *
 * A node's hook (next, previous) is at +4, parent at +216, children list at +220,
 * flags at +248. order: last frame's visits, only a hint for early fetches. */
#include <stdint.h>
#define AW_AHEAD 4u
#define AW_ORDER_MAX 1536u
#define AW_MOVED 0x100u        // the node moved: its children must be placed again
static inline void aw_fetch_node(uint32_t node) { aw_fetch(node); aw_fetch(node + 216); aw_fetch(node + 248); aw_fetch(node + 268); }
// root_hook: the first node's hook; end: that node's parent (or 0). Returns the visits.
static uint32_t aw_walk(uint32_t root_hook, uint32_t end, uint32_t *order, unsigned *known_count) {
    const unsigned known = *known_count;
    for (unsigned i = 1; i < AW_AHEAD && i < known; ++i) aw_fetch_node(order[i]);
    uint32_t hook = root_hook, list = aw_load(root_hook), parent = end, count = 0;   // list: where these siblings end
    for (;;) {
        const uint32_t node = hook - 4;
        if (count + AW_AHEAD < known) aw_fetch_node(order[count + AW_AHEAD]);
        if (count < AW_ORDER_MAX) order[count] = node;
        ++count;
        const uint32_t flags = aw_load(node + 248);
        if ((flags & 0x2000) && (flags & 24) != 24) {
            hook = aw_load(hook);                       // hidden, and may stay as it is: nor its children
        } else {
            aw_animate(node);
            if (aw_update(node)) aw_store(node + 248, aw_load(node + 248) | AW_MOVED);
            parent = node; hook = aw_load(node + 220); list = node + 220;
        }
        if (hook == list) {
            for (;;) {                                  // the children of `parent` are done
                if (parent == end) goto done;
                const uint32_t above = aw_load(parent + 216);
                hook = aw_load(parent + 4);
                list = above + 220;
                aw_store(parent + 248, aw_load(parent + 248) & ~AW_MOVED);
                parent = above;
                if (hook != list) break;
            }
        }
        if (parent == end) break;
    }
done:
    *known_count = count < AW_ORDER_MAX ? count : AW_ORDER_MAX;
    return count;
}
#endif
