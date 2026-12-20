/* Atlas streaming: placeholder now, full chain from a worker (see header). */
#include "gangstar_atlas_stream.h"
#include "gangstar_archive_cache.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static RioAtlasTable table;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER;   // a job was queued or a buffer freed
static uint64_t worker_us, swap_us, placeholder_us;
static unsigned worker_reads;

static const char *const archive_paths[2] = {
    "ux0:/data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb",
    "ux0:/data/gangstarrio/patch.12136.com.gameloft.android.ANMP.GloftG4HM.obb"
};
// One descriptor per archive per thread: positional reads on one shared
// descriptor would serialize on its handle.
static int frame_fds[2] = {-1, -1}, worker_fds[2] = {-1, -1};
static int archive_fd(int *fds, int archive) {
    if (fds[archive] == -2) return -1;
    if (fds[archive] < 0) {
        int fd = gangstar_archive_open_shared(archive_paths[archive]);
        fds[archive] = fd >= 0 ? fd : -2;
    }
    return fds[archive] >= 0 ? fds[archive] : -1;
}
static int read_exact(int fd, void *buffer, uint32_t size, uint64_t offset) {
    uint32_t done = 0;
    while (done < size) {
        ssize_t n = gangstar_archive_pread(fd, (char *)buffer + done, size - done, (off_t)(offset + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        done += (uint32_t)n;
    }
    return 1;
}

#ifdef __vita__
#include "gangstar_asset_perf.h"
#include "utils/logger.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vitaGL.h>
static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }
#else
uint64_t rio_atlas_test_now(void);
static uint64_t now_us(void) { return rio_atlas_test_now(); }
#endif

static void release(RioAtlasJob *job) { free(job->data); job->data = NULL; }

// Worker: full reads of queued jobs, oldest first. Touches only QUEUED/READING jobs.
static void *worker(void *unused) {
    (void)unused;
#ifdef __vita__
    sceKernelChangeThreadPriority(0, 191);
#endif
    for (;;) {
        pthread_mutex_lock(&lock);
        int slot;
        for (;;) {
            slot = -1;
            // Claimed jobs first (their texture is on screen), then oldest.
            for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) {
                RioAtlasJob *j = &table.jobs[i];
                if (j->state != RIO_ATLAS_QUEUED) continue;
                if (slot < 0) { slot = (int)i; continue; }
                RioAtlasJob *best = &table.jobs[slot];
                if ((j->gl && !best->gl) || ((!j->gl == !best->gl) && j->born_us < best->born_us)) slot = (int)i;
            }
            // Bounded memory: loaded buffers waiting for a swap stay within RIO_ATLAS_READY_BYTES
            // (one is always allowed, so an entry larger than the budget still streams).
            if (slot >= 0) {
                size_t waiting = rio_atlas_ready_bytes(&table);
                if (!waiting || waiting + rio_atlas_job_bytes(&table.jobs[slot]) <= RIO_ATLAS_READY_BYTES) break;
                slot = -1;
            }
            pthread_cond_wait(&work, &lock);
        }
        RioAtlasJob *job = &table.jobs[slot];
        if (job->cancelled) { job->state = RIO_ATLAS_READY; pthread_mutex_unlock(&lock); continue; }
        job->state = RIO_ATLAS_READING;
        int archive = job->archive; uint32_t offset = job->offset;
        uint32_t read_offset = job->read_offset, read_size = job->read_size;
        unsigned char header[128]; memcpy(header, job->header, sizeof(header));
        pthread_mutex_unlock(&lock);

        // data = the target chain's header + its levels (the whole entry for full targets).
        uint64_t began = now_us();
        unsigned char *data = malloc(128 + (size_t)read_size);
        int fd = archive_fd(worker_fds, archive);
        int ok = data && fd >= 0 && read_exact(fd, data + 128, read_size, (uint64_t)offset + read_offset);
        if (ok) memcpy(data, header, sizeof(header));
        else { free(data); data = NULL; }

        pthread_mutex_lock(&lock);
        job->data = data;
        job->state = ok ? RIO_ATLAS_READY : RIO_ATLAS_FAILED;
        worker_us += now_us() - began; ++worker_reads;
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}
static int worker_state;   // 0 not started, 1 running, -1 failed
static int ensure_worker(void) {
    if (worker_state) return worker_state > 0;
    pthread_t thread;
    if (pthread_create(&thread, NULL, worker, NULL)) { worker_state = -1; return 0; }
    pthread_detach(thread); worker_state = 1; return 1;
}

// Headers already read (frame thread only): a reopened entry then costs one
// storage read instead of two. The archives are immutable, so they never go stale.
#define RIO_HEADER_SLOTS 256u
static struct { int archive; uint32_t offset, size; unsigned char bytes[128]; int used; } header_cache[RIO_HEADER_SLOTS];
static unsigned header_hits, header_reads;
static int read_header(int fd, int archive, uint32_t offset, uint32_t size, unsigned char header[128]) {
    unsigned slot = (offset >> 4) % RIO_HEADER_SLOTS;
    if (header_cache[slot].used && header_cache[slot].archive == archive && header_cache[slot].offset == offset &&
        header_cache[slot].size == size) {
        memcpy(header, header_cache[slot].bytes, 128); ++header_hits; return 1;
    }
    if (!read_exact(fd, header, 128, offset)) return 0;
    ++header_reads;
    header_cache[slot].archive = archive; header_cache[slot].offset = offset; header_cache[slot].size = size;
    memcpy(header_cache[slot].bytes, header, 128); header_cache[slot].used = 1;
    return 1;
}

#ifndef __vita__
// Host tests rewrite their archive file; the real archives never change.
void gangstar_atlas_stream_test_reset_headers(void) { memset(header_cache, 0, sizeof(header_cache)); }
#endif

// Frame thread, from the OBB entry-open hook. Returns an owned placeholder DDS
// (header + the entry's own mips up to placeholder_edge) or NULL for the normal
// path. target_edge 0 swaps in the full entry; otherwise its chain up to that edge.
void *gangstar_atlas_stream_open(int archive, uint32_t offset, uint32_t size, unsigned target_edge,
    unsigned placeholder_edge, uint32_t *length) {
    if (archive < 0 || archive > 1 || size < 128 || !length) return NULL;
    if (target_edge && placeholder_edge >= target_edge) return NULL;
    uint64_t began = now_us();
    pthread_mutex_lock(&lock);
    int slot = rio_atlas_reserve(&table);
    if (slot < 0) { ++table.busy; pthread_mutex_unlock(&lock); return NULL; }
    table.jobs[slot].state = RIO_ATLAS_READING;   // held by this call while it reads
    pthread_mutex_unlock(&lock);

    unsigned char header[128]; RioTextureLod plan, target; unsigned char *placeholder = NULL;
    int fd = archive_fd(frame_fds, archive);
    int ok = fd >= 0 && ensure_worker() && read_header(fd, archive, offset, size, header) &&
        rio_lod_plan_edge(header, size, &plan, placeholder_edge);
    // The swap target: the reduced chain when it differs from the entry, else the whole entry.
    int full = !(ok && target_edge && rio_lod_plan_edge(header, size, &target, target_edge));
    if (ok && full) { target.skip = 0; target.output_size = size; memcpy(target.header, header, 128); }
    if (ok) {
        placeholder = malloc(plan.output_size);
        ok = placeholder && read_exact(fd, placeholder + 128, plan.output_size - 128, (uint64_t)offset + 128 + plan.skip);
        if (ok) memcpy(placeholder, plan.header, 128);
    }
    uint32_t width = ok ? rio_lod_u32(plan.header + 16) : 0, height = ok ? rio_lod_u32(plan.header + 12) : 0;
    ok = ok && rio_atlas_level_bytes(width, height) >= RIO_ATLAS_SIGNATURE;

    pthread_mutex_lock(&lock);
    RioAtlasJob *job = &table.jobs[slot];
    if (!ok) {
        *job = (RioAtlasJob){0};
        ++table.ineligible; pthread_mutex_unlock(&lock);
        free(placeholder); return NULL;
    }
    *job = (RioAtlasJob){.state = RIO_ATLAS_QUEUED, .archive = archive, .offset = offset, .size = size,
        .born_us = now_us(), .signature_level_bytes = rio_atlas_level_bytes(width, height),
        .read_offset = 128 + target.skip, .read_size = target.output_size - 128, .full = full};
    memcpy(job->header, target.header, sizeof(job->header));
    memcpy(job->signature, placeholder + 128, RIO_ATLAS_SIGNATURE);
    {   // Whole-level hashes of the placeholder's level 0 and level 1.
        uint32_t first = rio_atlas_level_bytes(width, height);
        uint32_t second = rio_atlas_level_bytes(width > 1 ? width >> 1 : 1, height > 1 ? height >> 1 : 1);
        job->level_bytes[0] = first; job->hash[0] = rio_atlas_hash(placeholder + 128, first);
        if (128 + first + second <= plan.output_size) {
            job->level_bytes[1] = second; job->hash[1] = rio_atlas_hash(placeholder + 128 + first, second);
        }
    }
    ++table.opened; placeholder_us += now_us() - began;
    pthread_cond_signal(&work);
    pthread_mutex_unlock(&lock);
    *length = plan.output_size;
    return placeholder;
}

void gangstar_atlas_stream_uploaded(unsigned level, unsigned format, uint32_t bytes, const void *data, unsigned bound) {
    if (level || format != RIO_ATLAS_FORMAT) return;
    pthread_mutex_lock(&lock);
    int slot = rio_atlas_claim(&table, level, format, bytes, data, bound, now_us());
    if (slot >= 0 && table.jobs[slot].state == RIO_ATLAS_QUEUED) pthread_cond_signal(&work);
    pthread_mutex_unlock(&lock);
}
void gangstar_atlas_stream_deleted(int count, const unsigned *names) {
    if (count <= 0 || !names) return;
    pthread_mutex_lock(&lock);
    rio_atlas_forget_names(&table, count, names);
    pthread_mutex_unlock(&lock);
}

#ifdef __vita__
int gangstar_texture_hot_offer(int archive, uint64_t offset, uint32_t size, void *data);
// Full chain into the claimed texture, restoring the caller-visible binding.
static void swap(RioAtlasJob *job) {
    GLint previous = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    glBindTexture(GL_TEXTURE_2D, job->gl);
    uint32_t width = rio_lod_u32(job->header + 16), height = rio_lod_u32(job->header + 12);
    uint32_t levels = rio_lod_u32(job->header + 28);
    const unsigned char *p = job->data + 128, *end = job->data + 128 + job->read_size;
    // Skip the top levels the engine itself skipped for this texture.
    for (unsigned skip = 0; skip < job->drop && levels > 1; ++skip, --levels) {
        p += rio_atlas_level_bytes(width, height);
        if (width > 1) width >>= 1;
        if (height > 1) height >>= 1;
    }
    for (uint32_t level = 0; level < levels; ++level) {
        uint32_t bytes = rio_atlas_level_bytes(width, height);
        if (p + bytes > end) break;
        gangstar_compressed_tex_image(GL_TEXTURE_2D, (GLint)level, RIO_ATLAS_FORMAT, (GLsizei)width,
            (GLsizei)height, 0, (GLsizei)bytes, p);
        p += bytes;
        if (width > 1) width >>= 1;
        if (height > 1) height >>= 1;
    }
    glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
}
#else
void rio_atlas_test_swap(RioAtlasJob *job);
static void swap(RioAtlasJob *job) { rio_atlas_test_swap(job); }
static int gangstar_texture_hot_offer(int a, uint64_t o, uint32_t s, void *d) { (void)a; (void)o; (void)s; (void)d; return 0; }
#endif

// Frame thread, once per frame: up to RIO_ATLAS_SWAP_MAX swaps, stopping once
// RIO_ATLAS_SWAP_BYTES were uploaded (always at least one ready swap).
void gangstar_atlas_stream_frame(void) {
    size_t uploaded = 0;
    for (unsigned n = 0; n < RIO_ATLAS_SWAP_MAX && uploaded < RIO_ATLAS_SWAP_BYTES; ++n) {
        pthread_mutex_lock(&lock);
        size_t waiting_before = rio_atlas_ready_bytes(&table);
        int slot = rio_atlas_step(&table, now_us(), release);
        if (rio_atlas_ready_bytes(&table) < waiting_before) pthread_cond_signal(&work);   // room for another read
        if (slot < 0) { pthread_mutex_unlock(&lock); return; }
        RioAtlasJob job = table.jobs[slot];
        table.jobs[slot] = (RioAtlasJob){0};   // taken: the worker never sees READY jobs
        ++table.swapped;
        pthread_cond_signal(&work);
        pthread_mutex_unlock(&lock);
        uint64_t began = now_us();
        swap(&job);
        swap_us += now_us() - began;
        uploaded += rio_atlas_job_bytes(&job);
        // A full target is the entry's exact bytes: keep it for the next reopen.
        if (!job.full || !gangstar_texture_hot_offer(job.archive, job.offset, job.size, job.data)) free(job.data);
    }
}

#if defined(__vita__) && !defined(GANGSTAR_RELEASE_BUILD)
// Diagnostic trace: why do some placeholders never match their upload?
static unsigned trace_budget, trace_lines;
static uint32_t first_word(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
void gangstar_atlas_stream_trace_open(const char *name, const unsigned char *placeholder, uint32_t length) {
    if (trace_lines >= 600 || !placeholder || length < 136) return;
    ++trace_lines; trace_budget = 14;
    l_info("RIO_ATLAS_TRACE open name=%s length=%u w=%u h=%u levels=%u sig=%08x%08x",
        name ? name : "?", length, rio_lod_u32(placeholder + 16), rio_lod_u32(placeholder + 12),
        rio_lod_u32(placeholder + 28), first_word(placeholder + 128), first_word(placeholder + 132));
}
void gangstar_atlas_stream_trace_upload(unsigned level, unsigned format, unsigned width, unsigned height,
    uint32_t bytes, const void *data, unsigned bound) {
    if (!trace_budget || trace_lines >= 600) return;
    --trace_budget; ++trace_lines;
    l_info("RIO_ATLAS_TRACE upload level=%u format=0x%x w=%u h=%u bytes=%u bound=%u data=%08x%08x",
        level, format, width, height, bytes, bound,
        data && bytes >= 8 ? first_word(data) : 0, data && bytes >= 8 ? first_word((const char *)data + 4) : 0);
}
#endif

RioAtlasTable gangstar_atlas_stream_stats(void) {
    pthread_mutex_lock(&lock); RioAtlasTable t = table; pthread_mutex_unlock(&lock); return t;
}

#ifdef __vita__
void gangstar_atlas_stream_report(void) {
    pthread_mutex_lock(&lock);
    unsigned pending = 0;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) pending += table.jobs[i].state != RIO_ATLAS_FREE;
    unsigned parked_now = 0;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) parked_now += table.jobs[i].state == RIO_ATLAS_PARKED;
    l_info("RIO_ATLAS_STREAM opened=%u claimed=%u late_claims=%u swapped=%u cancelled=%u parked=%u expired=%u "
        "failed=%u busy=%u ineligible=%u unmatched_256=%u pending=%u parked_now=%u claim_wait_max_us=%llu "
        "placeholder_us=%llu worker_reads=%u worker_us=%llu swap_us=%llu header_hits=%u header_reads=%u",
        table.opened, table.claimed, table.late_claims, table.swapped, table.cancelled, table.parked, table.expired,
        table.failed, table.busy, table.ineligible, table.unmatched, pending, parked_now,
        (unsigned long long)table.claim_wait_max_us, (unsigned long long)placeholder_us, worker_reads,
        (unsigned long long)worker_us, (unsigned long long)swap_us, header_hits, header_reads);
    header_hits = header_reads = 0;
    table.opened = table.claimed = table.swapped = table.cancelled = table.expired = table.failed = 0;
    table.busy = table.ineligible = table.parked = table.late_claims = table.unmatched = worker_reads = 0;
    table.claim_wait_max_us = 0; placeholder_us = worker_us = swap_us = 0;
    pthread_mutex_unlock(&lock);
}
#endif
