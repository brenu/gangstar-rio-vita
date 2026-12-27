/* City geometry that has settled is drawn from where it is.
 *
 * vitaGL copies the vertices of every draw of 64 KB or less, because the
 * engine may rewrite the memory before the GPU reads it. The streamed city
 * lives in one 7.5 MB buffer that only changes when blocks are loaded or
 * dropped, and every place that writes it is known, so each write is noticed
 * before it happens. Other buffers are filled without notice: still copied. */
#ifdef GANGSTAR_STATIC_BUFFERS
#include "gangstar_static_buffers.h"
#include "utils/logger.h"
#include <so_util/so_util.h>
#include <kubridge.h>
#include <psp2/kernel/threadmgr.h>
#include <string.h>
#include <stdlib.h>
#include <psp2/io/fcntl.h>
#include <vitaGL.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
extern so_module so_mod;
#include "gangstar_redirect.h"
#ifdef GANGSTAR_GL_QUEUE
#include "gangstar_glq.h"
void gangstar_glq_attrib_pointer(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
#define NEXT_ATTRIB_POINTER gangstar_glq_attrib_pointer
#else
#define NEXT_ATTRIB_POINTER glVertexAttribPointer_soloader
#define gangstar_glq_drain() ((void)0)
#endif
void glVertexAttribPointer_soloader(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);

// IBuffer: +8 data, +12 size, +26 flags (1 = owns the data).
#define DATA(b) (*(const uintptr_t *)((b) + 8))
#define SIZE(b) (*(const uint32_t *)((b) + 12))
#define FLAGS(b) (*(const volatile uint8_t *)((b) + 26))
#define OWNED(b) (FLAGS(b) & 1)
#define POOL_BYTES (1u << 20)            // only the city's buffer is this large
#define SETUP_ARRAYS_RETURN 0x87d448u

static _Atomic uint32_t frame_number = 1;
static uintptr_t stream_buffer[16];       // the IBuffer behind each vertex attribute
static int installed, draw_thread;
static RioStaticPool pool;
#ifdef GANGSTAR_VERTEX_SOURCES
uintptr_t gangstar_static_stream_buffer(unsigned attribute) { return attribute < 16 ? stream_buffer[attribute] : 0; }
#endif
static uintptr_t pool_buffer;             // its IBuffer
static _Atomic uint32_t pool_writes, pool_kb16, pool_busy[5], pool_block_writes, pool_moves, block_waits, block_gave_up, pool_same, pool_maps, pool_whole, flushes, frees, wait_us, waits, worst_wait_us;
extern SceGxmContext *gxm_context;       // vitaGL's
static struct { uint32_t settled_kb16, young_kb16, other_kb16, settled, young, other, checked, changed, restless; } drawn;

uintptr_t gangstar_static_caller[2] __attribute__((used));   // return address, r5
static void __attribute__((used)) attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer) {
    if (index < 16) stream_buffer[index] = gangstar_static_caller[0] == so_mod.text_base + SETUP_ARRAYS_RETURN ? gangstar_static_caller[1] : 0;
    NEXT_ATTRIB_POINTER(index, size, type, normalized, stride, pointer);
}
// The engine's setupArrays holds the IBuffer in r5 when it calls.
__attribute__((naked, target("arm"))) void gangstar_static_attrib_pointer(void) {
    __asm__ volatile("movw ip, #:lower16:gangstar_static_caller\n movt ip, #:upper16:gangstar_static_caller\n"
        "str lr, [ip]\n str r5, [ip, #4]\n"
        "movw ip, #:lower16:attrib_pointer\n movt ip, #:upper16:attrib_pointer\n bx ip\n");
}

#ifdef GANGSTAR_STATIC_BUFFERS_VERIFY
/* What this file is doing right now, for the freeze catcher below. */
static volatile uint32_t doing[2][4];     // [0] draw thread, [1] others: step, address, bytes, frame
#define DOING(step, at, bytes) do { volatile uint32_t *d = doing[sceKernelGetThreadId() != draw_thread]; d[1] = (uint32_t)(at); d[2] = (uint32_t)(bytes); d[3] = frame_number; d[0] = (step); } while (0)
#else
#define DOING(step, at, bytes) ((void)0)
#endif
/* Before the engine changes part of the city's buffer. If a frame still being
 * drawn reads that part, let the GPU finish first; then nothing earlier than
 * this frame can be in the way, so this happens at most once a frame. */
static void pool_free_to_write(uintptr_t begin, uintptr_t end, uint32_t now) {   // draw thread only
    const unsigned busy = rio_pool_busy(&pool, begin, end, now);
    if (!busy) return;
    ++pool_busy[busy];
    const uint64_t began = sceKernelGetProcessTimeWide();
    DOING(1, begin, busy);
    gangstar_glq_drain();                    // draws still queued read it too
    if (busy == 1) glFinish();               // drawn in this very frame: not submitted yet
    else sceGxmFinish(gxm_context);
    DOING(0, begin, busy);
    pool.finished = busy == 1 ? now + 1 : now;
    const uint32_t us = (uint32_t)(sceKernelGetProcessTimeWide() - began);
    wait_us += us; ++waits; if (us > worst_wait_us) worst_wait_us = us;
}
static void pool_written(uintptr_t begin, uintptr_t end) {
    const uint32_t now = frame_number;
    rio_pool_touched(&pool, begin, end, now);
    // Only the draw thread may use the graphics library. The others only fill space that has waited: see free_blocks.
    if (!draw_thread || sceKernelGetThreadId() == draw_thread) pool_free_to_write(begin, end, now);
}
static uintptr_t (*engine_map)(uintptr_t, uint32_t, uint32_t, uint32_t);
static uintptr_t map(uintptr_t b, uint32_t access, uint32_t offset, uint32_t size) {
    if (b == pool_buffer) {
        // The batcher maps everything, keeps the pointer for 250 ms and copies later: see batch_copy.
        if (access == 2 && !offset && size == UINT32_MAX) ++pool_maps;
        else { ++pool_whole; pool_written(pool.begin, pool.end); }
    }
    return engine_map(b, access, offset, size);
}
static void (*engine_sub_data)(uintptr_t, uint32_t, uint32_t, const void *, uint32_t, uint32_t, uint32_t);
static void sub_data(uintptr_t b, uint32_t offset, uint32_t size, const void *data, uint32_t how, uint32_t x, uint32_t y) {
    if (b == pool_buffer) {
        const uintptr_t to = DATA(b) + offset;
        if (to + size <= pool.end && !memcmp((const void *)to, data, size)) ++pool_same;   // changes nothing
        else { ++pool_writes; pool_kb16 += size >> 4; pool_written(to, to + size); }
    }
    engine_sub_data(b, offset, size, data, how, x, y);
}
static void (*engine_reset)(uintptr_t, uint32_t, uintptr_t, uint32_t);
static void reset(uintptr_t b, uint32_t size, uintptr_t data, uint32_t owns) {   // also called by the destructors
    if (b == pool_buffer) { ++pool_whole; pool_written(pool.begin, pool.end); pool_buffer = 0; pool.begin = pool.end = 0; }
    engine_reset(b, size, data, owns);
}
/* Stands in for memcpy where the city batcher fills its buffer. It writes each
 * block several times over; only the first time changes anything. */
static void *batch_copy(void *to, const void *from, size_t bytes) {
    if ((uintptr_t)to >= pool.begin && (uintptr_t)to < pool.end) {
        if (to == from || !memcmp(to, from, bytes)) { ++pool_same; return to; }
        ++pool_writes; pool_kb16 += bytes >> 4;
        pool_written((uintptr_t)to, (uintptr_t)to + bytes);
    }
    return memcpy(to, from, bytes);
}
// The same, where the allocator fills a new block (on the loading thread).
static void *block_copy(void *to, const void *from, size_t bytes) {
    ++pool_block_writes;
    int at_once = (uintptr_t)to >= pool.begin && (uintptr_t)to < pool.end;
#ifdef GANGSTAR_TEST_SPOT
    extern int gangstar_test_switch;
    if (gangstar_test_switch) at_once = 0;   // as it was
#endif
    if (!at_once) { pool_written((uintptr_t)to, (uintptr_t)to + bytes); return memcpy(to, from, bytes); }
    /* This space has rested: see blocks. A draw's range may still span it, as it
     * does any gap between buildings, but no triangle uses it until the engine
     * gets this block back. So it is not a change to anything on screen: written
     * out to memory here, it can be drawn from the start, and the rest of its
     * batch need not be copied for the next frames (up to 40 streams a frame
     * while driving through new streets). */
    if (!draw_thread || sceKernelGetThreadId() == draw_thread) pool_free_to_write((uintptr_t)to, (uintptr_t)to + bytes, frame_number);
    memcpy(to, from, bytes);
    kuKernelFlushCaches(to, bytes);
    return to;
}
/* Billboards that turn to the camera and breakable objects: the engine queues
 * a copy of the vertices onto themselves, then changes them where they are. */
static void (*engine_queue_copy)(uintptr_t, const uint32_t *);
static void queue_in_place(uintptr_t queue, const uint32_t *job) {   // segment, offset, bytes, source
    ++pool_moves;
    rio_pool_moved(&pool, job[3], job[3] + job[2], frame_number);
    pool_written(job[3], job[3] + job[2]);
    DOING(3, job[3], job[2]);
    engine_queue_copy(queue, job);
    DOING(4, job[3], job[2]);              // the engine is now changing them
}
/* A dropped block is really freed a few frames later. */
static RioStaticAllocator blocks;
static void (*engine_free)(uintptr_t, uintptr_t);
static uintptr_t (*engine_alloc)(uintptr_t, uint32_t, uint32_t, const void *);
static void traced_free(uintptr_t allocator, uintptr_t list) { DOING(5, list, 0); engine_free(allocator, list); DOING(0, list, 5); }
static uintptr_t traced_alloc(uintptr_t allocator, uint32_t range, uint32_t bytes, const void *data) {
    DOING(6, range, bytes);
    const uintptr_t list = engine_alloc(allocator, range, bytes, data);
    DOING(0, range, 6);
    return list;
}
/* The allocator's caller holds a lock the draw thread needs, so frames may not
 * advance: what was already submitted is done in this time all the same. */
#define EARLY_WAIT_MS 40u                 // for one allocation
static unsigned early_wait_left;
static void wait_frames(uint32_t frames) {
    if (sceKernelGetThreadId() == draw_thread) return;   // pool_written waits for the GPU itself
    const uint32_t from = frame_number;
    ++block_waits; DOING(2, frames, early_wait_left);
    while (early_wait_left && frame_number - from < frames) { sceKernelDelayThread(1000); --early_wait_left; }
    if (!early_wait_left) ++block_gave_up;
}
static void free_waiting(int all) { rio_blocks_release(&blocks, frame_number, all, UINT32_MAX); }
static void free_blocks(uintptr_t allocator, uintptr_t list) { ++frees; rio_blocks_free(&blocks, allocator, list, frame_number); }
static uintptr_t alloc_blocks(uintptr_t allocator, uint32_t range, uint32_t bytes, const void *data) {
    early_wait_left = EARLY_WAIT_MS;
    return rio_blocks_alloc(&blocks, allocator, range, bytes, data, frame_number);
}
// These forget every block at once: nothing may be left waiting.
static void (*engine_clear)(uintptr_t, uint32_t), (*engine_clear_flush)(uintptr_t, uint32_t);
static uintptr_t (*engine_destroy)(uintptr_t);
static void clear(uintptr_t mesh, uint32_t x) { free_waiting(1); engine_clear(mesh, x); }
static void clear_flush(uintptr_t mesh, uint32_t x) { free_waiting(1); engine_clear_flush(mesh, x); }
static uintptr_t destroy(uintptr_t allocator) { free_waiting(1); return engine_destroy(allocator); }
// The allocator starts by clearing the whole buffer.
static void (*engine_init)(uintptr_t, const uintptr_t *, uint32_t, uint32_t);
static void init(uintptr_t policy, const uintptr_t *buffer, uint32_t range_bytes, uint32_t ranges) {
    free_waiting(1);
    if (*buffer && *buffer == pool_buffer) { ++pool_whole; pool_written(pool.begin, pool.end); }
    engine_init(policy, buffer, range_bytes, ranges);
}
#ifdef GANGSTAR_STATIC_BUFFERS_VERIFY
/* The allocator keeps its notes inside the free space, up to 16 bytes at the
 * start of each free block. No draw reads those, but the check must know. */
static uint32_t noted[RIO_STATIC_PAGES], page_hash[RIO_STATIC_PAGES], page_state[RIO_STATIC_PAGES], page_checked[RIO_STATIC_PAGES];
// To tell what changed: a hash per 64 bytes, and where and by whom the page was last noted.
static uint32_t (*chunks)[32]; static uintptr_t last_note[RIO_STATIC_PAGES];
static struct { uint32_t in_note, elsewhere, one_chunk, many_chunks; } odd;
static uint32_t chunk_hash(const uint32_t *w) { uint32_t h = 2166136261u; for (unsigned k = 0; k < 16; ++k) h = (h ^ w[k]) * 16777619u; return h; }
static uintptr_t note_for_handle(const uintptr_t *policy, uint32_t range, uint32_t offset) {
    const uintptr_t at = policy[0] + policy[1] * range + offset;
    if (at >= pool.begin && at < pool.end) { last_note[(at - pool.begin) / RIO_STATIC_PAGE] = at; ++noted[(at - pool.begin) / RIO_STATIC_PAGE]; if (at + 15 < pool.end) ++noted[(at + 15 - pool.begin) / RIO_STATIC_PAGE]; }
    return at;
}
static void set_owner(const uintptr_t *policy, uint32_t range, uint32_t owner) { *(uint32_t *)(note_for_handle(policy, range, 0) + 4) = owner; }
// Each page is checked by itself, once a frame: a change must come with a write or a note in that page.
static void check(uintptr_t begin, uintptr_t end) {
    for (uint32_t i = (begin - pool.begin + RIO_STATIC_PAGE - 1) / RIO_STATIC_PAGE, stop = (end - pool.begin) / RIO_STATIC_PAGE; i < stop; ++i) {
        if (page_checked[i] == frame_number) continue;
        const uint32_t before = pool.written[i] * 65537u + noted[i];
        const uint32_t *w = (const uint32_t *)(pool.begin + i * RIO_STATIC_PAGE);
        uint32_t h = 2166136261u, now[32];
        for (unsigned c = 0; c < 32; ++c) h = (h ^ (now[c] = chunk_hash(w + c * 16))) * 16777619u;
        if (pool.written[i] * 65537u + noted[i] != before) continue;   // being written right now
        if (!chunks && !(chunks = calloc(RIO_STATIC_PAGES, sizeof(*chunks)))) return;
        if (page_checked[i] && page_state[i] == before) {
            ++drawn.checked;
            if (page_hash[i] != h) {
                static unsigned reports; unsigned n = 0, first = 0;
                for (unsigned c = 32; c--;) if (chunks[i][c] != now[c]) { ++n; first = c; }
                const uintptr_t at = (uintptr_t)(w + first * 16);
                const int note = n == 1 && last_note[i] + 12 > at && last_note[i] < at + 64;
                ++drawn.changed; ++*(note ? &odd.in_note : &odd.elsewhere); ++*(n == 1 ? &odd.one_chunk : &odd.many_chunks);
                if (!note && reports++ < 60) l_warn("RIO_STATIC_ODD at=%08x chunks=%u last_note=%08x notes=%u written_ago=%u seen_ago=%u data=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x", (unsigned)at, n,
                    (unsigned)last_note[i], noted[i], (unsigned)(frame_number - pool.written[i]), (unsigned)(frame_number - page_checked[i]),
                    (unsigned)w[first * 16], (unsigned)w[first * 16 + 1], (unsigned)w[first * 16 + 2], (unsigned)w[first * 16 + 3], (unsigned)w[first * 16 + 4], (unsigned)w[first * 16 + 5], (unsigned)w[first * 16 + 6], (unsigned)w[first * 16 + 7]);
            }
        }
        memcpy(chunks[i], now, sizeof(now));
        page_hash[i] = h; page_state[i] = before; page_checked[i] = frame_number;
    }
}
#endif

#ifdef GANGSTAR_STATIC_BUFFERS_VERIFY
/* Freeze catcher: no frame for 10 s while playing means the game is stuck.
 * Notes what was going on, then crashes on purpose: the system's crash dump
 * holds every thread's registers and stack. */
static int freeze_catcher(SceSize n, void *p) {
    (void)n; (void)p;
    uint32_t seen = 0; unsigned still = 0;
    for (;;) {
        sceKernelDelayThread(1000000);
        const uint32_t now = frame_number;
        still = pool_buffer && now > 600 && now == seen ? still + 1 : 0; seen = now;
        if (still < 10) continue;
        uint32_t note[16] = {0x46524545u, so_mod.text_base, now, (uint32_t)draw_thread, doing[0][0], doing[0][1], doing[0][2], doing[0][3],
            doing[1][0], doing[1][1], doing[1][2], doing[1][3], pool.begin, pool.end, blocks.queue.put, blocks.queue.taken};
        SceUID f = sceIoOpen(DATA_PATH "freeze.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (f >= 0) { sceIoWrite(f, note, sizeof(note)); sceIoClose(f); }
        *(volatile uint32_t *)0 = 0x46524545u;
    }
    return 0;
}
#endif

#ifdef GANGSTAR_STATIC_BUFFERS_COMPARE
/* On and off for two seconds each, in one drive, so scene and traffic are
 * alike. Frames next to a switch and loading screens are left out. */
static int compare_off;
static void compare_frame(void) {
    static uint64_t last, phase_began, us[2]; static uint32_t frames[2]; static unsigned settle;
    const uint64_t now = sceKernelGetProcessTimeWide(), took = now - last;
    last = now;
    if (!pool_buffer) return;
    if (settle) --settle;
    else if (took < 200000) { us[compare_off] += took; ++frames[compare_off]; }
    if (now - phase_began < 2000000) return;
    phase_began = now; settle = 4;
    if (compare_off && frames[0] && frames[1])
        l_warn("RIO_STATIC_COMPARE in_place_us=%u copied_us=%u frames=%u+%u", (unsigned)(us[0] / frames[0]), (unsigned)(us[1] / frames[1]), frames[0], frames[1]);
    if (compare_off) { us[0] = us[1] = 0; frames[0] = frames[1] = 0; }
    compare_off = !compare_off;
}
#endif

int gangstar_static_memory(uintptr_t p) { return p >= pool.begin && p < pool.end; }
static void flush(uintptr_t from, uint32_t bytes) { kuKernelFlushCaches((void *)from, bytes); ++flushes; }
#ifdef GANGSTAR_AB
// The change under test: remembering which ranges are ready. Both ways are counted and timed.
extern int gangstar_ab_off;
struct { uint64_t us; uint32_t calls, pages, remembered; } gangstar_static_way[2];
static int ready_before(uintptr_t begin, uintptr_t end, uint32_t now) {   // as it was
    uint32_t youngest = UINT32_MAX; int restless = 0;
    const uint32_t first = (begin - pool.begin) / RIO_STATIC_PAGE, last = (end - 1 - pool.begin) / RIO_STATIC_PAGE;
    for (uint32_t i = first; i <= last; ++i) {
        const uint32_t age = now - pool.written[i];
        if (age < youngest) youngest = age;
        if (now - pool.moved[i] < RIO_STATIC_RESTLESS) restless = 1;
    }
    if (youngest < RIO_STATIC_SETTLE || restless) return 0;
    for (uint32_t i = first; i <= last;) {
        while (i <= last && pool.flushed[i]) ++i;
        if (i > last) break;
        const uint32_t from = i;
        while (i <= last && !pool.flushed[i]) pool.flushed[i++] = 1;
        uint32_t bytes = (i - from) * RIO_STATIC_PAGE; const uintptr_t at = pool.begin + from * RIO_STATIC_PAGE;
        if (at + bytes > pool.end) bytes = pool.end - at;
        flush(at, bytes);
    }
    return 1;
}
static int ready(uintptr_t begin, uintptr_t end, uint32_t now) {
    const int off = gangstar_ab_off; const uint32_t first = (begin - pool.begin) / RIO_STATIC_PAGE, last = (end - 1 - pool.begin) / RIO_STATIC_PAGE;
    const typeof(pool.known[0]) *k = &pool.known[(first * 31u + last) & (RIO_STATIC_KNOWN - 1)];
    if (!off && k->valid && k->first == first && k->last == last && k->changes == rio_pool_changes(&pool, first, last)) ++gangstar_static_way[0].remembered;
    const uint64_t began = sceKernelGetProcessTimeWide();
    const int r = off ? ready_before(begin, end, now) : rio_pool_ready(&pool, begin, end, now, flush);
    gangstar_static_way[off].us += sceKernelGetProcessTimeWide() - began; ++gangstar_static_way[off].calls; gangstar_static_way[off].pages += last - first + 1;
    return r;
}
#else
static int ready(uintptr_t begin, uintptr_t end, uint32_t now) { return rio_pool_ready(&pool, begin, end, now, flush); }
#endif
/* vitaGL asks before copying one attribute's vertices. 1 = draw them in place. */
int gangstar_static_stream(unsigned attribute, uintptr_t begin, uintptr_t end) {
#ifdef GANGSTAR_GL_QUEUE
    if (gangstar_glq_is_worker()) return gangstar_glq_replay_settled(attribute);
#endif
#ifdef GANGSTAR_STATIC_BUFFERS_COMPARE
    if (compare_off) return 0;
#endif
    const uintptr_t b = attribute < 16 ? stream_buffer[attribute] : 0;
    const uint32_t now = frame_number, kb16 = (uint32_t)(end - begin) >> 4;   // 16-byte units; streams of one mesh overlap
    if (!pool_buffer && installed && b && SIZE(b) >= POOL_BYTES && OWNED(b)) {
        draw_thread = sceKernelGetThreadId();
        rio_pool_start(&pool, DATA(b), SIZE(b), now);
        if (pool.begin) pool_buffer = b;
    }
    if (!b || b != pool_buffer || begin < pool.begin || end > pool.end || begin >= end) { drawn.other_kb16 += kb16; ++drawn.other; return 0; }
    if (!ready(begin, end, now)) {
        drawn.young_kb16 += kb16; ++drawn.young;
#ifdef GANGSTAR_TEST_SPOT
        uint32_t newest; rio_pool_settled(&pool, begin, end, now, &newest);
        if (now - newest >= RIO_STATIC_SETTLE) ++drawn.restless;   // only because vertices were moved there
#endif
        return 0;
    }
    drawn.settled_kb16 += kb16; ++drawn.settled;
    rio_pool_drawn(&pool, begin, end, now);
#ifdef GANGSTAR_STATIC_BUFFERS_VERIFY
    check(begin, end);
    return 0;
#else
    return 1;
#endif
}
void gangstar_static_buffers_frame_end(void) {
    ++frame_number;
#ifdef GANGSTAR_STATIC_BUFFERS_COMPARE
    compare_frame();
#endif
}

void gangstar_static_buffers_install(void) {
    static const uint32_t copies[5][2] = {{0x401558u, 0xebfdbe7au}, {0x40157cu, 0xebfdbe71u}, {0x401788u, 0xebfdbdeeu}, {0x4017a8u, 0xebfdbde6u}, {0x408a08u, 0xebfda14eu}};
    static const uint32_t in_place[3][2] = {{0x3ecad4u, 0xeb007eefu}, {0x3d1104u, 0xeb00ed63u}, {0x3d1a74u, 0xeb00eb07u}};   // billboards, restore, break
    blocks.wait = wait_frames; blocks.free = traced_free; blocks.alloc = traced_alloc;
    engine_queue_copy = (void *)(so_mod.text_base + 0x40c698u);
    // All of them or nothing: a missed write would show as broken geometry.
    if (!(engine_map = (void *)gangstar_wrap(0x74112cu, 0xe92d4030u, map)) ||
        !(engine_sub_data = (void *)gangstar_wrap(0x740e60u, 0xe92d45f0u, sub_data)) ||
        !(engine_init = (void *)gangstar_wrap(0x662bf0u, 0xe92d41f0u, init)) ||
        !(engine_alloc = (void *)gangstar_wrap(0x40879cu, 0xe92d4ff0u, alloc_blocks)) ||
        !(engine_free = (void *)gangstar_wrap(0x4092e4u, 0xe92d4ff0u, free_blocks)) ||
        !(engine_clear = (void *)gangstar_wrap(0x4000a4u, 0xe92d4ff0u, clear)) ||
        !(engine_clear_flush = (void *)gangstar_wrap(0x400958u, 0xe92d4ff0u, clear_flush)) ||
        !(engine_destroy = (void *)gangstar_wrap(0x3fbff4u, 0xe92d4070u, destroy)) ||
        !(engine_reset = (void *)gangstar_wrap(0x740ce0u, 0xe92d4030u, reset))) { l_warn("RIO_STATIC engine buffers not recognised: every small draw is copied"); return; }
    for (unsigned i = 0; i < 5; ++i) if (!gangstar_redirect(copies[i][0], copies[i][1], i < 4 ? batch_copy : block_copy, 1)) {
        l_warn("RIO_STATIC city batcher not recognised: every small draw is copied"); return; }
    for (unsigned i = 0; i < 3; ++i) if (!gangstar_redirect(in_place[i][0], in_place[i][1], queue_in_place, 1)) {
        l_warn("RIO_STATIC moving geometry not recognised: every small draw is copied"); return; }
#ifdef GANGSTAR_STATIC_BUFFERS_VERIFY
    // ldm r0, {r3, ip} / ldr r3, [r0]: both are replaced whole.
    if (*(const uint32_t *)(so_mod.text_base + 0x662c9cu) != 0xe8901008u || *(const uint32_t *)(so_mod.text_base + 0x662f9cu) != 0xe5903000u) {
        l_warn("RIO_STATIC city allocator not recognised: every small draw is copied"); return; }
    hook_addr(so_mod.text_base + 0x662c9cu, (uintptr_t)note_for_handle); kuKernelFlushCaches((void *)(so_mod.text_base + 0x662c9cu), 8);
    hook_addr(so_mod.text_base + 0x662f9cu, (uintptr_t)set_owner); kuKernelFlushCaches((void *)(so_mod.text_base + 0x662f9cu), 8);
    SceUID catcher = sceKernelCreateThread("freeze_catcher", freeze_catcher, 64, 0x4000, 0, 0, NULL);
    if (catcher >= 0) sceKernelStartThread(catcher, 0, NULL);
#endif
    installed = 1;
}
void gangstar_static_buffers_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_STATIC per_frame settled=%u young=%u other=%u settled_kb=%u young_kb=%u other_kb=%u checked=%u changed=%u", drawn.settled / frames, drawn.young / frames,
        drawn.other / frames, drawn.settled_kb16 / 64 / frames, drawn.young_kb16 / 64 / frames, drawn.other_kb16 / 64 / frames, drawn.checked, drawn.changed);
    l_warn("RIO_STATIC_POOL bytes=%u blocks_written=%u moved=%u block_waits=%u gave_up=%u rewrites=%u rewritten_kb=%u already_there=%u frees=%u refused=%u early=%u waiting=%u keeps=%u whole=%u flushes=%u busy_by_age=%u,%u,%u,%u waits=%u wait_us=%u worst_us=%u",
        (unsigned)(pool.end - pool.begin), pool_block_writes, pool_moves, block_waits, block_gave_up, pool_writes, pool_kb16 / 64, pool_same, frees, blocks.refused, blocks.early, blocks.queue.put - blocks.queue.taken, pool_maps, pool_whole, flushes,
        pool_busy[1], pool_busy[2], pool_busy[3], pool_busy[4], waits, wait_us, worst_wait_us);
    pool_block_writes = pool_moves = block_waits = block_gave_up = pool_writes = pool_kb16 = pool_same = frees = blocks.refused = blocks.early = pool_maps = pool_whole = flushes = waits = wait_us = worst_wait_us = 0;
    for (unsigned i = 0; i < 5; ++i) pool_busy[i] = 0;
#ifdef GANGSTAR_STATIC_BUFFERS_VERIFY
    if (odd.in_note || odd.elsewhere) l_warn("RIO_STATIC_ODD_TOTAL in_note=%u elsewhere=%u one_chunk=%u many_chunks=%u", odd.in_note, odd.elsewhere, odd.one_chunk, odd.many_chunks);
#endif
#ifdef GANGSTAR_TEST_SPOT
    l_warn("RIO_STATIC_YOUNG per_frame_x10 all=%u only_moved=%u", drawn.young * 10 / frames, drawn.restless * 10 / frames);
#endif
    memset(&drawn, 0, sizeof(drawn));
}
#endif
