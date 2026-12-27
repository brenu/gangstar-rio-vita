/* Atlas streaming: placeholder now, full chain from a worker (see header). */
#include "gangstar_glq.h"
#include "gangstar_atlas_stream.h"
#include "gangstar_archive_cache.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

static RioAtlasTable table;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER;   // a job was queued or a buffer freed
static uint64_t worker_us, swap_us, placeholder_us;
static unsigned worker_reads;
static unsigned tiny_hits, lightmap_opened, lightmap_claimed, lightmap_source, lightmap_read;
// Lightmaps the port already holds in its source cache: the worker copies them
// from there (registered by the texture LOD module; host tests leave it unset).
static void *(*source_clone)(uint32_t offset, uint32_t size, size_t *length);
void gangstar_atlas_stream_set_source(void *(*clone)(uint32_t, uint32_t, size_t *)) { source_clone = clone; }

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

#ifdef __vita__
void vglEtc1ChainFree(void *data);
#define gpu_free vglEtc1ChainFree
#else
#define gpu_free free
#endif
static void release(RioAtlasJob *job) {   // frame thread
    free(job->data); job->data = NULL;
    if (job->gpu) gpu_free(job->gpu);
    job->gpu = NULL;
}

#ifdef __vita__
// vitaGL reorders every ETC1 level into GPU (swizzled) order inside
// glCompressedTexImage2D; for a 2048 chain that was most of an ~11 ms swap on
// the frame thread. The worker does it instead, with vitaGL's own routine and
// arguments, and the swap then uploads with a plain copy.
void SwizzleTexDataETC1(uint8_t *dst, uint8_t *src, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint32_t stride, uint32_t tile);
extern int vgl_etc1_preswizzled;
static unsigned char *preswizzle(unsigned char *data, uint32_t read_size) {
    uint32_t width = rio_lod_u32(data + 16), height = rio_lod_u32(data + 12), levels = rio_lod_u32(data + 28);
    if (!width || !height || (width & (width - 1)) || (height & (height - 1))) return NULL;
    unsigned char *out = malloc(128 + (size_t)read_size);
    if (!out) return NULL;
    memcpy(out, data, 128);
    uint32_t at = 128, end = 128 + read_size;
    for (uint32_t level = 0; level < levels; ++level) {
        uint32_t bytes = rio_atlas_level_bytes(width, height);
        if (at + bytes > end) break;
        // In 4x4 blocks, as vitaGL passes them (its ALIGNBLOCK(n, 4) is (n + 3) / 4).
        uint32_t w = rio_atlas_blocks(width), h = rio_atlas_blocks(height);
        uint32_t tile = rio_atlas_blocks(width < height ? width : height);
        if ((uint64_t)w * h * 8u != bytes) { free(out); return NULL; }
        SwizzleTexDataETC1(out + at, data + at, 0, 0, w, h, w, tile);
        at += bytes;
        if (width > 1) width >>= 1;
        if (height > 1) height >>= 1;
    }
    if (at != end) { free(out); return NULL; }   // not the exact chain: upload it the normal way
    return out;
}
#endif

// Worker: full reads of queued jobs, oldest first. Touches only QUEUED/READING jobs.
static void *worker(void *unused) {
    (void)unused;
#ifdef __vita__
    // Below the game's audio threads (191): copies and swizzling are CPU-bound,
    // and an audio thread starved while holding its emitter lock made the frame
    // thread wait 132 ms in vox::EmitterObj::IsPlaying (20 Dec 2026).
    sceKernelChangeThreadPriority(0, 220);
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
        int archive = job->archive, lightmap = job->lightmap, full = job->full; uint32_t offset = job->offset, size = job->size;
        uint32_t read_offset = job->read_offset, read_size = job->read_size;
        unsigned char header[128]; memcpy(header, job->header, sizeof(header));
        pthread_mutex_unlock(&lock);

        // data = the target chain's header + its levels (the whole entry for full targets).
        uint64_t began = now_us();
        unsigned char *data = NULL; int ok = 0, copied = 0;
        if (lightmap && source_clone && archive == 0 && read_offset == 128) {
            // A full lightmap is the entry's exact bytes: the source cache copy is the same data.
            size_t length = 0;
            data = source_clone(offset, size, &length);
            if (data && length == 128 + (size_t)read_size) ok = copied = 1;
            else { free(data); data = NULL; }
        }
        if (!ok) {
            data = malloc(128 + (size_t)read_size);
            int fd = archive_fd(worker_fds, archive);
            ok = data && fd >= 0 && read_exact(fd, data + 128, read_size, (uint64_t)offset + read_offset);
            if (ok) memcpy(data, header, sizeof(header));
            else { free(data); data = NULL; }
        }

        int swizzled = 0;
#ifdef __vita__
        // Full atlases keep their original bytes: they go on to the hot cache.
        if (ok && (lightmap || !full)) {
            unsigned char *ordered = preswizzle(data, read_size);
            if (ordered) { free(data); data = ordered; swizzled = 1; }
        }
#else
        (void)full;
#endif

        pthread_mutex_lock(&lock);
        if (lightmap && ok) { if (copied) ++lightmap_source; else ++lightmap_read; }
        job->swizzled = swizzled;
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
void rio_atlas_test_forget_cancelled(void) { table.cancelled = 0; }
void gangstar_atlas_stream_test_reset_headers(void) { memset(header_cache, 0, sizeof(header_cache)); }
#endif

/* Resident placeholders (main archive district textures).
 *
 * A first-time open used to read the entry's small-mip tail synchronously: on
 * hardware a ~11 KB read cost up to 52 ms when the card was busy (42 opens,
 * 385 ms on a favela-Copacabana drive, 18 Dec 2026). A background thread reads
 * each listed entry's header and RIO_ATLAS_TINY_EDGE tail once (~2.7 KB each);
 * an open then needs no storage access at all. */
typedef struct {
    uint32_t offset, size, length;      // length: placeholder bytes in blob (0 = not loaded)
    unsigned char header[128];          // the entry's own header
    unsigned char *blob;                // placeholder DDS: reduced header + tail levels
    atomic_int ready;
} RioTinyEntry;
static RioTinyEntry *tiny;
static unsigned tiny_count;
static atomic_uint tiny_ready;
static uint32_t tiny_tag;               // frame thread, under `lock`

// Once, before the fill starts. Entries sorted by offset, all in the main archive.
int gangstar_atlas_stream_tiny_init(const uint32_t *offsets, const uint32_t *sizes, unsigned count) {
    if (tiny || !count || !offsets || !sizes) return 0;
    for (unsigned i = 1; i < count; ++i) if (offsets[i] <= offsets[i - 1]) return 0;
    RioTinyEntry *entries = calloc(count, sizeof(*entries));
    if (!entries) return 0;
    for (unsigned i = 0; i < count; ++i) { entries[i].offset = offsets[i]; entries[i].size = sizes[i]; }
    tiny = entries; tiny_count = count;
    return 1;
}
static int raw_read(int fd, void *buffer, uint32_t size, uint64_t offset) {
    uint32_t done = 0;
    while (done < size) {
#ifdef __vita__
        // Frame-thread demand reads go first.
        while (gangstar_archive_demand_busy()) sceKernelDelayThread(2000);
#endif
        ssize_t n = pread(fd, (char *)buffer + done, size - done, (off_t)(offset + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        done += (uint32_t)n;
    }
    return 1;
}
// Fills every listed entry from `fd` (a plain descriptor: these reads bypass the
// archive block cache, so they evict nothing). Adjacent entries share one read:
// the tail of one and the header of the next. Returns the entries loaded.
unsigned gangstar_atlas_stream_tiny_fill(int fd) {
    unsigned loaded = 0, have_next = 0; unsigned char next_header[128];
    for (unsigned i = 0; i < tiny_count; ++i) {
        RioTinyEntry *e = &tiny[i];
        unsigned char header[128]; RioTextureLod plan;
        int known = have_next;
        if (known) memcpy(header, next_header, 128);
        have_next = 0;
        if (atomic_load_explicit(&e->ready, memory_order_acquire)) continue;
        if (!known && !raw_read(fd, header, 128, e->offset)) continue;
        if (!rio_lod_plan_edge(header, e->size, &plan, RIO_ATLAS_TINY_EDGE)) continue;
        uint32_t tail = plan.output_size - 128;
        int adjacent = i + 1 < tiny_count && tiny[i + 1].offset == e->offset + e->size;
        unsigned char *blob = malloc(plan.output_size + (adjacent ? 128u : 0u));
        if (!blob || !raw_read(fd, blob + 128, tail + (adjacent ? 128u : 0u), (uint64_t)e->offset + 128 + plan.skip)) {
            free(blob); continue;
        }
        if (adjacent) { memcpy(next_header, blob + 128 + tail, 128); have_next = 1; }
        memcpy(blob, plan.header, 128);
        memcpy(e->header, header, 128); e->blob = blob; e->length = plan.output_size;
        atomic_store_explicit(&e->ready, 1, memory_order_release);
        atomic_fetch_add(&tiny_ready, 1);
        ++loaded;
    }
    return loaded;
}
static const RioTinyEntry *tiny_find(uint32_t offset, uint32_t size) {
    unsigned first = 0, count = tiny_count;
    while (count) {
        unsigned half = count / 2;
        if (tiny[first + half].offset < offset) { first += half + 1; count -= half + 1; }
        else count = half;
    }
    if (first >= tiny_count || tiny[first].offset != offset || tiny[first].size != size) return NULL;
    return atomic_load_explicit(&tiny[first].ready, memory_order_acquire) ? &tiny[first] : NULL;
}

#ifdef __vita__
static void *tiny_thread(void *unused) {
    (void)unused;
    sceKernelChangeThreadPriority(0, 230);   // below the streaming worker
    uint64_t began = now_us();
    int fd = open(archive_paths[0], O_RDONLY);
    unsigned loaded = fd >= 0 ? gangstar_atlas_stream_tiny_fill(fd) : 0;
    if (fd >= 0) close(fd);
    size_t bytes = 0;
    for (unsigned i = 0; i < tiny_count; ++i) bytes += tiny[i].length;
    l_warn("RIO_ATLAS_TINY loaded=%u listed=%u bytes=%u elapsed_us=%llu", loaded, tiny_count, (unsigned)bytes,
        (unsigned long long)(now_us() - began));
    return NULL;
}
void gangstar_atlas_stream_tiny_start(void) {
    static int started;
    if (started || !tiny) return;
    started = 1;
    pthread_t thread;
    if (!pthread_create(&thread, NULL, tiny_thread, NULL)) pthread_detach(thread);
}
#endif

// Frame thread, from the OBB entry-open hook. Returns an owned placeholder DDS
// (header + the entry's own mips up to placeholder_edge) or NULL for the normal
// path. target_edge 0 swaps in the full entry; otherwise its chain up to that edge.
// A resident placeholder, when loaded, replaces placeholder_edge (no read).
static void *open_job(int archive, uint32_t offset, uint32_t size, unsigned target_edge,
    unsigned placeholder_edge, uint32_t *length, int lightmap) {
    if (archive < 0 || archive > 1 || size < 128 || !length) return NULL;
    const RioTinyEntry *resident = archive == 0 ? tiny_find(offset, size) : NULL;
    if (resident && target_edge && RIO_ATLAS_TINY_EDGE >= target_edge) resident = NULL;
    if (lightmap && !resident) return NULL;   // lightmaps never read on the frame thread
    if (!resident && target_edge && placeholder_edge >= target_edge) return NULL;
    uint64_t began = now_us();
    pthread_mutex_lock(&lock);
    int slot = rio_atlas_reserve(&table);
    if (slot < 0) { ++table.busy; pthread_mutex_unlock(&lock); return NULL; }
    table.jobs[slot].state = RIO_ATLAS_READING;   // held by this call while it reads
    pthread_mutex_unlock(&lock);

    unsigned char header[128]; RioTextureLod plan, target; unsigned char *placeholder = NULL;
    int ok;
    if (resident) {
        memcpy(header, resident->header, 128);
        plan.skip = 0; plan.output_size = resident->length; memcpy(plan.header, resident->blob, 128);
        ok = ensure_worker() && (placeholder = malloc(plan.output_size)) != NULL;
        if (ok) memcpy(placeholder, resident->blob, plan.output_size);
    } else {
        int fd = archive_fd(frame_fds, archive);
        ok = fd >= 0 && ensure_worker() && read_header(fd, archive, offset, size, header) &&
            rio_lod_plan_edge(header, size, &plan, placeholder_edge);
        if (ok) {
            placeholder = malloc(plan.output_size);
            ok = placeholder && read_exact(fd, placeholder + 128, plan.output_size - 128, (uint64_t)offset + 128 + plan.skip);
            if (ok) memcpy(placeholder, plan.header, 128);
        }
    }
    // The swap target: the reduced chain when it differs from the entry, else the whole entry.
    int full = !(ok && target_edge && rio_lod_plan_edge(header, size, &target, target_edge));
    if (ok && full) { target.skip = 0; target.output_size = size; memcpy(target.header, header, 128); }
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
        .read_offset = 128 + target.skip, .read_size = target.output_size - 128, .full = full, .lightmap = lightmap};
    if (resident) { rio_atlas_tag(placeholder, plan.output_size, ++tiny_tag); ++tiny_hits; }
    if (lightmap) ++lightmap_opened;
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
void *gangstar_atlas_stream_open(int archive, uint32_t offset, uint32_t size, unsigned target_edge,
    unsigned placeholder_edge, uint32_t *length) {
    return open_job(archive, offset, size, target_edge, placeholder_edge, length, 0);
}
// Lightmaps (kept whole): a resident placeholder now, the original entry from
// the worker (copied from the source cache when it holds it). NULL when the
// entry has no resident placeholder yet: the caller keeps its normal path.
void *gangstar_atlas_stream_open_lightmap(uint32_t offset, uint32_t size, uint32_t *length) {
    return open_job(0, offset, size, 0, RIO_ATLAS_TINY_EDGE, length, 1);
}

void gangstar_atlas_stream_uploaded(unsigned level, unsigned format, uint32_t bytes, const void *data, unsigned bound) {
    if (level || format != RIO_ATLAS_FORMAT) return;
    pthread_mutex_lock(&lock);
    int slot = rio_atlas_claim(&table, level, format, bytes, data, bound, now_us());
    if (slot >= 0 && table.jobs[slot].lightmap) ++lightmap_claimed;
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
    vgl_etc1_preswizzled = job->swizzled;
    for (uint32_t level = 0; level < levels; ++level) {
        uint32_t bytes = rio_atlas_level_bytes(width, height);
        if (p + bytes > end) break;
        gangstar_compressed_tex_image(GL_TEXTURE_2D, (GLint)level, RIO_ATLAS_FORMAT, (GLsizei)width,
            (GLsizei)height, 0, (GLsizei)bytes, p);
        p += bytes;
        if (width > 1) width >>= 1;
        if (height > 1) height >>= 1;
    }
    vgl_etc1_preswizzled = 0;
    glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
}
#else
void rio_atlas_test_swap(RioAtlasJob *job);
static void swap(RioAtlasJob *job) { rio_atlas_test_swap(job); }
static int gangstar_texture_hot_offer(int a, uint64_t o, uint32_t s, void *d) { (void)a; (void)o; (void)s; (void)d; return 0; }
#endif

/* Staged swaps. Putting a 2048 chain in GPU order and copying it to graphics
 * memory took 10-15 ms of one frame. Now the frame thread only reserves that
 * memory; the copier fills it, and a later frame points the texture at it. */
#ifndef GANGSTAR_GL_QUEUE
// The chain as the texture will hold it: behind the levels the engine skipped.
typedef struct { uint32_t width, height, levels; const unsigned char *first; } Chain;
static int staged_chain(const RioAtlasJob *job, Chain *c) {
    c->width = rio_lod_u32(job->header + 16); c->height = rio_lod_u32(job->header + 12); c->levels = rio_lod_u32(job->header + 28);
    c->first = job->data + 128;
    if (!c->width || !c->height || (c->width & (c->width - 1)) || (c->height & (c->height - 1)) || !c->levels) return 0;
    for (unsigned skip = 0; skip < job->drop && c->levels > 1; ++skip, --c->levels) {
        c->first += rio_atlas_level_bytes(c->width, c->height);
        if (c->width > 1) c->width >>= 1;
        if (c->height > 1) c->height >>= 1;
    }
    // Exactly the bytes that were read.
    uint32_t w = c->width, h = c->height, total = 0;
    for (uint32_t i = 0; i < c->levels; ++i) {
        total += rio_atlas_level_bytes(w, h);
        if (w > 1) w >>= 1;
        if (h > 1) h >>= 1;
    }
    return c->levels <= 13 && (uint32_t)(c->first - (job->data + 128)) + total == job->read_size;
}
#ifdef __vita__
void *vglEtc1ChainAlloc(uint32_t width, uint32_t height, uint32_t levels);
int vglEtc1ChainInstall(GLuint name, void *data, uint32_t width, uint32_t height, uint32_t levels);
#define staging_on 1
static void order_level(unsigned char *out, const unsigned char *in, uint32_t width, uint32_t height) {
    const uint32_t w = rio_atlas_blocks(width), h = rio_atlas_blocks(height);
    SwizzleTexDataETC1(out, (uint8_t *)in, 0, 0, w, h, w, rio_atlas_blocks(width < height ? width : height));
}
#else
int rio_atlas_test_staging;   // off: the earlier tests expect direct swaps
int rio_atlas_test_no_memory;
int rio_atlas_test_install(RioAtlasJob *job, uint32_t width, uint32_t height, uint32_t levels) __attribute__((weak));
#define staging_on rio_atlas_test_staging
static void *vglEtc1ChainAlloc(uint32_t w, uint32_t h, uint32_t levels) {
    size_t n = 0;
    for (; levels; --levels) { n += rio_atlas_level_bytes(w, h); if (w > 1) w >>= 1; if (h > 1) h >>= 1; }
    return rio_atlas_test_no_memory ? NULL : malloc(n);
}
static void order_level(unsigned char *out, const unsigned char *in, uint32_t w, uint32_t h) { memcpy(out, in, rio_atlas_level_bytes(w, h)); }
#endif
static pthread_cond_t copy_work = PTHREAD_COND_INITIALIZER;
static int copier_state;   // 0 not started, 1 running, -1 failed
static void *copier(void *unused) {
    (void)unused;
#ifdef __vita__
    sceKernelChangeThreadPriority(0, 210);   // below audio (191), before the reading worker (220)
#endif
    pthread_mutex_lock(&lock);
    for (;;) {
        int slot = -1;
        for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i)
            if (table.jobs[i].state == RIO_ATLAS_COPYING && (slot < 0 || table.jobs[i].claimed_us < table.jobs[slot].claimed_us)) slot = (int)i;
        if (slot < 0) { pthread_cond_wait(&copy_work, &lock); continue; }
        // A COPYING job is this thread's: nothing else frees or moves it.
        RioAtlasJob job = table.jobs[slot];
        pthread_mutex_unlock(&lock);
        Chain c;
        if (!job.cancelled && staged_chain(&job, &c)) {
            unsigned char *out = job.gpu; const unsigned char *in = c.first;
            for (uint32_t level = 0; level < c.levels; ++level) {
                const uint32_t bytes = rio_atlas_level_bytes(c.width, c.height);
                if (job.swizzled) memcpy(out, in, bytes); else order_level(out, in, c.width, c.height);
                out += bytes; in += bytes;
                if (c.width > 1) c.width >>= 1;
                if (c.height > 1) c.height >>= 1;
            }
            __sync_synchronize();
        }
        pthread_mutex_lock(&lock);
        table.jobs[slot].state = RIO_ATLAS_STAGED;
    }
    return NULL;
}
// Frame thread, lock held: hands a loaded job to the copier. 0: upload it directly.
static int stage(RioAtlasJob *job) {
    Chain c;
    if (!staging_on || copier_state < 0 || rio_atlas_job_bytes(job) < RIO_ATLAS_STAGE_MIN || !staged_chain(job, &c)) return 0;
    if (!copier_state) {
        pthread_t thread;
        copier_state = pthread_create(&thread, NULL, copier, NULL) ? -1 : 1;
        if (copier_state < 0) return 0;
        pthread_detach(thread);
    }
    if (!(job->gpu = vglEtc1ChainAlloc(c.width, c.height, c.levels))) return 0;
    job->state = RIO_ATLAS_COPYING;
    pthread_cond_signal(&copy_work);
    return 1;
}
static void install(RioAtlasJob *job) {
    Chain c;
    if (!job->gpu) { swap(job); return; }
#ifdef __vita__
    const int done = staged_chain(job, &c) && vglEtc1ChainInstall(job->gl, job->gpu, c.width, c.height, c.levels);
#else
    const int done = staged_chain(job, &c) && rio_atlas_test_install && rio_atlas_test_install(job, c.width, c.height, c.levels);
#endif
    if (!done) { gpu_free(job->gpu); swap(job); }   // not a texture this can be put into: the normal way
    job->gpu = NULL;
}
#else
#define stage(job) 0
#define install swap
#endif

// Upload a taken job, then keep or free its bytes.
static void finish_swap(RioAtlasJob *job) {
    uint64_t began = now_us();
    install(job);
    swap_us += now_us() - began;
    // A full target is the entry's exact bytes: keep it for the next reopen.
    // Lightmaps stay out of it: the source cache already keeps the ones worth keeping.
    if (!job->full || job->lightmap || !gangstar_texture_hot_offer(job->archive, job->offset, job->size, job->data))
        free(job->data);
}
#ifdef GANGSTAR_GL_QUEUE
// On the GL worker, in order with the draws: waiting for the queue to empty
// here cost up to 9 ms per frame while driving.
static void queued_swap(void *taken) { finish_swap(taken); free(taken); }
#endif

#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
unsigned rio_swap_frame_us, rio_swap_frame_bytes, rio_swap_frame_count;   // this frame's swaps, for the slow-frame log
#endif
// Frame thread, once per frame: up to RIO_ATLAS_SWAP_MAX swaps, stopping once
// RIO_ATLAS_SWAP_BYTES were uploaded (always at least one ready swap).
void gangstar_atlas_stream_frame(void) {
    size_t uploaded = 0;
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
    rio_swap_frame_us = rio_swap_frame_bytes = rio_swap_frame_count = 0;
#endif
    for (unsigned n = 0; n < RIO_ATLAS_SWAP_MAX && uploaded < RIO_ATLAS_SWAP_BYTES; ++n) {
        pthread_mutex_lock(&lock);
        size_t waiting_before = rio_atlas_ready_bytes(&table);
        int slot = rio_atlas_step(&table, now_us(), release);
        if (rio_atlas_ready_bytes(&table) < waiting_before) pthread_cond_signal(&work);   // room for another read
        if (slot < 0) { pthread_mutex_unlock(&lock); return; }
        if (table.jobs[slot].state == RIO_ATLAS_READY && stage(&table.jobs[slot])) { pthread_mutex_unlock(&lock); continue; }
        RioAtlasJob job = table.jobs[slot];
        table.jobs[slot] = (RioAtlasJob){0};   // taken: the worker never sees READY jobs
        ++table.swapped;
        pthread_cond_signal(&work);
        pthread_mutex_unlock(&lock);
        if (!job.gpu) uploaded += rio_atlas_job_bytes(&job);
#ifdef GANGSTAR_GL_QUEUE
        RioAtlasJob *taken = malloc(sizeof(*taken));
        if (taken) { *taken = job; gangstar_glq_call(queued_swap, taken); continue; }
        GANGSTAR_GL_SYNC();
#endif
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
        const uint64_t swap_began = now_us();
#endif
        finish_swap(&job);
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
        rio_swap_frame_us += (unsigned)(now_us() - swap_began); rio_swap_frame_bytes += (unsigned)rio_atlas_job_bytes(&job); ++rio_swap_frame_count;
#endif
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
        "placeholder_us=%llu worker_reads=%u worker_us=%llu swap_us=%llu header_hits=%u header_reads=%u "
        "tiny_ready=%u tiny_hits=%u lightmap_opened=%u lightmap_claimed=%u lightmap_source=%u lightmap_read=%u",
        table.opened, table.claimed, table.late_claims, table.swapped, table.cancelled, table.parked, table.expired,
        table.failed, table.busy, table.ineligible, table.unmatched, pending, parked_now,
        (unsigned long long)table.claim_wait_max_us, (unsigned long long)placeholder_us, worker_reads,
        (unsigned long long)worker_us, (unsigned long long)swap_us, header_hits, header_reads,
        atomic_load(&tiny_ready), tiny_hits, lightmap_opened, lightmap_claimed, lightmap_source, lightmap_read);
    header_hits = header_reads = 0;
    tiny_hits = lightmap_opened = lightmap_claimed = lightmap_source = lightmap_read = 0;
    table.opened = table.claimed = table.swapped = table.cancelled = table.expired = table.failed = 0;
    table.busy = table.ineligible = table.parked = table.late_claims = table.unmatched = worker_reads = 0;
    table.claim_wait_max_us = 0; placeholder_us = worker_us = swap_us = 0;
    pthread_mutex_unlock(&lock);
}
#endif
