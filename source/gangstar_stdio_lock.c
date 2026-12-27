/* The Vita's C library is built with its list of open files unlocked: __sfp_lock_acquire()
 * and __sfp_lock_release() are empty, and __sfp(), which hands out a free FILE, takes no lock.
 * Two threads opening a file at the same moment can get the same FILE, and so the same buffer:
 * it is then freed twice, or written to after it was freed, and the heap is damaged. The game
 * opens files from its loading threads, its own thread and the thread that writes the saves.
 *
 * The library calls the two functions in all the right places, so they only have to do their
 * work. The heap's own lock is used: it is recursive, there from the start, and __sfp() may
 * allocate while holding it, so no second lock can be taken in another order. */
#ifdef __vita__
#include <stdatomic.h>
#include <stdio.h>
#include <reent.h>

void __malloc_lock(struct _reent *);
void __malloc_unlock(struct _reent *);
FILE *__real___sfp(struct _reent *);
static atomic_uint inside, opened, together;

void __wrap___sfp_lock_acquire(void) { __malloc_lock(_REENT); }
void __wrap___sfp_lock_release(void) { __malloc_unlock(_REENT); }
FILE *__wrap___sfp(struct _reent *r) {
    atomic_fetch_add_explicit(&opened, 1, memory_order_relaxed);
    if (atomic_fetch_add(&inside, 1)) atomic_fetch_add_explicit(&together, 1, memory_order_relaxed);
    __malloc_lock(r);
    FILE *f = __real___sfp(r);          // marks it as taken before returning
    __malloc_unlock(r);
    atomic_fetch_sub(&inside, 1);
    return f;
}
// Files opened so far, and how many of those while another thread was opening one too.
void gangstar_stdio_lock_counts(unsigned *files, unsigned *at_once) {
    *files = atomic_load(&opened); *at_once = atomic_load(&together);
}

#ifdef GANGSTAR_TEST_SPOT
/* Two threads take and give back FILEs as fast as they can, first without the lock as the
 * library does it, then with it: how often do both hold the same one? Nothing is opened. */
#include "utils/logger.h"
#include <psp2/kernel/threadmgr.h>
#define ROUNDS 200000u
static _Atomic(FILE *) held[2];
static atomic_uint same, ready;
static int locked;
static void take_and_give(unsigned me) {
    atomic_fetch_add(&ready, 1); while (atomic_load(&ready) < 2) sceKernelDelayThread(10);
    for (unsigned i = 0; i < ROUNDS; ++i) {
        FILE *f = locked ? __wrap___sfp(_REENT) : __real___sfp(_REENT);
        if (!f) continue;
        atomic_store(&held[me], f);
        if (atomic_load(&held[!me]) == f) atomic_fetch_add(&same, 1);
        atomic_store(&held[me], NULL);
        if (locked) __wrap___sfp_lock_acquire();
        f->_flags = 0;                  // as fclose() gives it back
        if (locked) __wrap___sfp_lock_release();
    }
}
static int second(SceSize n, void *p) { (void)n; (void)p; take_and_give(1); return 0; }
void gangstar_stdio_lock_test(void) {
    static int done; if (done) return; done = 1;
    for (locked = 0; locked < 2; ++locked) {
        atomic_store(&same, 0); atomic_store(&ready, 0);
        const int mine = sceKernelGetThreadCpuAffinityMask(0);
        const SceUID other = sceKernelCreateThread("stdio test", second, sceKernelGetThreadCurrentPriority(), 0x4000, 0,
                                                   mine == SCE_KERNEL_CPU_MASK_USER_0 ? SCE_KERNEL_CPU_MASK_USER_1 : SCE_KERNEL_CPU_MASK_USER_0, NULL);
        if (other < 0) return;
        sceKernelStartThread(other, 0, NULL);
        take_and_give(0);
        sceKernelWaitThreadEnd(other, NULL, NULL); sceKernelDeleteThread(other);
        l_warn("RIO_STDIO_LOCK test lock=%d rounds=%u same_file_twice=%u", locked, ROUNDS, atomic_load(&same));
    }
}
#endif
#endif
