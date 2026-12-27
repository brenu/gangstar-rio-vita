#include "gangstar_archive_cache.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed = PTHREAD_COND_INITIALIZER;
static int entered, unblock, probe_done;

static RioArchiveCache cache;
static const uint64_t length = UINT64_C(2119380688);
struct Source { unsigned archive, calls; int fail, interrupt; };
static unsigned char value(uint64_t at, unsigned archive) {
    return (unsigned char)((at * 131) ^ (at >> 9) ^ (at >> 18) ^ (archive * 73));
}
static ssize_t backing(void *context, void *destination, size_t size, uint64_t offset) {
    struct Source *s = context; ++s->calls;
    if (s->interrupt) { s->interrupt = 0; errno = EINTR; return -1; }
    if (s->fail) { errno = EIO; return -1; }
    if (offset >= length) return 0;
    if (size > length - offset) size = length - offset;
    if (size > 4096) size = 4096; // exercise successful short backing reads
    for (size_t i = 0; i < size; ++i) ((unsigned char *)destination)[i] = value(offset + i, s->archive);
    return (ssize_t)size;
}
static void check(struct Source *source, uint64_t offset, size_t count) {
    unsigned char bytes[4096]; assert(count <= sizeof(bytes));
    size_t expected = offset >= length ? 0 : count;
    if (offset < length && expected > length - offset) expected = length - offset;
    assert(rio_archive_cache_read(&cache, source->archive, length, bytes, count,
        offset, backing, source) == (ssize_t)expected);
    for (size_t i = 0; i < expected; ++i) assert(bytes[i] == value(offset + i, source->archive));
}
static void check_large(struct Source *source, uint64_t offset, size_t count) {
    unsigned char *bytes = malloc(count); assert(bytes);
    assert(rio_archive_cache_read(&cache, source->archive, length, bytes, count, offset, backing, source) == (ssize_t)count);
    for (size_t i = 0; i < count; ++i) assert(bytes[i] == value(offset + i, source->archive));
    free(bytes);
}
static void *worker(void *argument) {
    struct Source s = {.archive = (unsigned)(uintptr_t)argument};
    for (unsigned i = 0; i < 100; ++i)
        check(&s, ((uint64_t)i * 77117 + s.archive * 113) % (8 * 1024 * 1024), 1000);
    return NULL;
}
static ssize_t blocked_backing(void *context, void *destination, size_t size, uint64_t offset) {
    pthread_mutex_lock(&gate_lock);
    entered = 1;
    pthread_cond_broadcast(&gate_changed);
    while (!unblock) pthread_cond_wait(&gate_changed, &gate_lock);
    pthread_mutex_unlock(&gate_lock);
    return backing(context, destination, size, offset);
}
static void *blocked_worker(void *unused) {
    (void)unused;
    struct Source s = {0}; unsigned char byte;
    assert(rio_archive_cache_read(&cache, 0, length, &byte, 1,
        (RIO_CACHE_BLOCKS + 300) * RIO_CACHE_BLOCK_SIZE, blocked_backing, &s) == 1);
    assert(byte == value((RIO_CACHE_BLOCKS + 300) * RIO_CACHE_BLOCK_SIZE, 0));
    return NULL;
}
static void *probe_worker(void *unused) {
    (void)unused;
    struct Source s = {0};
    check(&s, (RIO_CACHE_BLOCKS + 301) * RIO_CACHE_BLOCK_SIZE, 1);
    pthread_mutex_lock(&gate_lock);
    probe_done = 1; pthread_cond_broadcast(&gate_changed);
    pthread_mutex_unlock(&gate_lock);
    return NULL;
}
int main(void) {
    void *small=malloc(RIO_CACHE_BLOCK_SIZE);assert(small);
    assert(rio_archive_cache_init_blocks(&cache,small,0)==EINVAL);
    assert(rio_archive_cache_init_blocks(&cache,small,RIO_CACHE_BLOCKS+1)==EINVAL);
    assert(!rio_archive_cache_init_blocks(&cache,small,1));
    struct Source limited={0};
    check(&limited,0,1);check(&limited,RIO_CACHE_BLOCK_SIZE,1);check(&limited,0,1);
    assert(cache.block_count==1 && rio_archive_cache_stats(&cache).fills==3);
    pthread_cond_destroy(&cache.changed);pthread_mutex_destroy(&cache.lock);free(small);
    void *memory = malloc(RIO_CACHE_BLOCKS * RIO_CACHE_BLOCK_SIZE); assert(memory);
    assert(!rio_archive_cache_init(&cache, memory));
    struct Source a = {0}, b = {.archive = 1}, reopened = {0};
    check(&a, RIO_CACHE_BLOCK_SIZE - 17, 93);
    RioArchiveStats stats = rio_archive_cache_stats(&cache);
    // A boundary-straddling read fills both blocks with ONE physical read.
    assert(stats.fills == 2 && stats.miss_bytes == 17 && stats.hit_bytes == 76);
    check(&reopened, RIO_CACHE_BLOCK_SIZE - 17, 93);
    assert(reopened.calls == 0); // independent handles reuse the archive blocks
    check(&b, RIO_CACHE_BLOCK_SIZE - 17, 93);
    assert(b.calls > 0); // main/patch cannot alias at the same offset
    check(&a, length - 10, 30); check(&a, length, 10);
    unsigned char byte;
    a.fail = 1;
    assert(rio_archive_cache_read(&cache, 0, length, &byte, 1,
        100 * RIO_CACHE_BLOCK_SIZE, backing, &a) == -1);
    a.fail = 0; a.interrupt = 1;
    check(&a, 100 * RIO_CACHE_BLOCK_SIZE, 1); // failed fill was not published
    for (unsigned i = 0; i <= RIO_CACHE_BLOCKS; ++i) check(&a, i * RIO_CACHE_BLOCK_SIZE, 1);
    unsigned before = a.calls;
    check(&a, 0, 1); assert(a.calls > before); // oldest block evicted
    pthread_t workers[4];
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&workers[i], NULL, worker, (void *)(uintptr_t)(i & 1)));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(workers[i], NULL));
    // A blocked disk fill must not block an independent cold block's fill.
    pthread_t blocked, probe;
    assert(!pthread_create(&blocked, NULL, blocked_worker, NULL));
    pthread_mutex_lock(&gate_lock);
    while (!entered) pthread_cond_wait(&gate_changed, &gate_lock);
    pthread_mutex_unlock(&gate_lock);
    assert(!pthread_create(&probe, NULL, probe_worker, NULL));
    struct timespec deadline; clock_gettime(CLOCK_REALTIME, &deadline); deadline.tv_sec += 2;
    pthread_mutex_lock(&gate_lock);
    while (!probe_done)
        if (pthread_cond_timedwait(&gate_changed, &gate_lock, &deadline) == ETIMEDOUT) break;
    int independent = probe_done;
    unblock = 1; pthread_cond_broadcast(&gate_changed);
    pthread_mutex_unlock(&gate_lock);
    assert(!pthread_join(blocked, NULL)); assert(!pthread_join(probe, NULL));
    assert(independent);
    assert(rio_archive_cache_read(&cache, 0, length, NULL, 1, 0, backing, &a) == -1 && errno == EFAULT);

    // Protected range: hot small reads survive a flood of other reads, within the limit.
    {
        const uint64_t base = UINT64_C(919706398), end = UINT64_C(964450762);
        rio_archive_cache_protect(&cache, 0, base, end, 4);
        struct Source p = {.archive = 0};
        check(&p, base + 100, 1000); check(&p, base + 5 * RIO_CACHE_BLOCK_SIZE + 7, 1000);
        (void)rio_archive_cache_stats(&cache);
        for (unsigned i = 0; i < 3 * cache.block_count; ++i)      // district-load flood
            check(&p, UINT64_C(1500000000) + (uint64_t)i * RIO_CACHE_BLOCK_SIZE, 512);
        unsigned before = p.calls;
        check(&p, base + 100, 1000); check(&p, base + 5 * RIO_CACHE_BLOCK_SIZE + 7, 1000);
        assert(p.calls == before);                                // both still cached
        RioArchiveStats st = rio_archive_cache_stats(&cache);
        assert(st.protected_hit_bytes == 2000 && st.protected_miss_bytes == 0);
        // More protected blocks than the limit: the oldest give way, never the whole cache.
        for (unsigned i = 0; i < 12; ++i) check(&p, base + (uint64_t)(20 + i) * RIO_CACHE_BLOCK_SIZE, 100);
        for (unsigned i = 0; i < 3 * cache.block_count; ++i)
            check(&p, UINT64_C(1600000000) + (uint64_t)i * RIO_CACHE_BLOCK_SIZE, 512);
        st = rio_archive_cache_stats(&cache);
        assert(st.protected_blocks <= 5 && st.protected_blocks >= 4);
        // Every protected block filled from storage is reported once, in order, as an
        // archive offset; unprotected fills never are.
        {
            uint64_t fills[64]; unsigned n = rio_archive_cache_protect_new_fills(&cache, fills, 64);
            const uint64_t first = base / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE;
            assert(n >= 14);
            for (unsigned i = 0; i < n; ++i) {
                assert(fills[i] % RIO_CACHE_BLOCK_SIZE == 0 && fills[i] + RIO_CACHE_BLOCK_SIZE > base && fills[i] < end);
                if (i) assert(fills[i] > fills[i - 1]);
            }
            assert(fills[0] == first && fills[1] == first + 5 * RIO_CACHE_BLOCK_SIZE);
            assert(rio_archive_cache_protect_new_fills(&cache, fills, 64) == 0);
            check(&p, base + (uint64_t)60 * RIO_CACHE_BLOCK_SIZE, 10);
            assert(rio_archive_cache_protect_new_fills(&cache, fills, 64) == 1 &&
                   fills[0] == first + 60 * RIO_CACHE_BLOCK_SIZE);
        }
        // Unprotected reads still use the rest of the cache normally.
        check(&p, UINT64_C(1700000000), 512); before = p.calls;
        check(&p, UINT64_C(1700000000) + 600, 512); assert(p.calls == before);
        rio_archive_cache_protect(&cache, 0, 0, 0, 0);
    }
    // A large request goes past the cache, unless every block of it was read ahead.
    if (cache.block_count * (uint64_t)RIO_CACHE_BLOCK_SIZE > 2 * RIO_CACHE_DIRECT_MIN) {
        const uint64_t at = UINT64_C(1900000123); const size_t size = RIO_CACHE_DIRECT_MIN + 50000;
        struct Source p = {.archive = 0};
        for (uint64_t o = at; o < at + size; o += RIO_CACHE_BLOCK_SIZE) check(&p, o, 1);
        check(&p, at + size - 1, 1); unsigned before = p.calls;
        check_large(&p, at, size); assert(p.calls == before);                                // from memory
        check_large(&p, at, size + 2 * RIO_CACHE_BLOCK_SIZE); assert(p.calls > before);      // its end is missing: from storage
    }
    // Extra protected entry (a vehicle model): survives a flood, never reported as a fill.
    {
        const uint64_t base = UINT64_C(919706398), end = UINT64_C(964450762);
        const uint64_t model = UINT64_C(2083426518), model_end = model + 303267u;
        rio_archive_cache_protect(&cache, 0, base, end, 4);
        assert(rio_archive_cache_protect_extra(&cache, model, model_end));
        assert(!rio_archive_cache_protect_extra(&cache, model_end, model));   // empty range refused
        uint64_t fills[8]; (void)rio_archive_cache_protect_new_fills(&cache, fills, 8);
        struct Source p = {.archive = 0};
        check(&p, model + 10, 1000); check(&p, model + 2 * RIO_CACHE_BLOCK_SIZE, 1000);
        for (unsigned i = 0; i < 3 * cache.block_count; ++i)
            check(&p, UINT64_C(1800000000) + (uint64_t)i * RIO_CACHE_BLOCK_SIZE, 512);
        unsigned before = p.calls;
        check(&p, model + 10, 1000); check(&p, model + 2 * RIO_CACHE_BLOCK_SIZE, 1000);
        assert(p.calls == before);
        assert(rio_archive_cache_protect_new_fills(&cache, fills, 8) == 0);
        for (unsigned i = 1; i < RIO_CACHE_PROTECT_EXTRA; ++i)
            assert(rio_archive_cache_protect_extra(&cache, model, model_end));
        assert(!rio_archive_cache_protect_extra(&cache, model, model_end));   // list full
        rio_archive_cache_protect(&cache, 0, 0, 0, 0);
    }
    pthread_cond_destroy(&cache.changed);
    pthread_mutex_destroy(&cache.lock); free(memory);
    puts("Archive cache: byte accuracy, boundaries, shared handles, archive isolation, EOF, short reads, EINTR, failed fills, LRU, protected range within its limit, protected fill reporting and concurrency passed");
}
