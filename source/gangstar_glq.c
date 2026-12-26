#if defined(GANGSTAR_GL_QUEUE) || defined(GLQ_HOST_TEST)
#include "gangstar_glq.h"
#include <stdatomic.h>
#include <string.h>
#include <malloc.h>

/* ---------------------------------------------------------------- platform */
#ifdef GLQ_HOST_TEST
#include <pthread.h>
#include <semaphore.h>
#include <unistd.h>
#include <time.h>
typedef unsigned GLenum; typedef int GLint; typedef unsigned GLuint; typedef int GLsizei;
typedef float GLfloat; typedef unsigned char GLboolean; typedef unsigned GLbitfield; typedef long GLintptr; typedef long GLsizeiptr;
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_UNSIGNED_BYTE 0x1401
#define GL_SHORT 0x1402
#define GL_UNSIGNED_SHORT 0x1403
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_BYTE 0x1400
#define GL_FIXED 0x140C
#define GL_HALF_FLOAT_OES 0x8D61
#define l_warn(...) ((void)0)
#define l_info(...) ((void)0)
static sem_t wake_sema, frame_sema;
static void glq_sleep(unsigned us) { usleep(us); }
static void glq_sem_init(void) { sem_init(&wake_sema, 0, 0); sem_init(&frame_sema, 0, 0); }
static void glq_wait(sem_t *s) { sem_wait(s); }
static void glq_wait_timeout(sem_t *s, unsigned us) {
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (long)us * 1000; if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    sem_timedwait(s, &t);
}
static void glq_signal(sem_t *s) { sem_post(s); }
typedef pthread_t GlqThread;
static GlqThread glq_thread_id(void) { return pthread_self(); }
#define WAKE (&wake_sema)
#define FRAME (&frame_sema)
// Supplied by the test: classification of engine memory and the vitaGL calls replay needs.
int glq_test_extra_range(uintptr_t p, uintptr_t *end);
int glq_test_live(uintptr_t p);
static uint32_t glq_test_origin;   // where the byte counters start
void glq_test_pin(uintptr_t p, uint32_t position);
#define scratch_live glq_test_live
#define scratch_pin glq_test_pin
#define scratch_release_late() ((void)0)
unsigned glq_test_scratch_ranges(uintptr_t *ranges, unsigned capacity);
void glq_test_bind_buffer(GLenum target, GLuint buffer);
void glq_test_attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer);
#define extra_range glq_test_extra_range
#define scratch_ranges glq_test_scratch_ranges
#define direct_bind_buffer glq_test_bind_buffer
#define direct_attrib_pointer glq_test_attrib_pointer
#else
#include "utils/logger.h"
#include <kubridge.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/cpu.h>
#include <so_util/so_util.h>
#include <stdlib.h>
#include <vitaGL.h>
static SceUID wake_sema, frame_sema;
static void glq_sleep(unsigned us) { sceKernelDelayThread(us); }
static void glq_sem_init(void) {
    wake_sema = sceKernelCreateSema("glq_wake", 0, 0, 0x7fffffff, NULL);
    frame_sema = sceKernelCreateSema("glq_frame", 0, 0, 0x7fffffff, NULL);
}
static void glq_wait(SceUID s) { sceKernelWaitSema(s, 1, NULL); }
static void glq_wait_timeout(SceUID s, unsigned us) { SceUInt timeout = us; sceKernelWaitSema(s, 1, &timeout); }
static void glq_signal(SceUID s) { sceKernelSignalSema(s, 1); }
typedef SceUID GlqThread;
static GlqThread glq_thread_id(void) { return sceKernelGetThreadId(); }
#define WAKE wake_sema
#define FRAME frame_sema
int gangstar_vertex_extra_range(uintptr_t pointer, uintptr_t *end);
unsigned gangstar_vertex_scratch_ranges(uintptr_t *ranges, unsigned capacity);
#define extra_range gangstar_vertex_extra_range
int gangstar_vertex_scratch_live(uintptr_t pointer);
void gangstar_vertex_scratch_pin(uintptr_t pointer, uint32_t position);
void gangstar_vertex_scratch_release_late(void);
void gangstar_vertex_scratch_late_report(unsigned frames);
#define scratch_live gangstar_vertex_scratch_live
#define scratch_pin gangstar_vertex_scratch_pin
#define scratch_release_late gangstar_vertex_scratch_release_late
#define scratch_ranges gangstar_vertex_scratch_ranges
#define direct_bind_buffer glBindBuffer
#define direct_attrib_pointer glVertexAttribPointer
#endif

/* -------------------------------------------------------------------- ring */
#ifndef GLQ_WAKE_BATCH
#define GLQ_WAKE_BATCH 64u
#endif
#ifndef GLQ_SPIN_ROUNDS
#define GLQ_SPIN_ROUNDS 4000u     // polls before the worker sleeps (~tens of microseconds)
#endif
#ifndef GLQ_SMALL_DRAW_BYTES
#define GLQ_SMALL_DRAW_BYTES 65536u    // vitaGL's rio_small_client_draw limit
#endif
#ifndef GLQ_RING_BYTES
#define GLQ_RING_BYTES (2u << 20)
#endif
// The positions are 32-bit byte counters that wrap: only a power of two keeps
// offsets continuous there (every ~4 minutes of play).
_Static_assert(!(GLQ_RING_BYTES & (GLQ_RING_BYTES - 1)), "ring size must be a power of two");
#ifdef GLQ_COMPARE
static uint32_t ring_bytes = GLQ_RING_BYTES;   // changed only while the ring is empty
#else
#define ring_bytes GLQ_RING_BYTES
#endif
enum { KIND_CALL, KIND_DRAW, KIND_SWAP };
typedef uintptr_t Word;     // one argument: pointer-sized (32-bit on the Vita)
typedef void (*Call6)(Word, Word, Word, Word, Word, Word);
enum { SIG_WORDS, SIG_F2, SIG_F4, SIG_U_F4 };   // float arguments replay through typed calls
typedef struct {
    uint32_t bytes;          // whole record, 8-byte multiple
    uint8_t kind, sig;
    uint16_t nremap;
    int16_t data_arg;        // argument replaced by the data address, or -1
    uint16_t index_arg;      // for draws: argument holding client indices (or 0xffff)
    uint32_t data_offset;    // from the record start
    uintptr_t fn;
    Word args[6];
    uint32_t array_binding;  // draws: GL_ARRAY_BUFFER binding when recorded
#ifdef GLQ_VERIFY
    struct { uintptr_t begin; uint32_t bytes, hash; } check[4];   // vertices left in place
    uint32_t nchecks, pad2;
#endif
} Record;
typedef struct {             // draws: one remapped attribute
    uint8_t index, size, normalized, pad;
    uint32_t type;
    int32_t stride;
    uintptr_t original;          // engine pointer
    int32_t offset;              // the pointer's copy, from the record start
} Remap;

static uint8_t *ring;
static _Atomic GlqThread worker_id;
static _Atomic uint32_t written, consumed;     // byte counters, wrap at 2^32
static _Atomic int sleeping, running_flag, stop_flag;
static _Atomic uint32_t frames_submitted, frames_done;
static struct {
    uint64_t records, draws, copied_bytes, drains, sync_draws, waits_full, waits_frame, wakes, stable_in_place;
} stats;
#if defined(GANGSTAR_RELEASE_PERF_LOG) && !defined(GLQ_HOST_TEST)
#define GLQ_STATS 1      // where the queue's time goes, per frame, in the release fps log
#include <psp2/kernel/processmgr.h>
static struct { uint64_t drain, full, frame, record; } spent;   // frame thread
static _Atomic uint32_t worker_busy;                            // the GL calls themselves
static struct { uint64_t us; unsigned calls; } drained_by[129]; // per synchronous function; last = other callers
static const char *drained_name[129];
static unsigned drained_index(uintptr_t return_address);
#define CLOCK() sceKernelGetProcessTimeWide()
#define TIMED(field, code) do { uint64_t began_ = CLOCK(); code; spent.field += CLOCK() - began_; } while (0)
#else
#define TIMED(field, code) do { code; } while (0)
#endif
static unsigned unannounced;   // records committed since the worker was last told

static inline uint32_t ring_used(void) { return atomic_load_explicit(&written, memory_order_relaxed) - atomic_load_explicit(&consumed, memory_order_acquire); }

static void wake_worker(void) {
    unannounced = 0;
    // Order the published `written` before reading `sleeping` (the worker does
    // the reverse), so a worker going to sleep cannot miss this work.
    atomic_thread_fence(memory_order_seq_cst);
    // A sleeping worker costs a kernel call to wake; only then is it signalled.
    if (atomic_load_explicit(&sleeping, memory_order_relaxed) &&
        atomic_exchange_explicit(&sleeping, 0, memory_order_acq_rel)) { ++stats.wakes; glq_signal(WAKE); }
}

// Reserve a record of `bytes` (8-byte multiple) contiguous in the ring.
static Record *reserve(uint32_t bytes) {
    for (;;) {
        uint32_t w = atomic_load_explicit(&written, memory_order_relaxed);
        uint32_t offset = w & (ring_bytes - 1), tail = ring_bytes - offset;
        uint32_t needed = bytes + (tail < bytes ? tail : 0);
        if (ring_bytes - ring_used() > needed) {
            if (tail < bytes) {
                // Records never wrap: skip the end of the ring.
                if (tail >= sizeof(Record)) {
                    Record *pad = (Record *)(ring + offset);
                    memset(pad, 0, sizeof(*pad));
                    pad->bytes = tail; pad->kind = KIND_CALL; pad->data_arg = -1;   // fn 0: skipped
                }
                atomic_store_explicit(&written, w + tail, memory_order_release);
                continue;
            }
            Record *r = (Record *)(ring + offset);
            memset(r, 0, sizeof(*r));
            r->bytes = bytes; r->data_arg = -1; r->index_arg = 0xffff;
            return r;
        }
        ++stats.waits_full;
        TIMED(full, wake_worker(); glq_sleep(50));
    }
}
static void commit(Record *r) {
    ++stats.records;
    unsigned kind = r->kind;
    atomic_store_explicit(&written, atomic_load_explicit(&written, memory_order_relaxed) + r->bytes, memory_order_release);
    // State calls batch up; a draw, a swap or a full batch hands work over.
    if (kind != KIND_CALL || ++unannounced >= GLQ_WAKE_BATCH) wake_worker();
}
static inline uint32_t align8(uint32_t n) { return (n + 7u) & ~7u; }
static inline float ffrom(Word w) { uint32_t u = (uint32_t)w; float f; memcpy(&f, &u, 4); return f; }

enum { MEM_STABLE, MEM_BLOCK, MEM_STACK, MEM_UNKNOWN };
#ifdef GLQ_VERIFY
static _Atomic unsigned verify_checked, verify_changed, verify_bytes;
static uint32_t verify_hash(const void *p, uint32_t n) {
    uint32_t h = 2166136261u; const uint8_t *b = p;
    for (; n >= 4; n -= 4, b += 4) { uint32_t w; memcpy(&w, b, 4); h = (h ^ w) * 16777619u; h ^= h >> 15; }
    while (n--) h = (h ^ *b++) * 16777619u;
    return h;
}
// What still gets copied: by source range, and whether its bytes ever change.
#define COPY_SOURCES 256
static struct { uintptr_t begin; uint32_t bytes, hash, copies, changes, kind, count; } copy_source[COPY_SOURCES];
static uint64_t copy_kind_bytes[4];
static void note_copy(uintptr_t begin, uint32_t bytes, unsigned kind, unsigned count) {
    copy_kind_bytes[kind] += bytes;
    uint32_t h = verify_hash((const void *)begin, bytes);
    for (unsigned k = 0, i = (begin >> 4) % COPY_SOURCES; k < 32; ++k, i = (i + 1) % COPY_SOURCES) {
        if (copy_source[i].begin && (copy_source[i].begin != begin || copy_source[i].bytes != bytes)) continue;
        if (!copy_source[i].begin) { copy_source[i].begin = begin; copy_source[i].bytes = bytes; copy_source[i].hash = h; copy_source[i].kind = kind; copy_source[i].count = count; }
        ++copy_source[i].copies;
        if (copy_source[i].hash != h) { ++copy_source[i].changes; copy_source[i].hash = h; }
        return;
    }
}
static void verify(const Record *r) {
    for (unsigned i = 0; i < r->nchecks; ++i) {
        ++verify_checked; verify_bytes += r->check[i].bytes / 1024;
        if (verify_hash((void *)r->check[i].begin, r->check[i].bytes) != r->check[i].hash) ++verify_changed;
    }
}
#else
#define verify(r) ((void)0)
#endif
/* ------------------------------------------------------------------ replay */
static void execute(Record *r) {
    if (r->kind == KIND_CALL && !r->fn) return;   // padding at the ring's end
    Word a[6];
    memcpy(a, r->args, sizeof(a));
    uint8_t *base = (uint8_t *)r;
    if (r->data_arg >= 0) a[r->data_arg] = (Word)(base + r->data_offset);
    if (r->kind == KIND_SWAP) {
        ((void (*)(void))r->fn)();
        atomic_fetch_add_explicit(&frames_done, 1, memory_order_release);
        glq_signal(FRAME);
        return;
    }
    if (r->kind == KIND_CALL) {
        if (!r->fn) return;
        switch (r->sig) {
        case SIG_F2: ((void (*)(float, float))r->fn)(ffrom(a[0]), ffrom(a[1])); return;
        case SIG_F4: ((void (*)(float, float, float, float))r->fn)(ffrom(a[0]), ffrom(a[1]), ffrom(a[2]), ffrom(a[3])); return;
        case SIG_U_F4: ((void (*)(unsigned, float, float, float, float))r->fn)((unsigned)a[0], ffrom(a[1]), ffrom(a[2]), ffrom(a[3]), ffrom(a[4])); return;
        default: ((Call6)r->fn)(a[0], a[1], a[2], a[3], a[4], a[5]); return;
        }
    }
    Remap *remap = (Remap *)(base + sizeof(Record));
    verify(r);
    if (r->nremap) {
        if (r->array_binding) direct_bind_buffer(GL_ARRAY_BUFFER, 0);
        for (unsigned i = 0; i < r->nremap; ++i)
            direct_attrib_pointer(remap[i].index, remap[i].size, remap[i].type, remap[i].normalized, remap[i].stride, base + remap[i].offset);
        if (r->array_binding) direct_bind_buffer(GL_ARRAY_BUFFER, r->array_binding);
    }
    ((Call6)r->fn)(a[0], a[1], a[2], a[3], a[4], a[5]);
    verify(r);   // vitaGL has copied them by now
    if (r->nremap) {
        // Later draws must not see the copies: restore the engine's pointers.
        if (r->array_binding) direct_bind_buffer(GL_ARRAY_BUFFER, 0);
        for (unsigned i = 0; i < r->nremap; ++i)
            direct_attrib_pointer(remap[i].index, remap[i].size, remap[i].type, remap[i].normalized, remap[i].stride, (const void *)(uintptr_t)remap[i].original);
        if (r->array_binding) direct_bind_buffer(GL_ARRAY_BUFFER, r->array_binding);
    }
}

static void *worker(void *unused) {
    (void)unused;
    worker_id = glq_thread_id();
    for (;;) {
        uint32_t c = atomic_load_explicit(&consumed, memory_order_relaxed);
        if (c == atomic_load_explicit(&written, memory_order_acquire)) {
            if (atomic_load(&stop_flag)) return NULL;
            // The frame thread records in bursts: poll briefly before sleeping.
            unsigned spin = 0;
            while (spin < GLQ_SPIN_ROUNDS && c == atomic_load_explicit(&written, memory_order_acquire)) ++spin;
            if (spin < GLQ_SPIN_ROUNDS) continue;
            atomic_store_explicit(&sleeping, 1, memory_order_seq_cst);
            if (c != atomic_load_explicit(&written, memory_order_seq_cst)) { atomic_store(&sleeping, 0); continue; }
            glq_wait(WAKE);
            continue;
        }
        uint32_t offset = c & (ring_bytes - 1), tail = ring_bytes - offset;
        if (tail < sizeof(Record)) { atomic_store_explicit(&consumed, c + tail, memory_order_release); continue; }
        Record *r = (Record *)(ring + offset);
        uint32_t bytes = r->bytes;
#ifdef GLQ_STATS
        uint64_t began = r->kind == KIND_CALL ? 0 : CLOCK();   // draws and swaps; state calls are timed by count
#endif
        execute(r);
#ifdef GLQ_STATS
        if (began) atomic_fetch_add_explicit(&worker_busy, (uint32_t)(CLOCK() - began), memory_order_relaxed);
#endif
        atomic_store_explicit(&consumed, c + bytes, memory_order_release);
    }
}

/* ------------------------------------------------------------- frame side */
static struct {
    GLuint array_buffer, element_buffer;
    struct { uint8_t enabled, size, normalized; GLenum type; GLsizei stride; uintptr_t pointer; GLuint buffer; } attrib[GLQ_MAX_ATTRIBS];
} shadow;

uint32_t gangstar_glq_consumed(void) { return atomic_load_explicit(&consumed, memory_order_acquire); }
int gangstar_glq_running(void) { return atomic_load_explicit(&running_flag, memory_order_acquire); }

void gangstar_glq_drain(void) {
    if (!gangstar_glq_running()) return;
    if (glq_thread_id() == worker_id) return;   // waiting for itself would never end; its own GL calls are in order
    ++stats.drains;
#ifdef GLQ_STATS
    uint64_t began = CLOCK();
#endif
    while (ring_used()) { wake_worker(); glq_sleep(20); }
#ifdef GLQ_STATS
    uint64_t us = CLOCK() - began;
    unsigned by = drained_index((uintptr_t)__builtin_return_address(0));
    spent.drain += us; drained_by[by].us += us; ++drained_by[by].calls;
#endif
}

int gangstar_glq_owns(uintptr_t address, uintptr_t *end) {
    if (!ring || address < (uintptr_t)ring || address >= (uintptr_t)ring + GLQ_RING_BYTES) return 0;
    *end = (uintptr_t)ring + GLQ_RING_BYTES;
    return 1;
}

// Records a call whose arguments are plain words.
static void record_call_sig(uintptr_t fn, const Word *args, unsigned count, int sig) {
    Record *r = reserve(sizeof(Record));
    r->fn = fn; r->sig = (uint8_t)sig; memcpy(r->args, args, count * sizeof(Word));
    commit(r);
}
static void record_call(uintptr_t fn, const Word *args, unsigned count) { record_call_sig(fn, args, count, SIG_WORDS); }
// Records a call with one pointer argument whose `bytes` are copied now.
static void record_data_call(uintptr_t fn, const Word *args, unsigned count, int data_arg, const void *data, uint32_t bytes) {
    if (!data) { record_call(fn, args, count); return; }
    Record *r = reserve(sizeof(Record) + align8(bytes));
    r->fn = fn; memcpy(r->args, args, count * sizeof(Word));
    r->data_arg = (int16_t)data_arg; r->data_offset = sizeof(Record);
    memcpy((uint8_t *)r + sizeof(Record), data, bytes);
    stats.copied_bytes += bytes;
    commit(r);
}

static unsigned type_bytes(GLenum type) {
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT_OES: return 2;
    case GL_FLOAT: case GL_FIXED: case GL_UNSIGNED_INT: return 4;
    default: return 0;
    }
}

// Classifies engine memory the way the selective snapshot path does.
static int classify(uintptr_t p, uintptr_t *end) {
    int extra = extra_range(p, end);
    if (extra < 0) return MEM_UNKNOWN;
    if (extra > 0) return MEM_BLOCK;
    uintptr_t ranges[4];
    if (scratch_ranges(ranges, 2) != 2) return MEM_UNKNOWN;
    if (p >= ranges[0] && p < ranges[1]) return MEM_UNKNOWN;   // heap memory no allocation covers
    if (p >= ranges[2] && p < ranges[3]) { *end = ranges[3]; return MEM_STACK; }
    return MEM_STABLE;
}

#include "../lib/vitagl/source/utils/index_max.h"
static uint32_t max_index(const void *indices, GLenum type, GLsizei count) {
    uint32_t top = 0;
    if (type == GL_UNSIGNED_SHORT) top = rio_index_max16(indices, (size_t)count);
    else if (type == GL_UNSIGNED_BYTE) { const uint8_t *i = indices; for (GLsizei k = 0; k < count; ++k) if (i[k] > top) top = i[k]; }
    else { const uint32_t *i = indices; for (GLsizei k = 0; k < count; ++k) if (i[k] > top) top = i[k]; }
    return top;
}

/* Records a draw. Client-side vertex streams in volatile memory are copied:
 * a temporary-heap allocation from the first such pointer to its end, a stack
 * stream over the vertices the draw can reach. Returns 0 when the draw cannot
 * be captured safely (the caller then drains and draws directly). */
static int record_draw(uintptr_t fn, const Word *args, unsigned nargs, int index_arg,
    const void *indices, GLenum index_type, GLsizei count, int32_t first, uint32_t vertices) {
    struct { unsigned attrib; uintptr_t begin, end; } spans[GLQ_MAX_ATTRIBS], reused[GLQ_MAX_ATTRIBS];
    unsigned nspans = 0, nreused = 0, inplace[GLQ_MAX_ATTRIBS], ninplace = 0;
    uint32_t total = 0;
    uint32_t index_bytes = 0;
    if (index_arg >= 0 && !shadow.element_buffer && indices) {
        unsigned size = type_bytes(index_type);
        if (!size || count < 0) return 0;
        index_bytes = (uint32_t)count * size;
    }
    scratch_release_late();
    // Draws indexed through a buffer object cannot be range-scanned here (the
    // indices live in GPU memory): temporary-heap streams are copied to the end
    // of their allocation, as vitaGL also snapshots them.
    for (unsigned i = 0; i < GLQ_MAX_ATTRIBS; ++i) {
        if (!shadow.attrib[i].enabled || shadow.attrib[i].buffer || !shadow.attrib[i].pointer) continue;
        uintptr_t end = 0, p = shadow.attrib[i].pointer;
        int kind = classify(p, &end);
        if (kind == MEM_UNKNOWN) return 0;
        unsigned element = shadow.attrib[i].size * type_bytes(shadow.attrib[i].type);
        if (!element) return 0;
        // A live temporary block stays put until the worker has drawn it: its
        // release waits (gangstar_vertex_scratch.c), so nothing is copied.
        if (kind == MEM_BLOCK && scratch_live(p)) { inplace[ninplace++] = i; continue; }
        // Only copies need the range of vertices the indices reach.
        if (index_bytes && !vertices && count) vertices = max_index(indices, index_type, count) + 1;
        uint32_t stride = shadow.attrib[i].stride ? (uint32_t)shadow.attrib[i].stride : element;
        if (kind == MEM_STABLE) {
            // vitaGL copies every client stream of a small draw (the engine reuses
            // its UI, cloud and water arrays), and none when an index buffer is
            // bound. Keep those streams as candidates; decided below.
            if (!vertices) ++stats.stable_in_place;
            if (vertices) {
                reused[nreused].attrib = i; reused[nreused].begin = p;
                reused[nreused].end = p + (uintptr_t)(first + vertices - 1) * stride + element;
                total += (uint32_t)(reused[nreused].end - p); ++nreused;
            }
            continue;
        }
        // Copies start at the stream's own pointer: vitaGL classifies a stream
        // by that pointer, which must therefore lie inside the ring.
        uintptr_t begin = p, stop = end;
        if (vertices) {
            uintptr_t reach = p + (uintptr_t)(first + vertices - 1) * stride + element;
            if (reach < stop || kind == MEM_STACK) stop = reach;
            if (stop > end) return 0;
        } else if (kind == MEM_STACK) {
            return 0;   // stack data drawn through an index buffer we cannot read
        }
        spans[nspans].attrib = i; spans[nspans].begin = begin; spans[nspans].end = stop; ++nspans;
        total += (uint32_t)(stop - begin);
    }
    // vitaGL's measure: the union of the streams' byte ranges (interleaved
    // streams counted once), at most 64 KiB.
    (void)total;
    if (nreused) {
        uintptr_t lo[2 * GLQ_MAX_ATTRIBS], hi[2 * GLQ_MAX_ATTRIBS]; unsigned n = 0;
        for (unsigned k = 0; k < nspans; ++k) { lo[n] = spans[k].begin; hi[n++] = spans[k].end; }
        for (unsigned k = 0; k < nreused; ++k) { lo[n] = reused[k].begin; hi[n++] = reused[k].end; }
        for (unsigned a = 0; a < n; ++a)       // merge overlapping ranges
            for (unsigned b = a + 1; b < n;)
                if (lo[b] <= hi[a] && lo[a] <= hi[b]) {
                    if (lo[b] < lo[a]) lo[a] = lo[b];
                    if (hi[b] > hi[a]) hi[a] = hi[b];
                    lo[b] = lo[--n]; hi[b] = hi[n]; b = a + 1;
                } else ++b;
        uint32_t fetched = 0;
        for (unsigned a = 0; a < n; ++a) fetched += (uint32_t)(hi[a] - lo[a]);
        if (fetched <= GLQ_SMALL_DRAW_BYTES)
            for (unsigned k = 0; k < nreused; ++k) spans[nspans++] = reused[k];
    }
    // Interleaved streams share bytes: copy each merged range once, at its
    // original alignment modulo 16, and point every attribute into it.
    uintptr_t glo[GLQ_MAX_ATTRIBS], ghi[GLQ_MAX_ATTRIBS]; unsigned group_of[GLQ_MAX_ATTRIBS], ngroups = 0;
    for (unsigned k = 0; k < nspans; ++k) { glo[ngroups] = spans[k].begin; ghi[ngroups++] = spans[k].end; }
    for (unsigned a = 0; a < ngroups; ++a)
        for (unsigned b = a + 1; b < ngroups;)
            if (glo[b] <= ghi[a] && glo[a] <= ghi[b]) {
                if (glo[b] < glo[a]) glo[a] = glo[b];
                if (ghi[b] > ghi[a]) ghi[a] = ghi[b];
                glo[b] = glo[--ngroups]; ghi[b] = ghi[ngroups]; b = a + 1;
            } else ++b;
    for (unsigned k = 0; k < nspans; ++k)
        for (unsigned g = 0; g < ngroups; ++g)
            if (spans[k].begin >= glo[g] && spans[k].end <= ghi[g]) { group_of[k] = g; break; }
    uint32_t copy_bytes = 0;
    for (unsigned g = 0; g < ngroups; ++g) copy_bytes += 16 + align8((uint32_t)(ghi[g] - glo[g]));
    uint32_t remap_bytes = align8(nspans * sizeof(Remap));
    uint32_t record_bytes = sizeof(Record) + remap_bytes + align8(index_bytes) + copy_bytes;
    if (record_bytes > ring_bytes / 2) return 0;   // could never fit: drawn directly
    Record *r = reserve(record_bytes);
    r->kind = KIND_DRAW; r->fn = fn; memcpy(r->args, args, nargs * sizeof(Word));
    r->nremap = (uint16_t)nspans; r->array_binding = shadow.array_buffer;
    uint8_t *base = (uint8_t *)r;
    uint32_t cursor = sizeof(Record) + remap_bytes;
    if (index_bytes) {
        memcpy(base + cursor, indices, index_bytes);
        r->data_arg = (int16_t)index_arg; r->data_offset = cursor;
        cursor += align8(index_bytes);
    }
    uint32_t group_at[GLQ_MAX_ATTRIBS];
    for (unsigned g = 0; g < ngroups; ++g) {
        uintptr_t at = (uintptr_t)(base + cursor);
        at += (glo[g] - at) & 15u;                 // same address modulo 16 as the source
        uint32_t bytes = (uint32_t)(ghi[g] - glo[g]);
        memcpy((void *)at, (const void *)glo[g], bytes);
        group_at[g] = (uint32_t)(at - (uintptr_t)base);
        cursor = group_at[g] + align8(bytes);
        stats.copied_bytes += bytes;
    }
#ifdef GLQ_VERIFY
    for (unsigned g = 0; g < ngroups; ++g) { uintptr_t end = 0; note_copy(glo[g], (uint32_t)(ghi[g] - glo[g]), (unsigned)classify(glo[g], &end), (unsigned)count); }
#endif
    Remap *remap = (Remap *)(base + sizeof(Record));
    for (unsigned k = 0; k < nspans; ++k) {
        unsigned i = spans[k].attrib, g = group_of[k];
        remap[k] = (Remap){(uint8_t)i, shadow.attrib[i].size, shadow.attrib[i].normalized, 0, shadow.attrib[i].type,
            shadow.attrib[i].stride, shadow.attrib[i].pointer, (int32_t)(group_at[g] + (uint32_t)(spans[k].begin - glo[g]))};
    }
    ++stats.draws;
#ifdef GLQ_VERIFY
    if (!vertices && index_bytes && count) vertices = max_index(indices, index_type, count) + 1;
    for (unsigned k = 0; k < ninplace && k < 4; ++k) {
        unsigned i = inplace[k], element = shadow.attrib[i].size * type_bytes(shadow.attrib[i].type);
        uint32_t stride = shadow.attrib[i].stride ? (uint32_t)shadow.attrib[i].stride : element;
        uintptr_t end = 0, begin = shadow.attrib[i].pointer;
        extra_range(begin, &end);
        if (vertices && begin + (uintptr_t)(first + vertices - 1) * stride + element < end) end = begin + (uintptr_t)(first + vertices - 1) * stride + element;
        r->check[k].begin = begin; r->check[k].bytes = (uint32_t)(end - begin); r->check[k].hash = verify_hash((void *)begin, (uint32_t)(end - begin));
        r->nchecks = k + 1;
    }
#endif
    commit(r);
    uint32_t position = atomic_load_explicit(&written, memory_order_relaxed);
    for (unsigned k = 0; k < ninplace; ++k) scratch_pin(shadow.attrib[inplace[k]].pointer, position);
    return 1;
}

/* ------------------------------------------------------ recorded GL entries
 * Each forwards to the function the game's import resolved to (vitaGL or a
 * port wrapper), directly until the worker runs, then through the ring. */
enum {
    T_glDisableVertexAttribArray, T_glEnableVertexAttribArray, T_glUniform1i, T_glVertexAttribPointer,
    T_glUniform4fv, T_glBindTexture, T_glActiveTexture, T_glUniformMatrix4fv, T_glUniform3fv,
    T_glDrawElements, T_glBindBuffer, T_glUseProgram, T_glUniform1fv, T_glBlendColor, T_glDepthMask,
    T_glColorMask, T_glBlendFunc, T_glDisable, T_glEnable, T_glDepthRangef, T_glDepthFunc,
    T_glUniform2fv, T_glClear, T_glClearColor, T_glScissor, T_glBufferSubData, T_glDrawArrays,
    T_glFlush, T_glVertexAttrib4f, T_glGetError, T_glDeleteBuffers, T_glTexParameteri, T_COUNT
};
static const char *const target_names[T_COUNT] = {
    "glDisableVertexAttribArray", "glEnableVertexAttribArray", "glUniform1i", "glVertexAttribPointer",
    "glUniform4fv", "glBindTexture", "glActiveTexture", "glUniformMatrix4fv", "glUniform3fv",
    "glDrawElements", "glBindBuffer", "glUseProgram", "glUniform1fv", "glBlendColor", "glDepthMask",
    "glColorMask", "glBlendFunc", "glDisable", "glEnable", "glDepthRangef", "glDepthFunc",
    "glUniform2fv", "glClear", "glClearColor", "glScissor", "glBufferSubData", "glDrawArrays",
    "glFlush", "glVertexAttrib4f", "glGetError", "glDeleteBuffers", "glTexParameteri"};
uintptr_t gangstar_glq_targets[T_COUNT];
#define TARGET(name) gangstar_glq_targets[T_##name]
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
#define WORDS(...) (Word[]){__VA_ARGS__}, (unsigned)(sizeof((Word[]){__VA_ARGS__}) / sizeof(Word))
#define LIVE() gangstar_glq_running()

static void q_glDisableVertexAttribArray(GLuint index) {
    if (index < GLQ_MAX_ATTRIBS) shadow.attrib[index].enabled = 0;
    if (!LIVE()) { ((void (*)(GLuint))TARGET(glDisableVertexAttribArray))(index); return; }
    record_call(TARGET(glDisableVertexAttribArray), WORDS(index));
}
static void q_glEnableVertexAttribArray(GLuint index) {
    if (index < GLQ_MAX_ATTRIBS) shadow.attrib[index].enabled = 1;
    if (!LIVE()) { ((void (*)(GLuint))TARGET(glEnableVertexAttribArray))(index); return; }
    record_call(TARGET(glEnableVertexAttribArray), WORDS(index));
}
static void q_glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer) {
    if (index < GLQ_MAX_ATTRIBS) {
        shadow.attrib[index].size = (uint8_t)size; shadow.attrib[index].type = type;
        shadow.attrib[index].normalized = normalized; shadow.attrib[index].stride = stride;
        shadow.attrib[index].pointer = (uintptr_t)pointer; shadow.attrib[index].buffer = shadow.array_buffer;
    }
    if (!LIVE()) { ((void (*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))TARGET(glVertexAttribPointer))(index, size, type, normalized, stride, pointer); return; }
    record_call(TARGET(glVertexAttribPointer), WORDS(index, (uint32_t)size, type, normalized, (uint32_t)stride, (Word)pointer));
}
static void q_glBindBuffer(GLenum target, GLuint buffer) {
    if (target == GL_ARRAY_BUFFER) shadow.array_buffer = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) shadow.element_buffer = buffer;
    if (!LIVE()) { ((void (*)(GLenum, GLuint))TARGET(glBindBuffer))(target, buffer); return; }
    record_call(TARGET(glBindBuffer), WORDS(target, buffer));
}
static void q_glDeleteBuffers(GLsizei n, const GLuint *buffers) {
    // GL unbinds a deleted buffer; keep the shadow in step. Runs after a drain.
    for (GLsizei i = 0; buffers && i < n; ++i) {
        if (buffers[i] && buffers[i] == shadow.array_buffer) shadow.array_buffer = 0;
        if (buffers[i] && buffers[i] == shadow.element_buffer) shadow.element_buffer = 0;
    }
    gangstar_glq_drain();
    ((void (*)(GLsizei, const GLuint *))TARGET(glDeleteBuffers))(n, buffers);
}
#define UNIFORM_V(name, components) \
static void q_##name(GLint location, GLsizei count, const GLfloat *value) { \
    if (!LIVE() || count < 0) { ((void (*)(GLint, GLsizei, const GLfloat *))TARGET(name))(location, count, value); return; } \
    record_data_call(TARGET(name), WORDS((uint32_t)location, (uint32_t)count, 0), 2, value, (uint32_t)count * (components) * 4); \
}
UNIFORM_V(glUniform4fv, 4)
UNIFORM_V(glUniform3fv, 3)
UNIFORM_V(glUniform2fv, 2)
UNIFORM_V(glUniform1fv, 1)
static void q_glUniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    if (!LIVE() || count < 0) { ((void (*)(GLint, GLsizei, GLboolean, const GLfloat *))TARGET(glUniformMatrix4fv))(location, count, transpose, value); return; }
    record_data_call(TARGET(glUniformMatrix4fv), WORDS((uint32_t)location, (uint32_t)count, transpose, 0), 3, value, (uint32_t)count * 64);
}
static void q_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data) {
    if (!LIVE() || size < 0) { ((void (*)(GLenum, GLintptr, GLsizeiptr, const void *))TARGET(glBufferSubData))(target, offset, size, data); return; }
    record_data_call(TARGET(glBufferSubData), WORDS(target, (uint32_t)offset, (uint32_t)size, 0), 3, data, (uint32_t)size);
}
#define SIMPLE1(name, T0) static void q_##name(T0 a) { \
    if (!LIVE()) { ((void (*)(T0))TARGET(name))(a); return; } record_call(TARGET(name), WORDS((uint32_t)a)); }
#define SIMPLE2(name, T0, T1) static void q_##name(T0 a, T1 b) { \
    if (!LIVE()) { ((void (*)(T0, T1))TARGET(name))(a, b); return; } record_call(TARGET(name), WORDS((uint32_t)a, (uint32_t)b)); }
SIMPLE2(glUniform1i, GLint, GLint)
SIMPLE2(glBindTexture, GLenum, GLuint)
SIMPLE1(glActiveTexture, GLenum)
SIMPLE1(glUseProgram, GLuint)
SIMPLE1(glDepthMask, GLboolean)
SIMPLE2(glBlendFunc, GLenum, GLenum)
SIMPLE1(glDisable, GLenum)
SIMPLE1(glEnable, GLenum)
SIMPLE1(glDepthFunc, GLenum)
SIMPLE1(glClear, GLbitfield)
static void q_glTexParameteri(GLenum target, GLenum name, GLint value) {
    if (!LIVE()) { ((void (*)(GLenum, GLenum, GLint))TARGET(glTexParameteri))(target, name, value); return; }
    record_call(TARGET(glTexParameteri), WORDS(target, name, (uint32_t)value));
}
static void q_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    if (!LIVE()) { ((void (*)(GLboolean, GLboolean, GLboolean, GLboolean))TARGET(glColorMask))(r, g, b, a); return; }
    record_call(TARGET(glColorMask), WORDS(r, g, b, a));
}
static void q_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!LIVE()) { ((void (*)(GLint, GLint, GLsizei, GLsizei))TARGET(glScissor))(x, y, w, h); return; }
    record_call(TARGET(glScissor), WORDS((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h));
}
static void q_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    if (!LIVE()) { ((void (*)(GLfloat, GLfloat, GLfloat, GLfloat))TARGET(glBlendColor))(r, g, b, a); return; }
    record_call_sig(TARGET(glBlendColor), WORDS(fbits(r), fbits(g), fbits(b), fbits(a)), SIG_F4);
}
static void q_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    if (!LIVE()) { ((void (*)(GLfloat, GLfloat, GLfloat, GLfloat))TARGET(glClearColor))(r, g, b, a); return; }
    record_call_sig(TARGET(glClearColor), WORDS(fbits(r), fbits(g), fbits(b), fbits(a)), SIG_F4);
}
static void q_glDepthRangef(GLfloat n, GLfloat f) {
    if (!LIVE()) { ((void (*)(GLfloat, GLfloat))TARGET(glDepthRangef))(n, f); return; }
    record_call_sig(TARGET(glDepthRangef), WORDS(fbits(n), fbits(f)), SIG_F2);
}
static void q_glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    if (!LIVE()) { ((void (*)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat))TARGET(glVertexAttrib4f))(index, x, y, z, w); return; }
    record_call_sig(TARGET(glVertexAttrib4f), WORDS(index, fbits(x), fbits(y), fbits(z), fbits(w)), SIG_U_F4);
}
static void q_glFlush(void) {
    if (!LIVE()) { ((void (*)(void))TARGET(glFlush))(); return; }
    record_call(TARGET(glFlush), WORDS(0));
}
static GLenum q_glGetError(void) {
#ifdef GLQ_ERRORS_DISABLED
    // vitaGL is built without validation, but a few calls still record errors
    // (texture uploads among them). The engine checks right after uploads, which
    // run with the ring empty: ask vitaGL then. Errors from queued state calls
    // are not reported, as validation is off anyway.
    if (LIVE() && ring_used()) return 0;
#else
    gangstar_glq_drain();
#endif
    return ((GLenum (*)(void))TARGET(glGetError))();
}
static void q_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    if (LIVE()) {
        int recorded;
        TIMED(record, recorded = record_draw(TARGET(glDrawElements), WORDS(mode, (uint32_t)count, type, (Word)indices), 3, indices, type, count, 0, 0));
        if (recorded) return;
    }
    if (LIVE()) { ++stats.sync_draws; gangstar_glq_drain(); }
    ((void (*)(GLenum, GLsizei, GLenum, const void *))TARGET(glDrawElements))(mode, count, type, indices);
}
static void q_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (LIVE() && count > 0 && first >= 0 &&
        record_draw(TARGET(glDrawArrays), WORDS(mode, (uint32_t)first, (uint32_t)count), -1, NULL, 0, 0, first, (uint32_t)count)) return;
    if (LIVE()) { ++stats.sync_draws; gangstar_glq_drain(); }
    ((void (*)(GLenum, GLint, GLsizei))TARGET(glDrawArrays))(mode, first, count);
}
static void *const recorders[T_COUNT] = {
    q_glDisableVertexAttribArray, q_glEnableVertexAttribArray, q_glUniform1i, q_glVertexAttribPointer,
    q_glUniform4fv, q_glBindTexture, q_glActiveTexture, q_glUniformMatrix4fv, q_glUniform3fv,
    q_glDrawElements, q_glBindBuffer, q_glUseProgram, q_glUniform1fv, q_glBlendColor, q_glDepthMask,
    q_glColorMask, q_glBlendFunc, q_glDisable, q_glEnable, q_glDepthRangef, q_glDepthFunc,
    q_glUniform2fv, q_glClear, q_glClearColor, q_glScissor, q_glBufferSubData, q_glDrawArrays,
    q_glFlush, q_glVertexAttrib4f, q_glGetError, q_glDeleteBuffers, q_glTexParameteri};

void gangstar_glq_call(void (*fn)(void *), void *argument) {
    if (!LIVE()) { fn(argument); return; }
    record_call((uintptr_t)fn, WORDS((Word)argument));
}
void gangstar_glq_clear(float r, float g, float b, float a, unsigned mask) {
    q_glClearColor(r, g, b, a);
    q_glClear(mask);
}

void gangstar_glq_swap(void (*swap)(void)) {
    if (!gangstar_glq_running()) { swap(); return; }
    Record *r = reserve(sizeof(Record));
    r->kind = KIND_SWAP; r->fn = (uintptr_t)swap;
    uint32_t submitted = atomic_fetch_add_explicit(&frames_submitted, 1, memory_order_relaxed) + 1;
    commit(r);
    // Keep at most one earlier frame in flight, so input latency stays bounded.
    while (submitted - atomic_load_explicit(&frames_done, memory_order_acquire) > 1) {
        ++stats.waits_frame;
        TIMED(frame, wake_worker(); glq_wait_timeout(FRAME, 2000));   // a lost wakeup costs 2 ms, never a hang
    }
}

static void start_common(void *storage) {
    ring = storage;
    glq_sem_init();
#ifdef GLQ_HOST_TEST
    atomic_store(&consumed, glq_test_origin); atomic_store(&written, glq_test_origin);
#else
    atomic_store(&consumed, 0); atomic_store(&written, 0);
#endif
}

/* ---------------------------------------------------- host test interface */
#ifdef GLQ_HOST_TEST
static pthread_t worker_thread;
void glq_test_start(void *storage) {
    start_common(storage);
    pthread_create(&worker_thread, NULL, worker, NULL);
    atomic_store_explicit(&running_flag, 1, memory_order_release);
}
void glq_test_stop(void) {
    gangstar_glq_drain();
    atomic_store(&stop_flag, 1); atomic_store(&sleeping, 1); wake_worker(); glq_signal(WAKE);
    pthread_join(worker_thread, NULL);
    atomic_store(&running_flag, 0); atomic_store(&stop_flag, 0);
}
void *glq_test_recorder(const char *name) {
    for (unsigned i = 0; i < T_COUNT; ++i) if (!strcmp(target_names[i], name)) return recorders[i];
    return NULL;
}
void glq_test_set_target(const char *name, void *fn) {
    for (unsigned i = 0; i < T_COUNT; ++i) if (!strcmp(target_names[i], name)) gangstar_glq_targets[i] = (uintptr_t)fn;
}
uint64_t glq_test_sync_draws(void) { return stats.sync_draws; }
#else
/* ------------------------------------------------------------ Vita install */
#define SYNC_SLOTS 128
uint32_t gangstar_glq_sync_targets[SYNC_SLOTS];
extern char gangstar_glq_sync_stubs[];
// Drain, then continue in the real function with every argument untouched.
__asm__(
    ".arm\n"
    ".align 2\n"
    ".global gangstar_glq_sync_stubs\n"
    "gangstar_glq_sync_stubs:\n"
    ".set glq_i, 0\n"
    ".rept 128\n"
    "push   {r0, r1, r2, r3, ip, lr}\n"
    "bl     gangstar_glq_drain\n"
    "pop    {r0, r1, r2, r3, ip, lr}\n"
    "movw   ip, #:lower16:(gangstar_glq_sync_targets + glq_i * 4)\n"
    "movt   ip, #:upper16:(gangstar_glq_sync_targets + glq_i * 4)\n"
    "ldr    ip, [ip]\n"
    "bx     ip\n"
    ".set glq_i, glq_i + 1\n"
    ".endr\n"
    ".thumb\n");
#define SYNC_STUB_BYTES 28u
#ifndef GLQ_FRAME_CORE
#define GLQ_FRAME_CORE SCE_KERNEL_CPU_MASK_USER_1
#endif
#ifndef GLQ_WORKER_CORE
#define GLQ_WORKER_CORE SCE_KERNEL_CPU_MASK_USER_2
#endif
static SceUID main_thread;
#ifdef GLQ_STATS
static unsigned drained_index(uintptr_t return_address) {
    uintptr_t at = (return_address & ~(uintptr_t)1) - (uintptr_t)gangstar_glq_sync_stubs;
    return at < SYNC_SLOTS * SYNC_STUB_BYTES ? (unsigned)(at / SYNC_STUB_BYTES) : 128u;
}
#endif

static void patch(uintptr_t *slot, uintptr_t value) { kuKernelCpuUnrestrictedMemcpy(slot, &value, sizeof(value)); }

void gangstar_glq_install(struct so_module *module) {
    so_module *mod = (so_module *)module;
    const char *sync_names[SYNC_SLOTS]; unsigned nsync = 0, queued = 0, synced = 0;
    for (uint32_t i = 0; i < mod->num_reldyn + mod->num_relplt; ++i) {
        Elf32_Rel *rel = i < mod->num_reldyn ? &mod->reldyn[i] : &mod->relplt[i - mod->num_reldyn];
        int type = ELF32_R_TYPE(rel->r_info);
        if (type != R_ARM_GLOB_DAT && type != R_ARM_JUMP_SLOT) continue;
        Elf32_Sym *sym = &mod->dynsym[ELF32_R_SYM(rel->r_info)];
        if (sym->st_shndx != SHN_UNDEF || !sym->st_name) continue;
        const char *name = mod->dynstr + sym->st_name;
        if (name[0] != 'g' || name[1] != 'l' || name[2] < 'A' || name[2] > 'Z') continue;
        uintptr_t *slot = (uintptr_t *)(mod->load_addr + rel->r_offset), target = *slot;
        unsigned t;
        for (t = 0; t < T_COUNT && strcmp(target_names[t], name); ++t) {}
        if (t < T_COUNT) {
            gangstar_glq_targets[t] = target;
            patch(slot, (uintptr_t)recorders[t]);
            ++queued; continue;
        }
        unsigned s;
        for (s = 0; s < nsync && strcmp(sync_names[s], name); ++s) {}
        if (s == nsync) {
            if (nsync == SYNC_SLOTS) { l_warn("RIO_GLQ too many synchronous GL imports; %s left direct", name); continue; }

#ifdef GLQ_STATS
            drained_name[nsync] = name;
#endif
            sync_names[nsync] = name; gangstar_glq_sync_targets[nsync++] = target;
        }
        patch(slot, (uintptr_t)gangstar_glq_sync_stubs + s * SYNC_STUB_BYTES);
        ++synced;
    }
    for (unsigned t = 0; t < T_COUNT; ++t)
        if (!gangstar_glq_targets[t]) l_warn("RIO_GLQ %s is not imported; its recorder stays unused", target_names[t]);
    l_info("RIO_GLQ installed queued_slots=%u sync_slots=%u sync_functions=%u", queued, synced, nsync);
}

static int worker_entry(SceSize args, void *argp) { (void)args; (void)argp; worker(NULL); return 0; }

void gangstar_glq_start(void) {
    if (gangstar_glq_running() || !gangstar_glq_targets[T_glDrawElements]) return;
    void *storage = memalign(64, GLQ_RING_BYTES);
    if (!storage) { l_warn("RIO_GLQ ring allocation failed; GL stays on the frame thread"); return; }
    start_common(storage);
    main_thread = sceKernelGetThreadId();
    // The frame thread and the GL worker each get a core of their own; other
    // threads (audio, streaming, loaders) keep floating, mostly on core 0.
    int pinned = sceKernelChangeThreadCpuAffinityMask(main_thread, GLQ_FRAME_CORE);
    SceUID thread = sceKernelCreateThread("gangstar_gl", worker_entry, 0x10000100, 256 * 1024, 0,
        GLQ_WORKER_CORE, NULL);
    if (thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) {
        l_warn("RIO_GLQ worker creation failed 0x%x; GL stays on the frame thread", thread);
        free(storage); ring = NULL; return;
    }
    worker_id = thread;
    atomic_store_explicit(&running_flag, 1, memory_order_release);
    l_info("RIO_GLQ worker started ring_bytes=%u frame_core_mask=0x%x pin_result=0x%x worker_core_mask=0x%x",
        GLQ_RING_BYTES, GLQ_FRAME_CORE, pinned, GLQ_WORKER_CORE);
}

void gangstar_glq_report(unsigned frames) {
#ifdef GLQ_STATS
    if (frames) {
        l_warn("RIO_GLQ_FRAME drain_us=%u full_us=%u frame_wait_us=%u record_draw_us=%u worker_draw_swap_us=%u records=%u draws=%u sync_draws_x10=%u drains_x10=%u copied=%u stable_unread_x10=%u",
            (unsigned)(spent.drain / frames), (unsigned)(spent.full / frames), (unsigned)(spent.frame / frames), (unsigned)(spent.record / frames),
            atomic_exchange(&worker_busy, 0) / frames, (unsigned)(stats.records / frames), (unsigned)(stats.draws / frames),
            (unsigned)(stats.sync_draws * 10 / frames), (unsigned)(stats.drains * 10 / frames), (unsigned)(stats.copied_bytes / frames), (unsigned)(stats.stable_in_place * 10 / frames));
        gangstar_vertex_scratch_late_report(frames);
#ifdef GLQ_VERIFY
        l_warn("RIO_GLQ_COPIED per_frame stable=%u block=%u stack=%u", (unsigned)(copy_kind_bytes[MEM_STABLE] / frames),
            (unsigned)(copy_kind_bytes[MEM_BLOCK] / frames), (unsigned)(copy_kind_bytes[MEM_STACK] / frames));
        memset(copy_kind_bytes, 0, sizeof(copy_kind_bytes));
        for (unsigned shown = 0; shown < 24; ++shown) {
            unsigned best = 0; uint64_t most = 0;
            for (unsigned i = 0; i < COPY_SOURCES; ++i)
                if ((uint64_t)copy_source[i].copies * copy_source[i].bytes > most) { most = (uint64_t)copy_source[i].copies * copy_source[i].bytes; best = i; }
            if (!most) break;
            l_warn("RIO_GLQ_SOURCE at=%x bytes=%u kind=%u copies_x10=%u changes=%u indices=%u", (unsigned)copy_source[best].begin, copy_source[best].bytes,
                copy_source[best].kind, copy_source[best].copies * 10 / frames, copy_source[best].changes, copy_source[best].count);
            copy_source[best].begin = 0; copy_source[best].copies = 0;
        }
        memset(copy_source, 0, sizeof(copy_source));
        l_warn("RIO_GLQ_VERIFY checked=%u changed=%u kib=%u", atomic_load(&verify_checked), atomic_load(&verify_changed), atomic_load(&verify_bytes));
#endif
        for (unsigned i = 0; i < 129; ++i) if (drained_by[i].calls)
            l_warn("RIO_GLQ_DRAIN by=%s us_per_frame=%u calls_per_frame_x10=%u", i < 128 ? drained_name[i] : "port", (unsigned)(drained_by[i].us / frames), drained_by[i].calls * 10 / frames);
        memset(&spent, 0, sizeof(spent)); memset(drained_by, 0, sizeof(drained_by));
    }
#else
    (void)frames;
#endif
    l_info("RIO_GLQ records=%llu draws=%llu copied_bytes=%llu drains=%llu sync_draws=%llu waits_full=%llu waits_frame=%llu wakes=%llu",
        (unsigned long long)stats.records, (unsigned long long)stats.draws, (unsigned long long)stats.copied_bytes,
        (unsigned long long)stats.drains, (unsigned long long)stats.sync_draws, (unsigned long long)stats.waits_full,
        (unsigned long long)stats.waits_frame, (unsigned long long)stats.wakes);
    memset(&stats, 0, sizeof(stats));
}
int gangstar_glq_is_worker(void) { return ring && sceKernelGetThreadId() == worker_id; }
#ifdef GLQ_COMPARE
/* Fair comparison inside one drive: every setup gets two seconds in turn, so
 * scene and traffic are alike. Frames next to a switch are left out. */
extern int gangstar_fork_paused;
static const struct { const char *name; uint32_t ring; uint8_t on, pinned, helpers; } setups[] = {
    {"off", 0, 0, 0, 1},
    {"ring2M_pinned", 2u << 20, 1, 1, 1},
    {"ring512K_pinned", 512u << 10, 1, 1, 1},
    {"ring512K_free", 512u << 10, 1, 0, 1},
    {"ring512K_pinned_nohelpers", 512u << 10, 1, 1, 0},
};
#define SETUPS (sizeof(setups) / sizeof(setups[0]))
void gangstar_glq_compare_frame(void) {
    static uint64_t last, phase_began; static unsigned settle, now_on = 1, rounds;
    static struct { uint64_t us; unsigned frames; } total[SETUPS], window[SETUPS];
    if (!worker_id) return;
    uint64_t now = sceKernelGetProcessTimeWide(), us = now - last;
    last = now;
    if (settle) --settle;
    else if (us < 200000) { window[now_on].us += us; ++window[now_on].frames; }   // not loading screens
    if (now - phase_began < 2000000) return;
    phase_began = now; settle = 4;
    gangstar_glq_drain();
    gangstar_vertex_scratch_release_late();
    now_on = (now_on + 1) % SETUPS;
    if (setups[now_on].on) ring_bytes = setups[now_on].ring;
    gangstar_fork_paused = !setups[now_on].helpers;
    sceKernelChangeThreadCpuAffinityMask(main_thread, setups[now_on].pinned ? GLQ_FRAME_CORE : SCE_KERNEL_CPU_MASK_USER_ALL);
    atomic_store_explicit(&running_flag, setups[now_on].on, memory_order_release);
    if (now_on) return;
    ++rounds;
    unsigned complete = 1;
    for (unsigned i = 0; i < SETUPS; ++i) complete &= window[i].frames > 0;
    if (complete) {
        for (unsigned i = 0; i < SETUPS; ++i) {
            total[i].us += window[i].us; total[i].frames += window[i].frames;
            l_warn("RIO_GLQ_COMPARE round=%u setup=%s us=%u frames=%u total_us=%u total_frames=%u", rounds, setups[i].name,
                (unsigned)(window[i].us / window[i].frames), window[i].frames, (unsigned)(total[i].us / total[i].frames), total[i].frames);
        }
    }
    memset(window, 0, sizeof(window));
}
#endif
int gangstar_glq_is_frame_thread(void) { return sceKernelGetThreadId() == main_thread; }
#endif
#endif
