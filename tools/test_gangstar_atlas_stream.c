// Host test for atlas streaming: placeholder plan, GL claim, worker read,
// swap, cancellation by glDeleteTextures, expiry and a full table.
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
void gangstar_atlas_stream_uploaded(unsigned level, unsigned format, uint32_t bytes, const void *data, unsigned bound);
void gangstar_atlas_stream_deleted(int count, const unsigned *names);
void gangstar_atlas_stream_frame(void);
void gangstar_atlas_stream_test_reset_headers(void);
RioAtlasTable gangstar_atlas_stream_stats(void);

static char path[] = "/tmp/rio-atlas-XXXXXX";
static int file_fd = -1;
int gangstar_archive_open_shared(const char *p) { (void)p; return dup(file_fd); }
static _Atomic unsigned pread_calls;   // frame-thread (test main thread) reads only
static pthread_t test_main;
ssize_t gangstar_archive_pread(int fd, void *b, size_t n, off_t o) {
    if (pthread_equal(pthread_self(), test_main)) ++pread_calls;
    return pread(fd, b, n, o);
}

static uint64_t clock_us = 1000;
uint64_t rio_atlas_test_now(void) { return clock_us; }
static unsigned swaps, swapped_gl, swapped_drop; static unsigned char *expected; static uint32_t expected_size;
static uint32_t reduced_skip, reduced_bytes;   // set for the reduced (512 target) case
void rio_atlas_test_swap(RioAtlasJob *job) {
    ++swaps; swapped_gl = job->gl; swapped_drop = job->drop;
    assert(job->data && job->size == expected_size);
    if (job->full) {
        assert(job->read_offset == 128 && job->read_size == expected_size - 128);
        assert(!memcmp(job->data, expected, expected_size));
        assert(rio_lod_u32(job->header + 16) == 2048 && rio_lod_u32(job->header + 28) == 12);
    } else {
        // Only the entry's own 512 chain, behind a header describing it.
        assert(job->read_offset == 128 + reduced_skip && job->read_size == reduced_bytes);
        assert(!memcmp(job->data + 128, expected + 128 + reduced_skip, reduced_bytes));
        assert(rio_lod_u32(job->data + 16) == 512 && rio_lod_u32(job->data + 12) == 512 && rio_lod_u32(job->data + 28) == 10);
        assert(!memcmp(job->data, job->header, 128));
    }
}

extern int rio_atlas_test_staging, rio_atlas_test_no_memory;
static unsigned installs, refuse_install;
int rio_atlas_test_install(RioAtlasJob *job, uint32_t width, uint32_t height, uint32_t levels) {
    if (refuse_install) return 0;
    ++installs; swapped_gl = job->gl; swapped_drop = job->drop;
    const uint32_t skip = job->drop ? rio_atlas_level_bytes(2048, 2048) : 0;
    assert(job->full && width == 2048u >> job->drop && height == width && levels == 12 - job->drop);
    assert(job->state == RIO_ATLAS_STAGED && !memcmp(job->gpu, expected + 128 + skip, expected_size - 128 - skip));
    free(job->gpu); return 1;   // the texture owns it now
}
static void settle_copier(void) {
    for (unsigned spins = 0; spins < 20000; ++spins) {
        RioAtlasTable t = gangstar_atlas_stream_stats(); unsigned copying = 0;
        for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) copying += t.jobs[i].state == RIO_ATLAS_COPYING;
        if (!copying) return;
        struct timespec pause = {0, 200000}; nanosleep(&pause, NULL);
    }
    assert(!"copier stuck");
}

static uint32_t chain_bytes(uint32_t edge, unsigned levels) {
    uint32_t total = 0;
    for (unsigned i = 0; i < levels; ++i) { total += rio_atlas_level_bytes(edge, edge); if (edge > 1) edge >>= 1; }
    return total;
}
static void put(unsigned char *p, uint32_t v) { rio_lod_put(p, v); }
// Valid Rio ETC0 2048 chain: header + levels filled with a per-entry pattern.
static unsigned char *make_entry(uint32_t *size, unsigned seed) {
    uint32_t payload = chain_bytes(2048, 12);
    *size = 128 + payload;
    unsigned char *e = calloc(1, *size); assert(e);
    put(e, 0x20534444); put(e + 4, 124); put(e + 8, 0x21007); put(e + 12, 2048); put(e + 16, 2048);
    put(e + 28, 12); put(e + 76, 32); put(e + 80, 4); put(e + 84, 0x30435445); put(e + 108, 0x401008);
    for (uint32_t i = 128; i < *size; ++i) e[i] = (unsigned char)(i * 131u + seed * 7919u + (i >> 9));
    return e;
}
static void settle_worker(unsigned want_ready) {
    // The worker runs on its own thread: wait until it has loaded `want_ready` jobs.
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
    uint32_t size = 0; unsigned char *entry = make_entry(&size, 1);
    assert(size == 2796344);   // the observed atlas size
    unsigned char *second = make_entry(&size, 2);
    file_fd = mkstemp(path); assert(file_fd >= 0);
    assert(write(file_fd, entry, size) == (ssize_t)size);
    assert(write(file_fd, second, size) == (ssize_t)size);

    // Plan: 256x256 placeholder = header + the entry's own last 9 levels.
    RioTextureLod plan; assert(rio_atlas_plan(entry, size, &plan));
    uint32_t tail = chain_bytes(256, 9);
    assert(plan.output_size == 128 + tail && plan.skip == size - 128 - tail);
    assert(rio_lod_u32(plan.header + 16) == 256 && rio_lod_u32(plan.header + 12) == 256 && rio_lod_u32(plan.header + 28) == 9);

    // Open: placeholder bytes come from the tail of the entry.
    uint32_t length = 0; unsigned char *placeholder = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length);
    assert(placeholder && length == plan.output_size);
    assert(!memcmp(placeholder, plan.header, 128) && !memcmp(placeholder + 128, entry + 128 + plan.skip, tail));

    // Claim: only the matching level-0 upload claims the job, for the bound texture.
    uint32_t level0 = rio_atlas_level_bytes(256, 256);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, second + 128 + plan.skip, 41);   // other content
    gangstar_atlas_stream_uploaded(1, RIO_ATLAS_FORMAT, level0, placeholder + 128, 41);          // not level 0
    gangstar_atlas_stream_uploaded(0, 0x1908, level0, placeholder + 128, 41);                    // not ETC1
    assert(!gangstar_atlas_stream_stats().claimed);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, placeholder + 128, 41);
    assert(gangstar_atlas_stream_stats().claimed == 1);

    // Worker read, then one swap into texture 41 with the original bytes.
    expected = entry; expected_size = size;
    settle_worker(1); gangstar_atlas_stream_frame();
    assert(swaps == 1 && swapped_gl == 41);
    gangstar_atlas_stream_frame(); assert(swaps == 1);
    free(placeholder);

    assert(swapped_drop == 0);

    // The engine skips the top mip (characters): its first upload is our level 1.
    placeholder = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length); assert(placeholder);
    uint32_t level1 = rio_atlas_level_bytes(128, 128);
    unsigned char *tampered = malloc(level0); memcpy(tampered, placeholder + 128, level0); tampered[level0 - 1] ^= 1;
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, tampered, 55);   // same prefix, other bytes: no match
    assert(gangstar_atlas_stream_stats().claimed == 1);
    free(tampered);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level1, placeholder + 128 + level0, 55);
    assert(gangstar_atlas_stream_stats().claimed == 2);
    settle_worker(1); gangstar_atlas_stream_frame();
    assert(swaps == 2 && swapped_gl == 55 && swapped_drop == 1);
    free(placeholder);

    // Reduced world texture: 128 placeholder, 512 chain swapped in (not the full entry).
    {
        RioTextureLod p128, t512;
        assert(rio_lod_plan_edge(entry, size, &p128, 128) && rio_lod_plan_edge(entry, size, &t512, 512));
        reduced_skip = t512.skip; reduced_bytes = t512.output_size - 128;
        placeholder = gangstar_atlas_stream_open(0, 0, size, 512, 128, &length);
        assert(placeholder && length == p128.output_size && rio_lod_u32(placeholder + 16) == 128);
        assert(!memcmp(placeholder + 128, entry + 128 + p128.skip, p128.output_size - 128));
        uint32_t l128 = rio_atlas_level_bytes(128, 128);
        unsigned before = swaps;
        gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, l128, placeholder + 128, 61);
        settle_worker(1); gangstar_atlas_stream_frame();
        assert(swaps == before + 1 && swapped_gl == 61 && swapped_drop == 0);
        free(placeholder);
        // A placeholder edge not below the target is refused.
        assert(!gangstar_atlas_stream_open(0, 0, size, 512, 512, &length));
    }

    // Staged: one frame hands the chain to the copier, a later one installs it.
    {
        const unsigned swaps_before = swaps, cancelled_before = gangstar_atlas_stream_stats().cancelled;
        rio_atlas_test_staging = 1;
        for (unsigned way = 0; way < 6; ++way) {   // 0 whole, 1 top level skipped, 2 no memory, 3 refused, 4 deleted while copying, 5 deleted after
            placeholder = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length); assert(placeholder);
            const unsigned gl = 300 + way, direct = swaps, before = installs;
            if (way == 1) gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, rio_atlas_level_bytes(128, 128), placeholder + 128 + level0, gl);
            else gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, placeholder + 128, gl);
            settle_worker(1); rio_atlas_test_no_memory = way == 2; refuse_install = way == 3;
            gangstar_atlas_stream_frame();
            assert(swaps == direct + (way == 2) && installs == before);
            if (way == 4) gangstar_atlas_stream_deleted(1, &gl);
            settle_copier();
            if (way == 5) gangstar_atlas_stream_deleted(1, &gl);
            gangstar_atlas_stream_frame();
            assert(installs == before + (way < 2) && swaps == direct + (way == 2 || way == 3));
            if (way < 4) assert(swapped_gl == gl && swapped_drop == (way == 1));
            RioAtlasTable t = gangstar_atlas_stream_stats();
            for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) assert(t.jobs[i].state == RIO_ATLAS_FREE && !t.jobs[i].gpu);
            free(placeholder);
        }
        assert(gangstar_atlas_stream_stats().cancelled == cancelled_before + 2);
        rio_atlas_test_staging = 0; swaps = swaps_before;
        // Keep the totals the checks below expect.
        extern void rio_atlas_test_forget_cancelled(void); rio_atlas_test_forget_cancelled();
    }

    // Several small ready swaps go in one frame (up to RIO_ATLAS_SWAP_MAX).
    {
        RioTextureLod t512; assert(rio_lod_plan_edge(entry, size, &t512, 512));
        reduced_skip = t512.skip; reduced_bytes = t512.output_size - 128;
        unsigned char *ph[RIO_ATLAS_SWAP_MAX + 1];
        uint32_t l128 = rio_atlas_level_bytes(128, 128);
        for (unsigned i = 0; i <= RIO_ATLAS_SWAP_MAX; ++i) {
            ph[i] = gangstar_atlas_stream_open(0, 0, size, 512, 128, &length); assert(ph[i]);
            gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, l128, ph[i] + 128, 200 + i);
        }
        settle_worker(RIO_ATLAS_SWAP_MAX + 1);
        unsigned before = swaps; gangstar_atlas_stream_frame();
        assert(swaps == before + RIO_ATLAS_SWAP_MAX);              // capped per frame
        gangstar_atlas_stream_frame(); assert(swaps == before + RIO_ATLAS_SWAP_MAX + 1);
        for (unsigned i = 0; i <= RIO_ATLAS_SWAP_MAX; ++i) free(ph[i]);
    }

    // Deleted before the swap: never swapped, slot reclaimed.
    placeholder = gangstar_atlas_stream_open(0, size, size, 0, 256, &length); assert(placeholder);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, placeholder + 128, 77);
    unsigned names[2] = {5, 77}; gangstar_atlas_stream_deleted(2, names);
    settle_worker(1); gangstar_atlas_stream_frame();
    assert(swaps == 3 + RIO_ATLAS_SWAP_MAX + 1 && gangstar_atlas_stream_stats().cancelled == 1);
    free(placeholder);

    // Not uploaded in time: parked without data; a late upload still swaps.
    placeholder = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length); assert(placeholder);
    settle_worker(1);
    clock_us += RIO_ATLAS_UNCLAIMED_US + 1; gangstar_atlas_stream_frame();
    RioAtlasTable t = gangstar_atlas_stream_stats();
    assert(swaps == 3 + RIO_ATLAS_SWAP_MAX + 1 && t.parked == 1);
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) if (t.jobs[i].state == RIO_ATLAS_PARKED) assert(!t.jobs[i].data);
    clock_us += 30000000;   // 30 s later the engine uploads it
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, placeholder + 128, 99);
    t = gangstar_atlas_stream_stats(); assert(t.late_claims == 1);
    settle_worker(1); gangstar_atlas_stream_frame();
    assert(swaps == 4 + RIO_ATLAS_SWAP_MAX + 1 && swapped_gl == 99);
    free(placeholder);

    // Parked too long: retired, never swapped.
    placeholder = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length); assert(placeholder);
    settle_worker(1);
    clock_us += RIO_ATLAS_UNCLAIMED_US + 1; gangstar_atlas_stream_frame();
    clock_us += RIO_ATLAS_PARK_US + 1; gangstar_atlas_stream_frame();
    t = gangstar_atlas_stream_stats();
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) assert(t.jobs[i].state == RIO_ATLAS_FREE);
    gangstar_atlas_stream_uploaded(0, RIO_ATLAS_FORMAT, level0, placeholder + 128, 12);
    assert(gangstar_atlas_stream_stats().unmatched >= 1);
    free(placeholder);

    // Memory bound: with every slot queued, loaded buffers stay within RIO_ATLAS_READY_BYTES.
    const unsigned fit = RIO_ATLAS_READY_BYTES / size ? RIO_ATLAS_READY_BYTES / size : 1;
    unsigned char *open_now[RIO_ATLAS_SLOTS];
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) { open_now[i] = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length); assert(open_now[i]); }
    assert(!gangstar_atlas_stream_open(0, 0, size, 0, 256, &length) && gangstar_atlas_stream_stats().busy == 1);
    settle_worker(fit);
    { struct timespec pause = {0, 20000000}; nanosleep(&pause, NULL); }
    t = gangstar_atlas_stream_stats();
    unsigned loaded = 0;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) loaded += t.jobs[i].data != NULL;
    assert(loaded == fit);
    // Parking frees buffers and lets the worker go on; parked slots are reused by new opens.
    clock_us += RIO_ATLAS_UNCLAIMED_US + 1; gangstar_atlas_stream_frame();
    unsigned char *reused = gangstar_atlas_stream_open(0, 0, size, 0, 256, &length); assert(reused);
    free(reused);
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) free(open_now[i]);

    gangstar_atlas_stream_test_reset_headers();   // the file is rewritten below
    // Not the supported chain (bad magic): normal path, no slot kept.
    unsigned char bad[128]; memcpy(bad, entry, 128); bad[0] = 0;
    assert(pwrite(file_fd, bad, 128, 0) == 128);
    unsigned ineligible_before = gangstar_atlas_stream_stats().ineligible;
    clock_us += RIO_ATLAS_PARK_US + RIO_ATLAS_UNCLAIMED_US + 2;
    for (unsigned round = 0; round < 64; ++round) {
        gangstar_atlas_stream_frame();
        struct timespec pause = {0, 2000000}; nanosleep(&pause, NULL);
        clock_us += RIO_ATLAS_PARK_US + RIO_ATLAS_UNCLAIMED_US + 2;
    }
    unsigned free_slots = 0; t = gangstar_atlas_stream_stats();
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) free_slots += t.jobs[i].state == RIO_ATLAS_FREE;
    assert(free_slots > 0);
    assert(!gangstar_atlas_stream_open(0, 0, size, 0, 256, &length));
    t = gangstar_atlas_stream_stats();
    assert(t.ineligible == ineligible_before + 1 && swaps == 4 + RIO_ATLAS_SWAP_MAX + 1);

    // A reopened entry reuses its header (one read instead of two), same placeholder bytes.
    {
        // First open after the reset: header + tail; the reopen reads the tail only.
        unsigned reads_before = pread_calls;
        unsigned char *p1 = gangstar_atlas_stream_open(0, size, size, 0, 256, &length); assert(p1);
        assert(pread_calls - reads_before == 2);
        unsigned char *p2 = gangstar_atlas_stream_open(0, size, size, 0, 256, &length); assert(p2);
        assert(pread_calls - reads_before == 3 && !memcmp(p1, p2, length));
        free(p1); free(p2);
    }

    unlink(path); free(entry); free(second);
    puts("Atlas streaming: tail placeholder plan, whole-level hash claim, worker read and one swap, engine-skipped top mip swaps without it, reduced 512 target from a 128 placeholder, cached headers on reopen, delete cancels, parked late claim swaps, park expiry, byte-bounded waiting buffers, several small swaps per frame, staged copies with deletes and fallbacks, full-table and invalid-layout fallback passed");
}
