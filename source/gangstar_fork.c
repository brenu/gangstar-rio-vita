/* Fork-join helper (see gangstar_fork.h).
 *
 * ticket = generation << 16 | pieces left. A piece is claimed by lowering the
 * ticket with compare-and-swap, so a helper that wakes late finds nothing to
 * claim, and one that does claim knows the job is still current: the caller
 * cannot return before every claimed piece is counted in `done`. */
#if defined(GANGSTAR_SKIN_SPLIT) || defined(GANGSTAR_POSE_SPLIT) || defined(GANGSTAR_FORK_HOST_TEST)
#include "gangstar_fork.h"
#include <stdatomic.h>
#include <stdint.h>
#define HELPERS 2u

static _Atomic uint32_t ticket;
static _Atomic uint32_t done;
static atomic_flag busy = ATOMIC_FLAG_INIT;   // a second caller just runs its pieces itself
static GangstarForkPiece job_fn;
static const void *job_context;
static unsigned helpers, generation, pieces_caller, pieces_total;

static int claim_and_run(void) {
    uint32_t t = atomic_load_explicit(&ticket, memory_order_acquire);
    do { if (!(t & 0xffffu)) return 0; }
    while (!atomic_compare_exchange_weak_explicit(&ticket, &t, t - 1, memory_order_acquire, memory_order_acquire));
    job_fn(job_context, (t & 0xffffu) - 1);
    atomic_fetch_add_explicit(&done, 1, memory_order_release);
    return 1;
}

#ifdef GANGSTAR_FORK_HOST_TEST
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
static sem_t wake;
static void wake_helpers(unsigned n) { while (n--) sem_post(&wake); }
static void pause_caller(void) { sched_yield(); }
static void *helper(void *unused) { (void)unused; for (;;) { sem_wait(&wake); while (claim_and_run()) {} } return 0; }
static int start_helper(unsigned i) { (void)i; pthread_t t; return !pthread_create(&t, 0, helper, 0) && !pthread_detach(t); }
static int prepare(void) { return !sem_init(&wake, 0, 0); }
#else
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>
static SceUID wake;
static void wake_helpers(unsigned n) { sceKernelSignalSema(wake, (int)n); }
static void pause_caller(void) { sceKernelDelayThread(20); }
static int helper(SceSize size, void *argument) {
    (void)size; (void)argument;
    for (;;) { sceKernelWaitSema(wake, 1, 0); while (claim_and_run()) {} }
    return 0;
}
SceUID gangstar_fork_threads[2];         // for the freeze notes
static int start_helper(unsigned i) {
    // Same priority as the frame thread (160), free to use any of its three cores.
    SceUID id = sceKernelCreateThread(i ? "gangstar_fork1" : "gangstar_fork0", helper, 160, 32 * 1024, 0,
        SCE_KERNEL_CPU_MASK_USER_ALL, 0);
    if (i < 2) gangstar_fork_threads[i] = id;
    return id >= 0 && sceKernelStartThread(id, 0, 0) >= 0;
}
static int prepare(void) { wake = sceKernelCreateSema("gangstar_fork", 0, 0, 0x7fffffff, 0); return wake >= 0; }
#endif

int gangstar_fork_start(void) {
    if (helpers) return 1;
    if (!prepare()) return 0;
    while (helpers < HELPERS && start_helper(helpers)) ++helpers;
    return helpers != 0;
}

int gangstar_fork_paused;   // comparison builds: the caller runs every piece
void gangstar_fork_run(GangstarForkPiece fn, const void *context, unsigned pieces) {
    if (!helpers || gangstar_fork_paused || pieces < 2 || pieces > 0xffffu || atomic_flag_test_and_set_explicit(&busy, memory_order_acquire)) {
        for (unsigned i = 0; i < pieces; ++i) fn(context, i);
        return;
    }
    pieces_total += pieces;
    job_fn = fn; job_context = context;
    atomic_store_explicit(&done, 0, memory_order_relaxed);
    generation = (generation + 1) & 0xffffu;
    atomic_store_explicit(&ticket, generation << 16 | pieces, memory_order_release);
    wake_helpers(helpers < pieces - 1 ? helpers : pieces - 1);
    while (claim_and_run()) ++pieces_caller;
    // Helpers are at most finishing the piece they hold: spin first, and only
    // sleep if one lost its core.
    for (unsigned spins = 0; atomic_load_explicit(&done, memory_order_acquire) != pieces; )
        if (++spins > 20000u) pause_caller();
    atomic_flag_clear_explicit(&busy, memory_order_release);
}

void gangstar_fork_counts(unsigned *by_caller, unsigned *by_helpers) {
    *by_caller = pieces_caller; *by_helpers = pieces_total - pieces_caller;
    pieces_caller = pieces_total = 0;
}
#endif
