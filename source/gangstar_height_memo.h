/* Height query memo (GANGSTAR_HEIGHT_MEMO).
 *
 * PhysicAttributes::SetHeightAttributes(this, pos, PhysicInfo &slot, float radius,
 * int &steps) finds the triangle under `pos` (starting from the one cached in
 * the slot) and then reads every triangle within `radius` to compute the
 * ground attributes it stores in the slot. On dense terrain that is 40-110
 * triangles per query, and parked cars and helicopters repeat the identical
 * query every frame: ~15,900 triangles per frame at one spot (hardware,
 * 30 Nov 2026), ~7 ms of a 48 ms frame.
 *
 * Its only outputs are the slot (offsets < 616), the return value, `steps`
 * (incremented once per step) and per-query loop stamps in the triangle table;
 * it reads the static terrain mesh. So the same slot contents, position and
 * radius give the same outputs: a memo hit returns the stored value and adds
 * the stored steps, when the slot is byte-identical to the stored copy. Every
 * RIO_HEIGHT_MEMO_REFRESH-th reuse calls the original anyway, bounding
 * staleness if streamed terrain under a slot changes. Skipping a call also
 * skips its loop stamps, which can only make the engine's "already visited"
 * check fire less often. */
#ifndef GANGSTAR_HEIGHT_MEMO_H
#define GANGSTAR_HEIGHT_MEMO_H
#include <stdint.h>
#include <string.h>

#define RIO_HEIGHT_SLOT_BYTES 616u
#ifndef RIO_HEIGHT_MEMO_ENTRIES
#define RIO_HEIGHT_MEMO_ENTRIES 256u
#endif
#ifndef RIO_HEIGHT_MEMO_REFRESH
#define RIO_HEIGHT_MEMO_REFRESH 16u
#endif

typedef struct {
    uintptr_t slot;                       // PhysicInfo address (0: free)
    uint32_t pos[3], radius, result, steps, reuses, age;
    unsigned char after[RIO_HEIGHT_SLOT_BYTES] __attribute__((aligned(4)));
} RioHeightMemoEntry;
typedef struct {
    RioHeightMemoEntry entries[RIO_HEIGHT_MEMO_ENTRIES];
    uint16_t index[RIO_HEIGHT_MEMO_ENTRIES * 2u];   // entry + 1; 0 empty, 0xffff removed
    uint32_t age, tombstones;
    unsigned hits, misses, refreshes, stored;
} RioHeightMemo;

// Slot comparison, 4 bytes at a time: newlib's memcmp compares bytes one by
// one and cost ~2% of the frame thread at ~108 queries per frame (hardware).
static inline int rio_height_slot_equal(const void *a, const void *b) {
    if (((uintptr_t)a | (uintptr_t)b) & 3) return !memcmp(a, b, RIO_HEIGHT_SLOT_BYTES);
    const uint32_t *x = a, *y = b;
    for (unsigned i = 0; i < RIO_HEIGHT_SLOT_BYTES / 4; ++i) if (x[i] != y[i]) return 0;
    return 1;
}
// Slot -> entry: open-addressed index (twice the entries, linear probing) instead of
// scanning every entry; the scan cost ~2% of the frame thread at ~108 queries per frame.
#define RIO_HEIGHT_MEMO_INDEX (RIO_HEIGHT_MEMO_ENTRIES * 2u)
static inline unsigned rio_height_memo_hash(uintptr_t slot) {
    uint32_t h = (uint32_t)slot * 2654435761u;
    return (h >> 16) % RIO_HEIGHT_MEMO_INDEX;
}
static inline RioHeightMemoEntry *rio_height_memo_entry(RioHeightMemo *m, uintptr_t slot) {
    for (unsigned n = 0, i = rio_height_memo_hash(slot); n < RIO_HEIGHT_MEMO_INDEX; ++n, i = (i + 1) % RIO_HEIGHT_MEMO_INDEX) {
        uint16_t e = m->index[i];
        if (!e) return NULL;                                   // empty: not present
        if (e != 0xffff && m->entries[e - 1].slot == slot) return &m->entries[e - 1];
    }
    return NULL;
}
static inline void rio_height_memo_index_remove(RioHeightMemo *m, uintptr_t slot) {
    for (unsigned n = 0, i = rio_height_memo_hash(slot); n < RIO_HEIGHT_MEMO_INDEX; ++n, i = (i + 1) % RIO_HEIGHT_MEMO_INDEX) {
        uint16_t e = m->index[i];
        if (!e) return;
        if (e != 0xffff && m->entries[e - 1].slot == slot) { m->index[i] = 0xffff; return; }   // tombstone
    }
}
static inline void rio_height_memo_index_add(RioHeightMemo *m, uintptr_t slot, unsigned entry) {
    for (unsigned n = 0, i = rio_height_memo_hash(slot); n < RIO_HEIGHT_MEMO_INDEX; ++n, i = (i + 1) % RIO_HEIGHT_MEMO_INDEX)
        if (!m->index[i] || m->index[i] == 0xffff) { m->index[i] = (uint16_t)(entry + 1); return; }
}

// A reusable answer for this query, or NULL (then call the original and store).
static inline const RioHeightMemoEntry *rio_height_memo_lookup(RioHeightMemo *m, uintptr_t slot,
    const uint32_t pos[3], uint32_t radius, const void *slot_now) {
    RioHeightMemoEntry *e = rio_height_memo_entry(m, slot);
    if (!e || e->radius != radius || memcmp(e->pos, pos, sizeof(e->pos)) ||
        !rio_height_slot_equal(e->after, slot_now)) { ++m->misses; return NULL; }
    if (++e->reuses >= RIO_HEIGHT_MEMO_REFRESH) { e->reuses = 0; ++m->refreshes; return NULL; }
    e->age = ++m->age; ++m->hits;
    return e;
}

// After a real call: remember its inputs and outputs (evicting the least recently used).
static inline void rio_height_memo_store(RioHeightMemo *m, uintptr_t slot, const uint32_t pos[3], uint32_t radius,
    const void *slot_after, uint32_t result, uint32_t steps) {
    RioHeightMemoEntry *e = rio_height_memo_entry(m, slot);
    if (!e) {
        e = &m->entries[0];
        for (unsigned i = 0; i < RIO_HEIGHT_MEMO_ENTRIES; ++i) {
            if (!m->entries[i].slot) { e = &m->entries[i]; break; }
            if (m->entries[i].age < e->age) e = &m->entries[i];
        }
        if (e->slot) { rio_height_memo_index_remove(m, e->slot); ++m->tombstones; }
        if (m->tombstones > RIO_HEIGHT_MEMO_ENTRIES / 2) {     // rebuild: keep probe chains short
            memset(m->index, 0, sizeof(m->index)); m->tombstones = 0;
            for (unsigned i = 0; i < RIO_HEIGHT_MEMO_ENTRIES; ++i)
                if (m->entries[i].slot && &m->entries[i] != e) rio_height_memo_index_add(m, m->entries[i].slot, i);
        }
        e->reuses = 0;
        rio_height_memo_index_add(m, slot, (unsigned)(e - m->entries));
    }
    e->slot = slot; memcpy(e->pos, pos, sizeof(e->pos)); e->radius = radius;
    memcpy(e->after, slot_after, RIO_HEIGHT_SLOT_BYTES);
    e->result = result; e->steps = steps; e->age = ++m->age; ++m->stored;
}
#endif
