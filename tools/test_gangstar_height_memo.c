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
    // Unaligned slots fall back to a byte compare with the same answers.
    static unsigned char raw[RIO_HEIGHT_SLOT_BYTES + 1]; memcpy(raw + 1, slot, sizeof(slot));
    assert(rio_height_slot_equal(raw + 1, slot)); raw[300] ^= 4; assert(!rio_height_slot_equal(raw + 1, slot));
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
    puts("Height memo: hashed slot index under churn, exact-input reuse with stored steps, slot/position/radius misses, periodic refresh and LRU eviction passed");
}
