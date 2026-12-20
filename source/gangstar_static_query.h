/* Static collision query memo (GANGSTAR_STATIC_QUERY_MEMO).
 *
 * PhysicAttributes::Update(this, int dt, const aabbox3d &box) is called once
 * per frame for each vehicle, character and projectile, and once for the
 * camera. It counts down a timer in the object, stores box grown by a margin
 * in a global, and walks the static collision KD-tree with it, appending every
 * collidable triangle of each leaf it reaches to a global list. Once a frame,
 * UpdateStaticCollisions creates a Box2D fixture for each listed triangle that
 * has none and deletes the fixtures of triangles no longer listed.
 *
 * So the list only decides which static triangle fixtures exist near moving
 * objects, and a superset is harmless: a few fixtures appear slightly early or
 * go slightly late. On a miss the memo walks the tree with the box enlarged by
 * a slack (a fraction of the box's own size, so no world unit is assumed) and
 * remembers that enlarged box. While later boxes stay inside it, the stored
 * triangles are appended instead of walking the tree. Every
 * RIO_STATIC_QUERY_REFRESH-th reuse walks it anyway, which bounds staleness
 * should a triangle's type ever change. */
#ifndef GANGSTAR_STATIC_QUERY_H
#define GANGSTAR_STATIC_QUERY_H
#include <stdint.h>
#include <string.h>

#ifndef RIO_STATIC_QUERY_ENTRIES
#define RIO_STATIC_QUERY_ENTRIES 96u      // small entries
#endif
#ifndef RIO_STATIC_QUERY_LARGE_ENTRIES
#define RIO_STATIC_QUERY_LARGE_ENTRIES 4u // the camera and big vehicles
#endif
#define RIO_STATIC_QUERY_MAX_UIDS 256u
#define RIO_STATIC_QUERY_LARGE_UIDS 4096u
#ifndef RIO_STATIC_QUERY_REFRESH
#define RIO_STATIC_QUERY_REFRESH 16u
#endif
#ifndef RIO_STATIC_QUERY_SLACK
#define RIO_STATIC_QUERY_SLACK 0.15f      // of the box's largest extent, on every side
#endif
#define RIO_STATIC_QUERY_ALL (RIO_STATIC_QUERY_ENTRIES + RIO_STATIC_QUERY_LARGE_ENTRIES)

typedef struct {
    uintptr_t self, root;               // self 0: free
    uint32_t margin;
    float box[6];                       // the enlarged box the stored walk used
    uint32_t count, capacity, reuses, age;
    uint32_t *uids;
} RioStaticQueryEntry;

typedef struct {
    RioStaticQueryEntry entries[RIO_STATIC_QUERY_ALL];
    uint32_t small[RIO_STATIC_QUERY_ENTRIES][RIO_STATIC_QUERY_MAX_UIDS];
    uint32_t large[RIO_STATIC_QUERY_LARGE_ENTRIES][RIO_STATIC_QUERY_LARGE_UIDS];
    uint32_t age;
    int ready;
    unsigned hits, misses, refreshes, too_big, appended, walked;
} RioStaticQueryMemo;

static inline void rio_static_query_init(RioStaticQueryMemo *m) {
    if (m->ready) return;
    for (unsigned i = 0; i < RIO_STATIC_QUERY_ALL; ++i) {
        RioStaticQueryEntry *e = &m->entries[i];
        int large = i >= RIO_STATIC_QUERY_ENTRIES;
        e->uids = large ? m->large[i - RIO_STATIC_QUERY_ENTRIES] : m->small[i];
        e->capacity = large ? RIO_STATIC_QUERY_LARGE_UIDS : RIO_STATIC_QUERY_MAX_UIDS;
    }
    m->ready = 1;
}

static inline RioStaticQueryEntry *rio_static_query_find(RioStaticQueryMemo *m, uintptr_t self) {
    for (unsigned i = 0; i < RIO_STATIC_QUERY_ALL; ++i)
        if (m->entries[i].self == self) return &m->entries[i];
    return NULL;
}

static inline int rio_static_query_inside(const float outer[6], const float box[6]) {
    for (unsigned i = 0; i < 3; ++i)
        if (!(box[i] >= outer[i] && box[3 + i] <= outer[3 + i])) return 0;   // NaN never fits
    return 1;
}

// The box to walk on a miss: box enlarged by the slack on every side.
static inline void rio_static_query_enlarge(float out[6], const float box[6]) {
    float extent = 0.0f;
    for (unsigned i = 0; i < 3; ++i) { float d = box[3 + i] - box[i]; if (d > extent) extent = d; }
    float slack = extent * RIO_STATIC_QUERY_SLACK;
    if (!(slack > 0.0f)) slack = 0.0f;
    for (unsigned i = 0; i < 3; ++i) { out[i] = box[i] - slack; out[3 + i] = box[3 + i] + slack; }
}

// A stored answer covering this box, or NULL: walk the enlarged box and store.
static inline const RioStaticQueryEntry *rio_static_query_lookup(RioStaticQueryMemo *m, uintptr_t self,
    uintptr_t root, uint32_t margin, const float box[6]) {
    rio_static_query_init(m);
    RioStaticQueryEntry *e = rio_static_query_find(m, self);
    if (!e || e->root != root || e->margin != margin || e->count > e->capacity ||
        !rio_static_query_inside(e->box, box)) { ++m->misses; return NULL; }
    if (++e->reuses >= RIO_STATIC_QUERY_REFRESH) { e->reuses = 0; ++m->refreshes; return NULL; }
    e->age = ++m->age; ++m->hits; m->appended += e->count;
    return e;
}

// The least recently used entry of one size class.
static inline RioStaticQueryEntry *rio_static_query_victim(RioStaticQueryMemo *m, int large) {
    unsigned first = large ? RIO_STATIC_QUERY_ENTRIES : 0;
    unsigned last = large ? RIO_STATIC_QUERY_ALL : RIO_STATIC_QUERY_ENTRIES;
    RioStaticQueryEntry *e = &m->entries[first];
    for (unsigned i = first; i < last; ++i) {
        if (!m->entries[i].self) return &m->entries[i];
        if (m->entries[i].age < e->age) e = &m->entries[i];
    }
    return e;
}

// After a real walk of `walked` (the enlarged box): remember what it appended.
static inline void rio_static_query_store(RioStaticQueryMemo *m, uintptr_t self, uintptr_t root, uint32_t margin,
    const float walked[6], const uint32_t *uids, uint32_t count) {
    rio_static_query_init(m);
    ++m->walked;
    int large = count > RIO_STATIC_QUERY_MAX_UIDS;
    RioStaticQueryEntry *e = rio_static_query_find(m, self);
    if (e && (e->capacity > RIO_STATIC_QUERY_MAX_UIDS) != large) { e->self = 0; e = NULL; }   // wrong size class
    if (!e) e = rio_static_query_victim(m, large);
    e->reuses = 0;
    e->self = self; e->root = root; e->margin = margin; memcpy(e->box, walked, sizeof(e->box));
    e->age = ++m->age;
    if (count > e->capacity) { e->count = UINT32_MAX; ++m->too_big; return; }   // never reused
    e->count = count; memcpy(e->uids, uids, count * sizeof(uint32_t));
}

// The global box Update stores: box grown by the margin on every side.
static inline void rio_static_query_grow(float out[6], const float box[6], float margin) {
    for (unsigned i = 0; i < 3; ++i) { out[i] = box[i] - margin; out[3 + i] = box[3 + i] + margin; }
}
#endif
