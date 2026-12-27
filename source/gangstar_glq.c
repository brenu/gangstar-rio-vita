#if defined(GANGSTAR_GL_QUEUE) || defined(GLQ_HOST_TEST)
#include "gangstar_glq.h"
#include <stdatomic.h>
#include <string.h>
#include <malloc.h>
#include <stdlib.h>

/* ---------------------------------------------------------------- platform */
#ifdef GLQ_HOST_TEST
#define gangstar_glq_is_frame_thread() 1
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
int glq_test_settled(unsigned attribute, uintptr_t begin, uintptr_t end);
const uint16_t *glq_test_kept_list(const uint16_t *from, unsigned count, uint32_t *highest);
#define settled_stream glq_test_settled
#define settled_memory(p) ((p) >= glq_test_settled_begin && (p) < glq_test_settled_end)
static uintptr_t glq_test_settled_begin, glq_test_settled_end;
#define kept_list glq_test_kept_list
void glq_test_texture_deleted(GLsizei n, const GLuint *names);
void glq_test_texture_uploaded(GLenum format, uint32_t bytes, const void *data, GLuint bound);
#define texture_deleted glq_test_texture_deleted
#define texture_uploaded glq_test_texture_uploaded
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
#ifdef GANGSTAR_STATIC_BUFFERS
int gangstar_static_stream(unsigned attribute, uintptr_t begin, uintptr_t end);
void gangstar_static_attrib_pointer(void);
int gangstar_static_memory(uintptr_t p);
#define settled_stream gangstar_static_stream
#define settled_memory gangstar_static_memory
#else
#define settled_stream(attribute, begin, end) 0
#define settled_memory(p) 0
#endif
#ifdef GANGSTAR_KEPT_LISTS
const uint16_t *gangstar_kept_list(const uint16_t *from, unsigned count, uint32_t *highest);
#define kept_list gangstar_kept_list
#else
#define kept_list(from, count, highest) NULL
#endif
#ifdef GANGSTAR_ATLAS_STREAMING
void gangstar_atlas_stream_deleted(int count, const unsigned *names);
void gangstar_atlas_stream_uploaded(unsigned level, unsigned format, uint32_t bytes, const void *data, unsigned bound);
#define texture_deleted(n, names) gangstar_atlas_stream_deleted((int)(n), (const unsigned *)(names))
#define texture_uploaded(format, bytes, data, bound) gangstar_atlas_stream_uploaded(0, format, bytes, data, bound)
#else
#define texture_deleted(n, names) ((void)0)
#define texture_uploaded(format, bytes, data, bound) ((void)0)
#endif
#define direct_bind_buffer glBindBuffer
#define direct_attrib_pointer glVertexAttribPointer
#endif

/* -------------------------------------------------------------------- ring */
#ifndef GLQ_WAKE_BATCH
#define GLQ_WAKE_BATCH 256u
#define GLQ_DRAW_WEIGHT 16u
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
enum { KIND_PAD, KIND_CALL, KIND_DRAW, KIND_SWAP };
typedef uintptr_t Word;     // one argument: pointer-sized (32-bit on the Vita)
typedef void (*Call6)(Word, Word, Word, Word, Word, Word);
enum { SIG_WORDS, SIG_F2, SIG_F4, SIG_U_F4, SIG_U2_F };   // float arguments replay through typed calls
static inline uint32_t align8(uint32_t n) { return (n + 7u) & ~7u; }
typedef struct {             // starts every record
    uint32_t bytes;          // whole record, 8-byte multiple
    uint8_t kind, sig;
    int8_t data_arg;         // argument replaced by the data address, or -1
    uint8_t nargs;
} Head;
typedef struct {             // a state call: only what it needs, as there are over a thousand a frame
    Head h;
    uintptr_t fn;
    Word args[];             // then its data, if any, on the next 8 bytes
} Call;
typedef struct {             // a draw
    Head h;
    uint32_t nremap;
    uint32_t data_offset;    // from the record start
    uintptr_t fn;
    Word args[6];
    uint32_t array_binding;  // draws: GL_ARRAY_BUFFER binding when recorded
    uint32_t settled;        // draws: attributes the GPU may read where they are
    const uint16_t *list;    // draws: triangle list already in GPU memory, or NULL
    uint32_t highest, pad;   // its highest vertex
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

#define CALL_BYTES(nargs) align8((uint32_t)(sizeof(Call) + (nargs) * sizeof(Word)))
static uint8_t *ring;
_Static_assert(sizeof(Head) == 8 && !(sizeof(Record) & 7), "records are multiples of 8 bytes, so a pad always fits");
static _Atomic GlqThread worker_id;
static _Atomic uint32_t written, consumed;     // byte counters, wrap at 2^32
static _Atomic int sleeping, running_flag, stop_flag;
static _Atomic uint32_t frames_submitted, frames_done;
static struct {
    uint64_t records, draws, copied_bytes, drains, sync_draws, waits_full, waits_frame, wakes, stable_in_place, settled, lists;
} stats;
#if defined(GANGSTAR_RELEASE_PERF_LOG) && !defined(GLQ_HOST_TEST)
#define GLQ_STATS 1      // where the queue's time goes, per frame, in the release fps log
#include <psp2/kernel/processmgr.h>
static struct { uint64_t drain, full, frame, record; } spent;   // frame thread
static _Atomic uint32_t worker_busy;                            // the GL calls themselves
static _Atomic uint32_t worker_awake;                           // from finding work until there is none
static struct { uint64_t us; unsigned calls; } drained_by[129]; // per synchronous function; last = other callers
static const char *drained_name[129];
static unsigned drained_index(uintptr_t return_address);
#define CLOCK() sceKernelGetProcessTimeWide()
#define TIMED(field, code) do { uint64_t began_ = CLOCK(); code; spent.field += CLOCK() - began_; } while (0)
#else
#define TIMED(field, code) do { code; } while (0)
#endif
#if defined(GLQ_PARTS) && defined(GLQ_STATS)
enum { PART_LATE, PART_LIST, PART_CLASSIFY, PART_SETTLED, PART_HIGHEST, PART_RESERVE, PART_COPY, PART_COMMIT, PART_PIN, PART_CALLS, PARTS };
static uint64_t part_us[PARTS]; static unsigned call_count;
#define PART(which, code) do { uint64_t began_ = CLOCK(); code; part_us[PART_##which] += CLOCK() - began_; } while (0)
#else
#define PART(which, code) do { code; } while (0)
#endif
static unsigned unannounced;   // records committed since the worker was last told

/* Ordered memory accesses are slow on this CPU while the other core is busy,
 * and there are over a thousand records a frame: both sides keep a plain copy
 * of their position, and publish it once per batch. */
static uint32_t recorded, seen_consumed;       // frame thread only
static inline uint32_t ring_used(void) { return recorded - (seen_consumed = atomic_load_explicit(&consumed, memory_order_acquire)); }

static void wake_worker(void) {
    unannounced = 0;
    atomic_store_explicit(&written, recorded, memory_order_release);
    // Order the published `written` before reading `sleeping` (the worker does
    // the reverse), so a worker going to sleep cannot miss this work.
    atomic_thread_fence(memory_order_seq_cst);
    // A sleeping worker costs a kernel call to wake; only then is it signalled.
    if (atomic_load_explicit(&sleeping, memory_order_relaxed) &&
        atomic_exchange_explicit(&sleeping, 0, memory_order_acq_rel)) { ++stats.wakes; glq_signal(WAKE); }
}

// Reserve a record of `bytes` (8-byte multiple) contiguous in the ring.
static void *reserve(uint32_t bytes) {
    for (;;) {
        const uint32_t w = recorded;
        uint32_t offset = w & (ring_bytes - 1), tail = ring_bytes - offset;
        uint32_t needed = bytes + (tail < bytes ? tail : 0);
        if (ring_bytes - (w - seen_consumed) > needed || ring_bytes - ring_used() > needed) {
            if (tail < bytes) {
                // Records never wrap: skip the end of the ring.
                *(Head *)(ring + offset) = (Head){.bytes = tail, .kind = KIND_PAD};
                recorded = w + tail;
                continue;
            }
            return ring + offset;
        }
        ++stats.waits_full;
        TIMED(full, wake_worker(); glq_sleep(50));
    }
}
static void commit(const Head *r) {
    ++stats.records;
    unsigned kind = r->kind;
    recorded += r->bytes;
    // Handing work over waits for this core's writes and may wake a thread. The
    // worker has time to spare: a few draws at once, and always the swap.
    unannounced += kind == KIND_DRAW ? GLQ_DRAW_WEIGHT : 1u;
    if (kind == KIND_SWAP || unannounced >= GLQ_WAKE_BATCH) wake_worker();
}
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
/* vitaGL asks these while the worker draws: the frame thread already decided,
 * when it recorded the draw, because only it knows what the engine is doing. */
static struct { uint32_t settled, highest; const uint16_t *list; } replaying;
int gangstar_glq_replay_settled(unsigned attribute) { return replaying.settled >> attribute & 1; }
const uint16_t *gangstar_glq_replay_list(uint32_t *highest) { *highest = replaying.highest; return replaying.list; }
static void execute_call(const Call *c) {
    const Word *a = c->args; const uintptr_t fn = c->fn; Word with_data[6];
    if (c->h.data_arg >= 0) {
        memcpy(with_data, a, c->h.nargs * sizeof(Word));
        with_data[c->h.data_arg] = (Word)((const uint8_t *)c + CALL_BYTES(c->h.nargs));
        a = with_data;
    }
    switch (c->h.sig) {
    case SIG_F2: ((void (*)(float, float))fn)(ffrom(a[0]), ffrom(a[1])); return;
    case SIG_F4: ((void (*)(float, float, float, float))fn)(ffrom(a[0]), ffrom(a[1]), ffrom(a[2]), ffrom(a[3])); return;
    case SIG_U2_F: ((void (*)(unsigned, unsigned, float))fn)((unsigned)a[0], (unsigned)a[1], ffrom(a[2])); return;
    case SIG_U_F4: ((void (*)(unsigned, float, float, float, float))fn)((unsigned)a[0], ffrom(a[1]), ffrom(a[2]), ffrom(a[3]), ffrom(a[4])); return;
    }
    switch (c->h.nargs) {
    case 0: ((void (*)(void))fn)(); return;
    case 1: ((void (*)(Word))fn)(a[0]); return;
    case 2: ((void (*)(Word, Word))fn)(a[0], a[1]); return;
    case 3: ((void (*)(Word, Word, Word))fn)(a[0], a[1], a[2]); return;
    case 4: ((void (*)(Word, Word, Word, Word))fn)(a[0], a[1], a[2], a[3]); return;
    case 5: ((void (*)(Word, Word, Word, Word, Word))fn)(a[0], a[1], a[2], a[3], a[4]); return;
    default: ((Call6)fn)(a[0], a[1], a[2], a[3], a[4], a[5]); return;
    }
}
static void execute(Head *h) {
    if (h->kind == KIND_PAD) return;   // the ring's end
    if (h->kind == KIND_CALL) { execute_call((const Call *)h); return; }
    if (h->kind == KIND_SWAP) {
        execute_call((const Call *)h);
        atomic_fetch_add_explicit(&frames_done, 1, memory_order_release);
        glq_signal(FRAME);
        return;
    }
    Record *r = (Record *)h;
    Word a[6];
    memcpy(a, r->args, sizeof(a));
    uint8_t *base = (uint8_t *)r;
    if (h->data_arg >= 0) a[h->data_arg] = (Word)(base + r->data_offset);
    Remap *remap = (Remap *)(base + sizeof(Record));
    verify(r);
    if (r->nremap) {
        if (r->array_binding) direct_bind_buffer(GL_ARRAY_BUFFER, 0);
        for (unsigned i = 0; i < r->nremap; ++i)
            direct_attrib_pointer(remap[i].index, remap[i].size, remap[i].type, remap[i].normalized, remap[i].stride, base + remap[i].offset);
        if (r->array_binding) direct_bind_buffer(GL_ARRAY_BUFFER, r->array_binding);
    }
    replaying.settled = r->settled; replaying.list = r->list; replaying.highest = r->highest;
    ((Call6)r->fn)(a[0], a[1], a[2], a[3], a[4], a[5]);
    replaying.settled = 0; replaying.list = NULL;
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
#ifdef GLQ_STATS
    uint64_t awake = 0;
#endif
    uint32_t c = atomic_load_explicit(&consumed, memory_order_relaxed);
    for (;;) {
        uint32_t limit = atomic_load_explicit(&written, memory_order_acquire);
        if (c == limit) {
            if (atomic_load(&stop_flag)) return NULL;
#ifdef GLQ_STATS
            if (awake) { atomic_fetch_add_explicit(&worker_awake, (uint32_t)(CLOCK() - awake), memory_order_relaxed); awake = 0; }
#endif
            // The frame thread records in bursts: poll briefly before sleeping.
            unsigned spin = 0;
            while (spin < GLQ_SPIN_ROUNDS && c == atomic_load_explicit(&written, memory_order_relaxed)) ++spin;
            if (spin < GLQ_SPIN_ROUNDS) continue;
            atomic_store_explicit(&sleeping, 1, memory_order_seq_cst);
            if (c != atomic_load_explicit(&written, memory_order_seq_cst)) { atomic_store(&sleeping, 0); continue; }
            glq_wait(WAKE);
            continue;
        }
#ifdef GLQ_STATS
        if (!awake) awake = CLOCK();
#endif
        while (c != limit) {
            Head *r = (Head *)(ring + (c & (ring_bytes - 1)));
            const uint32_t bytes = r->bytes; const unsigned kind = r->kind;
#ifdef GLQ_STATS
            uint64_t began = kind < KIND_DRAW ? 0 : CLOCK();   // draws and swaps; state calls are timed by count
#endif
            if (kind == KIND_SWAP) atomic_store_explicit(&consumed, c, memory_order_release);
            execute(r);
#ifdef GLQ_STATS
            if (began) atomic_fetch_add_explicit(&worker_busy, (uint32_t)(CLOCK() - began), memory_order_relaxed);
#endif
            c += bytes;
            if (kind != KIND_CALL) atomic_store_explicit(&consumed, c, memory_order_release);
        }
        atomic_store_explicit(&consumed, c, memory_order_release);
    }
}

/* ------------------------------------------------------------- frame side */
static struct {
    GLuint array_buffer, element_buffer;
    GLuint texture[16]; unsigned unit; GLint row_length;   // bound 2D textures
    struct { uint8_t enabled, size, normalized; GLenum type; GLsizei stride; uintptr_t pointer; GLuint buffer; } attrib[GLQ_MAX_ATTRIBS];
} shadow;

uint32_t gangstar_glq_consumed(void) { return atomic_load_explicit(&consumed, memory_order_acquire); }
int gangstar_glq_running(void) { return atomic_load_explicit(&running_flag, memory_order_acquire); }

#ifdef GLQ_STATS
struct { unsigned us, calls, longest; const char *by; uintptr_t at; unsigned copy_us, copy_kb; } gangstar_glq_waited;   // this frame; the frame timer reads and clears it
#endif
void gangstar_glq_drain(void) {
    if (!gangstar_glq_running()) return;
    if (glq_thread_id() == worker_id) return;   // waiting for itself would never end; its own GL calls are in order
    ++stats.drains;
#ifdef GLQ_STATS
    uint64_t began = CLOCK();
#endif
    if (gangstar_glq_is_frame_thread()) { while (ring_used()) { wake_worker(); glq_sleep(20); } }
    // Another thread may not touch the frame thread's position; it waits for what has been handed over.
    else while (atomic_load(&written) != atomic_load(&consumed)) { if (atomic_exchange(&sleeping, 0)) glq_signal(WAKE); glq_sleep(20); }
#ifdef GLQ_STATS
    uint64_t us = CLOCK() - began;
    unsigned by = drained_index((uintptr_t)__builtin_return_address(0));
    spent.drain += us; drained_by[by].us += us; ++drained_by[by].calls;
    if (gangstar_glq_is_frame_thread()) { gangstar_glq_waited.us += (unsigned)us; ++gangstar_glq_waited.calls; if (us > gangstar_glq_waited.longest) { gangstar_glq_waited.longest = (unsigned)us; gangstar_glq_waited.by = by < 128 ? drained_name[by] : "port"; gangstar_glq_waited.at = (uintptr_t)__builtin_return_address(0); } }
#endif
}

int gangstar_glq_owns(uintptr_t address, uintptr_t *end) {
    if (!ring || address < (uintptr_t)ring || address >= (uintptr_t)ring + GLQ_RING_BYTES) return 0;
    *end = (uintptr_t)ring + GLQ_RING_BYTES;
    return 1;
}

// Records a call whose arguments are plain words.
static void record_call_sig(uintptr_t fn, const Word *args, unsigned count, int sig) {
#if defined(GLQ_PARTS) && defined(GLQ_STATS)
    const int sampled = !(call_count++ & 15); const uint64_t began = sampled ? CLOCK() : 0;
#endif
    const uint32_t bytes = CALL_BYTES(count);
    Call *r = reserve(bytes);
    r->h = (Head){bytes, KIND_CALL, (uint8_t)sig, -1, (uint8_t)count}; r->fn = fn;
    for (unsigned i = 0; i < count; ++i) r->args[i] = args[i];
    commit(&r->h);
#if defined(GLQ_PARTS) && defined(GLQ_STATS)
    if (sampled) part_us[PART_CALLS] += CLOCK() - began;
#endif
}
static void record_call(uintptr_t fn, const Word *args, unsigned count) { record_call_sig(fn, args, count, SIG_WORDS); }
// Records a call with one pointer argument whose `bytes` are copied now.
static void record_data_call(uintptr_t fn, const Word *args, unsigned count, int data_arg, const void *data, uint32_t bytes) {
    if (!data) { record_call(fn, args, count); return; }
    const uint32_t head = CALL_BYTES(count);
    Call *r = reserve(head + align8(bytes));
    r->h = (Head){head + align8(bytes), KIND_CALL, SIG_WORDS, (int8_t)data_arg, (uint8_t)count}; r->fn = fn;
    for (unsigned i = 0; i < count; ++i) r->args[i] = args[i];
    memcpy((uint8_t *)r + head, data, bytes);
    stats.copied_bytes += bytes;
    commit(&r->h);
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
static int find_list(const void *indices, unsigned count, uint32_t *highest, const uint16_t **list) {
    PART(LIST, *list = kept_list(indices, count, highest));
    return *list != NULL;
}
static int find_settled(unsigned i, uintptr_t begin, uintptr_t end) {
    int r; (void)i; (void)begin; (void)end;
    PART(SETTLED, r = settled_stream(i, begin, end));
    return r;
}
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
    const uint16_t *list = NULL; uint32_t highest = 0, settled = 0; const int client_indices = index_bytes != 0;
    if (index_bytes && index_type == GL_UNSIGNED_SHORT && find_list(indices, (unsigned)count, &highest, &list)) {
        vertices = highest + 1; index_bytes = 0; ++stats.lists;   // the engine's own list is not read again
    }
    uintptr_t still[GLQ_MAX_ATTRIBS][2], block = 0, block_end = 0, pinned = 0; unsigned nstill = 0; int block_live = 0;
    PART(LATE, scratch_release_late());
    // Draws indexed through a buffer object cannot be range-scanned here (the
    // indices live in GPU memory): temporary-heap streams are copied to the end
    // of their allocation, as vitaGL also snapshots them.
    for (unsigned i = 0; i < GLQ_MAX_ATTRIBS; ++i) {
        if (!shadow.attrib[i].enabled || shadow.attrib[i].buffer || !shadow.attrib[i].pointer) continue;
        uintptr_t end = 0, p = shadow.attrib[i].pointer;
        int kind, live = 0;
        // The fields of a vertex sit together: the block just looked up is usually this one too.
        if (settled_memory(p)) kind = MEM_STABLE;
        else if (block_end && p >= block && p < block_end) { kind = MEM_BLOCK; end = block_end; live = block_live; }
        else {
            PART(CLASSIFY, kind = classify(p, &end); live = kind == MEM_BLOCK && scratch_live(p));
            if (kind == MEM_BLOCK) { block = p; block_end = end; block_live = live; }
        }
        if (kind == MEM_UNKNOWN) return 0;
        unsigned element = shadow.attrib[i].size * type_bytes(shadow.attrib[i].type);
        if (!element) return 0;
        // A live temporary block stays put until the worker has drawn it: its
        // release waits (gangstar_vertex_scratch.c), so nothing is copied.
        if (live) { inplace[ninplace++] = i; continue; }
        // Only copies need the range of vertices the indices reach.
        if (index_bytes && !vertices && count) PART(HIGHEST, vertices = max_index(indices, index_type, count) + 1);
        uint32_t stride = shadow.attrib[i].stride ? (uint32_t)shadow.attrib[i].stride : element;
        if (kind == MEM_STABLE) {
            // vitaGL copies every client stream of a small draw (the engine reuses
            // its UI, cloud and water arrays), and none when an index buffer is
            // bound. Keep those streams as candidates; decided below.
            if (!vertices) ++stats.stable_in_place;
            if (vertices && !first && (client_indices || index_arg < 0) &&
                find_settled(i, p, p + (uintptr_t)(vertices - 1) * stride + element)) {
                settled |= 1u << i; ++stats.settled;
                still[nstill][0] = p; still[nstill++][1] = p + (uintptr_t)(vertices - 1) * stride + element;
            } else if (vertices) {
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
        uintptr_t lo[3 * GLQ_MAX_ATTRIBS], hi[3 * GLQ_MAX_ATTRIBS]; unsigned n = 0;
        for (unsigned k = 0; k < nspans; ++k) { lo[n] = spans[k].begin; hi[n++] = spans[k].end; }
        for (unsigned k = 0; k < nreused; ++k) { lo[n] = reused[k].begin; hi[n++] = reused[k].end; }
        for (unsigned k = 0; k < nstill; ++k) { lo[n] = still[k][0]; hi[n++] = still[k][1]; }   // vitaGL measures these too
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
    Record *r;
    PART(RESERVE, r = reserve(record_bytes));
    memset(r, 0, sizeof(*r));
    r->h = (Head){record_bytes, KIND_DRAW, SIG_WORDS, -1, (uint8_t)nargs}; r->fn = fn; memcpy(r->args, args, nargs * sizeof(Word));
    r->nremap = nspans; r->array_binding = shadow.array_buffer;
    r->settled = settled; r->list = list; r->highest = highest;
    uint8_t *base = (uint8_t *)r;
    uint32_t cursor = sizeof(Record) + remap_bytes;
    if (index_bytes) {
        PART(COPY, memcpy(base + cursor, indices, index_bytes));
        r->h.data_arg = (int8_t)index_arg; r->data_offset = cursor;
        cursor += align8(index_bytes);
    }
    uint32_t group_at[GLQ_MAX_ATTRIBS];
    for (unsigned g = 0; g < ngroups; ++g) {
        uintptr_t at = (uintptr_t)(base + cursor);
        at += (glo[g] - at) & 15u;                 // same address modulo 16 as the source
        uint32_t bytes = (uint32_t)(ghi[g] - glo[g]);
        PART(COPY, memcpy((void *)at, (const void *)glo[g], bytes));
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
    PART(COMMIT, commit(&r->h));
    uint32_t position = recorded;
    for (unsigned k = 0; k < ninplace; ++k) {
        const uintptr_t p = shadow.attrib[inplace[k]].pointer;
        if (pinned && p >= pinned && p < block_end && pinned == block) continue;   // same block
        PART(PIN, scratch_pin(p, position));
        pinned = p;
    }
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
    T_glFlush, T_glVertexAttrib4f, T_glGetError, T_glDeleteBuffers, T_glTexParameteri,
    T_glGenTextures, T_glDeleteTextures, T_glCompressedTexImage2D, T_glTexImage2D, T_glTexSubImage2D,
    T_glPixelStorei, T_glTexParameterf, T_glGenBuffers, T_glBufferData, T_COUNT
};
static const char *const target_names[T_COUNT] = {
    "glDisableVertexAttribArray", "glEnableVertexAttribArray", "glUniform1i", "glVertexAttribPointer",
    "glUniform4fv", "glBindTexture", "glActiveTexture", "glUniformMatrix4fv", "glUniform3fv",
    "glDrawElements", "glBindBuffer", "glUseProgram", "glUniform1fv", "glBlendColor", "glDepthMask",
    "glColorMask", "glBlendFunc", "glDisable", "glEnable", "glDepthRangef", "glDepthFunc",
    "glUniform2fv", "glClear", "glClearColor", "glScissor", "glBufferSubData", "glDrawArrays",
    "glFlush", "glVertexAttrib4f", "glGetError", "glDeleteBuffers", "glTexParameteri",
    "glGenTextures", "glDeleteTextures", "glCompressedTexImage2D", "glTexImage2D", "glTexSubImage2D",
    "glPixelStorei", "glTexParameterf", "glGenBuffers", "glBufferData"};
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
void gangstar_glq_attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer) {
    q_glVertexAttribPointer(index, size, type, normalized, stride, pointer);
}
static void q_glBindBuffer(GLenum target, GLuint buffer) {
    if (target == GL_ARRAY_BUFFER) shadow.array_buffer = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) shadow.element_buffer = buffer;
    if (!LIVE()) { ((void (*)(GLenum, GLuint))TARGET(glBindBuffer))(target, buffer); return; }
    record_call(TARGET(glBindBuffer), WORDS(target, buffer));
}
/* ------------------------------------------- textures and buffer objects
 * Streaming in new streets creates and fills these. Waiting for the queue to
 * empty first cost the frame thread up to 17 ms at once: it had to see the
 * previous frame drawn. Names come from a small stock the worker keeps filled,
 * contents are copied, and all of it runs in order with the draws. */
#ifdef GANGSTAR_TEST_SPOT
int gangstar_glq_objects_off;
#define OBJECTS_OFF gangstar_glq_objects_off
#else
#define OBJECTS_OFF 0
#endif
#ifndef GLQ_UPLOADS_MAX
#define GLQ_UPLOADS_MAX (6u << 20)     // copies waiting at once
#endif
static _Atomic uint32_t uploads_waiting, upload_errors, upload_trouble;
#ifdef GLQ_STATS
static _Atomic uint32_t upload_us;
#endif
static struct { uint32_t uploads, kb, direct, names, names_waited; } objects;
static int queue_objects(void) { return LIVE() && !OBJECTS_OFF && gangstar_glq_is_frame_thread(); }

#define NAMES 128u
typedef struct { GLuint name[NAMES]; uint32_t taken, asked; _Atomic uint32_t made; } Names;
static Names texture_names, buffer_names;
static void make_names(Names *s, Word count, Word generate) {   // worker
    uint32_t made = atomic_load_explicit(&s->made, memory_order_relaxed);
    for (Word i = 0; i < count; ++i) { GLuint name = 0; ((void (*)(GLsizei, GLuint *))generate)(1, &name); s->name[(made + i) % NAMES] = name; }
    atomic_store_explicit(&s->made, made + (uint32_t)count, memory_order_release);
}
static void take_names(Names *s, uintptr_t generate, GLsizei n, GLuint *out) {
    for (GLsizei i = 0; i < n; ++i) {
        if (s->asked - s->taken <= NAMES / 2) {
            record_call((uintptr_t)make_names, WORDS((Word)s, NAMES / 2, generate)); s->asked += NAMES / 2;
            wake_worker();
        }
        if (s->taken == atomic_load_explicit(&s->made, memory_order_acquire)) { ++objects.names_waited; gangstar_glq_drain(); }
        out[i] = s->name[s->taken++ % NAMES]; ++objects.names;
    }
}
static void q_glGenTextures(GLsizei n, GLuint *out) {
    if (queue_objects() && n > 0) { take_names(&texture_names, TARGET(glGenTextures), n, out); return; }
    gangstar_glq_drain(); ((void (*)(GLsizei, GLuint *))TARGET(glGenTextures))(n, out);
}
static void q_glGenBuffers(GLsizei n, GLuint *out) {
    if (queue_objects() && n > 0) { take_names(&buffer_names, TARGET(glGenBuffers), n, out); return; }
    gangstar_glq_drain(); ((void (*)(GLsizei, GLuint *))TARGET(glGenBuffers))(n, out);
}
static void q_glDeleteTextures(GLsizei n, const GLuint *names) {
    for (GLsizei i = 0; names && i < n; ++i) for (unsigned u = 0; u < 16; ++u) if (shadow.texture[u] == names[i]) shadow.texture[u] = 0;
    if (queue_objects() && names && n > 0 && n <= 64) {
        texture_deleted(n, names);   // now: no swap for it may be queued after this
        record_data_call(TARGET(glDeleteTextures), WORDS((uint32_t)n, 0), 1, names, (uint32_t)n * 4); return;
    }
    gangstar_glq_drain(); ((void (*)(GLsizei, const GLuint *))TARGET(glDeleteTextures))(n, names);
}
enum { UPLOAD_COMPRESSED, UPLOAD_IMAGE, UPLOAD_PART, UPLOAD_BUFFER };
typedef struct { unsigned kind; GLenum target, format, type; GLint level, internal, x, y; GLsizei w, h, border; uint32_t bytes; const void *data; uint64_t copy[]; } Upload;
static void call_upload(const Upload *u, const void *data) {
    switch (u->kind) {
    case UPLOAD_COMPRESSED: ((void (*)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *))TARGET(glCompressedTexImage2D))(u->target, u->level, u->format, u->w, u->h, u->border, (GLsizei)u->bytes, data); return;
    case UPLOAD_IMAGE: ((void (*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *))TARGET(glTexImage2D))(u->target, u->level, u->internal, u->w, u->h, u->border, u->format, u->type, data); return;
    case UPLOAD_PART: ((void (*)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *))TARGET(glTexSubImage2D))(u->target, u->level, u->x, u->y, u->w, u->h, u->format, u->type, data); return;
    default: ((void (*)(GLenum, GLsizeiptr, const void *, GLenum))TARGET(glBufferData))(u->target, (GLsizeiptr)u->bytes, data, u->type); return;
    }
}
static void run_upload(Upload *u) {   // worker
#ifdef GLQ_STATS
    const uint64_t began = CLOCK();
#endif
    call_upload(u, u->data);
    /* The engine asked for errors when it recorded this and was told there are
     * none. The next uploads run at once, so it hears of their errors itself. */
    if (((GLenum (*)(void))TARGET(glGetError))()) { atomic_fetch_add(&upload_errors, 1); atomic_store(&upload_trouble, 256); }
    atomic_fetch_sub(&uploads_waiting, u->bytes);
    free(u);
#ifdef GLQ_STATS
    atomic_fetch_add(&upload_us, (uint32_t)(CLOCK() - began));
#endif
}
/* The engine deletes a texture's memory as soon as it is uploaded. The queue
 * then reads that memory itself, and the delete follows in the queue. */
static struct { uintptr_t begin, end; int used; } leaving;
static struct { uint32_t borrowed_kb, handed, unexpected; } lent;
#include "../lib/vitagl/source/utils/copy_ahead.h"
static void upload(const Upload *u, uint32_t bytes, const void *data) {   // bytes: UINT32_MAX when unknown
    if (queue_objects() && bytes != UINT32_MAX && !atomic_load_explicit(&upload_trouble, memory_order_relaxed)) {
        const uint32_t copied = data ? bytes : 0;
        if (atomic_load(&uploads_waiting) + copied > GLQ_UPLOADS_MAX) gangstar_glq_drain();
        const uintptr_t from = (uintptr_t)data;
        const int borrow = data && from >= leaving.begin && from < leaving.end && bytes <= leaving.end - from;
        Upload *q = malloc(sizeof(*q) + (borrow ? 0 : copied + 16));
        if (q) {
#ifdef GLQ_STATS
            const uint64_t began = CLOCK();
#endif
            *q = *u; q->data = data;
            if (borrow) { leaving.used = 1; lent.borrowed_kb += copied >> 10; }
            else if (copied) {
                uint8_t *to = (uint8_t *)q->copy + ((from - (uintptr_t)q->copy) & 15u);   // the copy wants both alike modulo 16
                rio_copy_ahead(to, data, copied); q->data = to;
            }
#ifdef GLQ_STATS
            gangstar_glq_waited.copy_us += (unsigned)(CLOCK() - began); if (!borrow) gangstar_glq_waited.copy_kb += copied >> 10;
#endif
            atomic_fetch_add(&uploads_waiting, u->bytes);
            record_call((uintptr_t)run_upload, WORDS((Word)q));
            wake_worker();
            ++objects.uploads; objects.kb += copied >> 10;
            return;
        }
    }
    if (LIVE()) { ++objects.direct; if (atomic_load(&upload_trouble)) atomic_fetch_sub(&upload_trouble, 1); }
    gangstar_glq_drain();
    call_upload(u, data);
}
void gangstar_glq_texture_leaving(uintptr_t memory, uint32_t bytes) { if (queue_objects()) { leaving.begin = memory; leaving.end = memory + bytes; leaving.used = 0; } }
// The engine deletes a texture's memory. 1: the queue does it, after the uploads that read it.
int gangstar_glq_texture_delete(uintptr_t memory, void (*engine_delete)(void *)) {
    if (!leaving.used || memory != leaving.begin) return 0;
    record_call((uintptr_t)engine_delete, WORDS((Word)memory)); ++lent.handed;
    leaving.used = 0;
    return 1;
}
void gangstar_glq_texture_left(void) {
    if (leaving.used) { ++lent.unexpected; gangstar_glq_drain(); }   // it kept the memory after all
    leaving.begin = leaving.end = 0; leaving.used = 0;
}
static uint32_t image_bytes(GLsizei w, GLsizei h, GLenum format, GLenum type) {
    unsigned pixel;
    if (w < 0 || h < 0 || shadow.row_length) return UINT32_MAX;
    if (type == 0x8363 || type == 0x8033 || type == 0x8034) pixel = 2;   // 565, 4444, 5551
    else if (type != GL_UNSIGNED_BYTE) return UINT32_MAX;
    else switch (format) {
    case 0x1908: pixel = 4; break;                  // RGBA
    case 0x1907: pixel = 3; break;                  // RGB
    case 0x190A: pixel = 2; break;                  // LUMINANCE_ALPHA
    case 0x1906: case 0x1909: pixel = 1; break;     // ALPHA, LUMINANCE
    default: return UINT32_MAX;
    }
    return (uint32_t)w * (uint32_t)h * pixel;
}
static void q_glCompressedTexImage2D(GLenum target, GLint level, GLenum format, GLsizei w, GLsizei h, GLint border, GLsizei size, const void *data) {
    const int queued = queue_objects();
    upload(&(Upload){.kind = UPLOAD_COMPRESSED, .target = target, .level = level, .format = format, .w = w, .h = h, .border = border, .bytes = (uint32_t)size}, size < 0 ? UINT32_MAX : (uint32_t)size, data);
    // The wrapper does this itself, but not on the worker: only here is the engine's own copy known.
    if (queued && !level && target == 0x0DE1 && size > 0 && data) texture_uploaded(format, (uint32_t)size, data, shadow.texture[shadow.unit]);
}
static void q_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void *data) {
    const uint32_t bytes = image_bytes(w, h, format, type);
    upload(&(Upload){.kind = UPLOAD_IMAGE, .target = target, .level = level, .internal = internal, .w = w, .h = h, .border = border, .format = format, .type = type, .bytes = bytes}, bytes, data);
}
static void q_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void *data) {
    const uint32_t bytes = image_bytes(w, h, format, type);
    upload(&(Upload){.kind = UPLOAD_PART, .target = target, .level = level, .x = x, .y = y, .w = w, .h = h, .format = format, .type = type, .bytes = bytes}, bytes, data);
}
static void q_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    upload(&(Upload){.kind = UPLOAD_BUFFER, .target = target, .type = usage, .bytes = (uint32_t)size}, size < 0 ? UINT32_MAX : (uint32_t)size, data);
}
static void q_glPixelStorei(GLenum name, GLint value) {
    if (name == 0x0CF2) shadow.row_length = value;
    if (!LIVE()) { ((void (*)(GLenum, GLint))TARGET(glPixelStorei))(name, value); return; }
    record_call(TARGET(glPixelStorei), WORDS(name, (uint32_t)value));
}
static void q_glTexParameterf(GLenum target, GLenum name, GLfloat value) {
    if (!LIVE()) { ((void (*)(GLenum, GLenum, GLfloat))TARGET(glTexParameterf))(target, name, value); return; }
    record_call_sig(TARGET(glTexParameterf), WORDS(target, name, fbits(value)), SIG_U2_F);
}
static void q_glDeleteBuffers(GLsizei n, const GLuint *buffers) {
    // GL unbinds a deleted buffer; keep the shadow in step. Runs after a drain.
    for (GLsizei i = 0; buffers && i < n; ++i) {
        if (buffers[i] && buffers[i] == shadow.array_buffer) shadow.array_buffer = 0;
        if (buffers[i] && buffers[i] == shadow.element_buffer) shadow.element_buffer = 0;
    }
    if (queue_objects() && buffers && n > 0 && n <= 64) { record_data_call(TARGET(glDeleteBuffers), WORDS((uint32_t)n, 0), 1, buffers, (uint32_t)n * 4); return; }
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
static void q_glBindTexture(GLenum target, GLuint name) {
    if (target == 0x0DE1) shadow.texture[shadow.unit] = name;
    if (!LIVE()) { ((void (*)(GLenum, GLuint))TARGET(glBindTexture))(target, name); return; }
    record_call(TARGET(glBindTexture), WORDS(target, name));
}
static void q_glActiveTexture(GLenum unit) {
    shadow.unit = (unit - 0x84C0u) & 15u;
    if (!LIVE()) { ((void (*)(GLenum))TARGET(glActiveTexture))(unit); return; }
    record_call(TARGET(glActiveTexture), WORDS(unit));
}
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
    q_glFlush, q_glVertexAttrib4f, q_glGetError, q_glDeleteBuffers, q_glTexParameteri,
    q_glGenTextures, q_glDeleteTextures, q_glCompressedTexImage2D, q_glTexImage2D, q_glTexSubImage2D,
    q_glPixelStorei, q_glTexParameterf, q_glGenBuffers, q_glBufferData};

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
    Call *r = reserve(CALL_BYTES(0));
    r->h = (Head){CALL_BYTES(0), KIND_SWAP, SIG_WORDS, -1, 0}; r->fn = (uintptr_t)swap;
    uint32_t submitted = atomic_fetch_add_explicit(&frames_submitted, 1, memory_order_relaxed) + 1;
    commit(&r->h);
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
    atomic_store(&consumed, glq_test_origin); atomic_store(&written, glq_test_origin); recorded = seen_consumed = glq_test_origin;
#else
    atomic_store(&consumed, 0); atomic_store(&written, 0); recorded = seen_consumed = 0;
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

/* CTexture::bindImpl(flags, ..) uploads what changed; with flag 1 it then
 * drops the texture's memory through ITexture::setData(NULL). */
#include "gangstar_redirect.h"
static uintptr_t (*engine_bind)(uintptr_t, uint32_t, uint32_t, uint32_t);
static const uintptr_t *const *temporary_block;
static uintptr_t bind_texture(uintptr_t texture, uint32_t flags, uint32_t c, uint32_t d) {
    const uintptr_t memory = *(const uintptr_t *)(texture + 36);
    if (!(flags & 1) || !memory || !(*(const uint8_t *)(texture + 56) & 1)) return engine_bind(texture, flags, c, d);
    // CustomFree leaves the frame thread's temporary block alone, but only on this thread.
    const uintptr_t *const block = *temporary_block;
    if (block && memory >= block[1] && memory <= block[1] + block[2]) return engine_bind(texture, flags, c, d);
    gangstar_glq_texture_leaving(memory, *(const uint32_t *)(texture + 92));
    const uintptr_t r = engine_bind(texture, flags, c, d);
    gangstar_glq_texture_left();
    return r;
}
static void delete_texture_memory(void *memory) {
    void (*const engine_delete)(void *) = (void (*)(void *))(so_mod.text_base + 0x38c604u);
    if (!gangstar_glq_texture_delete((uintptr_t)memory, engine_delete)) engine_delete(memory);
}
void gangstar_glq_patch(void) {   // with the other engine patches
    // CustomFree: ldr r5,[pc,#144]; ldr r7,[pc,#144]; add r5,pc,r5 (at +16); ldr r4,[r5,r7].
    const uintptr_t custom_free = so_mod.text_base + 0x38c318u;
    const uint32_t *const w = (const uint32_t *)custom_free;
    if (w[1] != 0xe59f5090u || w[2] != 0xe59f7090u || w[4] != 0xe08f5005u || w[5] != 0xe7954007u) { l_warn("RIO_GLQ CustomFree not recognised: every upload is copied"); return; }
    temporary_block = *(const uintptr_t *const *const *)(custom_free + 24 + w[39] + w[40]);
    if (!gangstar_redirect(0x75dfb0u, 0xebf0b993u, delete_texture_memory, 1) ||
        !(engine_bind = (void *)gangstar_wrap(0x887e48u, 0xe92d47f0u, bind_texture)))
        l_warn("RIO_GLQ texture memory not recognised: every upload is copied");
}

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
            uintptr_t entry = (uintptr_t)recorders[t];
#ifdef GANGSTAR_STATIC_BUFFERS
            // Notes which engine buffer the stream is in, then continues in q_glVertexAttribPointer.
            if (t == T_glVertexAttribPointer) entry = (uintptr_t)gangstar_static_attrib_pointer;
#endif
            patch(slot, entry);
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
    // Below the skinning helpers (160), which the frame thread waits for; the worker has time to spare.
    SceUID thread = sceKernelCreateThread("gangstar_gl", worker_entry, 170, 256 * 1024, 0,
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
#ifdef GLQ_COMPARE
    if (ring) return;   // gangstar_glq_compare_frame reports instead
#endif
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
        l_warn("RIO_GLQ_OBJECTS uploads=%u kb=%u direct=%u names=%u names_waited=%u errors=%u borrowed_kb=%u deletes=%u unexpected=%u worker_us=%u", objects.uploads, objects.kb, objects.direct,
            objects.names, objects.names_waited, atomic_load(&upload_errors), lent.borrowed_kb, lent.handed, lent.unexpected, atomic_exchange(&upload_us, 0));
        memset(&objects, 0, sizeof(objects)); lent.borrowed_kb = lent.handed = 0;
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
int gangstar_glq_thread(void) { return (int)worker_id; }
void gangstar_glq_state(uint32_t *q) { q[0] = recorded; q[1] = written; q[2] = consumed; q[3] = (uint32_t)sleeping; q[4] = frames_submitted - frames_done; }
int gangstar_glq_is_worker(void) { return ring && sceKernelGetThreadId() == worker_id; }
#ifdef GLQ_COMPARE
/* Fair comparison: every setup gets one second in turn, so scene and traffic
 * are alike. Frames next to a switch are left out. With each frame time comes
 * what the queue did in it, to show that it ran. */
extern int gangstar_fork_paused;
#ifdef GANGSTAR_GPU_TIME
#include "gangstar_gpu_time.h"
#endif
static const struct { const char *name; uint32_t ring; uint8_t on, pinned, helpers, priority, flush; } setups[] = {
    {"off_flush", 0, 0, 0, 1, 160, 1},
    {"off", 0, 0, 0, 1, 160, 0},
    {"queue_flush", 512u << 10, 1, 1, 1, 170, 1},   // the helpers go first on the worker's core
    {"queue", 512u << 10, 1, 1, 1, 170, 0},
};
#ifdef GANGSTAR_SKIP_FLUSH
extern int gangstar_keep_flush;
#else
static int gangstar_keep_flush;
#endif
#define SETUPS (sizeof(setups) / sizeof(setups[0]))
void gangstar_glq_compare_frame(void) {
    static uint64_t last, phase_began; static unsigned settle, now_on = 1, rounds, counted;
    if (!worker_id) return;
    static struct { uint64_t us; unsigned frames; } window;
    uint64_t now = sceKernelGetProcessTimeWide(), us = now - last;
    last = now; ++counted;
    if (settle) --settle;
    else if (us < 200000) { window.us += us; ++window.frames; }   // not loading screens
    if (now - phase_began < 1000000) return;
    phase_began = now; settle = 4;
    gangstar_glq_drain();
    gangstar_vertex_scratch_release_late();
    if (window.frames)
        l_warn("RIO_GLQ_SETUP round=%u %s us=%u frames=%u queued_draws=%u direct_draws=%u settled=%u lists=%u record_us=%u drain_us=%u full_us=%u wait_us=%u worker_draw_us=%u worker_all_us=%u copied=%u", rounds, setups[now_on].name,
            (unsigned)(window.us / window.frames), window.frames, (unsigned)(stats.draws / counted), (unsigned)(stats.sync_draws / counted), (unsigned)(stats.settled / counted), (unsigned)(stats.lists / counted),
            (unsigned)(spent.record / counted), (unsigned)(spent.drain / counted), (unsigned)(spent.full / counted), (unsigned)(spent.frame / counted),
            atomic_exchange(&worker_busy, 0) / counted, atomic_exchange(&worker_awake, 0) / counted, (unsigned)(stats.copied_bytes / counted));
#ifdef GLQ_PARTS
    if (setups[now_on].on)
        l_warn("RIO_GLQ_PARTS %s us_x10 late=%u list=%u classify=%u settled=%u highest=%u reserve=%u copy=%u commit=%u pin=%u calls_sampled=%u calls=%u", setups[now_on].name,
            (unsigned)(part_us[0] * 10 / counted), (unsigned)(part_us[1] * 10 / counted), (unsigned)(part_us[2] * 10 / counted), (unsigned)(part_us[3] * 10 / counted), (unsigned)(part_us[4] * 10 / counted),
            (unsigned)(part_us[5] * 10 / counted), (unsigned)(part_us[6] * 10 / counted), (unsigned)(part_us[7] * 10 / counted), (unsigned)(part_us[8] * 10 / counted), (unsigned)(part_us[9] * 160 / counted), call_count / counted);
    memset(part_us, 0, sizeof(part_us)); call_count = 0;
#endif
#ifdef GANGSTAR_GPU_TIME
    gangstar_gpu_time_report(setups[now_on].name, counted);
#endif
    memset(&stats, 0, sizeof(stats)); memset(&spent, 0, sizeof(spent)); memset(&window, 0, sizeof(window)); counted = 0;
    now_on = (now_on + 1) % SETUPS;
    if (!now_on) ++rounds;
    if (setups[now_on].on) ring_bytes = setups[now_on].ring;
    gangstar_fork_paused = !setups[now_on].helpers;
    gangstar_keep_flush = setups[now_on].flush;
    sceKernelChangeThreadPriority(worker_id, setups[now_on].priority);
    sceKernelChangeThreadCpuAffinityMask(main_thread, setups[now_on].pinned ? GLQ_FRAME_CORE : SCE_KERNEL_CPU_MASK_USER_ALL);
    atomic_store_explicit(&running_flag, setups[now_on].on, memory_order_release);
}
#endif
int gangstar_glq_is_frame_thread(void) { return sceKernelGetThreadId() == main_thread; }
#endif
#endif
