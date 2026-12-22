// Host test for the height query memo: exact-match reuse, slot/position/radius checks,
// periodic refresh, stored step counts and LRU eviction.
#define RIO_HEIGHT_MEMO_ENTRIES 4
#define RIO_HEIGHT_MEMO_REFRESH 4
#include "gangstar_height_memo.h"
#include <assert.h>
#include <stdio.h>

static RioHeightMemo memo;
int main(void) {
    unsigned char slot[RIO_HEIGHT_SLOT_BYTES] __attribute__((aligned(4))); for (unsigned i = 0; i < sizeof(slot); ++i) slot[i] = (unsigned char)i;
    uint32_t pos[3] = {0x46000000, 0xc6000000, 0x43000000}, radius = 0x430e4000;
    uintptr_t key = (uintptr_t)slot;
    assert(!rio_height_memo_lookup(&memo, key, pos, radius, slot) && memo.misses == 1);
    rio_height_memo_store(&memo, key, pos, radius, slot, 0x449a0000, 52);
    const RioHeightMemoEntry *e = rio_height_memo_lookup(&memo, key, pos, radius, slot);
    assert(e && e->result == 0x449a0000 && e->steps == 52 && memo.hits == 1);
    // Any change in the inputs or the slot's bytes is a miss.
    uint32_t moved[3] = {pos[0], pos[1], pos[2] + 1};
    assert(!rio_height_memo_lookup(&memo, key, moved, radius, slot));
    assert(!rio_height_memo_lookup(&memo, key, pos, radius + 1, slot));
    slot[600] ^= 1; assert(!rio_height_memo_lookup(&memo, key, pos, radius, slot)); slot[600] ^= 1;
    slot[0] ^= 0x80; assert(!rio_height_memo_lookup(&memo, key, pos, radius, slot)); slot[0] ^= 0x80;
    slot[615] ^= 1; assert(!rio_height_memo_lookup(&memo, key, pos, radius, slot)); slot[615] ^= 1;
    // Every single-bit change anywhere in the slot changes the hash.
    uint32_t base[2], h[2]; rio_height_slot_hash(slot, base);
    for (unsigned i = 0; i < RIO_HEIGHT_SLOT_BYTES; ++i)
        for (unsigned bit = 0; bit < 8; ++bit) {
            slot[i] ^= (unsigned char)(1u << bit); rio_height_slot_hash(slot, h); slot[i] ^= (unsigned char)(1u << bit);
            assert(h[0] != base[0] && h[1] != base[1]);
        }
    // Swapping two words (same bytes, other order) changes it too.
    { uint32_t a, b; memcpy(&a, slot + 8, 4); memcpy(&b, slot + 12, 4); memcpy(slot + 8, &b, 4); memcpy(slot + 12, &a, 4);
      rio_height_slot_hash(slot, h); assert(h[0] != base[0] || h[1] != base[1]);
      memcpy(slot + 8, &a, 4); memcpy(slot + 12, &b, 4); }
    // Unaligned slots hash through memcpy to the same value.
    static unsigned char raw[RIO_HEIGHT_SLOT_BYTES + 1]; memcpy(raw + 1, slot, sizeof(slot));
    rio_height_slot_hash(raw + 1, h); assert(h[0] == base[0] && h[1] == base[1]);
    // Every RIO_HEIGHT_MEMO_REFRESH-th reuse asks for a real call.
    unsigned refreshed = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (!rio_height_memo_lookup(&memo, key, pos, radius, slot)) { ++refreshed; rio_height_memo_store(&memo, key, pos, radius, slot, 0x449a0000, 52); }
    assert(refreshed == 2 && memo.refreshes == 2);
    // A new store for the slot replaces its answer.
    rio_height_memo_store(&memo, key, pos, radius, slot, 0x449b0000, 9);
    e = rio_height_memo_lookup(&memo, key, pos, radius, slot); assert(e && e->result == 0x449b0000 && e->steps == 9);
    // LRU: four other slots evict the least recently used one.
    unsigned char others[4][RIO_HEIGHT_SLOT_BYTES] = {{0}};
    for (unsigned i = 0; i < 4; ++i) rio_height_memo_store(&memo, (uintptr_t)others[i], pos, radius, others[i], i, 1);
    assert(!rio_height_memo_entry(&memo, key));
    for (unsigned i = 0; i < 4; ++i) assert(rio_height_memo_entry(&memo, (uintptr_t)others[i]));
    // Many slots churning through the table: every present slot is always found, evicted ones never.
    static unsigned char pool[64][RIO_HEIGHT_SLOT_BYTES] __attribute__((aligned(4)));
    for (unsigned round = 0; round < 50; ++round)
        for (unsigned i = 0; i < 64; ++i) {
            uintptr_t k = (uintptr_t)pool[(i * 7 + round) % 64];
            rio_height_memo_store(&memo, k, pos, radius, (const void *)k, round, i);
            RioHeightMemoEntry *found = rio_height_memo_entry(&memo, k);
            assert(found && found->slot == k && found->result == round);
            unsigned present = 0;
            for (unsigned j = 0; j < 64; ++j) {
                RioHeightMemoEntry *x = rio_height_memo_entry(&memo, (uintptr_t)pool[j]);
                if (x) { assert(x->slot == (uintptr_t)pool[j]); ++present; }
            }
            assert(present <= RIO_HEIGHT_MEMO_ENTRIES);
        }
    puts("Height memo: slot hash bit sensitivity and alignment, hashed slot index under churn, exact-input reuse with stored steps, slot/position/radius misses, periodic refresh and LRU eviction passed");
}
