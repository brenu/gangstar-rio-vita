/* Diagnostic for a damaged list of free memory. Light, so as not to hide it:
 * notes when two threads are inside the allocator at once or its lock fails,
 * and keeps the last operations. A crash then writes heap-bad.txt: each broken
 * free block, what lies before it, and the operations that touched either. */
#include "utils/logger.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <so_util/so_util.h>
#include <reent.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
extern so_module so_mod;
extern uintptr_t __malloc_av_[];
int __real___malloc_lock(struct _reent *); int __real___malloc_unlock(struct _reent *);
void *__real_malloc(size_t); void *__real_calloc(size_t, size_t); void *__real_realloc(void *, size_t); void __real_free(void *);
static atomic_int inside; static unsigned depth;
static atomic_uint shared, lock_errors, unlock_errors, waits; static atomic_int last_error;
static SceUID shared_by[2];
void __wrap___malloc_lock(struct _reent *r) {
    const int me = sceKernelGetThreadId();
    const int before = atomic_load(&inside); if (before && before != me) atomic_fetch_add(&waits, 1);
    const int result = __real___malloc_lock(r);
    if (result < 0) { atomic_fetch_add(&lock_errors, 1); atomic_store(&last_error, result); }
    const int other = atomic_load(&inside);
    if (other && other != me) { if (!atomic_fetch_add(&shared, 1)) { shared_by[0] = other; shared_by[1] = me; } }
    atomic_store(&inside, me); ++depth;
}
void __wrap___malloc_unlock(struct _reent *r) {
    if (!--depth) atomic_store(&inside, 0);
    const int result = __real___malloc_unlock(r);
    if (result < 0) { atomic_fetch_add(&unlock_errors, 1); atomic_store(&last_error, result); }
}
#define OPS 8192u
#define STACK 20u
static struct { uintptr_t block, caller; unsigned size, us, thread; char kind; uint32_t stack[STACK]; } ops[OPS];
static atomic_uint done;
static __attribute__((always_inline)) inline void note(char kind, void *p, size_t size, uintptr_t caller) {
    const uint32_t *sp; __asm__("mov %0, sp" : "=r"(sp));
    const unsigned i = atomic_fetch_add(&done, 1) % OPS, room = (0x1000u - ((uintptr_t)sp & 0xfffu)) / 4;
    ops[i].kind = kind; ops[i].block = (uintptr_t)p; ops[i].size = (unsigned)size; ops[i].caller = caller; ops[i].us = (unsigned)sceKernelGetProcessTimeWide(); ops[i].thread = (unsigned)sceKernelGetThreadId();
    for (unsigned k = 0; k < STACK; ++k) ops[i].stack[k] = k < room ? sp[k] : 0;
}
#define CALLER (uintptr_t)__builtin_return_address(0)
void *__wrap_malloc(size_t n) { void *p = __real_malloc(n); note('m', p, n, CALLER); return p; }
void *__wrap_calloc(size_t n, size_t s) { void *p = __real_calloc(n, s); note('c', p, n * s, CALLER); return p; }
void *__wrap_realloc(void *o, size_t n) { if (o) note('R', o, 0, CALLER); void *p = __real_realloc(o, n); note('r', p, n, CALLER); return p; }
void __wrap_free(void *p) { if (p) note('f', p, ((unsigned *)p)[-1] & ~3u, CALLER); __real_free(p); }

static char line[1200]; static SceUID out;
#define PUT(...) do { int n_ = snprintf(line, sizeof(line), __VA_ARGS__); if (n_ > (int)sizeof(line) - 1) n_ = sizeof(line) - 1; sceIoWrite(out, line, (SceSize)n_); } while (0)
static int code(uint32_t a) { return (a >= so_mod.text_base && a < so_mod.text_base + 0xe00000) || (a >= 0x81000000 && a < 0x81240000); }
static void show(const char *what, uintptr_t from, unsigned bytes) {
    PUT("%s %x\n", what, (unsigned)from);
    for (const uint32_t *w = (const uint32_t *)from; (uintptr_t)w < from + bytes; w += 8) PUT("%08x: %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)(uintptr_t)w, (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3], (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]);
}
static void put_op(unsigned i) {
    int n = snprintf(line, sizeof(line), "%c %x size=%x us=%u thread=%x caller=%x stack", ops[i].kind, (unsigned)ops[i].block, ops[i].size, ops[i].us, ops[i].thread, (unsigned)ops[i].caller);
    for (unsigned k = 0; k < STACK; ++k) if (code(ops[i].stack[k])) n += snprintf(line + n, sizeof(line) - (size_t)n, " %x", (unsigned)ops[i].stack[k]);
    line[n++] = '\n'; sceIoWrite(out, line, (SceSize)n);
}
void gangstar_heap_check_crash(void) {   // from the crash note; the crashed thread may hold the lock, nobody else can take it
    out = sceIoOpen("ux0:data/gangstarrio/heap-bad.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (out < 0) return;
    const unsigned last = atomic_load(&done);
    PUT("us=%u game_code=%x loader_code=%x crashed=%x inside=%x depth=%u waits=%u shared=%u by=%x,%x lock_errors=%u unlock_errors=%u last_error=%x ops=%u\n", (unsigned)sceKernelGetProcessTimeWide(), (unsigned)so_mod.text_base, (unsigned)(uintptr_t)gangstar_heap_check_crash,
        (unsigned)sceKernelGetThreadId(), (unsigned)atomic_load(&inside), depth, atomic_load(&waits), atomic_load(&shared), (unsigned)shared_by[0], (unsigned)shared_by[1], atomic_load(&lock_errors), atomic_load(&unlock_errors), (unsigned)atomic_load(&last_error), last);
    PUT("-- last operations\n"); for (unsigned k = 1; k <= 60 && k <= last; ++k) put_op((last - k) % OPS);
    sceIoSyncByFd(out, 0);
    unsigned walked = 0, bad = 0;
    for (unsigned bin = 1; bin < 128 && bad < 6; ++bin) {
        const uintptr_t head = (uintptr_t)__malloc_av_ + 8 * bin;
        for (uintptr_t before = head, block = ((uintptr_t *)head)[2]; block != head; before = block, block = ((uintptr_t *)block)[2]) {
            const uintptr_t next = ((uintptr_t *)block)[2]; ++walked;
            if (((uintptr_t *)block)[3] == before && next >= 0x81000000u && !(next & 3) && walked < 200000) continue;
            ++bad; const unsigned size = ((unsigned *)block)[1] & ~3u;
            PUT("== bin=%u block=%x size=%x list_before=%x\n", bin, (unsigned)block, size, (unsigned)before);
            show("memory before the block", block - 512, 512); show("the block", block, size > 1024 ? 1024 : (size + 31) & ~31u);
            for (unsigned k = 1, found = 0; k <= OPS && k <= last && found < 40; ++k) { const unsigned i = (last - k) % OPS; if (ops[i].block >= block - 512 && ops[i].block < block + size + 8) { put_op(i); ++found; } }
            sceIoSyncByFd(out, 0); break;
        }
    }
    PUT("walked=%u bad=%u\n", walked, bad); sceIoSyncByFd(out, 0); sceIoClose(out);
}
void gangstar_heap_check_frame(void) {
    static unsigned frame;
    if (++frame % 300 == 0) l_warn("RIO_HEAP_CHECK ops=%u waits=%u two_inside=%u lock_errors=%u unlock_errors=%u last_error=0x%x", atomic_load(&done), atomic_load(&waits), atomic_load(&shared),
        atomic_load(&lock_errors), atomic_load(&unlock_errors), (unsigned)atomic_load(&last_error));
}
