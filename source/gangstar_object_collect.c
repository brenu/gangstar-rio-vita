/* Cheaper collection of the objects to draw, with the same result.
 *
 * Scene tree (CSceneGraphTraversalBasedCuller::start, 0x6e5a4c): about 640
 * nodes are walked per frame, 130 have a visibility test and 20 register
 * something. The walk below makes the same visits in the same order, calling
 * the engine's own test and registration, without the calls per node.
 *
 * City blocks (CStreamedBatchSceneNode::onRegisterSceneNode, 0x413df0): every
 * visible segment looked up its segment, its batch, the batch's entry in the
 * node and the material's technique (two spin locks). All but the first are the
 * same for every segment of a batch, so they are kept during one pass.
 *
 * Both follow scattered pointers, mostly the same ones as in the previous
 * frame, so last frame's order is used to fetch them into the cache early. That
 * is only a hint: a stale one costs nothing and changes nothing. */
#if defined(GANGSTAR_OBJECT_COLLECT) && defined(__vita__)
#include "gangstar_fast_mod.h"
#include "gangstar_redirect.h"
#include "utils/logger.h"
#include <string.h>

#ifdef GANGSTAR_OCCLUSION
void gangstar_occlusion_pass(uintptr_t camera);
#endif
static inline uint32_t w(uintptr_t address) { return *(const volatile uint32_t *)address; }
static inline void put(uintptr_t address, uint32_t value) { *(volatile uint32_t *)address = value; }
static inline uintptr_t slot(uintptr_t object, uint32_t offset) { return w(w(object) + offset); }
static inline void fetch(uintptr_t address) { __builtin_prefetch((const void *)address); }

static unsigned visits, flat_visits, tests, block_calls, block_first, block_engine, segment_calls;
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
static unsigned checked_tests, checked_flat, checked_visits, checked_segments, checked_blocks, mismatched;
static void mismatch(const char *what, uint32_t engine, uint32_t mine) {
    if (mismatched++ < 8) l_warn("RIO_COLLECT mismatch %s engine=%08x mine=%08x", what, (unsigned)engine, (unsigned)mine);
}
#endif

/* ---- Scene tree ----
 * A node's place in its parent's list is at +4 (a hook: next, previous), its
 * parent at +216, its own list of children at +220, its flags at +248. */
#define NODE_PARENT 216u
#define NODE_CHILDREN 220u
#define NODE_FLAGS 248u
#define NO_OP_REGISTER 0x697608u      // ISceneNode::onRegisterSceneNode: return true
#define CAMERA_FRUSTUM 0x681814u      // CCameraSceneNode::getViewFrustum: return this + 320
#define FRUSTUM_TEST 0x6b0998u
#define FLATTEN_WALK 0x6ed5d4u
#define AHEAD 3u
#define ORDERS 64u   // one for each camera or view, and each subtree entirely in view
#define ORDER_MAX 1024u
typedef struct { uintptr_t table, context; } Visitor;
static uintptr_t visitor_tables[2];   // for the walk with tests, and the one without
static struct { uintptr_t root; unsigned count; uintptr_t node[ORDER_MAX]; } orders[ORDERS];

static uintptr_t *order_for(uintptr_t root, unsigned *known, unsigned *index) {
    static unsigned next;
    for (unsigned i = 0; i < ORDERS; ++i) if (orders[i].root == root) { *known = orders[i].count; *index = i; return orders[i].node; }
    const unsigned i = next++ % ORDERS;
    orders[i].root = root; *known = orders[i].count = 0; *index = i;
    return orders[i].node;
}
static inline void fetch_node(uintptr_t node) { fetch(node); fetch(node + NODE_PARENT); fetch(node + NODE_FLAGS); }

#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
static struct { uintptr_t hook; uint32_t result, flat_visits; } expected[ORDER_MAX];
static unsigned expected_count, expected_next, expected_visits; static int comparing;
#endif

/* Returns the number of nodes visited. `flat` is the engine's second walk
 * (0x6ed5d4), for what is below a node entirely in view: the same without the
 * tests. With `record`, only notes the tests. */
static uint32_t walk(uintptr_t root, uintptr_t context, uintptr_t frustum, int flat, int record) {
    const uint32_t base = so_mod.text_base;
    int (*const in_view)(uintptr_t, uint32_t, uintptr_t) = (int (*)(uintptr_t, uint32_t, uintptr_t))(base + FRUSTUM_TEST);
    const Visitor visitor = {visitor_tables[flat], context};
    unsigned known, index; uintptr_t *order = order_for(root, &known, &index);
    for (unsigned i = 1; i < AHEAD && i < known; ++i) fetch_node(order[i]);
    uintptr_t hook = root, last = 0; uint32_t count = 0;   // last: where this list of siblings ends
    for (;;) {
        const uintptr_t node = hook - 4;
        if (count + AHEAD < known) fetch_node(order[count + AHEAD]);
        if (count < ORDER_MAX) order[count] = node;
        ++count;
        const uint32_t flags = w(node + NODE_FLAGS);
        if ((flags & 24) == 24) {
            int result = 2;
            if (!flat && (flags & 3)) {
                result = in_view(frustum, flags & 3, ((uintptr_t (*)(uintptr_t))slot(node, 72))(node));
                if (!record) { ++tests; put(context + 4, w(context + 4) + 1); if (!result) put(context + 8, w(context + 8) + 1); }
            }
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
            const unsigned noted = expected_count;
            if (record && !flat && expected_count < ORDER_MAX) { expected[expected_count].hook = hook; expected[expected_count++].result = result; }
#endif
            if (result == 2) {
                const uintptr_t reg = slot(node, 92);
                if (!record && reg != base + NO_OP_REGISTER) {
                    Visitor v = visitor;
                    ((int (*)(uintptr_t, const Visitor *))reg)(node, &v);
                }
                const uintptr_t children = node + NODE_CHILDREN, first = w(children);
                if (first != children) { hook = first; last = children; continue; }
            } else if (result == 1) {
                const uint32_t below = walk(hook, context, frustum, 1, record);
                flat_visits += below;
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
                if (record && noted < ORDER_MAX) expected[noted].flat_visits = below;
#endif
            }
        }
        // Next sibling, or the next sibling of the closest ancestor that has one.
        if (hook == root) break;
        uintptr_t next = w(hook);
        while (next == last) {
            hook = w(hook - 4 + NODE_PARENT) + 4;
            if (hook == root) goto done;
            last = w(hook - 4 + NODE_PARENT) + NODE_CHILDREN;
            next = w(hook);
        }
        hook = next;
    }
done:
    orders[index].count = count < ORDER_MAX ? count : ORDER_MAX;
    return count;
}

#define TREE_ENTRY 0x6e5b2cu
#define TREE_EXIT 0x6e5c80u
// r: r0-r12, lr at the loop's entry. Returns where to continue.
uint32_t gangstar_collect_tree(uint32_t *r) {
    const uint32_t base = so_mod.text_base;
    const uintptr_t context = r[5], camera = w(context), root = r[7];
    r[11] = 1;                                                   // the instruction replaced
    if (!camera || !root || slot(camera, 316) != base + CAMERA_FRUSTUM) return base + TREE_ENTRY + 4;
    const uintptr_t frustum = camera + 320;
    visitor_tables[0] = w(r[6] + 0x29e0) + 8; visitor_tables[1] = w(r[6] + 0x2d2c) + 8;
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
    expected_count = expected_next = 0;
    expected_visits = walk(root, context, frustum, 0, 1);
    comparing = 1;
    return base + TREE_ENTRY + 4;                                // the engine walks; compared as it goes
#else
#ifdef GANGSTAR_HIDDEN_CHECK
    { void gangstar_hidden_check_event(const char *, unsigned, unsigned); gangstar_hidden_check_event("walk", root, camera); }
#endif
#ifdef GANGSTAR_OCCLUSION
    gangstar_occlusion_pass(camera);
#endif
    const uint32_t count = walk(root, context, frustum, 0, 0);
    visits += count; r[11] = count;
    return base + TREE_EXIT;
#endif
}
#define COLLECT_THUNK(name, handler, before_leaving) \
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
COLLECT_THUNK(tree_thunk, gangstar_collect_tree, "")

#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
static int check_cull(uintptr_t *hook, uintptr_t context) {
    const int result = ((int (*)(uintptr_t *, uintptr_t))(so_mod.text_base + 0x6e59b4u))(hook, context);
    if (comparing) {
        const unsigned i = expected_next++;
        ++checked_tests;
        if (i < ORDER_MAX) {
            if (i >= expected_count) mismatch("extra test", *hook, i);
            else if (expected[i].hook != *hook) mismatch("order", *hook, expected[i].hook);
            else if (expected[i].result != (uint32_t)result) mismatch("visibility", result, expected[i].result);
        }
    }
    return result;
}
static uint32_t check_flat(uintptr_t *hook, uintptr_t context) {
    const uint32_t count = ((uint32_t (*)(uintptr_t *, uintptr_t))(so_mod.text_base + FLATTEN_WALK))(hook, context);
    const unsigned i = expected_next - 1;
    checked_flat += count;
    if (comparing && i < expected_count && expected[i].flat_visits != count) mismatch("visits in view", count, expected[i].flat_visits);
    return count;
}
uint32_t gangstar_collect_tree_exit(uint32_t *r) {
    if (comparing) {
        comparing = 0; checked_visits += r[11];
        if (r[11] != expected_visits) mismatch("visits", r[11], expected_visits);
        if (expected_count < ORDER_MAX && expected_next != expected_count) mismatch("tests", expected_next, expected_count);
    }
    return so_mod.text_base + TREE_EXIT + 4;
}
COLLECT_THUNK(tree_exit_thunk, gangstar_collect_tree_exit, "ldr r3, [sp, #44]\n")
#endif

/* ---- City blocks ---- */
#define GET_SEGMENT 0x3fdc00u
#define REGISTER 0x413df0u
#define SEGMENTS_MAX 512u
typedef uintptr_t (*GetSegment)(uintptr_t mesh, uint32_t id);
typedef uint32_t (*Register)(uintptr_t node, uint32_t id);
static uintptr_t engine_get_segment, engine_register, frame_address;
static struct { uintptr_t bucket, entry, segment, box; } seen[SEGMENTS_MAX];
static unsigned seen_count, seen_known, pass;

// boost::unordered_map: buckets at +20, their number at +24, and a sentinel in
// the bucket after the last. Links point past the key and value.
static inline uintptr_t find(uintptr_t map, uint32_t key, uint32_t key_back, RioMod *mod) {
    const uintptr_t buckets = w(map + 20);
    uintptr_t entry = w(buckets + gangstar_fast_mod(mod, key, w(map + 24)) * 4);
    while (entry && w(entry - key_back) != key) entry = w(entry);
    return entry;
}
static RioMod segment_mod, batch_mod, state_mod;

static uintptr_t get_segment(uintptr_t mesh, uint32_t id) {
    ++segment_calls;
    const unsigned at = seen_count++;
    if (at + 6 < seen_known) {   // each step needs what the one before it brought in
        fetch(seen[at + 6].bucket); fetch(seen[at + 6].entry - 8);
        fetch(seen[at + 3].segment + 8); fetch(seen[at + 3].segment + 40); fetch(seen[at + 3].box);
    }
    const uintptr_t map = mesh + 100, buckets = w(map + 20), bucket = buckets + gangstar_fast_mod(&segment_mod, id, w(map + 24)) * 4;
    uintptr_t entry = w(bucket);
    while (entry && w(entry - 8) != id) entry = w(entry);
    const uintptr_t segment = entry ? w(entry - 4) : 0;
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
    const uintptr_t theirs = ((GetSegment)engine_get_segment)(mesh, id);
    ++checked_segments; if (theirs != segment) mismatch("segment", theirs, segment);
#endif
    if (at < SEGMENTS_MAX) {
        seen[at].bucket = bucket; seen[at].entry = entry; seen[at].segment = segment;
        seen[at].box = segment ? w(segment + 8) : 0;
    }
    return segment;
}
// Stands in for the call that starts each pass over the blocks.
static uint32_t start_pass(uintptr_t mesh) {
    ++pass; seen_known = seen_count < SEGMENTS_MAX ? seen_count : SEGMENTS_MAX; seen_count = 0;
    return ((uint32_t (*)(uintptr_t))(so_mod.text_base + 0x401384u))(mesh);
}

typedef struct { unsigned pass; uint32_t frame, batch; uintptr_t node, state; } Known;
static Known batches[64];

/* The case where the batch is opaque and is already on this frame's list: the
 * engine only adds the segment to the batch's running totals. Returns 0, with
 * nothing changed that the engine would not redo, when it is not that case. */
static int add_to_batch(uintptr_t node, uint32_t id) {
    const uintptr_t mesh = w(node + 264), entry = find(mesh + 100, id, 8, &segment_mod);
    if (!entry) return 1;
    const uintptr_t segment = w(entry - 4);
    if (!segment) return 1;
    const uint32_t batch_id = *(const uint16_t *)(segment + 44), frame = w(frame_address);
    Known *k = &batches[batch_id & 63];
    if (k->pass != pass || k->batch != batch_id || k->node != node || k->frame != frame) {
        if (!*(const uint8_t *)(node + 308) || w(node + 340) != frame) return 0;
        const uintptr_t batch_entry = find(mesh + 64, batch_id, 8, &batch_mod);
        const uintptr_t batch = batch_entry ? w(batch_entry - 4) : 0, link = find(node + 268, batch_id, 24, &state_mod);
        if (!batch || !link || ((int (*)(uintptr_t))(so_mod.text_base + 0x402c04u))(batch)) return 0;
        const uintptr_t state = link - 24;
        if (w(state + 4) != frame) {
            if (!w(batch + 84)) { put(state + 12, 0); put(state + 20, 0); }
            put(state + 4, frame); put(state + 8, 0); put(state + 16, 0);
        }
        ++block_first;
        k->pass = pass; k->batch = batch_id; k->node = node; k->frame = frame; k->state = state;
    }
    *(uint16_t *)(segment + 42) = (uint16_t)frame;
    put(k->state + 8, w(k->state + 8) ^ id); put(k->state + 16, w(k->state + 16) + 1);
    return 1;
}
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
typedef struct { uint32_t state[6], node, segment; } Totals;
static void totals(uintptr_t node, uintptr_t segment, uintptr_t state, Totals *t, int restore) {
    if (restore) {
        memcpy((void *)state, t->state, sizeof(t->state)); put(node + 340, t->node); *(uint16_t *)(segment + 42) = (uint16_t)t->segment;
    } else { memcpy(t->state, (const void *)state, sizeof(t->state)); t->node = w(node + 340); t->segment = *(const uint16_t *)(segment + 42); }
}
#endif
static uint32_t register_block(uintptr_t node, uint32_t id) {
    ++block_calls;
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
    const uintptr_t mesh = w(node + 264), entry = find(mesh + 100, id, 8, &segment_mod), segment = entry ? w(entry - 4) : 0;
    const uintptr_t link = segment ? find(node + 268, *(const uint16_t *)(segment + 44), 24, &state_mod) : 0;
    if (!link) return ((Register)engine_register)(node, id);
    Totals before, mine, engine;
    totals(node, segment, link - 24, &before, 0);
    const int handled = add_to_batch(node, id);
    totals(node, segment, link - 24, &mine, 0);
    totals(node, segment, link - 24, &before, 1);
    const uint32_t result = ((Register)engine_register)(node, id);
    totals(node, segment, link - 24, &engine, 0);
    if (handled) {
        ++checked_blocks;
        if (result != 1) mismatch("block result", result, 1);
        for (unsigned i = 0; i < sizeof(mine) / 4; ++i)
            if (((uint32_t *)&mine)[i] != ((uint32_t *)&engine)[i]) mismatch("block totals", ((uint32_t *)&engine)[i], ((uint32_t *)&mine)[i]);
    }
    return result;
#else
    if (add_to_batch(node, id)) return 1;
    ++block_engine;
    return ((Register)engine_register)(node, id);
#endif
}

void gangstar_object_collect_install(void) {
    const uint32_t base = so_mod.text_base;
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
    if (!gangstar_redirect(TREE_EXIT, 0xe59d302cu, tree_exit_thunk, 0) || !gangstar_redirect(0x6e5b94u, 0xebffff86u, check_cull, 1) ||
        !gangstar_redirect(0x6e5da4u, w(base + 0x6e5da4u), check_flat, 1)) {
        l_warn("RIO_COLLECT tree not recognised: not checking"); return; }
#endif
    if (!gangstar_redirect(TREE_ENTRY, 0xe3a0b001u, tree_thunk, 0)) l_warn("RIO_COLLECT tree not recognised: left to the engine");
    // Without the pass marker nothing may be remembered, so it goes first.
    if (w(base + 0x413e60u) != 0xe79f3003u || !gangstar_redirect(0x466484u, 0xebfe6bbeu, start_pass, 1)) {
        l_warn("RIO_COLLECT blocks not recognised: left to the engine"); return; }
    frame_address = w(base + 0x413e68u + w(base + 0x41404cu));
    if (!(engine_get_segment = gangstar_wrap(GET_SEGMENT, 0xe92d4010u, get_segment)) || !(engine_register = gangstar_wrap(REGISTER, 0xe92d47f0u, register_block)))
        l_warn("RIO_COLLECT block lookups not recognised: left to the engine");
}
void gangstar_object_collect_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_COLLECT per_frame nodes=%u flat_nodes=%u tests=%u segments=%u blocks=%u first_of_batch=%u engine=%u", visits / frames, flat_visits / frames, tests / frames,
        segment_calls / frames, block_calls / frames, block_first / frames, block_engine / frames);
#ifdef GANGSTAR_OBJECT_COLLECT_VERIFY
    l_warn("RIO_COLLECT verify visits=%u flat=%u tests=%u segments=%u blocks=%u mismatched=%u", checked_visits, checked_flat, checked_tests, checked_segments,
        checked_blocks, mismatched);
#endif
    visits = flat_visits = tests = segment_calls = block_calls = block_first = block_engine = 0;
}
#endif
