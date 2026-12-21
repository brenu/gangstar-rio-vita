#include "gangstar_find_random.h"
#include <assert.h>
#include <stdio.h>

#define R RIO_FIND_RANDOM_RETRY_US

int main(void) {
    RioFindRandom t = {0};
    // First scan always runs.
    assert(!rio_find_random_skip(&t, 0x1000, 0));
    // Empty scan: wait one retry interval, then scan again.
    rio_find_random_result(&t, 0x1000, 0, 0);
    assert(rio_find_random_skip(&t, 0x1000, 1));
    assert(rio_find_random_skip(&t, 0x1000, R - 1));
    assert(!rio_find_random_skip(&t, 0x1000, R));
    // Another command is independent.
    assert(!rio_find_random_skip(&t, 0x2000, 5));
    // A second empty scan restarts the wait from its own time.
    rio_find_random_result(&t, 0x1000, R, 0);
    assert(rio_find_random_skip(&t, 0x1000, 2 * R - 1));
    assert(!rio_find_random_skip(&t, 0x1000, 2 * R));
    // A success frees the slot: a new command at the same address scans at once.
    rio_find_random_result(&t, 0x1000, 2 * R, 1);
    assert(!rio_find_random_skip(&t, 0x1000, 2 * R + 1));
    // Success without a slot records nothing.
    rio_find_random_result(&t, 0x3000, 0, 1);
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i) assert(t.slot[i].command != 0x3000);
    // Freed slots are reused before evicting.
    RioFindRandom u = {0};
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i) rio_find_random_result(&u, 0x100 + i * 4, 0, 0);
    rio_find_random_result(&u, 0x104, 0, 1);
    rio_find_random_result(&u, 0x900, 0, 0);
    assert(u.next == 0);
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i) if (i != 1) assert(rio_find_random_skip(&u, 0x100 + i * 4, 1));
    assert(rio_find_random_skip(&u, 0x900, 1));
    // Full table: oldest insertion is evicted, and the evicted command scans at once.
    rio_find_random_result(&u, 0xa00, 0, 0);
    assert(rio_find_random_skip(&u, 0xa00, 1));
    unsigned waiting = 0;
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i) waiting += rio_find_random_skip(&u, 0x100 + i * 4, 1);
    assert(waiting == RIO_FIND_RANDOM_SLOTS - 2);
    // A null command is never recorded.
    RioFindRandom z = {0};
    rio_find_random_result(&z, 0, 0, 0);
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i) assert(!z.slot[i].command);
    puts("gangstar_find_random: passed");
    return 0;
}
