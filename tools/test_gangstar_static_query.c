#include "gangstar_static_query.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static RioStaticQueryMemo memo;
static unsigned walks;
/* Stand-in for the KD-tree walk: one "triangle" per integer grid cell the box
 * touches in x, so a bigger box returns a superset of a smaller one inside it. */
static uint32_t walk(const float box[6], uint32_t *out, uint32_t cap) {
    ++walks;
    uint32_t n = 0;
    if (!(box[0] == box[0]) || !(box[3] == box[3])) return 0;   // NaN: nothing
    for (int x = (int)box[0] - 1; x <= (int)box[3] + 1 && n < cap; ++x) out[n++] = (uint32_t)(x + 1000);
    return n;
}
// One Update through the memo, as the hook does it; returns what was appended.
static uint32_t query(uintptr_t self, uintptr_t root, uint32_t margin, const float box[6], uint32_t *out, int *was_hit) {
    const RioStaticQueryEntry *hit = rio_static_query_lookup(&memo, self, root, margin, box);
    *was_hit = hit != NULL;
    if (hit) { memcpy(out, hit->uids, hit->count * 4); return hit->count; }
    float walked[6]; rio_static_query_enlarge(walked, box);
    uint32_t n = walk(walked, out, 8192);
    rio_static_query_store(&memo, self, root, margin, walked, out, n);
    return n;
}
static int contains_all(const uint32_t *set, uint32_t n, const uint32_t *sub, uint32_t m) {
    for (uint32_t i = 0; i < m; ++i) {
        uint32_t j = 0;
        while (j < n && set[j] != sub[i]) ++j;
        if (j == n) return 0;
    }
    return 1;
}

int main(void) {
    uint32_t out[8192], exact[8192];
    int hit;
    // The enlarged box adds 15% of the largest extent on every side.
    float b[6] = {0, 0, 0, 10, 2, 4}, e[6];
    rio_static_query_enlarge(e, b);
    assert(e[0] == -1.5f && e[1] == -1.5f && e[2] == -1.5f && e[3] == 11.5f && e[4] == 3.5f && e[5] == 5.5f);
    // First call walks; small moves inside the enlarged box reuse it, and every
    // reuse is a superset of what an exact walk of the moved box would return.
    query(0x100, 7, 1, b, out, &hit); assert(!hit && walks == 1);
    for (unsigned i = 1; i < RIO_STATIC_QUERY_REFRESH; ++i) {
        float moved[6] = {0.1f * i, 0, 0, 10 + 0.1f * i, 2, 4};
        if (moved[3] > 11.5f) break;
        uint32_t n = query(0x100, 7, 1, moved, out, &hit); assert(hit && walks == 1);
        uint32_t m = walk(moved, exact, 8192); --walks;
        assert(contains_all(out, n, exact, m));
    }
    // Leaving the enlarged box walks again.
    float far[6] = {5, 0, 0, 15, 2, 4};
    query(0x100, 7, 1, far, out, &hit); assert(!hit && walks == 2);
    query(0x100, 7, 1, far, out, &hit); assert(hit);
    // Every REFRESH-th reuse walks again.
    memo.refreshes = 0;
    for (unsigned i = 0; i < RIO_STATIC_QUERY_REFRESH; ++i) query(0x100, 7, 1, far, out, &hit);
    assert(memo.refreshes == 1);
    // Margin, tree and object are part of the key; NaN boxes never hit.
    query(0x100, 7, 2, far, out, &hit); assert(!hit);
    query(0x100, 8, 2, far, out, &hit); assert(!hit);
    query(0x200, 8, 2, far, out, &hit); assert(!hit);
    query(0x100, 8, 2, far, out, &hit); assert(hit);
    float nan_box[6] = {0.0f / 0.0f, 0, 0, 1, 1, 1};
    query(0x300, 8, 2, nan_box, out, &hit); assert(!hit);
    query(0x300, 8, 2, nan_box, out, &hit); assert(!hit);
    // Large results go to the large entries and are reused; too large are never reused.
    float wide[6] = {0, 0, 0, 1000, 1, 1};
    uint32_t n = query(0x400, 8, 2, wide, out, &hit); assert(!hit && n > RIO_STATIC_QUERY_MAX_UIDS && n <= RIO_STATIC_QUERY_LARGE_UIDS);
    uint32_t again = query(0x400, 8, 2, wide, out, &hit); assert(hit && again == n);
    float huge[6] = {0, 0, 0, 5000, 1, 1};
    unsigned big_before = memo.too_big;
    query(0x500, 8, 2, huge, out, &hit); assert(!hit && memo.too_big == big_before + 1);
    query(0x500, 8, 2, huge, out, &hit); assert(!hit);
    // An object moving from the small to the large class keeps a single entry.
    float small_box[6] = {0, 0, 0, 2, 1, 1};
    query(0x600, 8, 2, small_box, out, &hit);
    query(0x600, 8, 2, wide, out, &hit); assert(!hit);
    unsigned owners = 0;
    for (unsigned i = 0; i < RIO_STATIC_QUERY_ALL; ++i) owners += memo.entries[i].self == 0x600;
    assert(owners == 1);
    query(0x600, 8, 2, wide, out, &hit); assert(hit);
    // Least recently used small entries are replaced; recent ones stay.
    for (uintptr_t s = 0x1000; s < 0x1000 + RIO_STATIC_QUERY_ENTRIES * 2; ++s) {
        query(s, 8, 2, small_box, out, &hit);
        query(0x200, 8, 2, far, out, &hit);
    }
    query(0x200, 8, 2, far, out, &hit); assert(hit);
    // The grown box matches Update's arithmetic.
    float box[6] = {1.5f, -2.25f, 3.0f, 4.0f, 5.5f, -6.0f}, g[6];
    rio_static_query_grow(g, box, 0.75f);
    assert(g[0] == 0.75f && g[1] == -3.0f && g[2] == 2.25f && g[3] == 4.75f && g[4] == 6.25f && g[5] == -5.25f);
    puts("Static query memo: enlarged walks, superset reuse inside the box, refresh, keys, size classes, LRU and box growth passed");
    return 0;
}
