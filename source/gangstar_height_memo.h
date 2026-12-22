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
 * the stored steps, when the slot is byte-identical to the slot the stored
 * call left behind. That is checked with a 64-bit hash of the slot's 616 bytes
 * (two independent 32-bit lanes) instead of a stored copy: a hit then reads
 * only the live slot, and the table is ~10 KB instead of ~170 KB, which did
 * not stay in cache (the copy compare cost ~1.5% of the frame thread at the
 * end area, 21 Dec 2026). A false match needs a 64-bit collision. Every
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
    uint32_t after[2];                    // hash of the slot the stored call left behind
} RioHeightMemoEntry;
typedef struct {
    RioHeightMemoEntry entries[RIO_HEIGHT_MEMO_ENTRIES];
    uint16_t index[RIO_HEIGHT_MEMO_ENTRIES * 2u];   // entry + 1; 0 empty, 0xffff removed
    uint32_t age, tombstones;
    unsigned hits, misses, refreshes, stored;
} RioHeightMemo;

// Hash of a slot's bytes, two independent 32-bit lanes, 4 bytes at a time.
static inline uint32_t rio_height_rotl(uint32_t x, unsigned r) { return (x << r) | (x >> (32 - r)); }
static inline void rio_height_slot_hash(const void *slot, uint32_t out[2]) {
    uint32_t h1 = 0x811c9dc5u, h2 = 0x2545f491u;
    const unsigned char *b = slot;
    for (unsigned i = 0; i < RIO_HEIGHT_SLOT_BYTES; i += 4) {
        uint32_t w;
        if ((uintptr_t)slot & 3) memcpy(&w, b + i, 4); else w = *(const uint32_t *)(const void *)(b + i);
        h1 = rio_height_rotl((h1 ^ w) * 0x9e3779b1u, 15);
        h2 = rio_height_rotl(h2 + w * 0x85ebca77u, 13) * 5u + 0xe6546b64u;
    }
    h1 ^= h1 >> 16; h1 *= 0x85ebca6bu; h1 ^= h1 >> 13; h1 *= 0xc2b2ae35u; h1 ^= h1 >> 16;
    h2 ^= h2 >> 15; h2 *= 0x2c1b3c6du; h2 ^= h2 >> 12; h2 *= 0x297a2d39u; h2 ^= h2 >> 15;
    out[0] = h1; out[1] = h2;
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
    if (!e || e->radius != radius || memcmp(e->pos, pos, sizeof(e->pos))) { ++m->misses; return NULL; }
    uint32_t now[2]; rio_height_slot_hash(slot_now, now);
    if (now[0] != e->after[0] || now[1] != e->after[1]) { ++m->misses; return NULL; }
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
    rio_height_slot_hash(slot_after, e->after);
    e->result = result; e->steps = steps; e->age = ++m->age; ++m->stored;
}
#endif
