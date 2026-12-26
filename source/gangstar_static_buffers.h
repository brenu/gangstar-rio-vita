#ifndef GANGSTAR_STATIC_BUFFERS_H
#define GANGSTAR_STATIC_BUFFERS_H
#include <stdint.h>
/* Which parts of the city's vertex buffer have settled. Pure bookkeeping: no
 * engine or GPU access, so it can be tested on the PC. */
#define RIO_STATIC_IN_FLIGHT 4u           // frames the GPU may still read a drawn range
#define RIO_STATIC_SETTLE 8u              // frames without a write before drawing in place
#define RIO_STATIC_RESTLESS 600u          // the same after the engine moved vertices where they are: it will again
/* The streamed city shares one buffer of several MB, written piece by piece
 * while driving, so its writes are tracked per 2 KB page. */
#define RIO_STATIC_PAGE 2048u
#define RIO_STATIC_PAGES 8192u
#define RIO_STATIC_RANGES 512u            // power of two
typedef struct {
    uintptr_t begin, end;                 // 0 = no such buffer
    _Atomic uint32_t written[RIO_STATIC_PAGES];
    _Atomic uint32_t moved[RIO_STATIC_PAGES];    // when vertices were last moved in place
    _Atomic uint8_t flushed[RIO_STATIC_PAGES];   // the CPU cache holds nothing newer than memory
    // What was drawn in place lately, exactly: neighbours often share a page.
    struct { uintptr_t begin, end; uint32_t frame; } ranges[RIO_STATIC_RANGES];
    uint32_t next, finished;              // finished: every frame before this one has left the GPU
} RioStaticPool;
// Another thread wrote here. Which pages is all that matters: see the delayed frees.
static inline void rio_pool_touched(RioStaticPool *p, uintptr_t begin, uintptr_t end, uint32_t frame) {
    if (begin < p->begin) begin = p->begin;
    if (end > p->end) end = p->end;
    if (!p->begin || begin >= end) return;
    for (uint32_t i = (begin - p->begin) / RIO_STATIC_PAGE, last = (end - 1 - p->begin) / RIO_STATIC_PAGE; i <= last; ++i) { p->written[i] = frame; p->flushed[i] = 0; }
}
// Billboards and broken objects are changed where they are, over and over: copied until they rest.
static inline void rio_pool_moved(RioStaticPool *p, uintptr_t begin, uintptr_t end, uint32_t frame) {
    if (begin < p->begin) begin = p->begin;
    if (end > p->end) end = p->end;
    if (!p->begin || begin >= end) return;
    for (uint32_t i = (begin - p->begin) / RIO_STATIC_PAGE, last = (end - 1 - p->begin) / RIO_STATIC_PAGE; i <= last; ++i) p->moved[i] = frame;
}
static inline void rio_pool_start(RioStaticPool *p, uintptr_t begin, uint32_t size, uint32_t frame) {
    p->begin = p->end = 0; p->finished = frame; p->next = 0;
    for (unsigned i = 0; i < RIO_STATIC_RANGES; ++i) p->ranges[i].begin = p->ranges[i].end = 0;
    if (!size || size > RIO_STATIC_PAGE * RIO_STATIC_PAGES) return;
    for (uint32_t i = 0; i <= (size - 1) / RIO_STATIC_PAGE; ++i) { p->written[i] = frame; p->moved[i] = frame - RIO_STATIC_RESTLESS; p->flushed[i] = 0; }
    p->end = begin + size; p->begin = begin;
}
// The range must lie inside the pool. Returns 1 when all of it has settled; *newest gets its last write.
static inline int rio_pool_settled(const RioStaticPool *p, uintptr_t begin, uintptr_t end, uint32_t frame, uint32_t *newest) {
    uint32_t youngest = UINT32_MAX; int restless = 0;
    for (uint32_t i = (begin - p->begin) / RIO_STATIC_PAGE, last = (end - 1 - p->begin) / RIO_STATIC_PAGE; i <= last; ++i) {
        uint32_t age = frame - p->written[i];
        if (age < youngest) youngest = age;
        if (frame - p->moved[i] < RIO_STATIC_RESTLESS) restless = 1;
    }
    *newest = frame - youngest;
    return youngest >= RIO_STATIC_SETTLE && !restless;
}
// Takes the next run of pages in the range that must be flushed before the GPU reads them. 0 = none left.
static inline int rio_pool_unflushed(RioStaticPool *p, uintptr_t begin, uintptr_t end, uintptr_t *from, uint32_t *bytes) {
    uint32_t i = (begin - p->begin) / RIO_STATIC_PAGE, last = (end - 1 - p->begin) / RIO_STATIC_PAGE, first;
    while (i <= last && p->flushed[i]) ++i;
    if (i > last) return 0;
    for (first = i; i <= last && !p->flushed[i]; ++i) p->flushed[i] = 1;
    *from = p->begin + first * RIO_STATIC_PAGE; *bytes = (i - first) * RIO_STATIC_PAGE;
    if (*from + *bytes > p->end) *bytes = p->end - *from;
    return 1;
}
static inline void rio_pool_drawn(RioStaticPool *p, uintptr_t begin, uintptr_t end, uint32_t frame) {
    if (p->next) {   // the attributes of one mesh overlap: one range
        typeof(p->ranges[0]) *last = &p->ranges[(p->next - 1) & (RIO_STATIC_RANGES - 1)];
        if (last->frame == frame && begin <= last->end && last->begin <= end) {
            if (begin < last->begin) last->begin = begin;
            if (end > last->end) last->end = end;
            return;
        }
    }
    typeof(p->ranges[0]) *r = &p->ranges[p->next++ & (RIO_STATIC_RANGES - 1)];
    r->begin = begin; r->end = end; r->frame = frame;
}
/* Any range; the part inside the pool counts. Returns 0 when the GPU is not
 * reading it, or 1 + the age in frames of the latest draw that does. */
static inline unsigned rio_pool_busy(const RioStaticPool *p, uintptr_t begin, uintptr_t end, uint32_t frame) {
    unsigned busy = 0;
    if (begin < p->begin) begin = p->begin;
    if (end > p->end) end = p->end;
    if (!p->begin || begin >= end) return 0;
    for (uint32_t n = 1; n <= RIO_STATIC_RANGES && n <= p->next; ++n) {   // newest first
        const typeof(p->ranges[0]) *r = &p->ranges[(p->next - n) & (RIO_STATIC_RANGES - 1)];
        uint32_t age = frame - r->frame;
        if (age >= RIO_STATIC_IN_FLIGHT || (int32_t)(r->frame - p->finished) < 0) return 0;
        if (begin < r->end && r->begin < end) { busy = 1 + age; break; }
        if (n == RIO_STATIC_RANGES) busy = 1 + age;   // older draws are no longer known: assume the worst
    }
    return busy;
}
static inline unsigned rio_pool_written(RioStaticPool *p, uintptr_t begin, uintptr_t end, uint32_t frame) {
    rio_pool_touched(p, begin, end, frame);
    return rio_pool_busy(p, begin, end, frame);
}
/* Dropped blocks wait here before their space is used again, so nothing new is
 * written over vertices the GPU may still be reading. */
#define RIO_STATIC_FREES 256u             // power of two
#define RIO_STATIC_FREE_DELAY 5u          // frames: one that may still be listing it, and those in flight
typedef struct {
    struct { uintptr_t allocator, blocks; uint32_t frame; } entries[RIO_STATIC_FREES];
    uint32_t put, taken;
} RioStaticFrees;
static inline int rio_frees_put(RioStaticFrees *q, uintptr_t allocator, uintptr_t blocks, uint32_t frame) {
    if (q->put - q->taken == RIO_STATIC_FREES) return 0;
    typeof(q->entries[0]) *e = &q->entries[q->put++ & (RIO_STATIC_FREES - 1)];
    e->allocator = allocator; e->blocks = blocks; e->frame = frame;
    return 1;
}
// Oldest first. `all`: also those that have not waited long enough.
static inline int rio_frees_take(RioStaticFrees *q, uint32_t frame, int all, uintptr_t *allocator, uintptr_t *blocks) {
    if (q->put == q->taken) return 0;
    const typeof(q->entries[0]) *e = &q->entries[q->taken & (RIO_STATIC_FREES - 1)];
    if (!all && frame - e->frame < RIO_STATIC_FREE_DELAY) return 0;
    *allocator = e->allocator; *blocks = e->blocks; ++q->taken;
    return 1;
}
/* The engine's own allocate and free, with that wait in between. All of it
 * runs under the batcher's lock. */
typedef struct {
    RioStaticFrees queue;
    void (*free)(uintptr_t allocator, uintptr_t blocks);
    uintptr_t (*alloc)(uintptr_t allocator, uint32_t range, uint32_t bytes, const void *data);
    void (*wait)(uint32_t frames);        // until that many more frames have passed, or long enough
    int allocating;
    uint32_t early;                       // releases that could not wait
    uint32_t refused;                     // first failures, left to the engine
    uint32_t failed_bytes; const void *failed_data;
} RioStaticAllocator;
static inline void rio_blocks_release(RioStaticAllocator *a, uint32_t frame, int all, unsigned count) {
    uintptr_t allocator, blocks;
    while (count-- && rio_frees_take(&a->queue, frame, all, &allocator, &blocks)) a->free(allocator, blocks);
}
static inline void rio_blocks_free(RioStaticAllocator *a, uintptr_t allocator, uintptr_t blocks, uint32_t frame) {
    if (!blocks) return;
    // An allocation that runs out of room gives back what it had taken. Never drawn, so it need not
    // wait; and it must not: each retry below would refill the queue it is emptying, forever.
    if (a->allocating) { a->free(allocator, blocks); return; }
    rio_blocks_release(a, frame, 0, UINT32_MAX);
    if (!rio_frees_put(&a->queue, allocator, blocks, frame)) { ++a->early; rio_blocks_release(a, frame, 1, 1); rio_frees_put(&a->queue, allocator, blocks, frame); }
}
static inline uintptr_t rio_blocks_alloc(RioStaticAllocator *a, uintptr_t allocator, uint32_t range, uint32_t bytes, const void *data, uint32_t frame) {
    rio_blocks_release(a, frame, 0, UINT32_MAX);
    a->allocating = 1;
    uintptr_t blocks = a->alloc(allocator, range, bytes, data);
    /* No room: the engine first moves the batch to another range of addresses,
     * which copies nothing, and asks again. Only then is it worth cutting the
     * wait short: what has waited longest may make some room. */
    const int again = a->failed_bytes == bytes && a->failed_data == data;
    a->failed_bytes = 0; a->failed_data = 0;
    if (!blocks && !again) { ++a->refused; a->failed_bytes = bytes; a->failed_data = data; }
    while (!blocks && again && a->queue.put != a->queue.taken) {
        ++a->early; rio_blocks_release(a, frame, 1, 16);
        // Oldest first, so the last one released is the one that rested least.
        const uint32_t rested = frame - a->queue.entries[(a->queue.taken - 1) & (RIO_STATIC_FREES - 1)].frame;
        if (rested < RIO_STATIC_FREE_DELAY) a->wait(RIO_STATIC_FREE_DELAY - rested);
        blocks = a->alloc(allocator, range, bytes, data);
    }
    a->allocating = 0;
    return blocks;
}
#endif
