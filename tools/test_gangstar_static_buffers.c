// When may city geometry be drawn in place? Bookkeeping only.
#include <assert.h>
#include <stdio.h>
#include "gangstar_static_buffers.h"
#include "gangstar_startup_trampoline.h"
// An allocator like the engine's: one-unit pieces, and a request that does not fit gives back what it took.
static RioStaticAllocator city; static unsigned room, tries, frame_now, waited;
static void wait_more(uint32_t frames) { waited += frames; }
static void give_back(uintptr_t allocator, uintptr_t units) { (void)allocator; room += units; }
static uintptr_t take(uintptr_t allocator, uint32_t range, uint32_t units, const void *data) {
    (void)range; (void)data;
    assert(++tries < 1000);               // a retry that never ends froze the game
    if (units <= room) { room -= units; return units; }
    uintptr_t taken = room; room = 0;
    rio_blocks_free(&city, allocator, taken, frame_now);   // the engine calls its own free, which is hooked
    return 0;
}
// Remembering which ranges are ready must never change an answer, nor lose a flush.
static uint8_t dirty[2][300]; static unsigned which; static uintptr_t pool_at;
static void clean(uintptr_t from, uint32_t bytes) { for (uint32_t i = (from - pool_at) / RIO_STATIC_PAGE; i <= (from + bytes - 1 - pool_at) / RIO_STATIC_PAGE; ++i) dirty[which][i] = 0; }
static unsigned seed = 7; static unsigned pick(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 12) % n; }
static void remembering(void) {
    static RioStaticPool a, b; const uint32_t bytes = 300 * RIO_STATIC_PAGE - 77; unsigned drawn = 0, hits = 0; uint32_t f = 0xffffff00u;
    pool_at = 0x83000010u; rio_pool_start(&a, pool_at, bytes, f); rio_pool_start(&b, pool_at, bytes, f);
    for (unsigned i = 0; i < 300; ++i) dirty[0][i] = dirty[1][i] = 1;
    uintptr_t mesh[40][2]; for (unsigned m = 0; m < 40; ++m) { mesh[m][0] = pool_at + pick(bytes - 9000); mesh[m][1] = mesh[m][0] + 1 + pick(m & 1 ? 9000 : (unsigned)(pool_at + bytes - mesh[m][0])); }
    for (unsigned step = 0; step < 300000; ++step) {
        if (!pick(40)) ++f;
        const unsigned what = pick(400); const uintptr_t at = pool_at + pick(bytes - 600), to = at + 1 + pick(600);
        if (what < 2) { rio_pool_touched(&a, at, to, f); rio_pool_touched(&b, at, to, f); for (uint32_t i = (at - pool_at) / RIO_STATIC_PAGE; i <= (to - 1 - pool_at) / RIO_STATIC_PAGE; ++i) dirty[0][i] = dirty[1][i] = 1; }
        else if (what == 2 && !pick(20)) { rio_pool_moved(&a, at, to, f); rio_pool_moved(&b, at, to, f); }
        else {
            const uintptr_t *m = mesh[pick(40)]; uint32_t newest, n; uintptr_t from;
            const int plain = rio_pool_settled(&a, m[0], m[1], f, &newest);
            which = 0; if (plain) while (rio_pool_unflushed(&a, m[0], m[1], &from, &n)) clean(from, n);
            const uint32_t first = (m[0] - pool_at) / RIO_STATIC_PAGE, last = (m[1] - 1 - pool_at) / RIO_STATIC_PAGE;
            const typeof(b.known[0]) *k = &b.known[(first * 31u + last) & (RIO_STATIC_KNOWN - 1)];
            hits += k->valid && k->first == first && k->last == last && k->changes == rio_pool_changes(&b, first, last);
            which = 1; assert(rio_pool_ready(&b, m[0], m[1], f, clean) == plain);
            if (plain) { ++drawn; for (uint32_t i = first; i <= last; ++i) assert(!dirty[1][i]); }
        }
    }
    assert(drawn > 20000 && hits > 5000 && hits < drawn);
    printf("remembered ranges: %u draws in place, %u from memory, every answer and flush as before\n", drawn, hits);
}
int main(void) {
    remembering();
    // The engine functions it listens to can all be hooked.
    const uint32_t starts[8][2] = {{0xe92d4ff0u, 0xe24dd064u}, {0xe92d4ff0u, 0xe2514000u}, {0xe92d4ff0u, 0xe24dd044u}, {0xe92d4070u, 0xe1a04000u}, {0xe92d41f0u, 0xe1a04003u}, {0xe92d4030u, 0xe5d0c01bu}, {0xe92d45f0u, 0xe24dd00cu}, {0xe92d4030u, 0xe2515000u}}, none[2] = {0, 0};
    uint32_t code[6];
    for (unsigned i = 0; i < 8; ++i) assert(rio_startup_trampoline(code, 0x98000000u, starts[i], none) && code[1] == starts[i][1]);
    assert(!rio_startup_trampoline(code, 0x98000000u, (const uint32_t[2]){0xe92d4030u, 0xe25f5000u}, none));   // reads pc
    // The city's buffer: a write only unsettles the pages it touches.
    static RioStaticPool pool;
    const uintptr_t at = 0x83000010u; uint32_t newest, f = 0xfffffffau;   // the frame counter may wrap

    rio_pool_start(&pool, at, RIO_STATIC_PAGE * RIO_STATIC_PAGES + 1, f); assert(!pool.begin);
    rio_pool_start(&pool, at, RIO_STATIC_PAGE * 10 + 1, f); assert(pool.begin == at);
    assert(!rio_pool_settled(&pool, at, pool.end, f + 7, &newest) && rio_pool_settled(&pool, at, pool.end, f + 8, &newest) && newest == f);
    // Each page is flushed once after it was written, and never past the end.
    uintptr_t from; uint32_t bytes;
    assert(rio_pool_unflushed(&pool, at + 9 * RIO_STATIC_PAGE, pool.end, &from, &bytes) && from == at + 9 * RIO_STATIC_PAGE && from + bytes == pool.end);
    assert(rio_pool_unflushed(&pool, at, pool.end, &from, &bytes) && from == at && bytes == 9 * RIO_STATIC_PAGE && !rio_pool_unflushed(&pool, at, pool.end, &from, &bytes));
    rio_pool_written(&pool, at + 2 * RIO_STATIC_PAGE, at + 2 * RIO_STATIC_PAGE + 1, f); rio_pool_written(&pool, at + 5 * RIO_STATIC_PAGE, at + 5 * RIO_STATIC_PAGE + 1, f);
    assert(rio_pool_unflushed(&pool, at, pool.end, &from, &bytes) && from == at + 2 * RIO_STATIC_PAGE && bytes == RIO_STATIC_PAGE);
    assert(rio_pool_unflushed(&pool, at, pool.end, &from, &bytes) && from == at + 5 * RIO_STATIC_PAGE && !rio_pool_unflushed(&pool, at, pool.end, &from, &bytes));
    rio_pool_drawn(&pool, at + 100, at + 4000, f + 20); rio_pool_drawn(&pool, at + 90, at + 5000, f + 20);   // one mesh
    assert(pool.next == 1);
    assert(!rio_pool_written(&pool, at + 3 * RIO_STATIC_PAGE, at + 3 * RIO_STATIC_PAGE + 1, f + 21));
    assert(rio_pool_settled(&pool, at, at + 3 * RIO_STATIC_PAGE, f + 22, &newest) && !rio_pool_settled(&pool, at, at + 3 * RIO_STATIC_PAGE + 1, f + 22, &newest));
    assert(newest == f + 21 && rio_pool_settled(&pool, at + 4 * RIO_STATIC_PAGE, pool.end, f + 22, &newest));
    // Same page, but not the drawn bytes: nobody waits. The drawn bytes: until four frames later.
    assert(!rio_pool_written(&pool, at - 100, at + 90, f + 20) && rio_pool_written(&pool, at - 100, at + 91, f + 20) == 1);
    assert(rio_pool_written(&pool, at + 4999, pool.end, f + 23) == 4 && !rio_pool_written(&pool, at + 5000, pool.end, f + 23));
    assert(!rio_pool_written(&pool, at, pool.end, f + 24));
    assert(!rio_pool_written(&pool, at - 100, at, f + 20) && !rio_pool_written(&pool, pool.end, pool.end + 9, f + 20));
    // After waiting for the GPU, only what this frame draws can be in the way.
    pool.finished = f + 23; assert(!rio_pool_written(&pool, at, pool.end, f + 23));
    rio_pool_drawn(&pool, at + 100, at + 200, f + 23); assert(rio_pool_written(&pool, at, pool.end, f + 23) == 1);
    // More draws than it can remember: assume the worst.
    for (unsigned i = 0; i < RIO_STATIC_RANGES; ++i) rio_pool_drawn(&pool, at + 1000 + i * 8, at + 1004 + i * 8, f + 25);
    assert(rio_pool_written(&pool, at + 9000, at + 9001, f + 25) == 1 && !rio_pool_written(&pool, at + 9000, at + 9001, f + 29));
    // Another thread's write unsettles its pages, and asks nobody to wait.
    rio_pool_start(&pool, at, RIO_STATIC_PAGE * 4, f); rio_pool_touched(&pool, at - 9, at + 1, f + 30); rio_pool_touched(&pool, at - 9, at, f + 30);
    assert(!rio_pool_settled(&pool, at, at + 1, f + 31, &newest) && rio_pool_settled(&pool, at + RIO_STATIC_PAGE, pool.end, f + 31, &newest));
    // Vertices moved in place: that page is copied for a while, and only that page.
    rio_pool_start(&pool, at, RIO_STATIC_PAGE * 4, f); rio_pool_moved(&pool, at + RIO_STATIC_PAGE, at + RIO_STATIC_PAGE + 1, f + 1); rio_pool_moved(&pool, at - 9, at, f + 1);
    assert(rio_pool_settled(&pool, at, at + RIO_STATIC_PAGE, f + 9, &newest) && rio_pool_settled(&pool, at + 2 * RIO_STATIC_PAGE, pool.end, f + 9, &newest));
    assert(!rio_pool_settled(&pool, at, at + RIO_STATIC_PAGE + 1, f + RIO_STATIC_RESTLESS, &newest) && rio_pool_settled(&pool, at, pool.end, f + 1 + RIO_STATIC_RESTLESS, &newest));
    // Asking whether the GPU reads a range is not a write.
    rio_pool_drawn(&pool, at + 100, at + 200, f + 700);
    assert(rio_pool_busy(&pool, at + 150, at + 151, f + 701) == 2 && !rio_pool_busy(&pool, at + 150, at + 151, f + 704) && rio_pool_settled(&pool, at, pool.end, f + 701, &newest));
    // Dropped blocks: in order, five frames later, or all at once when room is needed.
    static RioStaticFrees q; uintptr_t who, what;
    assert(!rio_frees_take(&q, f, 1, &who, &what) && rio_frees_put(&q, 1, 10, f) && rio_frees_put(&q, 1, 11, f + 2));
    assert(!rio_frees_take(&q, f + 4, 0, &who, &what) && rio_frees_take(&q, f + 5, 0, &who, &what) && who == 1 && what == 10);
    assert(!rio_frees_take(&q, f + 6, 0, &who, &what) && rio_frees_take(&q, f + 6, 1, &who, &what) && what == 11 && !rio_frees_take(&q, f + 99, 1, &who, &what));
    for (unsigned i = 0; i < RIO_STATIC_FREES; ++i) assert(rio_frees_put(&q, 2, i, f));
    assert(!rio_frees_put(&q, 2, 999, f));
    for (unsigned i = 0; i < RIO_STATIC_FREES; ++i) assert(rio_frees_take(&q, f + 5, 0, &who, &what) && what == i);
    // Out of room, with and without dropped blocks waiting: it ends, and nothing is lost.
    city.wait = wait_more; city.free = give_back; city.alloc = take; room = 100; frame_now = f;
    assert(!rio_blocks_alloc(&city, 1, 0, 101, 0, f) && room == 100 && tries == 1 && city.queue.put == city.queue.taken);
    for (unsigned i = 0; i < 40; ++i) assert(rio_blocks_alloc(&city, 1, 0, 2, 0, f) == 2);
    for (unsigned i = 0; i < 40; ++i) rio_blocks_free(&city, 1, 2, f);
    assert(room == 20 && city.queue.put - city.queue.taken == 40);
    assert(!rio_blocks_alloc(&city, 1, 0, 50, 0, f + 1) && city.early == 0 && waited == 0 && room == 20);   // the engine's turn first
    assert(rio_blocks_alloc(&city, 1, 3, 50, 0, f + 1) == 50 && city.early == 1 && city.queue.put - city.queue.taken == 24 && room == 2 && waited == 4);   // oldest first, no more than needed; they had rested one frame of five
    tries = waited = 0; assert(!rio_blocks_alloc(&city, 1, 0, 99, 0, f + 1) && tries == 1 && !rio_blocks_alloc(&city, 1, 0, 99, 0, f + 1) && room == 50 && tries == 4 && waited == 8 && !city.allocating);
    rio_blocks_free(&city, 1, 50, f + 1); assert(room == 50); assert(rio_blocks_alloc(&city, 1, 0, 100, 0, f + 6) == 100 && room == 0 && waited == 8);   // rested: no waiting
    printf("static buffers: ok\n");
    return 0;
}
