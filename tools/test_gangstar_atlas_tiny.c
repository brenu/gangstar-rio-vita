// Host test for resident placeholders and lightmap streaming: background fill
// (adjacent entries share a read), opens without storage reads, unique tags per
// open, reduced and full swaps, and lightmaps copied from the source cache.
#include "gangstar_atlas_stream.h"
#include <assert.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void *gangstar_atlas_stream_open(int archive, uint32_t offset, uint32_t size, unsigned target_edge,
    unsigned placeholder_edge, uint32_t *length);
void *gangstar_atlas_stream_open_lightmap(uint32_t offset, uint32_t size, uint32_t *length);
int gangstar_atlas_stream_tiny_init(const uint32_t *offsets, const uint32_t *sizes, unsigned count);
unsigned gangstar_atlas_stream_tiny_fill(int fd);
void gangstar_atlas_stream_set_source(void *(*clone)(uint32_t, uint32_t, size_t *));
void gangstar_atlas_stream_uploaded(unsigned level, unsigned format, uint32_t bytes, const void *data, unsigned bound);
void gangstar_atlas_stream_frame(void);
RioAtlasTable gangstar_atlas_stream_stats(void);

static char path[] = "/tmp/rio-atlas-tiny-XXXXXX";
static int file_fd = -1;
int gangstar_archive_open_shared(const char *p) { (void)p; return dup(file_fd); }
static _Atomic unsigned pread_calls;   // frame-thread (test main thread) archive reads only
static pthread_t test_main;
ssize_t gangstar_archive_pread(int fd, void *b, size_t n, off_t o) {
    if (pthread_equal(pthread_self(), test_main)) ++pread_calls;
    return pread(fd, b, n, o);
}
static uint64_t clock_us = 1000;
uint64_t rio_atlas_test_now(void) { return clock_us; }

static unsigned char *entries[4]; static uint32_t entry_size;
static const unsigned char *expected; static uint32_t expected_skip;   // skip 0: full entry
static unsigned swaps, swapped_gl, swapped_lightmap;
void rio_atlas_test_swap(RioAtlasJob *job) {
    ++swaps; swapped_gl = job->gl; swapped_lightmap = (unsigned)job->lightmap;
    assert(job->data && job->read_offset == 128 + expected_skip);
    assert(!memcmp(job->data + 128, expected + 128 + expected_skip, job->read_size));
    assert(!memcmp(job->data, job->header, 128));
}
static _Atomic unsigned clones; static int clone_gives = 1;
static void *clone_source(uint32_t offset, uint32_t size, size_t *length) {
    ++clones;
    if (!clone_gives || size != entry_size || offset != entry_size) return NULL;   // entry 1 only
    void *copy = malloc(size); memcpy(copy, entries[1], size); *length = size; return copy;
}

static uint32_t chain_bytes(uint32_t edge, unsigned levels) {
    uint32_t total = 0;
    for (unsigned i = 0; i < levels; ++i) { total += rio_atlas_level_bytes(edge, edge); if (edge > 1) edge >>= 1; }
    return total;
}
static unsigned char *make_entry(uint32_t *size, unsigned seed) {
    *size = 128 + chain_bytes(2048, 12);
    unsigned char *e = calloc(1, *size); assert(e);
    rio_lod_put(e, 0x20534444); rio_lod_put(e + 4, 124); rio_lod_put(e + 8, 0x21007); rio_lod_put(e + 12, 2048);
    rio_lod_put(e + 16, 2048); rio_lod_put(e + 28, 12); rio_lod_put(e + 76, 32); rio_lod_put(e + 80, 4);
    rio_lod_put(e + 84, 0x30435445); rio_lod_put(e + 108, 0x401008);
    for (uint32_t i = 128; i < *size; ++i) e[i] = (unsigned char)(i * 131u + seed * 7919u + (i >> 9));
    return e;
}
static void settle_worker(unsigned want_ready) {
    for (unsigned spins = 0; spins < 20000; ++spins) {
        RioAtlasTable t = gangstar_atlas_stream_stats();
        unsigned ready = 0;
        for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i)
            ready += t.jobs[i].state == RIO_ATLAS_READY || t.jobs[i].state == RIO_ATLAS_FAILED;
        if (ready >= want_ready) return;
        struct timespec pause = {0, 200000}; nanosleep(&pause, NULL);
    }
    assert(!"worker did not finish");
}

int main(void) {
    test_main = pthread_self();
    for (unsigned i = 0; i < 4; ++i) entries[i] = make_entry(&entry_size, i + 1);
    entries[3][0] = 0;   // not the supported layout: never resident
    // Layout: 0 and 1 adjacent, a gap, then 2 and 3 adjacent.
    const uint32_t gap = 4096;
    uint32_t offsets[4] = {0, entry_size, 2 * entry_size + gap, 3 * entry_size + gap};
    uint32_t sizes[4] = {entry_size, entry_size, entry_size, entry_size};
    file_fd = mkstemp(path); assert(file_fd >= 0);
    for (unsigned i = 0; i < 4; ++i) assert(pwrite(file_fd, entries[i], entry_size, offsets[i]) == (ssize_t)entry_size);

    // Unsorted lists are refused; a sorted one is taken once.
    uint32_t unsorted[2] = {entry_size, 0};
    assert(!gangstar_atlas_stream_tiny_init(unsorted, sizes, 2));
    assert(gangstar_atlas_stream_tiny_init(offsets, sizes, 4));
    assert(!gangstar_atlas_stream_tiny_init(offsets, sizes, 4));

    // Before the fill: lightmaps keep their normal path, without any read.
    uint32_t length = 0;
    assert(!gangstar_atlas_stream_open_lightmap(offsets[1], entry_size, &length) && !pread_calls);

    assert(gangstar_atlas_stream_tiny_fill(file_fd) == 3);
    assert(gangstar_atlas_stream_tiny_fill(file_fd) == 0);   // nothing left to load

    // A world texture opens from the resident 64 tail: no storage read, the
    // entry's own bytes except the tag words, its 512 chain swapped in.
    RioTextureLod p64, t512;
    assert(rio_lod_plan_edge(entries[0], entry_size, &p64, RIO_ATLAS_TINY_EDGE));
    assert(rio_lod_plan_edge(entries[0], entry_size, &t512, 512));
    unsigned char *a = gangstar_atlas_stream_open(0, offsets[0], entry_size, 512, 128, &length);
    assert(a && !pread_calls && length == p64.output_size);
    assert(rio_lod_u32(a + 16) == 64 && rio_lod_u32(a + 12) == 64 && rio_lod_u32(a + 28) == 7);
    uint32_t l0 = rio_atlas_level_bytes(64, 64), l1 = rio_atlas_level_bytes(32, 32);
    const unsigned char *tail = entries[0] + 128 + p64.skip;
    assert(!memcmp(a, p64.header, 128));
    assert(!memcmp(a + 128, tail, l0 - 4) && !memcmp(a + 128 + l0, tail + l0, l1 - 4));
    assert(!memcmp(a + 128 + l0 + l1, tail + l0 + l1, length - 128 - l0 - l1));

    // A second open of the same entry gets another tag: each claims its own texture.
    unsigned char *b = gangstar_atlas_stream_open(0, offsets[0], entry_size, 512, 128, &length);
    assert(b && !pread_calls && memcmp(a + 128, b + 128, l0));
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, l0, b + 128, 31);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, l1, a + 128 + l0, 32);   // engine skipped a's top mip
    RioAtlasTable t = gangstar_atlas_stream_stats();
    assert(t.claimed == 2);
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i)
        if (t.jobs[i].gl == 32) assert(t.jobs[i].drop == 1);
    expected = entries[0]; expected_skip = t512.skip;
    settle_worker(2); gangstar_atlas_stream_frame();
    assert(swaps == 2 && !swapped_lightmap);
    free(a); free(b);

    // The entry after the gap was loaded too; the invalid one was not.
    unsigned char *c = gangstar_atlas_stream_open(0, offsets[2], entry_size, 512, 128, &length);
    assert(c && !pread_calls && rio_lod_u32(c + 16) == 64);
    t = gangstar_atlas_stream_stats();
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) if (t.jobs[i].state != RIO_ATLAS_FREE) assert(t.jobs[i].offset == offsets[2]);
    clock_us += RIO_ATLAS_UNCLAIMED_US + RIO_ATLAS_PARK_US + 2; settle_worker(1);
    gangstar_atlas_stream_frame(); clock_us += RIO_ATLAS_PARK_US + 1; gangstar_atlas_stream_frame();
    free(c);
    assert(!gangstar_atlas_stream_open_lightmap(offsets[3], entry_size, &length));

    // Lightmap: resident placeholder, full entry copied from the source cache.
    gangstar_atlas_stream_set_source(clone_source);
    unsigned char *m = gangstar_atlas_stream_open_lightmap(offsets[1], entry_size, &length);
    assert(m && !pread_calls && rio_lod_u32(m + 16) == 64);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, l0, m + 128, 40);
    expected = entries[1]; expected_skip = 0;
    settle_worker(1); gangstar_atlas_stream_frame();
    assert(swaps == 3 && swapped_gl == 40 && swapped_lightmap && clones == 1);
    free(m);

    // Not in the source cache: the worker reads the archive instead.
    clone_gives = 0;
    m = gangstar_atlas_stream_open_lightmap(offsets[1], entry_size, &length); assert(m);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, l0, m + 128, 41);
    settle_worker(1); gangstar_atlas_stream_frame();
    assert(swaps == 4 && swapped_gl == 41 && clones == 2 && !pread_calls);
    free(m);

    unlink(path);
    for (unsigned i = 0; i < 4; ++i) free(entries[i]);
    puts("Atlas resident placeholders: sorted list, background fill with shared reads, opens without reads, unique tags per open, reduced swap, lightmaps from the source cache or the archive passed");
}
